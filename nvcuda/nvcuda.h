/*
 * nvcuda - CUDA driver API bridge: PE thunks -> host libcuda.so.1
 *
 * TensorRT-RTX (tensorrt_rtx_1_5.dll) imports nvcuda.dll directly and resolves
 * the rest of the driver API through cuGetProcAddress. Wine has no nvcuda
 * implementation, so both paths are served here:
 *
 *   PE side (nvcuda.c + generated nvcuda_stubs.c)
 *       one export per CUDA function; each marshals its arguments into a
 *       uint64_t array and forwards to the unix side through __wine_unix_call
 *
 *   unix side (nvcuda_unix.c)
 *       dlopen("libcuda.so.1"), dlsym(name), call with the marshalled args
 *
 * Why thunks and not raw host pointers: a Linux function pointer cannot be
 * called from PE code (Win64 ABI uses rcx/rdx/r8/r9 plus shadow space, SysV
 * uses rdi/rsi/rdx/rcx/r8/r9), so cuGetProcAddress must hand out PE entry
 * points, never host addresses.
 */
#ifndef NVCUDA_H
#define NVCUDA_H

#include <stdint.h>

/* CUDA driver API result codes used by the bridge itself */
#define NVCUDA_SUCCESS 0
#define NVCUDA_ERROR_INVALID_VALUE 1
#define NVCUDA_ERROR_NOT_FOUND 500
#define NVCUDA_ERROR_NOT_SUPPORTED 801
#define NVCUDA_ERROR_INVALID_DEVICE 101

/* maximum argument count across the whole bridged surface (cuda.h max is 11) */
#define NVCUDA_MAX_ARGS 16

/* Forwarded export tables: the host driver serves several UUID-keyed vtables
 * that the app (TensorRT's NVRTC cache among them) fetches through
 * cuGetExportTable. Their entries are SysV function pointers, which PE code
 * cannot call, so the host table image is copied into PE memory with every
 * code pointer replaced by a PE thunk bound to (route, slot). Each thunk
 * forwards the call back through NVCUDA_UNIX_EXPORT_CALL. */
#define NVCUDA_FWD_SLOTS 32      /* slots bridged per table (0x100 bytes) */
#define NVCUDA_FWD_ROUTES 8      /* distinct tables bridgeable at once */

struct nvcuda_export_params
{
    unsigned char uuid[16];
    uint32_t    error;              /* out: 0 ok, 1 library, 2 symbol, 3 not served,
                                     *      4 no route, 5 null slot */
    uint32_t    index;              /* in: slot being called */
    uint32_t    nargs;              /* in: live args[] entries */
    uint32_t    slots;              /* in: slot_fn[] entries (= image words) */
    uint64_t    route;              /* in: bridge table id */
    uint64_t    image;              /* in: PE address of the table image to fill */
    uint64_t    image_size;         /* in: bytes to copy from the host table */
    uint64_t    table;              /* out: host table address (diagnostics) */
    uint64_t    slot_fn[NVCUDA_FWD_SLOTS]; /* in: PE thunk per slot */
    uint64_t    args[NVCUDA_MAX_ARGS];
    uint64_t    result;             /* out: forwarded call result */
};

enum nvcuda_unix_func
{
    NVCUDA_UNIX_INVOKE = 0,
    /* A float argument cannot ride an integer slot: on Win64 it arrives in an
     * XMM register and on SysV in xmm0, so the one driver entry point that
     * takes a float by value (cuParamSetf) gets its own marshalling path. */
    NVCUDA_UNIX_INVOKE_F32,
    /* Reports a call that the PE side answers by itself (cuGetProcAddress,
     * cuGetExportTable). Without it those exports stay invisible to
     * NVCUDA_TRACE, because they never reach the host driver. */
    NVCUDA_UNIX_TRACE,
    /* Copies a host export table into a PE buffer, swapping code pointers for
     * the PE thunks supplied by the caller. */
    NVCUDA_UNIX_EXPORT_LOOKUP,
    /* Calls one slot of a previously copied host table. */
    NVCUDA_UNIX_EXPORT_CALL,
    NVCUDA_UNIX_COUNT
};

struct nvcuda_invoke_params
{
    const char *name;             /* driver API symbol to call, e.g. "cuMemAlloc_v2" */
    uint32_t    nargs;            /* how many entries of args[] are live */
    uint32_t    error;            /* out: 0 ok, 1 library missing, 2 symbol missing */
    uint64_t    args[NVCUDA_MAX_ARGS];
    uint32_t    f32_index;        /* argument index carried in f32, or ~0u */
    float       f32;              /* by-value float argument, if f32_index is set */
    uint64_t    result;           /* out: raw return value (CUresult unless documented) */
};

#endif /* NVCUDA_H */
