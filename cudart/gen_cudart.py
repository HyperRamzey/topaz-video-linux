#!/usr/bin/env python3
"""Generate the CUDA runtime bridge (cudart64_12.dll) from cuda_runtime_api.h.

Why this exists: NVIDIA's Windows cudart64_12.dll resolves the driver through
cuGetExportTable, an undocumented, Windows-only table of driver-internal
function pointers. Wine cannot serve it (the host driver answers
CUDA_ERROR_INVALID_VALUE for that UUID, and host pointers are SysV addresses PE
code must not call), so any consumer of NVIDIA's Windows cudart dies before it
reaches a device. Replacing cudart itself removes the table from the path: this
module is our own PE DLL, and it forwards each runtime entry point to the host
libcudart.so through the same generated-thunk machinery as the nvcuda bridge.

Entry points whose parameters are scalars, pointers or handle typedefs (which
are pointers) are generated automatically. A function taking a struct by value
cannot cross the bridge with mechanical marshalling - the Win64 and SysV rules
differ for anything that is not 1/2/4/8 bytes - so the generator refuses those
instead of emitting a thunk that would pass garbage, and prints them for hand
implementation.
"""

from __future__ import annotations

import os
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
# The ABI is fixed by the runtime the unix side forwards to. The default is the
# vendored CUDA 12.8 SDK (sdk12/): CUDA 13 deleted fields from cudaDeviceProp
# (clockRate, computeMode, maxTexture1DLinear, ...), so a bridge generated from
# 13.x headers hands callers a struct with different offsets. fetch_sdk12.sh
# refreshes the vendored headers.
HEADER = Path(os.environ.get("CUDA_HOME", Path(__file__).resolve().parent / "sdk12")) / "include" / "cuda_runtime_api.h"
OUT_ABI = HERE / "pe" / "cudart_abi.h"
OUT_STUBS = HERE / "pe" / "cudart_stubs.c"
# wine derives the unix library name from the DLL name; a mismatch makes every
# call return NOT_FOUND while LoadLibrary still succeeds
OUT_SPEC = HERE / "cudart64_12.spec"

MAX_ARGS = 16
COMMENT_RE = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
# The declaration style is "extern <attrs> <RET> CUDARTAPI <name>(<args>);" where RET is
# cudaError_t for most calls but also const char *, void, size_t, handles ... Matching
# only cudaError_t silently dropped cudaGetErrorString/cudaGetErrorName and ~600 others.
PROTO_RE = re.compile(r"extern\b([^;]*?)\bCUDARTAPI\s+(cuda\w+)\s*\(([^;{]*)\)\s*;", re.S)

# attributes/specifiers that are not part of the return type
RET_ATTR_RE = re.compile(r"__\w+__|__attribute__\s*\([^)]*\)|CUDARTAPI|extern|\bstatic\b|\binline\b")
NAME_RE = re.compile(r"([A-Za-z_]\w*)\s*$")

# parameters that may ride a uint64_t slot untouched
SCALAR_TYPES = {
    "int", "unsigned int", "unsigned", "long", "unsigned long", "long long",
    "unsigned long long", "size_t", "char", "signed char", "unsigned char",
    "short", "unsigned short", "float", "double", "bool", "_Bool",
}

# handle typedefs are pointers (or ints on 32-bit), so they ride a slot as-is
HANDLE_TYPES = {
    "cudaStream_t", "cudaEvent_t", "cudaGraph_t", "cudaGraphExec_t",
    "cudaGraphNode_t", "cudaUserObject_t", "cudaTextureObject_t",
    "cudaSurfaceObject_t", "cudaMemPool_t", "cudaArray_t",
    "cudaMipmappedArray_t", "cudaFunction_t", "cudaLibrary_t",
    "cudaExternalMemory_t", "cudaExternalSemaphore_t", "cudaHostFn_t",
}

# a callback parameter cannot cross the bridge: the host would call a Win64
# function through a SysV call, so these are excluded by name of the typedef
CALLBACK_TYPES = {"cudaHostFn_t", "cudaStreamCallback_t"}

HAND_IMPLEMENTED: set[str] = {
    # dim3 travels by value; hand-written (see pe/cudart.c)
    "cudaLaunchKernel",
    "cudaLaunchCooperativeKernel",
}


def clean(text: str) -> str:
    return " ".join(COMMENT_RE.sub(" ", text).split())


def split_params(params: str) -> list[str]:
    depth, current, parts = 0, "", []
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
    if current.strip():
        parts.append(current)
    return [p.strip() for p in parts if p.strip() and p.strip() != "void"]


