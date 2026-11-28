#!/usr/bin/env python3
"""Build the nvcuda bridge inputs from the CUDA driver headers.

Inputs : cuda.h (CUDA_HOME, default /opt/cuda) and the TensorRT-RTX symbol lists
         in data/ (extracted from tensorrt_rtx_1_5.dll).
Outputs: thunk_table.json            name -> exact prototype parameters
         data/cuda-types.json        handle / integer typedef names
         pe/nvcuda_cuda_abi.h        self-contained ABI header for the PE side

Two details matter for ABI correctness:

* cuda.h declares both the modern prototype under the base name (line 9103:
  "CUresult cuMemAlloc(CUdeviceptr *dptr, size_t bytesize)") and a deprecated
  CUdeviceptr_v1 form under the versioned name, with "#define cuMemAlloc
  cuMemAlloc_v2" linking them. Using the deprecated form would truncate 64-bit
  sizes, so the alias target resolves to the base name's modern declaration and
  the first non-legacy variant wins.

* The PE module must not depend on the host CUDA headers being installed, so the
  ABI header is generated here: fundamental driver types are spelled out (they
  are stable API), handles become opaque pointers, and everything else becomes
  an incomplete struct type (the driver API passes structs by pointer only).
"""

from __future__ import annotations

import json
import os
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
CUDA_HEADER = Path(os.environ.get("CUDA_HOME", "/opt/cuda")) / "include" / "cuda.h"
NEEDS_FILES = (
    HERE / "data" / "trt-dynamic-names.txt",
    HERE / "data" / "trt-static-imports.txt",
)
OUT_TABLE = HERE / "thunk_table.json"
OUT_TYPES = HERE / "data" / "cuda-types.json"
OUT_ABI = HERE / "pe" / "nvcuda_cuda_abi.h"

# CUDA 13 removed the OpenGL/EGL/D3D11 interop entry points from cuda.h, but
# code built against older headers still resolves them by name: ffmpeg's
# ffnvcodec loader dlsym()s its whole CudaFunctions table up front and refuses
# to initialize CUDA if any is missing ("Cannot load cuGLGetDevices_v2" /
# "Could not dynamically load CUDA"). Export them as NOT_SUPPORTED stubs so
# the loader is satisfied; nothing on the CUDA-video path calls them.
# Prototypes follow ffnvcodec's dynlink_cuda.h (data/, MIT); interop types
# cuda.h no longer declares are spelled as their ABI equivalents (handles are
# pointers, GL enums and device-list enums are 32-bit ints, and the by-value
# CUeglFrame is passed as a pointer-quality word and ignored).
INTEROP_STUBS: dict[str, list[str]] = {
    "cuGLGetDevices_v2": [
        "unsigned int *pCudaDeviceCount", "CUdevice *pCudaDevices",
        "unsigned int cudaDeviceCount", "int deviceList",
    ],
    "cuGraphicsGLRegisterImage": [
        "CUgraphicsResource *pCudaResource", "unsigned int image",
        "unsigned int target", "unsigned int Flags",
    ],
    "cuEGLStreamProducerConnect": [
        "void *conn", "void *stream", "int width", "int height",
    ],
    "cuEGLStreamProducerDisconnect": ["void *conn"],
    "cuEGLStreamConsumerDisconnect": ["void *conn"],
    "cuEGLStreamProducerPresentFrame": [
        "void *conn", "void *eglframe", "CUstream *pStream",
    ],
    "cuEGLStreamProducerReturnFrame": [
        "void *conn", "void *eglframe", "CUstream *pStream",
    ],
    "cuD3D11GetDevice": ["CUdevice *device", "void *dxgiAdapter"],
    "cuD3D11GetDevices": [
        "unsigned int *deviceCountOut", "CUdevice *devices",
        "unsigned int deviceCount", "void *d3d11device", "int listType",
    ],
    "cuGraphicsD3D11RegisterResource": [
        "CUgraphicsResource *cudaResourceOut", "void *d3d11Resource",
        "unsigned int flags",
    ],
}

