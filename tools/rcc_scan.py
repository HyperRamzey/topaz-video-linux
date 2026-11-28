#!/usr/bin/env python3
"""Locate Qt resource (RCC) arrays inside a Windows PE without hardcoded bases.

Qt registers every compiled-in resource blob with

    qRegisterResourceData(version, tree, names, data)

so the three array bases are visible in the code that builds the call. Under
the Win64 ABI the compiler loads them with RIP-relative ``lea`` instructions
into rdx (tree), r8 (names) and r9 (data); rcx carries the format version.
This tool scans the executable PE sections for those triples, then validates
each candidate against the blob itself:

  * all three pointers resolve inside a non-executable PE section whose raw
    data is present in the file,
  * the root node is a directory with name offset 0, children starting at
    node 1, and a sane child count,
  * every node offset, child count, directory depth and name entry is in
    bounds; every referenced name is valid UTF-16BE, contains no path
    separator, and its stored hash equals Qt's qt_hash() of the text,
  * every file payload's [u32 size][payload] fits the data region, the
    payload intervals tile that region from offset 0 with no gaps or
    overlaps (rcc writes them sequentially), and a sample of zlib entries
    decompresses to the declared size,
  * known QML anchors (default: /startup/MainPage.qml, /videomanager/,
    /workflows/) are present.

Candidates are scored so the application's QML blob wins over smaller
Qt-internal resource blobs: structural validity is required, anchors and
tree size add points, and array order plus a code-supplied version add a
little more. Both qrc_extract.py and qrc_patch.py use the best candidate in
their default --auto mode and print the score breakdown, so a future Topaz
update can be diagnosed when the expected blob is not chosen.

The scan cost is bounded: only executable section bytes (about 1 MB here)
are searched with a compiled regex; validation walks one resource tree. The
whole file is mmap'd, never read into Python memory.

Usage:
  rcc_scan.py <exe> [--anchor PATH]... [--no-anchor] [--all] [--json]

Exit status is 0 when a candidate is selected, 1 otherwise. With the default
anchors, a structurally valid blob that matches no anchor is not selected:
choosing an unrelated Qt-internal blob would be worse than failing.
"""

from __future__ import annotations

import argparse
import json
import mmap
import re
import struct
import sys
import zlib
from dataclasses import dataclass, field
from pathlib import Path

NODE_SIZE_V1 = 14
NODE_SIZE_V2 = 22

FLAG_ZLIB = 0x1
FLAG_DIR = 0x2
FLAG_ZSTD = 0x4
KNOWN_FLAGS = FLAG_ZLIB | FLAG_DIR | FLAG_ZSTD

MAX_DEPTH = 64
MAX_NODES = 200_000
MAX_CHILDREN = 65_535
MAX_NAME_LEN = 4_096
MAX_ZLIB_PROBES = 4
MAX_ZLIB_SIZE = 4 << 20
MAX_ZLIB_OUTPUT = 64 << 20
MAX_TRIPLES_PER_CLUSTER = 256
CLUSTER_GAP = 24
VERSION_LOOKBACK = 32
VERSION_LOOKAHEAD = 16

DEFAULT_ANCHORS = (
    "/startup/MainPage.qml",
    "/videomanager/",
    "/workflows/",
)

# The only x86-64 encodings that load the three resource pointers in the
# Win64 argument registers: 48 8D 15 = lea rdx, 4C 8D 05 = lea r8,
# 4C 8D 0D = lea r9, all RIP-relative with a 4-byte displacement.
_LEA_RE = re.compile(rb"\x48\x8d\x15|\x4c\x8d\x05|\x4c\x8d\x0d")
_LEA_REG = {
    b"\x48\x8d\x15": "rdx",
    b"\x4c\x8d\x05": "r8",
    b"\x4c\x8d\x0d": "r9",
}
_LEA_SIZE = 7
_RIP_AFTER = 7  # instruction length, used for the RIP-relative target


class ScanError(Exception):
    """The file cannot be scanned (not a PE image, or truncated)."""


class _Invalid(Exception):
    """A candidate failed structural validation."""


@dataclass(frozen=True)
class Section:
    name: str
    va: int
    virtual_size: int
    raw_offset: int
    raw_size: int
    characteristics: int

    @property
    def executable(self) -> bool:
        return bool(self.characteristics & 0x2000_0000)

    @property
    def raw_end(self) -> int:
        return self.raw_offset + self.raw_size


