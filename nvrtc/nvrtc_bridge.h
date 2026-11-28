/*
 * nvrtc bridge: PE thunks -> host libnvrtc.so.13
 *
 * TensorRT-RTX builds the name "nvrtc64_%d_0.dll" from the driver version and
 * LoadLibrary's it to JIT-compile kernels for the current architecture (its
 * "FORT SASS compilation" path), so wine needs a module under that name that
 * can reach the host NVRTC library.
 *
 * NVRTC takes only integers and pointers - no structs or floats by value - so
 * the same argument-slot marshalling as the nvcuda bridge works unchanged.
 */
#ifndef NVRTC_BRIDGE_H
#define NVRTC_BRIDGE_H

#include <stdint.h>

#define NVRTC_BRIDGE_MAX_ARGS 16

/* result codes the bridge itself returns (nvrtcResult values) */
#define NVRTC_BRIDGE_SUCCESS 0
#define NVRTC_BRIDGE_ERROR_INVALID_VALUE 1
#define NVRTC_BRIDGE_ERROR_NOT_FOUND 12

enum nvrtc_bridge_func
{
    NVRTC_BRIDGE_INVOKE = 0,
    NVRTC_BRIDGE_COUNT
};

struct nvrtc_bridge_params
{
    const char *name;             /* host symbol to call, e.g. "nvrtcCompileProgram" */
    uint32_t    nargs;
    uint32_t    error;            /* out: 0 ok, 1 library missing, 2 symbol missing */
    uint64_t    args[NVRTC_BRIDGE_MAX_ARGS];
    uint64_t    result;           /* out: raw return value (nvrtcResult) */
};

#endif /* NVRTC_BRIDGE_H */