BLOCK_COMMENT_RE = re.compile(r"/\*.*?\*/", re.S)
LINE_COMMENT_RE = re.compile(r"//[^\n]*")
PROTO_RE = re.compile(r"(CUresult\s+CUDAAPI\s+cu\w+\s*\([^;{]*\))\s*;")
SIGNATURE_RE = re.compile(r"(CUresult)\s+CUDAAPI\s+(cu\w+)\s*\((.*)\)$")
COUNT_SUFFIX_RE = re.compile(r"\s*\(\d+\)$")
VERSION_SUFFIX_RE = re.compile(r"_v\d+$")
PTDS_SUFFIX_RE = re.compile(r"_pt[ds]s?$")
ALIAS_RE = re.compile(r"^#define\s+(cu\w+)\s+(cu\w+)\s*$", re.MULTILINE)
PTR_TYPEDEF_RE = re.compile(r"typedef\s+struct\s+\w+\s*\*\s*(CU\w+)\s*;")
FNPTR_TYPEDEF_RE = re.compile(
    r"typedef\s+[^;]*?\(\s*(?:CUDAAPI\s*)?\*\s*(CU\w+)\s*\)[^;]*;", re.S
)
ENUM_TYPEDEF_RE = re.compile(r"typedef\s+enum\s+\w*\s*\{[^}]*\}\s*(CU\w+)\s*;", re.S)
INT_TYPEDEF_RE = re.compile(
    r"typedef\s+(?:unsigned\s+)?(?:int|long|long long|short|char|size_t|"
    r"cuuint32_t|cuuint64_t|int32_t|int64_t)\s+(CU\w+)\s*;"
)
CU_TYPE_TOKEN_RE = re.compile(r"\bCU\w+\b")

LEGACY_MARKERS = ("CUdeviceptr_v1",)

# Fundamental driver types: stable, documented API. Spelled out so the module
# does not need cuda.h at build time.
FUNDAMENTAL_TYPES = (
    ("CUresult", "int"),
    ("CUdevice", "int"),
    # cuda.h typedefs CUdeviceptr_v2 as unsigned long long on 64-bit addresses
    # and unsigned int on 32-bit ones, i.e. it is a uintptr_t.
    ("CUdeviceptr", "uintptr_t"),
    ("cuuint64_t", "unsigned long long"),
    ("cuuint32_t", "unsigned int"),
)


def strip_comments(text: str) -> str:
    return LINE_COMMENT_RE.sub(" ", BLOCK_COMMENT_RE.sub(" ", text))


def read_header() -> str:
    try:
        return strip_comments(CUDA_HEADER.read_text(encoding="utf-8", errors="replace"))
    except OSError as exc:
        sys.exit(f"cannot read {CUDA_HEADER} (set CUDA_HOME): {exc}")


def split_params(params: str) -> list[str]:
    """Split a C parameter list on top-level commas only."""
    depth = 0
    current = ""
    parts: list[str] = []
    for ch in params:
        if ch in "([":
            depth += 1
        elif ch in ")]":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append(current)
            current = ""
        else:
            current += ch
    parts.append(current)
    return [part.strip() for part in parts if part.strip()]


def parse_variants(header: str) -> dict[str, list[list[str]]]:
    """name -> every declared parameter list, in header order."""
    variants: dict[str, list[list[str]]] = {}
    for decl in PROTO_RE.findall(header):
        match = SIGNATURE_RE.match(" ".join(decl.split()))
        if not match:
            continue
        _ret, name, params = match.groups()
        params = params.strip()
        plist = [] if params in ("void", "") else split_params(params)
        variants.setdefault(name, []).append(plist)
    return variants


def pick_variant(variants: list[list[str]] | None) -> list[str] | None:
    """Prefer the first declaration that does not use deprecated types."""
    if not variants:
        return None
    for params in variants:
        if not any(marker in " ".join(params) for marker in LEGACY_MARKERS):
            return params
    return variants[0]


def normalise(name: str) -> str:
    """Drop the version and per-thread-default-stream suffixes."""
    return PTDS_SUFFIX_RE.sub("", VERSION_SUFFIX_RE.sub("", name))