@dataclass
class Validation:
    ok: bool
    error: str | None = None
    node_size: int = 0
    node_count: int = 0
    file_count: int = 0
    dir_count: int = 0
    qml_count: int = 0
    ordered: bool = False
    anchors: list[str] = field(default_factory=list)
    zlib_probes: int = 0
    zstd_entries: int = 0


@dataclass
class Layout:
    tree: int
    names: int
    data: int
    version: int
    node_size: int
    score: int
    reasons: list[str]
    source: str
    sites: list[int] = field(default_factory=list)
    version_hint: int | None = None
    version_inferred: bool = False
    node_count: int = 0
    file_count: int = 0
    dir_count: int = 0
    qml_count: int = 0
    ordered: bool = False
    anchors_found: list[str] = field(default_factory=list)
    zlib_probes: int = 0
    zstd_entries: int = 0


@dataclass
class Rejected:
    tree: int
    names: int
    data: int
    version_hint: int | None
    site: int
    error: str


@dataclass
class Detection:
    path: str
    anchors: tuple[str, ...]
    candidates: list[Layout]
    rejected: list[Rejected]

    @property
    def best(self) -> Layout | None:
        """Highest-scoring candidate, but anchors gate selection when given.

        A structurally valid Qt-internal resource blob must never be chosen
        for the application tree just because the application blob failed to
        validate: with anchors supplied, a candidate must contain at least
        one of them, and more anchors rank first.
        """
        if not self.candidates:
            return None
        pool = self.candidates
        if self.anchors:
            anchored = [c for c in self.candidates if c.anchors_found]
            if not anchored:
                return None
            pool = anchored
        return max(pool, key=lambda c: (len(c.anchors_found), c.score,
                                        c.file_count, -c.tree))


class PEImage:
    """Minimal PE32/PE32+ section table reader over an mmap."""

    def __init__(self, mm, path: str = "<memory>"):
        self.mm = mm
        self.path = path
        self.sections: list[Section] = []
        self.image_base = 0
        self._parse()

    def _u16(self, off: int) -> int:
        return struct.unpack_from("<H", self.mm, off)[0]

    def _u32(self, off: int) -> int:
        return struct.unpack_from("<I", self.mm, off)[0]

    def _u64(self, off: int) -> int:
        return struct.unpack_from("<Q", self.mm, off)[0]

    def _parse(self) -> None:
        size = len(self.mm)
        if size < 0x40:
            raise ScanError(f"{self.path}: too small to be a PE image "
                            f"({size} bytes)")
        if self.mm[0:2] != b"MZ":
            raise ScanError(f"{self.path}: not a PE image (missing MZ header)")
        pe_off = self._u32(0x3C)
        if pe_off + 24 > size:
            raise ScanError(f"{self.path}: PE header offset {pe_off:#x} lies "
                            f"outside the file (truncated image?)")
        if bytes(self.mm[pe_off:pe_off + 4]) != b"PE\0\0":
            raise ScanError(f"{self.path}: not a PE image (missing PE signature)")

        coff = pe_off + 4
        nsec = self._u16(coff + 2)
        opt_size = self._u16(coff + 16)
        opt = coff + 20
        if opt_size < 32:
            raise ScanError(f"{self.path}: optional header size {opt_size} "
                            f"is too small for a PE image")
        if opt + opt_size > size:
            raise ScanError(f"{self.path}: optional header extends past end "
                            f"of file (truncated image?)")
        magic = self._u16(opt)
        if magic == 0x20B:      # PE32+
            self.image_base = self._u64(opt + 24)
        elif magic == 0x10B:    # PE32
            self.image_base = self._u32(opt + 28)
        else:
            raise ScanError(f"{self.path}: unsupported optional header magic "
                            f"{magic:#x}")
        if not 1 <= nsec <= 96:
            raise ScanError(f"{self.path}: implausible section count {nsec}")

        sec_off = opt + opt_size
        if sec_off + nsec * 40 > size:
            raise ScanError(f"{self.path}: section table extends past end "
                            f"of file (truncated image?)")
        for i in range(nsec):
            off = sec_off + i * 40
            raw = bytes(self.mm[off:off + 8])
            name = raw.rstrip(b"\0").decode("latin-1") or f"<section {i}>"
            vsize, va, raw_size, raw_off = struct.unpack_from(
                "<IIII", self.mm, off + 8)
            characteristics = self._u32(off + 36)
            if raw_size and raw_off + raw_size > size:
                raise ScanError(
                    f"{self.path}: section {name} raw data "
                    f"[{raw_off:#x}, {raw_off + raw_size:#x}) extends past "
                    f"end of file ({size:#x}) - truncated image?")
            self.sections.append(Section(name, va, vsize, raw_off, raw_size,
                                         characteristics))

    def va_to_off(self, va: int, size: int = 1) -> int | None:
        """File offset for a virtual address (image base included)."""
        rva = va - self.image_base
        for sec in self.sections:
            if not sec.raw_size:
                continue
            if sec.va <= rva and rva + size <= sec.va + sec.raw_size:
                return sec.raw_offset + (rva - sec.va)
        return None

    def section_for_off(self, off: int) -> Section | None:
        for sec in self.sections:
            if sec.raw_size and sec.raw_offset <= off < sec.raw_end:
                return sec
        return None


