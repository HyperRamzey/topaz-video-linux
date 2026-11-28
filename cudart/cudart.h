/*
 * cudart - CUDA runtime bridge: PE thunks -> host libcudart.so
 *
 * NVIDIA's Windows cudart64_12.dll reaches the driver through cuGetExportTable,
 * an undocumented table of driver-internal pointers that wine cannot serve, so
 * it never reaches a device under wine. This module replaces it: the same
 * entry points, forwarded to the host runtime.
 *
 * The launch functions take dim3 by value. Win64 passes a 12-byte struct by
 * reference while SysV splits it across two registers, so those do not ride the
 * generic slot marshalling: they unpack the three components on the PE side and
 * are rebuilt on the Unix side (CUDART_UNIX_LAUNCH).
 */
#ifndef CUDART_H
#define CUDART_H

#include <stdint.h>

#define NVCUDART_SUCCESS 0
#define NVCUDART_ERROR_INVALID_VALUE 1
#define NVCUDART_ERROR_NOT_FOUND 500

#define NVCUDART_MAX_ARGS 16

enum cudart_unix_func
{
    CUDART_UNIX_INVOKE = 0,
    /* cudaLaunchKernel / cudaLaunchCooperativeKernel: dim3 components arrive
     * as scalars so no struct crosses the ABI boundary. */
    CUDART_UNIX_LAUNCH,
    CUDART_UNIX_COUNT
};

struct cudart_invoke_params
{
    const char *name;
    uint32_t    nargs;
    uint32_t    error;                 /* out: 0 ok, 1 library missing, 2 symbol missing */
    uint64_t    args[NVCUDART_MAX_ARGS];
    uint64_t    result;
};

/* implemented in pe/cudart.c; the generated stubs marshal into this */
uint64_t cudart_invoke( const char *name, const uint64_t *args, uint32_t nargs );

struct cudart_launch_params
{
    const char *name;                  /* cudaLaunchKernel or ...CooperativeKernel */
    uint64_t    func;
    uint32_t    grid[3];
    uint32_t    block[3];
    uint64_t    kernel_args;
    uint64_t    shared_mem;
    uint64_t    stream;
    uint32_t    error;
    uint64_t    result;
};

#endif /* CUDART_H */
