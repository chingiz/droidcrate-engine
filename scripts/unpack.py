#!/usr/bin/env python3
"""Unpack Android's disk images into plain folders.

    scripts/unpack.py FOLDER FILE.[c]apex...        makes FOLDER/com.android.art, FOLDER/com.android.runtime, …
                                                    Android 10 has them as folders already; these are moved there
    scripts/unpack.py --image FILE.img FOLDER       a file system, such as system.img
    scripts/unpack.py --super FILE.img FOLDER       Android 10 and newer: a disk with several of them, put together
    scripts/unpack.py --ramdisk FILE.img FOLDER     the files that Android starts from

An APEX, a package of system files, is a zip file with a disk image in it, an ext4 file system that Android mounts.
macOS can't read ext4, so this does: only what these images use (files in extents, no journal, nothing compressed or
encrypted).
"""
import concurrent.futures
import ctypes
import gzip
import json
import mmap
import os
import pathlib
import stat
import struct
import sys
import zipfile


libc = ctypes.CDLL(None, use_errno=True)


def label(path, value):
    """Keep a file's SELinux label where the engine looks for it (src/sys_file.c)"""
    if libc.setxattr(os.fsencode(path), b"linux.security.selinux", value, ctypes.c_size_t(len(value)), 0, 1):
        raise OSError(ctypes.get_errno(), "can't label", str(path))