def _qt_hash(raw: bytes) -> int:
    """Qt's qt_hash() over UTF-16BE code units (qhash.cpp)."""
    h = 0
    for i in range(0, len(raw) - 1, 2):
        unit = (raw[i] << 8) | raw[i + 1]
        h = ((h << 4) + unit) & 0xFFFF_FFFF
        h ^= (h & 0xF000_0000) >> 23
        h &= 0x0FFF_FFFF
    return h


def _fail(message: str) -> Validation:
    return Validation(ok=False, error=message)


def _read_name(mm, names: int, offset: int, limit: int) -> tuple[str, int]:
    """Decode and hash-check one names entry; returns (text, stored hash)."""
    pos = names + offset
    if offset < 0 or pos + 6 > limit:
        raise _Invalid(f"name offset {offset:#x} outside the names region")
    length = struct.unpack_from(">H", mm, pos)[0]
    if not 1 <= length <= MAX_NAME_LEN:
        raise _Invalid(f"implausible name length {length} at names+{offset:#x}")
    end = pos + 6 + length * 2
    if end > limit:
        raise _Invalid(f"name at names+{offset:#x} extends past the names "
                       f"region")
    stored = struct.unpack_from(">I", mm, pos + 2)[0]
    raw = bytes(mm[pos + 6:end])
    try:
        text = raw.decode("utf-16-be")
    except UnicodeDecodeError as exc:
        raise _Invalid(f"name at names+{offset:#x} is not valid UTF-16BE: "
                       f"{exc}") from exc
    if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in text):
        raise _Invalid(f"name at names+{offset:#x} contains control "
                       f"characters")
    if "/" in text or "\\" in text:
        raise _Invalid(f"name {text!r} at names+{offset:#x} contains a path "
                       f"separator")
    digest = _qt_hash(raw)
    if digest != stored:
        raise _Invalid(f"name hash mismatch at names+{offset:#x} for "
                       f"{text!r}: stored {stored:#010x}, qt_hash "
                       f"{digest:#010x}")
    return text, stored


def _probe_zlib(mm, pos: int, csize: int) -> None:
    if csize < 4:
        raise _Invalid(f"zlib payload at {pos:#x} is too short ({csize} "
                       f"bytes) for its size word")
    payload = bytes(mm[pos:pos + csize])
    if len(payload) != csize:
        raise _Invalid(f"zlib payload at {pos:#x} is truncated")
    usize = struct.unpack_from(">I", payload, 0)[0]
    if usize > MAX_ZLIB_OUTPUT:
        # Too large to sample; the bounds checks already passed. Never
        # inflate an unbounded amount of memory from an untrusted file.
        return
    engine = zlib.decompressobj()
    try:
        raw = engine.decompress(payload[4:], usize + 1)
    except zlib.error as exc:
        raise _Invalid(f"zlib payload at {pos:#x} does not decompress: "
                       f"{exc}") from exc
    if len(raw) != usize or engine.unconsumed_tail or not engine.eof:
        raise _Invalid(f"zlib payload at {pos:#x} does not inflate to the "
                       f"declared {usize} bytes")


