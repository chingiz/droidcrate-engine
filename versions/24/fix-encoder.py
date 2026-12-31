"""Android 7's own H.264 encoder and decoder read some 32-bit numbers with all 64 bits of a register.

Their hand-written functions get the length of a picture's row, for example, as a 32-bit argument. The upper half of such a
register is undefined, and the encoder's compiled code does leave something in it, so it soon reads from a wrong address and
crashes. Google repaired its source later: there each function first widens these arguments (Android 10 has it). This does the
same in the finished file: a function's first instruction becomes a jump to a few new ones behind the library's code, which
widen the arguments, do that first instruction and jump back.

    python3 -I fix-encoder.py FOLDER        with libstagefright_soft_avcenc.so and libstagefright_soft_avcdec.so
"""
import hashlib
import os
import struct
import sys

FILES = {  # what Google's look like, and how many of the functions below they have
    "libstagefright_soft_avcenc.so": ("4d77bb0883b7c5bb50fb1050b2c460ddd92e41004eafc286c9b06069d58c6df0", 65),
    "libstagefright_soft_avcdec.so": ("4303ea121953ca250bfcae921b153be7312d144c0db3add18a75a23772116e1d", 62),
}
# The number of each argument that is a 32-bit one and gets used with 64 bits, and the functions (their names end in _av8).
# None of these is a pointer: compared with the declarations in libavc's headers, android-7.0.0_r1.
WIDEN = {
    (1,): """ih264_deblk_chroma_horz_bs4 ih264_deblk_chroma_horz_bslt4 ih264_deblk_chroma_vert_bs4 ih264_deblk_chroma_vert_bslt4
        ih264_deblk_luma_horz_bs4 ih264_deblk_luma_horz_bslt4 ih264_deblk_luma_vert_bs4 ih264_deblk_luma_vert_bslt4
        ih264_pad_top""",
    (1, 3): "ih264_pad_left_chroma ih264_pad_left_luma ih264_pad_right_chroma ih264_pad_right_luma",
    (2, 3): """ih264_interleave_copy ih264_weighted_pred_chroma ih264_weighted_pred_luma ih264e_sixtapfilter_horz
        ime_calculate_sad4_prog ime_compute_sad_16x16 ime_compute_sad_16x16_ea8 ime_compute_sad_16x16_fast ime_compute_sad_16x8
        ime_compute_satqd_16x16_lumainter""",
    (2, 3, 4, 5): """ih264_inter_pred_luma_copy ih264_inter_pred_luma_horz ih264_inter_pred_luma_horz_hpel_vert_hpel
        ih264_inter_pred_luma_horz_hpel_vert_qpel ih264_inter_pred_luma_horz_qpel ih264_inter_pred_luma_horz_qpel_vert_hpel
        ih264_inter_pred_luma_horz_qpel_vert_qpel ih264_inter_pred_luma_vert ih264_inter_pred_luma_vert_qpel""",
    (2, 3, 4, 5, 6, 7): "ih264_inter_pred_chroma",
    (3,): """ih264_intra_pred_chroma_8x8_mode_dc ih264_intra_pred_chroma_8x8_mode_horz ih264_intra_pred_chroma_8x8_mode_plane
        ih264_intra_pred_chroma_8x8_mode_vert ih264_intra_pred_luma_16x16_mode_dc ih264_intra_pred_luma_16x16_mode_horz
        ih264_intra_pred_luma_16x16_mode_plane ih264_intra_pred_luma_16x16_mode_vert ih264_intra_pred_luma_4x4_mode_dc
        ih264_intra_pred_luma_4x4_mode_diag_dl ih264_intra_pred_luma_4x4_mode_diag_dr ih264_intra_pred_luma_4x4_mode_horz
        ih264_intra_pred_luma_4x4_mode_horz_d ih264_intra_pred_luma_4x4_mode_horz_u ih264_intra_pred_luma_4x4_mode_vert
        ih264_intra_pred_luma_4x4_mode_vert_l ih264_intra_pred_luma_4x4_mode_vert_r ih264_intra_pred_luma_8x8_mode_dc
        ih264_intra_pred_luma_8x8_mode_diag_dl ih264_intra_pred_luma_8x8_mode_diag_dr ih264_intra_pred_luma_8x8_mode_horz
        ih264_intra_pred_luma_8x8_mode_horz_d ih264_intra_pred_luma_8x8_mode_horz_u ih264_intra_pred_luma_8x8_mode_vert
        ih264_intra_pred_luma_8x8_mode_vert_l ih264_intra_pred_luma_8x8_mode_vert_r""",
    (3, 4): """ih264_iquant_itrans_recon_4x4 ih264_iquant_itrans_recon_4x4_dc ih264_iquant_itrans_recon_8x8
        ih264_iquant_itrans_recon_8x8_dc ih264_iquant_itrans_recon_chroma_4x4 ih264_iquant_itrans_recon_chroma_4x4_dc
        ih264_resi_trans_quant_4x4 ih264_resi_trans_quant_chroma_4x4 ih264e_evaluate_intra16x16_modes
        ih264e_evaluate_intra_chroma_modes ih264e_sixtap_filter_2dvh_vert ime_calculate_sad2_prog""",
    (3, 4, 5): """ih264_default_weighted_pred_chroma ih264_default_weighted_pred_luma ih264_weighted_bi_pred_chroma
        ih264_weighted_bi_pred_luma""",
    (4, 5): "ime_calculate_sad3_prog ime_sub_pel_compute_sad_16x16",
}


