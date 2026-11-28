#!/usr/bin/env python3
"""List and extract Qt resource (RCC) entries embedded in a Windows PE.

Topaz Video 1.7.2 links its QML as plain C++ arrays (no "qres" header), so the
three RCC section bases are supplied on the command line. Defaults are the
values located in Topaz Video 1.7.2's Topaz Video.exe; re-locate them after an
upgrade by scanning for the root node pattern (name_off=0, flags=dir,
child_count 1..65535, child_offset=1, 8 zero bytes) and validating the names.

Qt 6.10 binary RCC layout (big-endian), node = 22 bytes:
  +0  u32 name_offset        (relative to names base)
  +4  u16 flags              1=zlib, 2=directory, 4=zstd
  +6  u32 child_count        (directory)
  |   u16 country, u16 language  (file)
  +10 u32 child_offset       (directory, relative to tree base)
  |   u32 data_offset        (file, relative to data base)
  +14 u64 last_modified
Names entry: u16 length, u32 hash, UTF-16BE name.
File data: at data base + data_offset, u32 uncompressed size then zlib stream
(flags & 1).

Usage:
  qrc_extract.py <exe> list [substring] [--tree N --names N --data N]
  qrc_extract.py <exe> extract <substring> <outdir> [--tree N --names N --data N]
"""

from __future__ import annotations

import argparse
import struct
import sys
import zlib
from pathlib import Path

DEFAULT_TREE = 18_683_968
DEFAULT_NAMES = 18_666_096
DEFAULT_DATA = 956_368
NODE_SIZE = 22

FLAG_ZLIB = 0x1
FLAG_DIR = 0x2
FLAG_ZSTD = 0x4


class Rcc:
    def __init__(self, blob: bytes, tree: int, names: int, data: int):
        self.blob = blob
        self.tree = tree
        self.names = names
        self.data = data
        self._check_root()

    def _check_root(self) -> None:
        if self.tree + NODE_SIZE > len(self.blob):
            raise ValueError("tree base outside file")
        name_off, flags, child_count = struct.unpack_from(">IHI", self.blob, self.tree)
        if name_off != 0 or not flags & FLAG_DIR:
            raise ValueError(f"root node invalid (name_off={name_off}, flags={flags})")
        if child_count == 0:
            raise ValueError("root node has no children")

    def read_name(self, off: int) -> str:
        pos = self.names + off
        (length,) = struct.unpack_from(">H", self.blob, pos)
        if length > 4096:
            raise ValueError(f"name length {length} at offset {off} is implausible")
        # entry: u16 length, u32 hash, then the UTF-16BE text
        raw = self.blob[pos + 6:pos + 6 + length * 2]
        try:
            return raw.decode("utf-16-be")
        except UnicodeDecodeError as exc:
            raise ValueError(f"bad name at offset {off:#x} (len {length}): {exc}") from exc

    def walk(self, with_data: bool = True, only: str = ""):
        """Yield (path, data, flags) for every file node; data is b"" if skipped.

        Children of a directory live at node indices [child_offset, +count)
        computed by rcc's writeDataStructure — they are NOT adjacent to the
        parent node, so traversal is by absolute node index, not by address.
        """
        stack: list[tuple[int, str]] = [(0, "")]
        while stack:
            node, prefix = stack.pop()
            node_off = self.tree + node * NODE_SIZE
            (flags,) = struct.unpack_from(">H", self.blob, node_off + 4)
            if not flags & FLAG_DIR:
                raise ValueError(f"node {node} in directory walk is a file ({prefix!r})")
            (child_count,) = struct.unpack_from(">I", self.blob, node_off + 6)
            (child_off,) = struct.unpack_from(">I", self.blob, node_off + 10)
            for i in range(child_count):
                child = self.tree + (child_off + i) * NODE_SIZE
                (c_name_off,) = struct.unpack_from(">I", self.blob, child)
                (c_flags,) = struct.unpack_from(">H", self.blob, child + 4)
                (c_field,) = struct.unpack_from(">I", self.blob, child + 10)
                name = self.read_name(c_name_off)
                path = f"{prefix}/{name}"
                if c_flags & FLAG_DIR:
                    stack.append((child_off + i, path))
                    continue
                data = self._read_data(child, c_flags, c_field) \
                    if with_data and only in path else b""
                yield path, data, c_flags

    def _read_data(self, node_off: int, flags: int, data_off: int) -> bytes:
        # Every file entry is [u32 payload_size][payload]; the tree's
        # data_offset points at that size word (QResourceRoot::data).  A zlib
        # payload is qCompress output: [u32 uncompressed_size][zlib stream].
        pos = self.data + data_off
        (csize,) = struct.unpack_from(">I", self.blob, pos)
        payload = self.blob[pos + 4:pos + 4 + csize]
        if len(payload) != csize:
            raise ValueError(f"truncated payload at {node_off:#x}")
        if flags & FLAG_ZLIB:
            (usize,) = struct.unpack_from(">I", payload)
            data = zlib.decompress(payload[4:])
            if len(data) != usize:
                raise ValueError(f"size mismatch at {node_off:#x}: {len(data)} != {usize}")
            return data
        if flags & FLAG_ZSTD:
            raise ValueError(f"zstd entry at {node_off:#x} not supported")
        return payload


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("exe")
    parser.add_argument("mode", choices=["list", "extract"])
    parser.add_argument("pattern", nargs="?", default="")
    parser.add_argument("outdir", nargs="?", default=None)
    parser.add_argument("--tree", type=int, default=DEFAULT_TREE)
    parser.add_argument("--names", type=int, default=DEFAULT_NAMES)
    parser.add_argument("--data", type=int, default=DEFAULT_DATA)
    args = parser.parse_args(argv)

    blob = Path(args.exe).read_bytes()
    rcc = Rcc(blob, args.tree, args.names, args.data)

    if args.mode == "list":
        total = 0
        for path, data, flags in rcc.walk(with_data=False):
            total += 1
            if args.pattern in path:
                print(f"flags={flags:#04x}  {path}")
        print(f"total entries: {total}")
        return 0

    if not args.outdir:
        parser.error("extract mode needs an output directory")
    out = Path(args.outdir)
    out.mkdir(parents=True, exist_ok=True)
    count = compressed = 0
    for path, data, flags in rcc.walk(only=args.pattern):
        if args.pattern in path:
            target = out / path.lstrip("/")
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
            count += 1
            compressed += bool(flags & FLAG_ZLIB)
    print(f"({compressed} of them zlib-compressed)")
    print(f"extracted {count} entries matching {args.pattern!r} into {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