def _validate(pe: PEImage, tree: int, names: int, data: int,
              node_size: int, anchors: tuple[str, ...]) -> Validation:
    """Walk one candidate resource tree; return stats or a failure reason."""
    mm = pe.mm
    size = len(mm)
    sec_t = pe.section_for_off(tree)
    sec_n = pe.section_for_off(names)
    sec_d = pe.section_for_off(data)
    if sec_t is None or sec_n is None or sec_d is None:
        return _fail("tree/names/data pointer outside mapped PE sections")
    for label, sec in (("tree", sec_t), ("names", sec_n), ("data", sec_d)):
        if sec.executable:
            return _fail(f"{label} base lies in executable section {sec.name}")
    if tree + node_size > size:
        return _fail("tree base too close to end of file")

    if not data < names:
        return _fail(f"data base {data:#x} is not below names base "
                     f"{names:#x} (rcc emits data, names, tree in order)")
    tree_limit = min(sec_t.raw_end, size) - tree
    names_end = (min(tree, sec_n.raw_end, size) if names < tree
                 else min(sec_n.raw_end, size))
    names_limit = names_end - names
    if names_limit <= 0:
        return _fail("names region is empty")
    data_limit = min(names, sec_d.raw_end, size) - data
    if data_limit <= 0:
        return _fail("data region is empty")
    max_nodes = min(MAX_NODES, tree_limit // node_size)
    if max_nodes < 2:
        return _fail("tree region too small for a root and one child")

    name_off, root_flags, child_count = struct.unpack_from(">IHI", mm, tree)
    if name_off != 0:
        return _fail(f"root name offset is {name_off}, expected 0")
    if root_flags != FLAG_DIR:
        return _fail(f"root flags are {root_flags:#x}, expected a directory "
                     f"({FLAG_DIR:#x})")
    if not 1 <= child_count <= MAX_CHILDREN:
        return _fail(f"root child count {child_count} is out of range")
    child_off = struct.unpack_from(">I", mm, tree + 10)[0]
    if child_off != 1:
        return _fail(f"root children start at node {child_off}, expected 1")
    if child_count + child_off > max_nodes:
        return _fail(f"root children [{child_off}, "
                     f"{child_off + child_count}) exceed the tree region")

    visited: set[int] = {0}
    # Stack entries are (node index, parent directory path, depth); a
    # directory's own name is appended when it is popped, so the parent path
    # is pushed, not the directory's full path.
    stack: list[tuple[int, str, int]] = [(0, "", 0)]
    dir_count = file_count = qml_count = zlib_probes = zstd_entries = 0
    ordered = True
    file_paths: list[str] = []
    payloads: list[tuple[int, int]] = []

    while stack:
        node, parent, depth = stack.pop()
        node_off = tree + node * node_size
        if node != 0:
            node_name_off, flags = struct.unpack_from(">IH", mm, node_off)
            if flags & ~KNOWN_FLAGS or not flags & FLAG_DIR:
                raise _Invalid(f"node {node} is not a directory "
                               f"(flags {flags:#x})")
            text, _ = _read_name(mm, names, node_name_off, names + names_limit)
            prefix = f"{parent}/{text}"
        else:
            flags = FLAG_DIR
            prefix = ""
        if depth > MAX_DEPTH:
            raise _Invalid(f"directory depth exceeds {MAX_DEPTH} at "
                           f"{prefix or '/'}")
        count = struct.unpack_from(">I", mm, node_off + 6)[0]
        first = struct.unpack_from(">I", mm, node_off + 10)[0]
        if count > MAX_CHILDREN:
            raise _Invalid(f"directory {prefix or '/'} has {count} children")
        dir_count += 1
        if count == 0:
            continue
        if first < 1 or first + count > max_nodes:
            raise _Invalid(f"directory {prefix or '/'} children "
                           f"[{first}, {first + count}) exceed the tree "
                           f"region")
        if depth + 1 > MAX_DEPTH:
            raise _Invalid(f"directory depth exceeds {MAX_DEPTH} below "
                           f"{prefix or '/'}")
        hashes: list[int] = []
        for i in range(count):
            child = first + i
            if child in visited:
                raise _Invalid(f"node {child} is referenced twice")
            visited.add(child)
            child_off = tree + child * node_size
            if child_off + node_size > tree + tree_limit:
                raise _Invalid(f"node {child} lies outside the tree region")
            c_name_off, c_flags = struct.unpack_from(">IH", mm, child_off)
            if c_flags & ~KNOWN_FLAGS:
                raise _Invalid(f"node {child} has unknown flags {c_flags:#x}")
            if c_flags & FLAG_DIR and c_flags & (FLAG_ZLIB | FLAG_ZSTD):
                raise _Invalid(f"node {child} is both directory and "
                               f"compressed")
            text, digest = _read_name(mm, names, c_name_off,
                                      names + names_limit)
            hashes.append(digest)
            path = f"{prefix}/{text}"
            if c_flags & FLAG_DIR:
                stack.append((child, prefix, depth + 1))
                continue
            data_off = struct.unpack_from(">I", mm, child_off + 10)[0]
            if data_off + 4 > data_limit:
                raise _Invalid(f"data offset {data_off:#x} of {path} lies "
                               f"outside the data region")
            if c_flags & FLAG_ZLIB and c_flags & FLAG_ZSTD:
                raise _Invalid(f"{path} is both zlib and zstd compressed")
            csize = struct.unpack_from(">I", mm, data + data_off)[0]
            if data_off + 4 + csize > data_limit:
                raise _Invalid(f"payload of {path} ({csize} bytes at "
                               f"data+{data_off:#x}) extends past the data "
                               f"region")
            if (c_flags & FLAG_ZLIB and zlib_probes < MAX_ZLIB_PROBES
                    and csize <= MAX_ZLIB_SIZE):
                _probe_zlib(mm, data + data_off + 4, csize)
                zlib_probes += 1
            if c_flags & FLAG_ZSTD:
                zstd_entries += 1
            payloads.append((data_off, csize))
            file_count += 1
            file_paths.append(path)
            if path.endswith(".qml"):
                qml_count += 1
        if hashes != sorted(hashes):
            ordered = False

    if not file_count:
        return _fail("resource tree contains no file entries")

    # rcc writes every payload sequentially into qt_resource_data, so the
    # [offset, offset+4+size) intervals must tile [0, region_end) exactly.
    # This binds the chosen data base to this tree; a wrong data pointer
    # almost never survives it.
    payloads.sort()
    cursor = 0
    for offset, csize in payloads:
        if offset != cursor:
            raise _Invalid(f"payload tiling broken at data+{offset:#x}: "
                           f"expected data+{cursor:#x} (gap or overlap)")
        cursor = offset + 4 + csize

    found: list[str] = []
    for anchor in anchors:
        if anchor.endswith("/"):
            if any(path.startswith(anchor) for path in file_paths):
                found.append(anchor)
        elif anchor in file_paths:
            found.append(anchor)

    return Validation(ok=True, node_size=node_size,
                      node_count=len(visited), file_count=file_count,
                      dir_count=dir_count, qml_count=qml_count,
                      ordered=ordered, anchors=found,
                      zlib_probes=zlib_probes,
                      zstd_entries=zstd_entries)


def _version_hint(pe: PEImage, lo: int, hi: int, sec: Section) -> int | None:
    """Find a unique `mov ecx, imm` near a triple of LEAs.

    Values outside the supported 1..3 are still reported so an upgrade to a
    future RCC format shows up as "unrecognized version N" in the score
    breakdown instead of disappearing.
    """
    start = max(sec.raw_offset, lo - VERSION_LOOKBACK)
    end = min(sec.raw_end, hi + VERSION_LOOKAHEAD)
    found: set[int] = set()
    i = start
    while i + 5 <= end:
        op = pe.mm[i]
        if op == 0xB9:                          # mov ecx, imm32
            imm = struct.unpack_from("<I", pe.mm, i + 1)[0]
            if imm <= 15:
                found.add(imm)
        elif op == 0xC7 and i + 6 <= end and pe.mm[i + 1] == 0xC1:
            imm = struct.unpack_from("<I", pe.mm, i + 2)[0]  # mov ecx, imm32
            if imm <= 15:
                found.add(imm)
        i += 1
    return found.pop() if len(found) == 1 else None


def _cluster_triples(pe: PEImage, refs: list[tuple[int, str, int]],
                     sec: Section) -> list[tuple[int, int, int, int | None, int]]:
    by_reg: dict[str, dict[int, int]] = {"rdx": {}, "r8": {}, "r9": {}}
    for insn_off, reg, target_off in refs:
        by_reg[reg].setdefault(target_off, insn_off)
    if not all(by_reg.values()):
        return []
    # The version is set somewhere in the same instruction cluster; search
    # the whole cluster, not just the three chosen LEA offsets, because the
    # first occurrence of a target can belong to a neighbouring function.
    lo, hi = refs[0][0], refs[-1][0]
    hint = _version_hint(pe, lo, hi, sec)
    combos = []
    for tree, site_t in by_reg["rdx"].items():
        for names, site_n in by_reg["r8"].items():
            for data, site_d in by_reg["r9"].items():
                span = max(site_t, site_n, site_d) - min(site_t, site_n,
                                                         site_d)
                combos.append((span, tree, names, data, site_t))
    # Prefer the tightest instruction groups; this keeps the cap from
    # dropping the true triple when a cluster holds several registrations.
    combos.sort()
    return [(tree, names, data, hint, site)
            for _, tree, names, data, site
            in combos[:MAX_TRIPLES_PER_CLUSTER]]


def _scan_code_refs(pe: PEImage) -> list[tuple[int, int, int, int | None, int]]:
    """Return (tree, names, data, version hint, site) triples from code."""
    triples: list[tuple[int, int, int, int | None, int]] = []
    for sec in pe.sections:
        if not sec.executable or sec.raw_size < _LEA_SIZE:
            continue
        raw = bytes(pe.mm[sec.raw_offset:sec.raw_end])
        refs: list[tuple[int, str, int]] = []
        for match in _LEA_RE.finditer(raw):
            if match.start() + _LEA_SIZE > len(raw):
                continue
            disp = struct.unpack_from("<i", raw, match.start() + 3)[0]
            insn_off = sec.raw_offset + match.start()
            insn_va = pe.image_base + sec.va + (insn_off - sec.raw_offset)
            target_off = pe.va_to_off(insn_va + _RIP_AFTER + disp)
            if target_off is None:
                continue
            target_sec = pe.section_for_off(target_off)
            if target_sec is None or target_sec.executable:
                continue
            refs.append((insn_off, _LEA_REG[match.group(0)], target_off))
        start = 0
        while start < len(refs):
            end = start + 1
            while (end < len(refs)
                   and refs[end][0] - refs[end - 1][0] <= CLUSTER_GAP):
                end += 1
            triples.extend(_cluster_triples(pe, refs[start:end], sec))
            start = end
    return triples


def _validate_best(pe: PEImage, tree: int, names: int, data: int,
                   hint: int | None, anchors: tuple[str, ...]):
    if hint == 1:
        order = [NODE_SIZE_V1, NODE_SIZE_V2]
    elif hint in (2, 3):
        order = [NODE_SIZE_V2, NODE_SIZE_V1]
    else:
        order = [NODE_SIZE_V2, NODE_SIZE_V1]
    first: Validation | None = None
    for node_size in order:
        try:
            result = _validate(pe, tree, names, data, node_size, anchors)
        except (_Invalid, struct.error) as exc:
            result = _fail(str(exc))
        if result.ok:
            return result, node_size
        if first is None:
            # The hinted stride's failure is the meaningful one; a fallback
            # stride on a v2/v3 tree produces misleading bounds errors.
            first = result
    return first or _fail("validation produced no result"), 0


def _make_layout(tree: int, names: int, data: int,
                 result: Validation, node_size: int, hint: int | None,
                 site: int) -> Layout:
    score = 100
    reasons = [(f"structure valid: {result.node_count} nodes "
                f"({result.dir_count} dirs, {result.file_count} files), "
                f"{result.zlib_probes} zlib payloads checked")]
    version_ok = hint is not None and ((hint == 1) == (node_size == NODE_SIZE_V1))
    if version_ok:
        score += 10
        reasons.append(f"code supplies format version {hint}")
    elif hint is not None:
        reasons.append(f"code supplies unrecognized format version {hint} "
                       f"(validated as {node_size}-byte nodes)")
    if result.ordered:
        score += 5
        reasons.append("children sorted by name hash")
    if data < names < tree:
        score += 10
        reasons.append("arrays in rcc emit order (data < names < tree)")
    if result.anchors:
        score += 25 * len(result.anchors)
        reasons.append("anchors present: " + ", ".join(result.anchors))
    file_bonus = min(result.file_count // 100, 20)
    if file_bonus:
        score += file_bonus
        reasons.append(f"{result.file_count} files (+{file_bonus})")
    qml_bonus = min(result.qml_count // 100, 10)
    if qml_bonus:
        score += qml_bonus
        reasons.append(f"{result.qml_count} .qml files (+{qml_bonus})")
    if result.zstd_entries:
        reasons.append(f"{result.zstd_entries} zstd-compressed entries "
                       f"(qrc_extract/qrc_patch cannot decode zstd)")

    if node_size == NODE_SIZE_V1:
        version = 1
    elif hint in (2, 3):
        version = hint
    else:
        version = 3  # Qt 6 default; versions 2 and 3 share this array layout
    inferred = not version_ok
    return Layout(tree=tree, names=names, data=data, version=version,
                  node_size=node_size, score=score, reasons=reasons,
                  source="qRegisterResourceData refs", sites=[site],
                  version_hint=hint, version_inferred=inferred,
                  node_count=result.node_count, file_count=result.file_count,
                  dir_count=result.dir_count, qml_count=result.qml_count,
                  ordered=result.ordered, anchors_found=list(result.anchors),
                  zlib_probes=result.zlib_probes,
                  zstd_entries=result.zstd_entries)


def _detect(mm, path: str, anchors: tuple[str, ...]) -> Detection:
    pe = PEImage(mm, path)
    candidates: dict[tuple[int, int, int], Layout] = {}
    rejected: list[Rejected] = []
    seen_rejects: set[tuple[int, int, int, str]] = set()
    for tree, names, data, hint, site in _scan_code_refs(pe):
        result, node_size = _validate_best(pe, tree, names, data, hint,
                                           anchors)
        if not result.ok:
            key = (tree, names, data, result.error or "unknown")
            if key not in seen_rejects:
                seen_rejects.add(key)
                rejected.append(Rejected(tree, names, data, hint, site,
                                         result.error or "unknown"))
            continue
        layout = _make_layout(tree, names, data, result, node_size, hint, site)
        key = (tree, names, data)
        old = candidates.get(key)
        if old is None:
            candidates[key] = layout
        else:
            old.sites.extend(s for s in layout.sites if s not in old.sites)
            if layout.score > old.score:
                layout.sites = old.sites
                candidates[key] = layout
    return Detection(path=path, anchors=anchors,
                     candidates=list(candidates.values()), rejected=rejected)


def detect_file(path: str | Path, anchors: tuple[str, ...] = DEFAULT_ANCHORS) -> Detection:
    """Scan *path* and return all valid RCC candidates plus rejected tries."""
    p = Path(path)
    try:
        with p.open("rb") as fh:
            try:
                mm = mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ)
            except ValueError as exc:  # empty file
                raise ScanError(f"{path}: cannot map file: {exc}") from exc
            with mm:
                return _detect(mm, str(p), tuple(anchors))
    except OSError as exc:
        raise ScanError(f"{path}: {exc}") from exc
    except struct.error as exc:
        raise ScanError(f"{path}: malformed PE structure: {exc}") from exc


def describe(layout: Layout) -> str:
    """Multi-line, human-readable account of the chosen bases."""
    sites = ", ".join(f"{s:#x}" for s in layout.sites[:4])
    if len(layout.sites) > 4:
        sites += f", ... ({len(layout.sites)} sites)"
    version = f"{layout.version}"
    if layout.version_inferred:
        version += f" (inferred from {layout.node_size}-byte nodes)"
        if layout.version_hint is not None:
            version += (f", code hint {layout.version_hint} did not match "
                        f"the node stride")
    else:
        version += " (from registration code)"
    lines = [
        (f"auto-detected RCC bases: tree={layout.tree} ({layout.tree:#x}) "
         f"names={layout.names} ({layout.names:#x}) "
         f"data={layout.data} ({layout.data:#x}) version={version} "
         f"score={layout.score}"),
        f"  source: {layout.source} at file offset(s) {sites}",
        (f"  validated: {layout.node_count} nodes ({layout.dir_count} dirs, "
         f"{layout.file_count} files), {layout.zlib_probes} zlib payloads"
         + (f", anchors: {', '.join(layout.anchors_found)}"
            if layout.anchors_found else ", no anchors found")),
        f"  score breakdown: {'; '.join(layout.reasons)}",
    ]
    return "\n".join(lines)


def _layout_json(layout: Layout) -> dict:
    return {
        "tree": layout.tree,
        "names": layout.names,
        "data": layout.data,
        "version": layout.version,
        "version_inferred": layout.version_inferred,
        "node_size": layout.node_size,
        "score": layout.score,
        "source": layout.source,
        "sites": layout.sites,
        "node_count": layout.node_count,
        "file_count": layout.file_count,
        "dir_count": layout.dir_count,
        "qml_count": layout.qml_count,
        "ordered": layout.ordered,
        "anchors_found": layout.anchors_found,
        "zlib_probes": layout.zlib_probes,
        "zstd_entries": layout.zstd_entries,
        "version_hint": layout.version_hint,
        "reasons": layout.reasons,
    }


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("exe")
    parser.add_argument("--anchor", action="append", metavar="PATH",
                        help="resource path (or directory prefix ending in /) "
                             "that the application blob must contain; may be "
                             "repeated (default: "
                             + ", ".join(DEFAULT_ANCHORS) + ")")
    parser.add_argument("--no-anchor", action="store_true",
                        help="do not require/rank by anchors; pick the "
                             "highest-scoring structurally valid candidate")
    parser.add_argument("--all", action="store_true",
                        help="show rejected candidates and every reason")
    parser.add_argument("--json", action="store_true",
                        help="machine-readable output")
    args = parser.parse_args(argv)

    if args.no_anchor and args.anchor:
        parser.error("--no-anchor cannot be combined with --anchor")
    if args.no_anchor:
        anchors = ()
    elif args.anchor:
        anchors = tuple(args.anchor)
    else:
        anchors = DEFAULT_ANCHORS
    try:
        detection = detect_file(args.exe, anchors)
    except ScanError as exc:
        print(f"rcc_scan: {exc}", file=sys.stderr)
        return 1

    if args.json:
        payload = {
            "path": detection.path,
            "anchors": list(detection.anchors),
            "best": _layout_json(detection.best) if detection.best else None,
            "candidates": [_layout_json(c) for c in detection.candidates],
            "rejected": [
                {"tree": r.tree, "names": r.names, "data": r.data,
                 "version_hint": r.version_hint, "site": r.site,
                 "error": r.error}
                for r in detection.rejected
            ],
        }
        print(json.dumps(payload, indent=2))
        return 0 if detection.best else 1

    if args.all:
        for rej in detection.rejected:
            hint = (f" version_hint={rej.version_hint}"
                    if rej.version_hint is not None else "")
            print(f"rejected tree={rej.tree:#x} names={rej.names:#x} "
                  f"data={rej.data:#x}{hint} (site {rej.site:#x}): "
                  f"{rej.error}")
    for cand in sorted(detection.candidates,
                       key=lambda c: (-c.score, -c.file_count, c.tree)):
        mark = "*" if cand is detection.best else " "
        print(f"{mark} score={cand.score:3d} tree={cand.tree:#x} "
              f"names={cand.names:#x} data={cand.data:#x} "
              f"version={cand.version} files={cand.file_count} "
              f"anchors={len(cand.anchors_found)}/{len(anchors)}")
        if args.all or cand is detection.best:
            for reason in cand.reasons:
                print(f"    {reason}")
    if detection.best is None:
        if detection.candidates and detection.anchors:
            print(f"rcc_scan: {len(detection.candidates)} structurally valid "
                  f"candidate(s) found, but none matched the anchors "
                  f"({', '.join(detection.anchors)}); pass --anchor, "
                  f"--no-anchor, or explicit bases", file=sys.stderr)
        else:
            print("rcc_scan: no structurally valid RCC candidate found",
                  file=sys.stderr)
        if detection.rejected:
            print(f"rcc_scan: {len(detection.rejected)} candidate(s) were "
                  f"rejected; re-run with --all for reasons", file=sys.stderr)
        return 1
    print(describe(detection.best))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