def owner(path, uid, gid, mode):
    """Say whose file it is, as the engine does: in the file's creation time, with a flag (src/path.c)"""
    value = uid | gid << 21 | mode << 42
    asked = struct.pack("<HHIIIII", 5, 0, 0x200 | 0x40000, 0, 0, 0, 0)  # the time and the flags
    if libc.setattrlist(os.fsencode(path), asked, struct.pack("<qqI", value // 10**9, value % 10**9, 8), ctypes.c_size_t(20), 1):
        raise OSError(ctypes.get_errno(), "can't set the owner of", str(path))


class Ext4:
    def __init__(self, data, labels=False):
        self.data = data
        self.labels = labels
        sb = data[1024:2048]
        if struct.unpack_from("<H", sb, 56)[0] != 0xEF53:
            raise ValueError("not an ext4 image")
        needs = struct.unpack_from("<I", sb, 96)[0]
        if needs & ~(0x2 | 0x40 | 0x80 | 0x200):  # file types in folders, extents, 64 bit, flexible groups
            raise ValueError(f"an ext4 image with features this can't read ({needs:#x})")
        self.block = 1024 << struct.unpack_from("<I", sb, 24)[0]
        self.first = struct.unpack_from("<I", sb, 20)[0]
        self.per_group = struct.unpack_from("<I", sb, 40)[0]
        self.inode_size = struct.unpack_from("<H", sb, 88)[0]
        self.wide = bool(needs & 0x80)
        self.group_size = struct.unpack_from("<H", sb, 254)[0] if self.wide else 32

    def inode(self, number):
        group, index = divmod(number - 1, self.per_group)
        at = (self.first + 1) * self.block + group * self.group_size
        table = struct.unpack_from("<I", self.data, at + 8)[0]
        if self.wide:
            table |= struct.unpack_from("<I", self.data, at + 40)[0] << 32
        at = table * self.block + index * self.inode_size
        return self.data[at:at + self.inode_size]

    def pieces(self, node):
        """(block in the file, number of blocks, block in the image) of an extent tree"""
        magic, entries, _, depth = struct.unpack_from("<HHHH", node)
        if magic != 0xF30A:
            raise ValueError("a file without extents")
        for i in range(entries):
            if depth:
                _, low, high = struct.unpack_from("<IIH", node, 12 + 12 * i)
                at = (high << 32 | low) * self.block
                yield from self.pieces(self.data[at:at + self.block])
            else:
                logical, count, high, low = struct.unpack_from("<IHHI", node, 12 + 12 * i)
                if count <= 32768:  # more means reserved but never written, which reads as zeros
                    yield logical, count, high << 32 | low

    def content(self, inode):
        size = struct.unpack_from("<I", inode, 4)[0] | struct.unpack_from("<I", inode, 108)[0] << 32
        if stat.S_ISLNK(struct.unpack_from("<H", inode)[0]) and size < 60:
            return bytes(inode[40:40 + size])
        out = bytearray(size)
        for logical, count, block in self.pieces(inode[40:100]):
            at, end = logical * self.block, min((logical + count) * self.block, size)
            out[at:end] = self.data[block * self.block:block * self.block + end - at]
        return bytes(out)

    def selinux(self, inode):
        """The attribute security.selinux: behind the inode's own fields, or in a block of its own"""
        places = []
        extra = struct.unpack_from("<H", inode, 128)[0] if len(inode) > 128 else 0
        if extra and struct.unpack_from("<I", inode, 128 + extra)[0] == 0xEA020000:
            places.append((inode[132 + extra:], 0))
        block = struct.unpack_from("<I", inode, 104)[0] | struct.unpack_from("<H", inode, 118)[0] << 32
        if block:
            places.append((self.data[block * self.block:(block + 1) * self.block], 32))
        for data, at in places:
            while at + 16 <= len(data) and data[at:at + 4] != bytes(4):
                length, index, start, _, size = struct.unpack_from("<BBHII", data, at)
                if index == 6 and data[at + 16:at + 16 + length] == b"selinux":
                    return data[start:start + size]
                at += (16 + length + 3) & ~3
        return None

    def folder(self, inode):
        data, at = self.content(inode), 0
        while at + 8 <= len(data):
            number, length, name = struct.unpack_from("<IHB", data, at)
            text = data[at + 8:at + 8 + name].decode()
            if number and text not in (".", ".."):
                yield text, number
            at += length or len(data)

    def unpack(self, number, to):
        inode = self.inode(number)
        mode, when = struct.unpack_from("<H", inode)[0], struct.unpack_from("<I", inode, 16)[0]
        if stat.S_ISDIR(mode):
            to.mkdir()
            for name, child in self.folder(inode):
                if "/" in name:
                    raise ValueError("a strange file name")
                if name != "lost+found":
                    self.unpack(child, to / name)
        elif stat.S_ISREG(mode):
            to.write_bytes(self.content(inode))
        elif stat.S_ISLNK(mode):
            to.symlink_to(self.content(inode).decode())
        else:
            raise ValueError(f"{to.name} is neither a file nor a folder")
        kept = self.selinux(inode) if self.labels else None
        if kept:
            label(to, kept)
        if stat.S_ISLNK(mode):
            return
        to.chmod(stat.S_IMODE(mode) & 0o777 | (0o700 if stat.S_ISDIR(mode) else 0o600))
        os.utime(to, (when, when))
        uid = struct.unpack_from("<H", inode, 2)[0] | struct.unpack_from("<H", inode, 120)[0] << 16
        gid = struct.unpack_from("<H", inode, 24)[0] | struct.unpack_from("<H", inode, 122)[0] << 16
        if self.labels and (uid or gid or mode & 0o7000 or stat.S_IMODE(mode) != stat.S_IMODE(to.stat().st_mode)):
            owner(to, uid, gid, stat.S_IMODE(mode))


def manifest(data):
    """Name and version, the first two fields of apex_manifest.pb: a string and a number of 7 bits per byte."""
    end = 2 + data[1]
    if data[0] != 10 or data[1] > 127 or data[end] != 16:
        raise ValueError("a manifest this can't read")
    version = 0
    for i, byte in enumerate(data[end + 1:]):
        version |= (byte & 127) << 7 * i
        if byte < 128:
            break
    return data[2:end].decode(), version


def one(file, folder):
    if file.suffix == ".capex":  # Android would unpack it to /data when it starts
        with zipfile.ZipFile(file) as z:
            file.with_suffix(".apex").write_bytes(z.read("original_apex"))
        file.unlink()
        file = file.with_suffix(".apex")
    made = int(file.stat().st_mtime)
    about = zipfile.Path(file) if file.is_file() else file
    if (about / "apex_manifest.pb").exists():
        name, version = manifest((about / "apex_manifest.pb").read_bytes())
    else:
        about = json.loads((about / "apex_manifest.json").read_text())
        name, version = about["name"], about["version"]
    if not name.replace(".", "").replace("_", "").isalnum():
        raise ValueError("a strange package name")
    if file.is_dir():
        file.rename(folder / name)
    else:
        with zipfile.ZipFile(file) as z:
            Ext4(z.read("apex_payload.img"), labels=True).unpack(2, folder / name)
    path = f"/{file.parent.parent.name}/apex/{file.name}"
    return (f'    <apex-info moduleName="{name}" modulePath="{path}" preinstalledModulePath="{path}" versionCode="{version}" versionName="" '
            f'isFactory="true" isActive="true" lastUpdateMillis="{made}" provideSharedApexLibs="false" '
            f'partition="{file.parent.parent.name.upper()}">\n    </apex-info>\n')


def image(file, folder):
    with open(file, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        Ext4(data, labels=True).unpack(2, folder)


def partitions(data):
    """(name, start) of what is in a system.img of Android 10 and newer: a disk (GPT) whose partition "super" has a table
    of its own (Android's liblp)"""
    at, count, size = struct.unpack_from("<QII", data, 512 + 72)
    for i in range(count):
        entry = data[at * 512 + i * size:at * 512 + (i + 1) * size]
        if entry[56:128].decode("utf-16le").strip("\0") == "super":
            start = struct.unpack_from("<Q", entry, 32)[0] * 512
            break
    else:
        raise ValueError("no partition named super")
    table = start + 3 * 4096  # behind a reserved block and two copies of the geometry
    magic, _, _, header = struct.unpack_from("<IHHI", data, table)
    if data[512:520] != b"EFI PART" or magic != 0x414C5030:
        raise ValueError("not a disk image of Android")
    parts, pieces = (struct.unpack_from("<III", data, table + 80 + 12 * i) for i in (0, 1))
    for i in range(parts[1]):
        name, _, first, count, _ = struct.unpack_from("<36sIIII", data, table + header + parts[0] + i * parts[2])
        if count == 0:
            continue
        _, kind, sector, _ = struct.unpack_from("<QIQI", data, table + header + pieces[0] + first * pieces[2])
        if count != 1 or kind != 0:
            raise ValueError("a partition in several pieces")
        yield name.rstrip(b"\0").decode(), start + sector * 512


def partition(file, start, folder):
    with open(file, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ, offset=start) as data:
        Ext4(data, labels=True).unpack(2, folder)


def disk(file, folder):
    """The partition "system" is the top folder; the others belong into the empty folders it has for them"""
    with open(file, "rb") as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        found = {name: start for name, start in partitions(data) if name in ("system", "system_ext", "product", "vendor")}
    with concurrent.futures.ProcessPoolExecutor() as pool:
        jobs = [pool.submit(partition, file, start, folder if name == "system" else folder.with_name(f"{folder.name}.{name}")) for name, start in found.items()]
        for job in jobs:
            job.result()
    for name in found:
        if name != "system":
            (folder / name).rmdir()
            folder.with_name(f"{folder.name}.{name}").rename(folder / name)


def ramdisk(file, folder):
    """A cpio archive in its "newc" form: for each file 13 numbers of 8 digits, the name, the content"""
    data, at = gzip.decompress(file.read_bytes()), 0
    folder.mkdir()
    while data[at:at + 6] == b"070701":
        field = [int(data[at + 6 + 8 * i:at + 14 + 8 * i], 16) for i in range(13)]
        mode, size, length = field[1], field[6], field[11]
        name = data[at + 110:at + 110 + length - 1].decode()
        start = (at + 110 + length + 3) & ~3
        content, at = data[start:start + size], (start + size + 3) & ~3
        if name == "TRAILER!!!":
            return
        to = folder / name
        if name.startswith("/") or ".." in name.split("/"):
            raise ValueError("a strange file name")
        if stat.S_ISDIR(mode):
            to.mkdir(exist_ok=True)
        elif stat.S_ISLNK(mode):
            to.symlink_to(content.decode())
        elif stat.S_ISREG(mode):
            to.write_bytes(content)
            to.chmod(stat.S_IMODE(mode) & 0o777 | 0o600)
    raise ValueError("not a whole ramdisk")


def main():
    if sys.argv[1] in ("--image", "--super", "--ramdisk"):
        {"--image": image, "--super": disk, "--ramdisk": ramdisk}[sys.argv[1]](pathlib.Path(sys.argv[2]), pathlib.Path(sys.argv[3]))
        return
    folder = pathlib.Path(sys.argv[1])
    folder.mkdir(exist_ok=True)
    with concurrent.futures.ProcessPoolExecutor() as pool:
        entries = list(pool.map(one, map(pathlib.Path, sys.argv[2:]), [folder] * len(sys.argv[2:])))
    # the list that Android's apexd writes when it has mounted them all
    (folder / "apex-info-list.xml").write_text('<?xml version="1.0" encoding="utf-8"?>\n<apex-info-list>\n' + "".join(entries) + "</apex-info-list>\n")
    print(f"{len(entries)} packages of system files unpacked")


if __name__ == "__main__":
    main()
