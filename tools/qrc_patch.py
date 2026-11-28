#!/usr/bin/env python3
"""Replace Qt resource (RCC) entries inside a Windows PE copy.

The three RCC array bases are located automatically by default, using the
same qRegisterResourceData reference scan and structural validation as
qrc_extract.py (see rcc_scan.py); the chosen bases and score are printed to
stderr. Explicit bases can still be supplied with --tree/--names/--data.

Each patched file's new [u32 size][payload] blob is appended after the last
used data entry (there is a large gap before the names section), and the
file node's data_offset is rewritten to point at it. Untouched entries keep
their original offsets, so nothing else in the resource tree moves.

Usage:
  qrc_patch.py <exe> <patchdir> <out.exe> [--auto | --tree N --names N --data N]
               [--inplace]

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

# Import the sibling scanner even under `python3 -I`, which does not put the
# script directory on sys.path.
sys.path.insert(0, str(Path(__file__).resolve().parent))
import rcc_scan

NODE_SIZE = 22

FLAG_ZLIB = 0x1
FLAG_DIR = 0x2
FLAG_ZSTD = 0x4


class Rcc:
    def __init__(self, blob: bytearray, tree: int, names: int, data: int,
                 node_size: int = NODE_SIZE):
        self.blob = blob
        self.tree = tree
        self.names = names
        self.data = data
        self.node_size = node_size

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
            node_off = self.tree + node * self.node_size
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
        try:
            with tempfile.TemporaryDirectory(prefix="qrc7z-") as td:
                src = Path(td) / "in.bin"
                zp = Path(td) / "out.zip"
                src.write_bytes(raw)
                subprocess.run(
                    [exe, "a", "-tzip", "-mm=Deflate", "-mx=9", str(zp),
                     src.name],
                    cwd=td, stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL, check=True, timeout=120)
                hdr = zp.read_bytes()
                csize, fnl, exl = struct.unpack_from("<I", hdr, 18)[0], \
                    struct.unpack_from("<H", hdr, 26)[0], \
                    struct.unpack_from("<H", hdr, 28)[0]
                data_off = 30 + fnl + exl
                stream = hdr[data_off:data_off + csize]
                if len(stream) == csize:
                    return stream
        except (OSError, subprocess.SubprocessError, struct.error):
            pass  # fall back to zlib's encoder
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


def resolve_bases(ap: argparse.ArgumentParser,
                  args: argparse.Namespace) -> tuple[int, int, int, int]:
    """Return (tree, names, data, node_size) from the CLI or the scanner."""
    given = (args.tree, args.names, args.data)
    if args.auto or not any(v is not None for v in given):
        if any(v is not None for v in given):
            ap.error("--auto cannot be combined with --tree/--names/--data")
        anchors = (tuple(args.anchor) if args.anchor
                   else rcc_scan.DEFAULT_ANCHORS)
        try:
            detection = rcc_scan.detect_file(args.exe, anchors)
        except rcc_scan.ScanError as exc:
            ap.error(str(exc))
        layout = detection.best
        if layout is None:
            if detection.candidates:
                detail = ("structurally valid candidate(s) found, but none "
                          "matched the known QML anchors")
            elif detection.rejected:
                detail = f"{len(detection.rejected)} candidate(s) rejected"
            else:
                detail = "no qRegisterResourceData references found"
            ap.error("could not locate the RCC arrays automatically "
                     f"({detail}); pass --tree/--names/--data explicitly or "
                     "run tools/rcc_scan.py --all to diagnose")
        if layout.zstd_entries:
            ap.error(f"the resource blob uses zstd compression "
                     f"({layout.zstd_entries} entries); qrc_patch only "
                     f"re-encodes zlib")
        print(rcc_scan.describe(layout), file=sys.stderr)
        return layout.tree, layout.names, layout.data, layout.node_size
    if not all(v is not None for v in given):
        ap.error("--tree, --names and --data must be supplied together "
                 "(or omit all three for automatic detection)")
    if args.anchor:
        ap.error("--anchor only applies to automatic detection; drop it "
                 "or omit --tree/--names/--data")
    return args.tree, args.names, args.data, NODE_SIZE


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("exe")
    ap.add_argument("patchdir")
    ap.add_argument("out")
    ap.add_argument("--auto", action="store_true",
                    help="locate the RCC bases by scanning the executable "
                         "(default when --tree/--names/--data are omitted)")
    ap.add_argument("--anchor", action="append", metavar="PATH",
                    help="resource path (or directory prefix ending in /) "
                         "that identifies the application blob in auto mode; "
                         "may be repeated (default: the scanner's QML anchors)")
    ap.add_argument("--tree", type=int, default=None,
                    help="tree base file offset (explicit mode, 22-byte nodes)")
    ap.add_argument("--names", type=int, default=None,
                    help="names base file offset (explicit mode)")
    ap.add_argument("--data", type=int, default=None,
                    help="data base file offset (explicit mode)")
    ap.add_argument("--inplace", action="store_true",
                    help="overwrite each patched entry at its original data "
                         "offset; requires the new entry to fit the old slot, "
                         "and leaves every other byte untouched")
    args = ap.parse_args(argv)

    tree, names, data, node_size = resolve_bases(ap, args)
    blob = bytearray(Path(args.exe).read_bytes())
    rcc = Rcc(blob, tree, names, data, node_size)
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
            pos = data + field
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
    limit = names - data
    cursor = 0
    region = bytearray()
    for res_path, node, flags, field in entries:
        raw = (patches[res_path].read_bytes() if res_path in patches
               else decode(blob, data, flags, field))
        entry = encode(raw, flags)
        region += entry
        cursor += len(entry)
        if cursor > limit:
            raise SystemExit(f"repacked data region overflows: {cursor} > {limit}")
        struct.pack_into(">I", blob, node + 10, cursor - len(entry))
        if res_path in patches:
            print(f"{res_path}: flags={flags:#04x} entry {len(entry)} bytes at data+{cursor - len(entry)}")

    blob[data:data + len(region)] = region
    print(f"data region: {len(region)} of {limit} bytes ({limit - len(region)} free)")

    Path(args.out).write_bytes(blob)
    print(f"patched {len(patches)} entries, wrote {args.out} ({len(blob)} bytes)")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
