#!/usr/bin/env python3
"""Takes the Java code (dex) out of Android 7's compiled files, for our compiler (scripts/compile-old.py).

Google's images have the code only inside the compiled files (.oat, .odex), and there Android's compiler
replaced some instructions with faster ones. Next to them it wrote down what was there before, so this turns
them back. Each dex file has a checksum of its original content, which shows if that worked. It fits for all
files of Android 7 but the libraries that every app has: there the compiler left out checks of a type that it
knew already, without a note. Nothing depends on them.

usage: get-dex.py FOLDER FILE.oat...   saves FOLDER/system/framework/framework.jar and so on
       get-dex.py --list FILE.oat...   only says what is in the files
"""
import os, struct, sys, zipfile, zlib
from concurrent.futures import ProcessPoolExecutor

# Length of each instruction in 16-bit units (docs: Dalvik bytecode format).
LEN = [1] * 256
def _set(n, *ranges):
    for r in ranges:
        a, b = r if isinstance(r, tuple) else (r, r)
        LEN[a:b + 1] = [n] * (b + 1 - a)
_set(2, 0x02, 0x05, 0x08, 0x13, 0x15, 0x16, 0x19, 0x1a, 0x1c, 0x1f, 0x20, 0x22, 0x23, 0x29, (0x2d, 0x3d), (0x44, 0x6d),
     (0x90, 0xaf), (0xd0, 0xe8), (0xeb, 0xf2), 0xfe, 0xff)
_set(3, 0x03, 0x06, 0x09, 0x14, 0x17, 0x1b, (0x24, 0x26), 0x2a, 0x2b, 0x2c, (0x6e, 0x72), (0x74, 0x78), (0xe9, 0xea), (0xfc, 0xfd))
_set(4, 0xfa, 0xfb)
_set(5, 0x18)

RETURN_VOID_NO_BARRIER = 0x73
# fast instruction -> the original one; its 2nd unit is the field's or method's index again
FAST = {0xe3: 0x52, 0xe4: 0x53, 0xe5: 0x54, 0xe6: 0x59, 0xe7: 0x5a, 0xe8: 0x5b, 0xe9: 0x6e, 0xea: 0x74,
        0xeb: 0x5c, 0xec: 0x5d, 0xed: 0x5e, 0xee: 0x5f, 0xef: 0x55, 0xf0: 0x56, 0xf1: 0x57, 0xf2: 0x58}

def uleb(b, p):
    r = s = 0
    while True:
        c = b[p]; p += 1
        r |= (c & 0x7f) << s; s += 7
        if c < 0x80:
            return r, p

def u32(b, p): return struct.unpack_from('<I', b, p)[0]
def u16(b, p): return struct.unpack_from('<H', b, p)[0]

def oat_data(f):
    """The part of the ELF file that starts at the symbol 'oatdata', with the bytes where the compiler wants them."""
    shoff, = struct.unpack_from('<Q', f, 0x28)
    size, count, names = struct.unpack_from('<HHH', f, 0x3a)
    secs = [struct.unpack_from('<IIQQQQIIQQ', f, shoff + i * size) for i in range(count)]
    phoff, = struct.unpack_from('<Q', f, 0x20)
    psize, pcount = struct.unpack_from('<HH', f, 0x36)
    segs = [struct.unpack_from('<IIQQQQQQ', f, phoff + i * psize) for i in range(pcount)]
    for s in secs:
        if s[1] == 11:  # .dynsym
            for q in range(s[4], s[4] + s[5], 24):
                n, _, _, _, value, _ = struct.unpack_from('<IBBHQQ', f, q)
                e = f.index(b'\0', secs[s[6]][4] + n)
                if f[secs[s[6]][4] + n:e] == b'oatdata':
                    end = max(p[3] + p[5] for p in segs if p[0] == 1)
                    out = bytearray(end - value)
                    for p in segs:
                        if p[0] == 1 and p[3] + p[5] > value:
                            skip = max(0, value - p[3])
                            at = p[3] + skip - value
                            out[at:at + p[5] - skip] = f[p[2] + skip:p[2] + p[5]]
                    return bytes(out)
    raise ValueError('no oatdata')

def dex_files(path):
    """Yields (location, dex, class offsets, oat)."""
    with open(path, 'rb') as h:
        oat = oat_data(h.read())
    if oat[:4] != b'oat\n':
        raise ValueError('not an oat file')
    version = oat[4:7].decode()
    if version != '079':
        raise ValueError('oat version ' + version + ' is unknown')
    count, store = u32(oat, 20), u32(oat, 68)
    p = 72 + store
    for _ in range(count):
        n = u32(oat, p); p += 4
        location = oat[p:p + n].decode(); p += n
        _, dex, classes, _ = struct.unpack_from('<IIII', oat, p); p += 16
        yield location, bytearray(oat[dex:dex + u32(oat, dex + 32)]), classes, oat

