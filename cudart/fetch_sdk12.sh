#!/usr/bin/env bash
# Fetch the CUDA 12.8 runtime and headers the cudart bridge is generated from and
# forwards to.
#
# Why 12.8 and not the host toolkit: the bridge's thunk signatures and the
# struct layout of every out-parameter (cudaDeviceProp in particular) are decided
# by the headers it is generated from. CUDA 13 deleted and reordered fields in
# cudaDeviceProp (clockRate, computeMode, maxTexture1DLinear, ...), so a bridge
# generated from 13.x hands a 12.x caller a struct whose fields sit at different
# offsets - torch's CUDA 12.8 build then fails with
# CUDA_ERROR_INSUFFICIENT_DRIVER from its statically linked runtime.
#
# The pip wheel is the reproducible source: it is versioned, checksummed by pip
# and contains both the headers and libcudart.so.12 that the unix side dlopens.
#
#   ./cudart/fetch_sdk12.sh            # headers into cudart/sdk12, runtime into ~/.local/lib/topaz
#   CUDART_WHEEL_VERSION=12.8.90 ./cudart/fetch_sdk12.sh
set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
VERSION="${CUDART_WHEEL_VERSION:-12.8.90}"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

echo "fetching nvidia-cuda-runtime-cu12==${VERSION}"
python3 -m pip download --no-deps --no-cache-dir \
    "nvidia-cuda-runtime-cu12==${VERSION}" -d "$WORK" >/dev/null

wheel=$(find "$WORK" -name '*.whl' | head -1)
[ -n "$wheel" ] || { echo "no wheel downloaded" >&2; exit 1; }
python3 -m zipfile -e "$wheel" "$WORK/x"

src="$WORK/x/nvidia/cuda_runtime"
mkdir -p "$HERE/sdk12/include"
for header in cuda_runtime_api.h driver_types.h vector_types.h builtin_types.h; do
    cp "$src/include/$header" "$HERE/sdk12/include/$header"
done
echo "headers -> $HERE/sdk12/include ($(du -sh "$HERE/sdk12/include" | cut -f1))"

mkdir -p "$HOME/.local/lib/topaz"
cp -f "$src/lib/libcudart.so.12" "$HOME/.local/lib/topaz/libcudart.so.12"
echo "runtime -> $HOME/.local/lib/topaz/libcudart.so.12 ($(stat -c%s "$HOME/.local/lib/topaz/libcudart.so.12") bytes)"
echo
echo "next: CUDA_HOME=$HERE/sdk12 python3 $HERE/gen_cudart.py"
