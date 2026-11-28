#!/usr/bin/env python3
"""Generate the nvcuda PE thunks and export table from thunk_table.json.

Each CUDA driver entry point becomes a PE export with the exact prototype from
cuda.h - so the Win64 register layout the caller uses is the one we declare -
whose body marshals its arguments into a uint64_t array and forwards them to the
unix side, which calls the host libcuda.so.1.

Two entry points are hand-written in pe/nvcuda.c rather than generated:
cuGetProcAddress (it must hand out PE thunks, never host pointers) and
cuGetExportTable (unsupported).
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
TABLE = HERE / "thunk_table.json"
OUT_STUBS = HERE / "pe" / "nvcuda_stubs.c"
OUT_SPEC = HERE / "nvcuda.spec"
TYPES_JSON = HERE / "data" / "cuda-types.json"

# hand-written in pe/nvcuda.c: exported through the spec, no generated body
HAND_IMPLEMENTED = {
    "cuGetProcAddress",   # must return PE thunks, never host pointers
    # cuda.h spells the current resolver cuGetProcAddress_v2 (it #defines the
    # plain name onto it), and cudart resolves that spelling by name. Without
    # this entry the generator emits a forwarding stub, which hands a *host*
    # SysV function pointer back to PE code - cudart then calls the driver
    # through the wrong ABI, gets garbage, and reports
    # "CUDA driver version is insufficient for CUDA runtime version" (35).
    "cuGetProcAddress_v2",
    "cuGetExportTable",   # driver-internal table, answered with PE thunks
    "cuDeviceGetLuid",    # host has no LUID; answered from DXGI
    "cuParamSetf",        # by-value float: needs its own marshalling path
    "cuTexRefSetMipmapLevelBias",  # same, (handle, float)
    # No D3D interop on Linux. aiengine passes the IDXGIAdapter it enumerated,
    # so these map the adapter LUID to the CUDA ordinal (pe/nvcuda.c) instead
    # of refusing - a refusal makes the engine report "CUDA ID: -1" and drop
    # the TensorRT backend for DirectML.
    "cuD3D11GetDevice",
    "cuD3D11GetDevices",
    # The shim keeps the object returned by the CTM table as its CUcontext and
    # passes it back to the driver. It is not a real host context (it is a block
    # whose offset +0x150.. flags the shim reads), so every entry point that
    # takes a CUcontext translates it to the host context on the way in, and
    # translates the host context back on the way out.
    "cuCtxSetCurrent",
    "cuCtxGetCurrent",
    "cuCtxPushCurrent",
    "cuCtxPushCurrent_v2",
    "cuCtxPopCurrent",
    "cuCtxPopCurrent_v2",
    "cuStreamGetCtx",
    "cuStreamGetCtx_v2",
}

MAX_ARGS = 16  # must match NVCUDA_MAX_ARGS in nvcuda.h

# cuda.h aliases the plain name onto the newest ABI revision it declares
# (#define cuMemAlloc cuMemAlloc_v2, #define cuCtxCreate cuCtxCreate_v4, ...).
# libcuda.so.1 still exports the *legacy* plain symbol next to the versioned
# ones, and the legacy one refuses to work with contexts created through the
# current ABI: cuMemAlloc on a live primary context returns 201 (invalid device
# context), while cuMemAlloc_v2 succeeds. So each thunk forwards to the
# versioned symbol whose prototype matches the header's, not to the plain one.
# (cuStreamGetCtx is the exception: its _v2 variant has an extra green-context
# argument, so the prototypes differ and the plain two-argument symbol stays.)
def version_targets(table: dict[str, dict[str, object]]) -> dict[str, str]:
    def params(name: str) -> list[str]:
        return [str(p) for p in table[name]["params"]]  # type: ignore[index]

    targets: dict[str, str] = {}
    for name in table:
        if name.endswith(("_v2", "_v3", "_v4")):
            continue
        wanted = params(name)
        best = name
        for suffix in ("", "_v2", "_v3", "_v4", "_v5"):
            candidate = name + suffix
            if candidate in table and params(candidate) == wanted:
                best = candidate
        targets[name] = best
    return targets

UNSIGNED_SCALARS = {
    "unsigned int", "unsigned", "unsigned long", "unsigned long long",
    "size_t", "cuuint32_t", "cuuint64_t", "CUdeviceptr", "uint32_t", "uint64_t",
    "unsigned char", "unsigned short",
}
SIGNED_SCALARS = {"int", "long", "long long", "int32_t", "int64_t", "char", "short"}

# wine .spec "long" is word sized (4 bytes on i386, 8 on win64) and "int64" is
# always 8, so a word-sized driver type must be declared "long": CUdeviceptr is
# word sized per cuda.h ("typedef unsigned long long CUdeviceptr_v2" on 64-bit,
# "unsigned int" on 32-bit), and size_t is word sized by definition.
SPEC_64BIT = {"cuuint64_t", "uint64_t", "int64_t", "unsigned long long", "long long"}


def load_cuda_types() -> tuple[set[str], set[str]]:
    """CU* handle and integer typedefs from cuda.h (see parse_cuda.py)."""
    try:
        data = json.loads(TYPES_JSON.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return set(), set()
    return set(data.get("handles", [])), set(data.get("scalars", []))


def spec_type(param: str) -> str:
    """Map one cuda.h parameter type to a wine .spec type."""
    if "*" in param:
        return "ptr"
    base = split_type(param)
    if base in SPEC_64BIT:
        return "int64"
    if base in UNSIGNED_SCALARS or base in SIGNED_SCALARS:
        return "long"
    return "long"


def split_type(param: str) -> str:
    """Return just the type text of a declaration (no identifier)."""
    stripped = param.strip()
    if "*" in stripped:
        return stripped.rsplit("*", 1)[0].strip() + " *"
    parts = stripped.rsplit(" ", 1)
    if len(parts) == 2 and parts[1] not in ("int", "long", "double", "float"):
        return parts[0].strip()
    return stripped


def param_name(param: str, index: int) -> str:
    """Recover the parameter identifier from its declaration."""
    stripped = param.replace("const ", "").strip()
    if "*" in stripped:
        tail = stripped.rsplit("*", 1)[1].strip()
        return tail or f"arg{index}"
    parts = stripped.rsplit(" ", 1)
    if len(parts) == 2 and parts[1] not in ("int", "long", "double", "float"):
        return parts[1]
    return f"arg{index}"


def param_decl(param: str, name: str) -> str:
    """Rebuild a declaration with a guaranteed-unique identifier."""
    stripped = param.strip()
    if "*" in stripped:
        head = stripped.rsplit("*", 1)[0]
        return f"{head}*{name}"
    parts = stripped.rsplit(" ", 1)
    head = parts[0] if len(parts) == 2 else stripped
    return f"{head} {name}"


# Filled from data/cuda-types.json by main(): CU* types that are pointers.
HANDLE_TYPES: set[str] = set()

# typedef names that alias a signed int: sign-extend so negative values survive
SIGNED_CU_SCALARS = {"CUdevice", "CUdevice_v1"}


def marshal(index: int, param: str, name: str) -> str:
    """Cast one argument into its uint64_t slot, sign-extending signed 32-bit."""
    slot = f"a[{index}]"
    if "*" in param:
        return f"{slot} = (uint64_t)(uintptr_t){name};"
    base = split_type(param)
    if base in HANDLE_TYPES:
        return f"{slot} = (uint64_t)(uintptr_t){name};"
    if base in ("int", "int32_t") or base in SIGNED_CU_SCALARS:
        return f"{slot} = (uint64_t)(int64_t){name};"
    return f"{slot} = (uint64_t){name};"


def emit_not_supported(name: str, params: list[str]) -> str:
    """A loader-only export: resolvable by name, refused if ever called.

    ffmpeg's ffnvcodec loader dlsym()s every entry of its CudaFunctions table
    before it will initialize CUDA, including the OpenGL/EGL/D3D11 interop
    entry points that CUDA 13 removed from cuda.h. They are not part of the
    CUDA-video path this bridge serves, so they exist to satisfy the loader
    and answer CUDA_ERROR_NOT_SUPPORTED if something does call them.
    """
    decls = [
        param_decl(param, param_name(param, index))
        for index, param in enumerate(params)
    ]
    return "\n".join(
        [
            f"#undef {name}",
            f"CUresult CUDAAPI {name}( {', '.join(decls) if decls else 'void'} )",
            "{",
            "    return CUDA_ERROR_NOT_SUPPORTED;",
            "}",
        ]
    )


def emit_stub(name: str, params: list[str], target: str | None = None) -> str:
    if target is None:
        target = name
    names: list[str] = []
    for index, param in enumerate(params):
        candidate = param_name(param, index)
        while candidate in names:
            candidate = f"{candidate}_{index}"
        names.append(candidate)

    decls = [
        param_decl(param, pname)
        for param, pname in zip(params, names, strict=True)
    ]
    # cuda.h aliases base names to versioned ones (#define cuArray3DCreate
    # cuArray3DCreate_v2), and both spellings are exported here, so each
    # definition has to drop the macro first.
    out = [
        f"#undef {name}",
        f"CUresult CUDAAPI {name}( {', '.join(decls) if decls else 'void'} )",
        "{",
    ]
    if not params:
        out.append(f'    return (CUresult)nvcuda_invoke( "{target}", NULL, 0 );')
        out.append("}")
        return "\n".join(out)

    out.append(f"    uint64_t a[{len(params)}];")
    out.append("")
    for index, (param, pname) in enumerate(zip(params, names, strict=True)):
        out.append("    " + marshal(index, param, pname))
    out.append("")
    out.append(f'    return (CUresult)nvcuda_invoke( "{target}", a, {len(params)} );')
    out.append("}")
    return "\n".join(out)


def check_params(
    name: str,
    params: list[str],
    handle_types: set[str],
    scalar_types: set[str],
) -> list[str]:
    """Flag by-value parameter types the bridge cannot classify."""
    problems: list[str] = []
    for param in params:
        base = split_type(param)
        # Every by-value type in the public driver API is a handle (pointer
        # sized), an integer, or an enum typedef (int sized): the API passes all
        # structs by pointer. cuda.h confirms this - CUdevice is
        # "typedef int CUdevice", CUlimit/CUfunc_cache are enum typedefs.
        known = (
            "*" in base
            or base in UNSIGNED_SCALARS
            or base in SIGNED_SCALARS
            or base in handle_types
            or base in scalar_types
            or base.startswith("CU")
        )
        if not known:
            problems.append(f"{name}: by-value type '{param}' needs review")
    return problems


def write_outputs(stubs: list[str], spec_lines: list[str]) -> None:
    """Emit the generated thunk source and the wine export table."""
    header = (
        "/* Generated by gen_bridge.py from cuda.h - do not edit by hand.\n"
        " *\n"
        " * One PE export per CUDA driver entry point: arguments are marshalled\n"
        " * into a uint64_t array and forwarded to the unix side, which calls the\n"
        " * host libcuda.so.1 entry point of the same name. */\n"
        "#include <stdint.h>\n"
        '#include "nvcuda_cuda_abi.h"\n\n'
        "extern uint64_t nvcuda_invoke( const char *name, const uint64_t *args,\n"
        "                              uint32_t nargs );\n\n"
    )
    try:
        OUT_STUBS.parent.mkdir(parents=True, exist_ok=True)
        OUT_STUBS.write_text(header + "\n\n".join(stubs) + "\n", encoding="utf-8")
        OUT_SPEC.write_text("\n".join(spec_lines) + "\n", encoding="utf-8")
    except OSError as exc:
        sys.exit(f"cannot write outputs: {exc}")


def build(
    table: dict[str, dict[str, object]],
    handle_types: set[str],
    scalar_types: set[str],
) -> tuple[list[str], list[str], list[str]]:
    """Render every thunk and .spec line; return the review notes as well."""
    stubs: list[str] = []
    spec_lines: list[str] = []
    problems: list[str] = []

    targets = version_targets(table)
    for name in sorted(table):
        params = [str(p) for p in table[name]["params"]]  # type: ignore[index]
        if len(params) > MAX_ARGS:
            problems.append(f"{name}: {len(params)} args exceeds NVCUDA_MAX_ARGS")
            continue
        problems.extend(check_params(name, params, handle_types, scalar_types))
        spec_lines.append(
            "@ stdcall " + name + "(" + " ".join(spec_type(p) for p in params) + ")"
        )
        if name in HAND_IMPLEMENTED:
            continue
        if table[name].get("stub"):
            stubs.append(emit_not_supported(name, params))
            continue
        stubs.append(emit_stub(name, params, targets.get(name, name)))
    return stubs, spec_lines, problems


def main() -> int:
    try:
        table = json.loads(TABLE.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        sys.exit(f"cannot read {TABLE}: {exc}")

    handle_types, scalar_types = load_cuda_types()
    HANDLE_TYPES.update(handle_types)
    stubs, spec_lines, problems = build(table, handle_types, scalar_types)
    write_outputs(stubs, spec_lines)

    print(f"generated {len(stubs)} thunks, {len(spec_lines)} spec entries")
    if problems:
        print("needs review:")
        for item in problems:
            print("  " + item)
    return 0


if __name__ == "__main__":
    sys.exit(main())