def split_param(param: str) -> tuple[str, str]:
    # the header carries default arguments both as "= 0" and as the __dv(0)
    # macro; keeping either tail makes the type text unrecognisable
    param = re.sub(r"__dv\([^)]*\)", "", param)
    param = param.split("=")[0]
    param = param.replace("const ", "").strip()
    match = NAME_RE.search(param)
    if not match:
        return param.strip(), "arg"
    return param[: match.start()].strip(), match.group(1)


ENUM_RE = re.compile(r"typedef\s+enum[^;{]*\{[^}]*\}\s*(\w+)\s*;", re.S)
# the CUDA enums used as parameters live in driver_types.h, not in the api header
EXTRA_HEADERS = ["driver_types.h", "vector_types.h"]
ENUM_TYPES: set[str] = set()


def load_enum_types(header_text: str) -> None:
    """CUDA's option/limit/attribute types are enums: int-sized on both ABIs, so
    they ride a uint64_t slot like any scalar. Treating them as structs was
    excluding most of the runtime surface."""
    for match in ENUM_RE.finditer(header_text):
        ENUM_TYPES.add(match.group(1))
    # attributed alias form used by the CUDA headers: "typedef __device_builtin__
    # enum cudaError cudaError_t;" - both the tag and the alias are int-sized
    for match in re.finditer(r"typedef\s+(?:__\w+__\s+)*enum\s+(\w+)\s+(\w+)\s*;", header_text):
        ENUM_TYPES.add(match.group(1))
        ENUM_TYPES.add(match.group(2))
    # typedef enum Name Name; forms carry no body
    for match in re.finditer(r"typedef\s+enum\s+(\w+)\s+(\w+)\s*;", header_text):
        ENUM_TYPES.add(match.group(2))


def classify(param: str) -> str:
    """scalar | pointer | handle | struct | callback"""
    type_text, _ = split_param(param)
    if "(*" in type_text or type_text in CALLBACK_TYPES:
        return "callback"
    if "*" in type_text:
        return "pointer"
    if type_text.startswith("enum ") or type_text in SCALAR_TYPES or type_text in ENUM_TYPES:
        return "scalar"
    if type_text.startswith("struct "):
        return "struct"
    if type_text in HANDLE_TYPES:
        return "handle"
    return "struct"


def declaration(param: str, index: int) -> tuple[str, str]:
    type_text, name = split_param(param)
    if type_text.startswith("enum "):
        type_text = "int"
    unique = f"a_{index}_{name}"
    joiner = "" if type_text.endswith("*") else " "
    return f"{type_text}{joiner}{unique}", unique


def return_type(raw: str) -> str:
    """The return type text with declaration attributes stripped."""
    return " ".join(RET_ATTR_RE.sub(" ", raw).split())


def returns_pointer(ret: str) -> bool:
    """True when the value is a pointer-sized non-error result (string, handle)."""
    if "*" in ret:
        return True
    base = ret.replace("const", "").strip()
    return base.endswith("_t") and base not in ENUM_TYPES and base != "cudaError_t"


def parse_functions(text: str) -> list[tuple[str, list[str], str]]:
    out, seen = [], set()
    for match in PROTO_RE.finditer(text):
        name = match.group(2)
        if name in seen:
            continue
        seen.add(name)
        out.append((name, split_params(match.group(3)), return_type(match.group(1))))
    return out


SPEC_64BIT = {"long long", "unsigned long long"}


def spec_type(param: str) -> str:
    """wine spec spelling for one argument.

    "long" is word-sized in a .spec (4 on i386, 8 on win64), which is what a
    pointer, size_t or enum needs. 64-bit scalars must say int64 explicitly -
    calling them "long" produced i386 decorations four bytes short and the
    link failed with undefined references to cudaGraphInstantiate@12 & friends.
    """
    type_text = split_param(param)[0]
    if type_text in SPEC_64BIT:
        return "int64"
    if type_text == "float":
        return "float"
    if type_text == "double":
        return "double"
    return "long"


def emit_stub(name: str, params: list[str], pointer_result: bool = False) -> str:
    decls, names = [], []
    for index, param in enumerate(params):
        decl, unique = declaration(param, index)
        decls.append(decl)
        names.append(unique)
    signature = ", ".join(decls) if decls else "void"
    fill = "\n".join(f"    a[{i}] = (uint64_t)(uintptr_t){n};" for i, n in enumerate(names))
    # a non-error result (cudaGetErrorString's const char *, a handle) must come back
    # pointer-sized; everything else is an error code
    result_type = "void *" if pointer_result else "cudaError_t"
    cast = "(void *)(uintptr_t)" if pointer_result else "(cudaError_t)"
    return f"""
#undef {name}
{result_type} CUDARTAPI {name}( {signature} )
{{
    uint64_t a[NVCUDART_MAX_ARGS];
    uint32_t i;

    for (i = 0; i < NVCUDART_MAX_ARGS; i++) a[i] = 0;
{fill}
    return {cast}cudart_invoke( "{name}", a, {len(names)} );
}}
"""


