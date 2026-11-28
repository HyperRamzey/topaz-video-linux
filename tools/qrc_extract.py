#!/usr/bin/env python3
"""List and extract Qt resource (RCC) entries embedded in a Windows PE.

The three RCC array bases (tree/names/data) are located automatically by
default: rcc_scan.py finds the qRegisterResourceData(version, tree, names,
data) references in the executable sections and validates each candidate
against the resource tree, the name hashes and the known QML anchors. This
survives Topaz version updates, where the arrays move. The chosen bases and
the score breakdown are printed to stderr.

Explicit bases can still be supplied with --tree/--names/--data (all three
together); they are used as-is, which is useful for cross-checking the
scanner or for a binary whose registration code was rewritten.

Qt 6 binary RCC layout (big-endian), node = 22 bytes for format version >= 2
(14 bytes for version 1; only the stride changes):
  +0  u32 name_offset        (relative to names base)
  +4  u16 flags              1=zlib, 2=directory, 4=zstd
  +6  u32 child_count        (directory)
  |   u16 country, u16 language  (file)
  +10 u32 child_offset       (directory, relative to tree base)
  |   u32 data_offset        (file, relative to data base)
  +14 u64 last_modified      (version >= 2 only)
Names entry: u16 length, u32 hash, UTF-16BE name.
File data: at data base + data_offset, u32 uncompressed size then zlib stream
(flags & 1).

Usage:
  qrc_extract.py <exe> list [substring] [--auto | --tree N --names N --data N]
  qrc_extract.py <exe> extract <substring> <outdir> [--auto | --tree N ...]
"""

from __future__ import annotations

import argparse
import struct
import sys
import zlib
from pathlib import Path

# Import the sibling scanner even under `python3 -I`, which does not put the
# script directory on sys.path.
sys.path.insert(0, str(Path(__file__).resolve().parent))
import rcc_scan

NODE_SIZE = 22

FLAG_ZLIB = 0x1
FLAG_DIR = 0x2
FLAG_ZSTD = 0x4


class Rcc:
    def __init__(self, blob: bytes, tree: int, names: int, data: int,
                 node_size: int = NODE_SIZE):
        self.blob = blob
        self.tree = tree
        self.names = names
        self.data = data
        self.node_size = node_size
        self._check_root()

    def _check_root(self) -> None:
        if self.tree + self.node_size > len(self.blob):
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
            node_off = self.tree + node * self.node_size
            (flags,) = struct.unpack_from(">H", self.blob, node_off + 4)
            if not flags & FLAG_DIR:
                raise ValueError(f"node {node} in directory walk is a file ({prefix!r})")
            (child_count,) = struct.unpack_from(">I", self.blob, node_off + 6)
            (child_off,) = struct.unpack_from(">I", self.blob, node_off + 10)
            for i in range(child_count):
                child = self.tree + (child_off + i) * self.node_size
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


def resolve_bases(parser: argparse.ArgumentParser,
                  args: argparse.Namespace) -> tuple[int, int, int, int]:
    """Return (tree, names, data, node_size) from the CLI or the scanner."""
    given = (args.tree, args.names, args.data)
    if args.auto or not any(v is not None for v in given):
        if any(v is not None for v in given):
            parser.error("--auto cannot be combined with "
                         "--tree/--names/--data")
        anchors = (tuple(args.anchor) if args.anchor
                   else rcc_scan.DEFAULT_ANCHORS)
        try:
            detection = rcc_scan.detect_file(args.exe, anchors)
        except rcc_scan.ScanError as exc:
            parser.error(str(exc))
        layout = detection.best
        if layout is None:
            if detection.candidates:
                detail = ("structurally valid candidate(s) found, but none "
                          "matched the known QML anchors")
            elif detection.rejected:
                detail = f"{len(detection.rejected)} candidate(s) rejected"
            else:
                detail = "no qRegisterResourceData references found"
            parser.error("could not locate the RCC arrays automatically "
                         f"({detail}); pass --tree/--names/--data explicitly "
                         "or run tools/rcc_scan.py --all to diagnose")
        if layout.zstd_entries:
            parser.error(f"the resource blob uses zstd compression "
                         f"({layout.zstd_entries} entries); qrc_extract only "
                         f"decodes zlib")
        print(rcc_scan.describe(layout), file=sys.stderr)
        return layout.tree, layout.names, layout.data, layout.node_size
    if not all(v is not None for v in given):
        parser.error("--tree, --names and --data must be supplied together "
                     "(or omit all three for automatic detection)")
    if args.anchor:
        parser.error("--anchor only applies to automatic detection; drop it "
                     "or omit --tree/--names/--data")
    return args.tree, args.names, args.data, NODE_SIZE


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("exe")
    parser.add_argument("mode", choices=["list", "extract"])
    parser.add_argument("pattern", nargs="?", default="")
    parser.add_argument("outdir", nargs="?", default=None)
    parser.add_argument("--auto", action="store_true",
                        help="locate the RCC bases by scanning the executable "
                             "(default when --tree/--names/--data are omitted)")
    parser.add_argument("--anchor", action="append", metavar="PATH",
                        help="resource path (or directory prefix ending in /) "
                             "that identifies the application blob in auto "
                             "mode; may be repeated (default: the scanner's "
                             "QML anchors)")
    parser.add_argument("--tree", type=int, default=None,
                        help="tree base file offset (explicit mode, "
                             "22-byte nodes)")
    parser.add_argument("--names", type=int, default=None,
                        help="names base file offset (explicit mode)")
    parser.add_argument("--data", type=int, default=None,
                        help="data base file offset (explicit mode)")
    args = parser.parse_args(argv)
    if args.mode == "extract" and not args.outdir:
        parser.error("extract mode needs an output directory")

    tree, names, data, node_size = resolve_bases(parser, args)
    blob = Path(args.exe).read_bytes()
    rcc = Rcc(blob, tree, names, data, node_size)

    if args.mode == "list":
        total = 0
        for path, data, flags in rcc.walk(with_data=False):
            total += 1
            if args.pattern in path:
                print(f"flags={flags:#04x}  {path}")
        print(f"total entries: {total}")
        return 0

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