def functions(lib):
    """The library's functions by name, with their addresses."""
    at, size, count = struct.unpack_from("<Q", lib, 40)[0], *struct.unpack_from("<HH", lib, 58)
    sections = [struct.unpack_from("<IIQQQQIIQQ", lib, at + i * size) for i in range(count)]
    symbols = next(s for s in sections if s[1] == 11)
    names, found = sections[symbols[6]][4], {}
    for i in range(symbols[4], symbols[4] + symbols[5], 24):
        name, info, _, _, value, _ = struct.unpack_from("<IBBHQQ", lib, i)
        if info & 15 in (0, 2) and value:       # those written by hand don't say that they are functions
            found[lib[names + name:lib.index(b"\0", names + name)].decode()] = value
    return found


def movable(word):
    """Whether this instruction does the same at another address."""
    return not (word & 0x7c000000 == 0x14000000 or word & 0xff000010 == 0x54000000 or word & 0x7c000000 == 0x34000000
                or word & 0x1f000000 == 0x10000000 or word & 0x3b000000 == 0x18000000 or word & 0xfc000000 == 0xd4000000)


def jump(at, to):
    return 0x14000000 | ((to - at) // 4 & 0x3ffffff)


def repaired(lib, number):
    lib = bytearray(lib)
    head, size, count = struct.unpack_from("<Q", lib, 32)[0], *struct.unpack_from("<HH", lib, 54)
    loads = [p for p in range(head, head + size * count, size) if struct.unpack_from("<I", lib, p)[0] == 1]
    offset, start, _, length = struct.unpack_from("<QQQQ", lib, loads[0] + 8)
    end, limit = offset + length, struct.unpack_from("<Q", lib, loads[1] + 8)[0]
    shift = start - offset      # an address in memory is that much more than its place in the file
    known = functions(lib)
    at = end + 3 & ~3
    done = 0
    for arguments, names in WIDEN.items():
        for name in names.split():
            entry = known.get(name + "_av8")
            if not entry:
                continue        # the encoder and the decoder have some of them each
            first, = struct.unpack_from("<I", lib, entry - shift)
            assert movable(first), name
            new = [0x93407c00 | n << 5 | n for n in arguments] + [first]    # sxtw x<n>, w<n>
            new.append(jump(at + shift + 4 * len(new), entry + 4))
            assert at + 4 * len(new) <= limit and not any(lib[at:at + 4 * len(new)]), "no room left"
            struct.pack_into("<%dI" % len(new), lib, at, *new)
            struct.pack_into("<I", lib, entry - shift, jump(entry, at + shift))
            at += 4 * len(new)
            done += 1
    assert done == number, done
    struct.pack_into("<QQ", lib, loads[0] + 32, at - offset, at - offset)
    return bytes(lib)


for file, (sum_, number) in FILES.items():
    path = os.path.join(sys.argv[1], file)
    before = path + ".orig" if os.path.exists(path + ".orig") else path
    with open(before, "rb") as f:
        lib = f.read()
    if hashlib.sha256(lib).hexdigest() != sum_:
        print(file + ": not the one that I know, so it stays as it is")
        continue
    if before == path:
        with open(path + ".orig", "wb") as f:
            f.write(lib)
    with open(path + ".new", "wb") as f:
        f.write(repaired(lib, number))
    os.chmod(path + ".new", 0o644)
    os.replace(path + ".new", path)     # a running Android keeps the file it has open