def emit_abi_header(functions: list[tuple[str, list[str]]]) -> str:
    """Forward-declare the struct/union tags that appear in bridged prototypes.

    Only tags are emitted: by-value structs are not bridged at all, and a bare
    "struct" line for an already-elaborated type would be a syntax error (the
    earlier version emitted "struct struct CUstream_st *;", which is exactly the
    kind of thing that only shows up at compile time).
    """
    tags = set()
    handles = set()
    skip_names = {"void"} | SCALAR_TYPES | ENUM_TYPES
    for _, params, _ret in functions:
        for param in params:
            type_text = split_param(param)[0]
            for match in re.finditer(r"\b(struct|union)\s+(\w+)", type_text):
                tags.add((match.group(1), match.group(2)))
            # CUDA handles are pointers (cudaStream_t == struct CUstream_st *),
            # so declaring them as void * keeps the ABI identical while letting
            # the generated prototypes compile without the vendor headers
            base = type_text.replace("*", " ").replace("struct ", " ").replace("union ", " ").strip()
            if not base or " " in base or base in skip_names:
                continue
            if base.startswith("cuda") or base.startswith("CU"):
                handles.add(base)
    lines = [
        "/* generated by gen_cudart.py - do not edit */",
        "#ifndef CUDART_ABI_H",
        "#define CUDART_ABI_H",
        "",
        "typedef int cudaError_t;",
        "",
        "/* CUDARTAPI is __stdcall on 32-bit Windows and nothing on x86-64; the",
        " * bridge declares it so the generated prototypes match the .spec */",
        "#if defined(_WIN64)",
        "#define CUDARTAPI",
        "#else",
        "#define CUDARTAPI __stdcall",
        "#endif",
        "",
    ]
    for kind, name in sorted(tags):
        lines.append(f"{kind} {name};")
    for name in sorted(handles):
        lines.append(f"typedef void *{name};")
    lines += ["", "#endif /* CUDART_ABI_H */", ""]
    return "\n".join(lines)


def write_outputs(payloads: list[tuple[Path, str]]) -> None:
    """Write generated files, refusing any path outside this module."""
    root = HERE.resolve()
    for path, text in payloads:
        target = path.resolve()
        if root not in target.parents:
            sys.exit(f"refusing to write outside {root}: {target}")
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8")


def main() -> int:
    if not HEADER.is_file():
        print(f"missing header: {HEADER}", file=sys.stderr)
        return 1
    text = clean(HEADER.read_text(errors="ignore"))
    load_enum_types(text)
    for extra in EXTRA_HEADERS:
        candidate = HEADER.parent / extra
        if candidate.is_file():
            load_enum_types(clean(candidate.read_text(errors="ignore")))
    functions = parse_functions(text)
    if not functions:
        print("no cuda* entry points parsed", file=sys.stderr)
        return 1

    stubs, spec_lines, skipped = [], [], []
    pointer_results = 0
    for name, params, ret in functions:
        kinds = [classify(p) for p in params]
        if "callback" in kinds:
            skipped.append((name, "callback parameter (ABI incompatible)"))
            continue
        if "struct" in kinds or name in HAND_IMPLEMENTED:
            skipped.append((name, "struct by value (hand-written or unsupported)"))
            continue
        is_ptr = returns_pointer(ret)
        pointer_results += is_ptr
        stubs.append(emit_stub(name, params, is_ptr))
        args = " ".join(spec_type(p) for p in params)
        # a .spec carries no return type: the calling convention and argument
        # sizes are all winebuild needs, the prototype lives in the stub
        spec_lines.append(f"@ stdcall {name}({args})")

    write_outputs([
        (OUT_STUBS,
         "/* generated by gen_cudart.py - do not edit */\n"
         "#include <stdint.h>\n#include <stddef.h>\n\n"
         '#include "windows.h"\n#include "cudart_abi.h"\n'
         '#include "cudart.h"\n\n' + "\n".join(stubs)),
        (OUT_ABI, emit_abi_header(functions)),
        (OUT_SPEC, "\n".join(spec_lines) + "\n"),
    ])

    print(f"entry points parsed : {len(functions)}")
    print(f"bridged             : {len(stubs)}")
    print(f"pointer results     : {pointer_results}")
    print(f"skipped             : {len(skipped)}")
    for name, why in skipped[:20]:
        print(f"  {name}: {why}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
