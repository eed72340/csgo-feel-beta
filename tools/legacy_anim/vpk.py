"""Source VPK (v1/v2) 只读访问：目录树解析 + 单文件读取。

只做读取，不写游戏目录，不执行任何游戏二进制。
"""
from __future__ import annotations

import struct
import zlib
from pathlib import Path

VPK_MAGIC = 0x55AA1234


class Vpk:
    def __init__(self, directory: Path):
        self.dir_path = Path(directory)
        self.entries, self.data_start = self._read_tree()

    def _read_tree(self):
        with self.dir_path.open('rb') as f:
            magic, version, tree_size = struct.unpack('<III', f.read(12))
            if magic != VPK_MAGIC or version not in (1, 2):
                raise ValueError(f'not a Source VPK: {self.dir_path}')
            header_size = 12 if version == 1 else 28
            f.seek(header_size)
            tree = f.read(tree_size)
        pos = 0

        def string():
            nonlocal pos
            end = tree.index(b'\0', pos)
            s = tree[pos:end].decode('utf-8')
            pos = end + 1
            return s

        entries = {}
        while True:
            ext = string()
            if not ext:
                break
            while True:
                folder = string()
                if not folder:
                    break
                while True:
                    name = string()
                    if not name:
                        break
                    crc, preload_size, archive, offset, size, terminator = struct.unpack_from(
                        '<IHHIIH', tree, pos)
                    pos += 18
                    if terminator != 0xFFFF:
                        raise ValueError('invalid VPK entry terminator')
                    preload = tree[pos:pos + preload_size]
                    pos += preload_size
                    filename = ('' if folder == ' ' else folder + '/') + name + ('' if ext == ' ' else '.' + ext)
                    entries[filename.lower()] = (crc, archive, offset, size, preload)
        return entries, header_size + tree_size

    def contains(self, path: str) -> bool:
        return path.lower() in self.entries

    def read(self, path: str) -> bytes:
        crc, archive, offset, size, preload = self.entries[path.lower()]
        if archive == 0x7FFF:
            with self.dir_path.open('rb') as f:
                f.seek(self.data_start + offset)
                payload = preload + f.read(size)
        else:
            part = self.dir_path.with_name(f'pak01_{archive:03d}.vpk')
            with part.open('rb') as f:
                f.seek(offset)
                payload = preload + f.read(size)
        if zlib.crc32(payload) & 0xFFFFFFFF != crc:
            raise ValueError(f'CRC mismatch: {path}')
        return payload