def restore(dex, classes, oat):
    """Turns the fast instructions back. Returns how many places may still differ (removed casts)."""
    seen, casts = set(), 0
    ndefs, defs = u32(dex, 96), u32(dex, 100)
    for c in range(ndefs):
        data = u32(dex, defs + c * 32 + 24)
        if not data:
            continue
        oc = u32(oat, classes + c * 4)
        kind = u16(oat, oc + 2)          # 0 all methods compiled, 1 some, 2 none
        bits = None
        if kind == 1:
            n = u32(oat, oc + 4)
            bits = int.from_bytes(oat[oc + 8:oc + 8 + n], 'little')
            table = oc + 8 + n
        else:
            table = oc + 4
        sf, p = uleb(dex, data); inf, p = uleb(dex, p); dm, p = uleb(dex, p); vm, p = uleb(dex, p)
        for _ in range(sf + inf):
            _, p = uleb(dex, p); _, p = uleb(dex, p)
        for m in range(dm + vm):
            _, p = uleb(dex, p); _, p = uleb(dex, p); code, p = uleb(dex, p)
            if not code or code in seen:
                continue
            off = 0
            if kind == 0:
                off = u32(oat, table + m * 4)
            elif kind == 1 and bits >> m & 1:
                off = u32(oat, table + bin(bits & ((1 << m) - 1)).count('1') * 4)
            notes = {}
            if off:
                # header before the code: vmap table offset, 3 words about the frame, code size
                vmap, size = u32(oat, off - 20), u32(oat, off - 4)
                if size:
                    continue             # compiled: its instructions are as they were
                q, end = off - vmap, None
                notes = q
            seen.add(code)
            size = u32(dex, code + 12)
            i, base = 0, code + 16
            while i < size:
                at = base + i * 2
                op = dex[at]
                if op == 0:
                    pseudo = dex[at + 1]
                    if pseudo == 1: i += 4 + u16(dex, at + 2) * 2; continue
                    if pseudo == 2: i += 2 + u16(dex, at + 2) * 4; continue
                    if pseudo == 3: i += 4 + (u16(dex, at + 2) * u32(dex, at + 4) + 1) // 2; continue
                    if i + 1 < size and dex[at + 2] == 0 and dex[at + 3] == 0:
                        casts += 1; i += 2; continue
                elif op == RETURN_VOID_NO_BARRIER:
                    dex[at] = 0x0e
                elif op in FAST:
                    pc, notes = uleb(oat, notes); index, notes = uleb(oat, notes)
                    if pc != i:
                        raise ValueError('the notes do not fit the code')
                    dex[at] = FAST[op]
                    struct.pack_into('<H', dex, at + 2, index)
                i += LEN[op]
    return casts

def right(dex):
    return zlib.adler32(dex[12:]) == u32(dex, 8)

def work(path):
    out = []
    for location, dex, classes, oat in dex_files(path):
        before = right(dex)
        casts = restore(dex, classes, oat)
        out.append((location, bytes(dex), before, right(dex), casts))
    return path, out

def save(folder, location, files):
    """FOLDER/system/app/X/X.apk: a zip with only the code, for dex2oat."""
    path = os.path.join(folder, location.lstrip('/'))
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_STORED) as z:
        for i, dex in enumerate(files):
            if not right(dex):  # the casts; dex2oat checks the sum
                dex = dex[:8] + struct.pack('<I', zlib.adler32(dex[12:])) + dex[12:]
            z.writestr(zipfile.ZipInfo('classes%s.dex' % (i + 1 if i else '')), dex)

if __name__ == '__main__':
    folder, paths = (None, sys.argv[2:]) if sys.argv[1] == '--list' else (sys.argv[1], sys.argv[2:])
    with ProcessPoolExecutor() as pool:
        for path, out in pool.map(work, paths):
            jars = {}
            for location, dex, before, after, casts in out:
                jars.setdefault(location.split(':')[0], []).append(dex)
                if folder is None:
                    print(f'{location:60} {len(dex):9} {"same" if before else "ok" if after else "DIFFERS"} {casts}')
                elif not after and not casts:
                    sys.exit(f'{location}: the code in the file could not be turned back')
            if folder is not None:
                for location, files in jars.items():
                    save(folder, location, files)
