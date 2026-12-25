#!/usr/bin/env python3
"""Unpack Android's packages of system files (APEX) into plain folders.

    scripts/unpack-apex.py FOLDER FILE.apex...      makes FOLDER/com.android.art, FOLDER/com.android.runtime, …

An APEX is a zip file with a disk image in it, an ext4 file system that Android mounts. macOS can't read ext4,
so this does: only what these images use (files in extents, no journal, nothing compressed or encrypted).
"""
import concurrent.futures
import os
import pathlib
import stat
import struct
import sys
import zipfile


class Ext4:
    def __init__(self, data):
        self.data = data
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
            return
        else:
            raise ValueError(f"{to.name} is neither a file nor a folder")
        to.chmod(stat.S_IMODE(mode) & 0o777 | (0o700 if stat.S_ISDIR(mode) else 0o600))
        os.utime(to, (when, when))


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
    with zipfile.ZipFile(file) as z:
        name, version = manifest(z.read("apex_manifest.pb"))
        if not name.replace(".", "").replace("_", "").isalnum():
            raise ValueError("a strange package name")
        Ext4(z.read("apex_payload.img")).unpack(2, folder / name)
    path = f"/{file.parent.parent.name}/apex/{file.name}"
    return (f'    <apex-info moduleName="{name}" modulePath="{path}" preinstalledModulePath="{path}" versionCode="{version}" versionName="" '
            f'isFactory="true" isActive="true" lastUpdateMillis="{int(file.stat().st_mtime)}" provideSharedApexLibs="false" '
            f'partition="{file.parent.parent.name.upper()}">\n    </apex-info>\n')


def main():
    folder = pathlib.Path(sys.argv[1])
    folder.mkdir(exist_ok=True)
    with concurrent.futures.ProcessPoolExecutor() as pool:
        entries = list(pool.map(one, map(pathlib.Path, sys.argv[2:]), [folder] * len(sys.argv[2:])))
    # the list that Android's apexd writes when it has mounted them all
    (folder / "apex-info-list.xml").write_text('<?xml version="1.0" encoding="utf-8"?>\n<apex-info-list>\n' + "".join(entries) + "</apex-info-list>\n")
    print(f"{len(entries)} packages of system files unpacked")


if __name__ == "__main__":
    main()
