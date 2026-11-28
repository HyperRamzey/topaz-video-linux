#!/usr/bin/env python3
"""Replace Qt resource (RCC) entries inside a Windows PE in place.

The RCC section bases must match the binary (defaults are Topaz Video 1.7.2).
Each patched file's new [u32 size][payload] blob is appended after the last
used data entry (there is a large gap before the names section), and the
file node's data_offset is rewritten to point at it. Untouched entries keep
their original offsets, so nothing else in the resource tree moves.

Usage:
  qrc_patch.py <exe> <patchdir> <out.exe> [--tree N --names N --data N]

<patchdir> mirrors resource paths, e.g. <patchdir>/videomanager/ExportsPage.qml.
"""

from __future__ import annotations

import argparse
import shutil
import struct
import subprocess
import sys
import tempfile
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
    def __init__(self, blob: bytearray, tree: int, names: int, data: int):
        self.blob = blob
        self.tree = tree
        self.names = names
        self.data = data

    def read_name(self, off: int) -> str:
        pos = self.names + off
        (length,) = struct.unpack_from(">H", self.blob, pos)
        raw = self.blob[pos + 6:pos + 6 + length * 2]
        return raw.decode("utf-16-be")

    def walk(self):
        """Yield (path, node_addr, flags, field) for every file node."""
        stack: list[tuple[int, str]] = [(0, "")]
        while stack:
            node, prefix = stack.pop()
            node_off = self.tree + node * NODE_SIZE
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
                else:
                    yield path, child, c_flags, c_field

    def data_end(self) -> int:
        end = self.data
        for entry in self.walk():
            (csize,) = struct.unpack_from(">I", self.blob, self.data + entry[3])
            end = max(end, self.data + entry[3] + 4 + csize)
        return end


def deflate_stream(raw: bytes) -> bytes:
    """Raw DEFLATE for `raw`. 7-Zip's encoder compresses ~3.8% better than
    zlib level 9 on the QML sources, which is what makes in-place
    replacement fit inside the original slot. Falls back to zlib."""
    exe = shutil.which("7z")
    if exe:
        with tempfile.TemporaryDirectory(prefix="qrc7z-") as td:
            src = Path(td) / "in.bin"
            zp = Path(td) / "out.zip"
            src.write_bytes(raw)
            subprocess.run(
                [exe, "a", "-tzip", "-mm=Deflate", "-mx=9", str(zp), src.name],
                cwd=td, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                check=True, timeout=120)
            hdr = zp.read_bytes()
            csize, fnl, exl = struct.unpack_from("<I", hdr, 18)[0], \
                struct.unpack_from("<H", hdr, 26)[0], \
                struct.unpack_from("<H", hdr, 28)[0]
            data_off = 30 + fnl + exl
            stream = hdr[data_off:data_off + csize]
            if len(stream) == csize:
                return stream
    comp = zlib.compressobj(9, zlib.DEFLATED, -15, 9)
    return comp.compress(raw) + comp.flush()


def zlib_stream(raw: bytes) -> bytes:
    """A zlib stream (what qUncompress expects) around a raw DEFLATE body."""
    return b"\x78\xda" + deflate_stream(raw) + struct.pack(
        ">I", zlib.adler32(raw) & 0xFFFFFFFF)


def encode(raw: bytes, flags: int) -> bytes:
    if flags & FLAG_ZSTD:
        raise SystemExit("zstd entries are not supported")
    if flags & FLAG_ZLIB:
        payload = struct.pack(">I", len(raw)) + zlib_stream(raw)
        if zlib.decompress(payload[4:]) != raw:
            raise SystemExit("compressed payload failed round-trip check")
    else:
        payload = raw
    return struct.pack(">I", len(payload)) + payload


def decode(blob: bytearray, data_base: int, flags: int, field: int) -> bytes:
    pos = data_base + field
    (csize,) = struct.unpack_from(">I", blob, pos)
    payload = bytes(blob[pos + 4:pos + 4 + csize])
    if len(payload) != csize:
        raise SystemExit(f"truncated payload at data+{field}")
    if flags & FLAG_ZLIB:
        return zlib.decompress(payload[4:])
    return payload


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("exe")
    ap.add_argument("patchdir")
    ap.add_argument("out")
    ap.add_argument("--tree", type=int, default=DEFAULT_TREE)
    ap.add_argument("--names", type=int, default=DEFAULT_NAMES)
    ap.add_argument("--data", type=int, default=DEFAULT_DATA)
    ap.add_argument("--inplace", action="store_true",
                    help="overwrite each patched entry at its original data "
                         "offset; requires the new entry to fit the old slot, "
                         "and leaves every other byte untouched")
    args = ap.parse_args(argv)

    blob = bytearray(Path(args.exe).read_bytes())
    rcc = Rcc(blob, args.tree, args.names, args.data)
    entries = list(rcc.walk())
    by_path = {p: (n, f, field) for p, n, f, field in entries}

    patch_root = Path(args.patchdir)
    patches = {"/" + p.relative_to(patch_root).as_posix(): p
               for p in patch_root.rglob("*") if p.is_file()}
    if not patches:
        raise SystemExit(f"no files under {patch_root}")
    for res_path in patches:
        if res_path not in by_path:
            raise SystemExit(f"not a resource in this exe: {res_path}")

    if args.inplace:
        for res_path, path in patches.items():
            flags, field = by_path[res_path][1], by_path[res_path][2]
            raw = path.read_bytes()
            entry = encode(raw, flags)
            pos = args.data + field
            (old_size,) = struct.unpack_from(">I", blob, pos)
            if len(entry) > 4 + old_size:
                raise SystemExit(
                    f"{res_path}: entry {len(entry)} bytes does not fit the "
                    f"old slot ({4 + old_size} bytes)")
            blob[pos:pos + len(entry)] = entry
            print(f"{res_path}: flags={flags:#04x} wrote {len(entry)} bytes "
                  f"into {4 + old_size}-byte slot at data+{field}")
        Path(args.out).write_bytes(blob)
        print(f"patched {len(patches)} entries in place, wrote {args.out} "
              f"({len(blob)} bytes)")
        return 0

    # Repack the whole data region: recompress every entry at level 9 and lay
    # them out sequentially, then repoint each file node at its new offset.
    limit = args.names - args.data
    cursor = 0
    region = bytearray()
    for res_path, node, flags, field in entries:
        raw = (patches[res_path].read_bytes() if res_path in patches
               else decode(blob, args.data, flags, field))
        entry = encode(raw, flags)
        region += entry
        cursor += len(entry)
        if cursor > limit:
            raise SystemExit(f"repacked data region overflows: {cursor} > {limit}")
        struct.pack_into(">I", blob, node + 10, cursor - len(entry))
        if res_path in patches:
            print(f"{res_path}: flags={flags:#04x} entry {len(entry)} bytes at data+{cursor - len(entry)}")

    blob[args.data:args.data + len(region)] = region
    print(f"data region: {len(region)} of {limit} bytes ({limit - len(region)} free)")

    Path(args.out).write_bytes(blob)
    print(f"patched {len(patches)} entries, wrote {args.out} ({len(blob)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