def resolve(
    name: str,
    variants: dict[str, list[list[str]]],
    aliases: dict[str, str],
) -> list[str] | None:
    """The prototype the host driver actually implements for this symbol."""
    for alias, target in aliases.items():
        if target == name:
            chosen = pick_variant(variants.get(alias))
            if chosen is not None:
                return chosen
    for candidate in (name, normalise(name)):
        chosen = pick_variant(variants.get(candidate))
        if chosen is not None:
            return chosen
    for alias, target in aliases.items():
        if normalise(target) == normalise(name):
            chosen = pick_variant(variants.get(alias))
            if chosen is not None:
                return chosen
    return None


def wanted_names(declared: list[str]) -> list[str]:
    """Every entry point cuda.h declares, plus any name scraped from TensorRT.

    The scraped lists are a subset (a string scan of tensorrt_rtx_1_5.dll finds
    648 cu* strings, and an earlier pass captured 184 of them, missing cuInit),
    so the header's declarations are the authoritative surface: an entry point
    the header declares and the module omits is a hole TensorRT can fall into at
    runtime.
    """
    names: set[str] = set(declared)
    for path in NEEDS_FILES:
        try:
            lines = path.read_text(encoding="utf-8", errors="replace").splitlines()
        except OSError:
            continue
        for line in lines:
            candidate = COUNT_SUFFIX_RE.sub("", line.strip())
            if candidate.startswith("cu"):
                names.add(candidate)
    return sorted(names)


TYPEDEF_ALL_RE = re.compile(r"typedef[^;]+;")


def classify_typedef(statement: str) -> str:
    """Kind of a CU* typedef: handle, callback, enum, int64, or int."""
    body = " ".join(statement.split())
    if "(*" in body or "(__stdcall *" in body:
        return "callback"
    if re.search(r"\*\s*CU\w+\s*;", body):
        return "handle"
    if " enum " in f" {body} " or body.startswith("typedef enum"):
        return "enum"
    if "long long" in body or "int64" in body or "cuuint64_t" in body:
        return "int64"
    return "int"


def cuda_type_sets(header: str) -> dict[str, str]:
    """Map every CU* typedef name to its kind (see classify_typedef)."""
    kinds: dict[str, str] = {}
    for statement in TYPEDEF_ALL_RE.findall(header):
        if "CU" not in statement:
            continue
        names = re.findall(r"\bCU\w+\b(?=\s*;|\s*,)", statement)
        if not names:
            continue
        kind = classify_typedef(statement)
        for name in names:
            kinds.setdefault(name, kind)
    return kinds


def build_abi_header(
    prototypes: list[list[str]],
    kinds: dict[str, str],
) -> str:
    """Self-contained ABI declarations for the types our prototypes mention."""
    handles = {name for name, kind in kinds.items() if kind == "handle"}
    enums = {name for name, kind in kinds.items() if kind == "enum"}
    fnptrs = {name for name, kind in kinds.items() if kind == "callback"}
    int64s = {name for name, kind in kinds.items() if kind == "int64"}
    needed: set[str] = set()
    for params in prototypes:
        for param in params:
            needed.update(CU_TYPE_TOKEN_RE.findall(param))

    lines = [
        "/* Generated by parse_cuda.py from cuda.h - do not edit by hand.",
        " *",
        " * Self-contained CUDA driver ABI declarations used by the bridge's",
        " * prototypes, so the wine module builds without the host CUDA headers.",
        " * Handles are opaque pointers; all other CU* types are declared as",
        " * incomplete structs because the driver API passes structs by pointer.",
        " */",
        "#ifndef NVCUDA_CUDA_ABI_H",
        "#define NVCUDA_CUDA_ABI_H",
        "",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "/* x86-64 has one calling convention; 32-bit builds need __stdcall to",
        " * agree with the .spec export decoration. */",
        "#if defined(_WIN32) && !defined(_WIN64)",
        "#define CUDAAPI __stdcall",
        "#else",
        "#define CUDAAPI",
        "#endif",
        "",
        "/* return values the bridge itself produces */",
        "#define CUDA_SUCCESS 0",
        "#define CUDA_ERROR_INVALID_VALUE 1",
        "#define CUDA_ERROR_NOT_FOUND 500",
        "#define CUDA_ERROR_NOT_SUPPORTED 801",
        "",
        "/* fundamental driver types */",
    ]
    fundamentals = {name for name, _ in FUNDAMENTAL_TYPES}
    for name, underlying in FUNDAMENTAL_TYPES:
        lines.append(f"typedef {underlying} {name};")

    opaque = sorted(needed - fundamentals)
    if opaque:
        lines.append("")
        lines.append("/* handles (opaque pointers) and by-pointer struct types */")
    for name in opaque:
        if name in fnptrs:
            lines.append(
                f"typedef void (CUDAAPI *{name})(void);  /* callback pointer, ABI is a pointer */"
            )
        elif name in enums:
            lines.append(f"typedef int {name};  /* enum in cuda.h, int-sized on x86-64 */")
        elif name in handles:
            lines.append(f"typedef struct {name}_st *{name};")
        elif name in int64s:
            lines.append(f"typedef unsigned long long {name};  /* 64-bit in cuda.h */")
        else:
            lines.append(f"typedef int {name};  /* int-sized in cuda.h */")
    lines.append("")
    lines.append("#endif /* NVCUDA_CUDA_ABI_H */")
    return "\n".join(lines) + "\n"


def write_outputs(payloads: list[tuple[Path, str]]) -> None:
    """Write generated files, refusing any path outside this module."""
    root = HERE.resolve()
    for path, text in payloads:
        target = path.resolve()
        if root not in target.parents:
            sys.exit(f"refusing to write outside {root}: {target}")
        try:
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text(text, encoding="utf-8")
        except OSError as exc:
            sys.exit(f"cannot write {target}: {exc}")


def main() -> int:
    header = read_header()
    variants = parse_variants(header)
    aliases = dict(ALIAS_RE.findall(header))
    kinds = cuda_type_sets(header)

    # cuda.h #defines the base spelling onto the versioned one (cuMemAllocPitch
    # -> cuMemAllocPitch_v2), so callers that resolve symbols at runtime ask for
    # the _v2 name - ffmpeg's dynlink_cuda loader does exactly that and refuses
    # to initialize when any of them is missing. The real driver exports both
    # spellings, so the bridge has to as well. resolve() already maps an alias
    # target to the base name's modern (non-deprecated) prototype.
    need = sorted(set(wanted_names(list(variants))) | set(aliases.values()))
    resolved: dict[str, list[str]] = {}
    unresolved: list[str] = []
    for name in need:
        params = resolve(name, variants, aliases)
        if params is None:
            unresolved.append(name)
        else:
            resolved[name] = params

    print(f"cuda.h declares {len(variants)} cu* functions")
    print(f"TRT needs {len(need)}; resolved {len(resolved)}; unresolved {len(unresolved)}")
    by_kind: dict[str, int] = {}
    for kind in kinds.values():
        by_kind[kind] = by_kind.get(kind, 0) + 1
    print("typedef kinds: " + ", ".join(f"{k}={v}" for k, v in sorted(by_kind.items())))

    table = {name: {"ret": "CUresult", "params": params} for name, params in resolved.items()}
    for name, params in INTEROP_STUBS.items():
        table.setdefault(name, {"ret": "CUresult", "params": params, "stub": True})
    types = {
        "handles": sorted(n for n, k in kinds.items() if k == "handle"),
        "scalars": sorted(n for n, k in kinds.items() if k in ("int", "int64")),
        "enums": sorted(n for n, k in kinds.items() if k == "enum"),
        "callbacks": sorted(n for n, k in kinds.items() if k == "callback"),
    }
    abi = build_abi_header(list(resolved.values()), kinds)

    write_outputs(
        [
            (OUT_TABLE, json.dumps(table, indent=1)),
            (OUT_TYPES, json.dumps(types, indent=1)),
            (OUT_ABI, abi),
        ]
    )
    print(f"wrote {OUT_TABLE.name}, {OUT_TYPES.name}, {OUT_ABI.name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
