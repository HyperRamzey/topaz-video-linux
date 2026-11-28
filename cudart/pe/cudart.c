/*
 * cudart PE side: the bridge's own PE-callable entry points.
 *
 * The generated cudart_stubs.c provides one export per CUDA runtime function;
 * each marshals its arguments into uint64_t slots and lands in cudart_invoke()
 * below, which forwards to the unix side (unix/cudart_unix.c). The launch
 * functions are hand-written because dim3 does not travel the same way on the
 * two ABIs - see cudart_launch().
 */
#include <stdint.h>
#include <string.h>

#include "windows.h"
#include "cudart_abi.h"

#include "cudart.h"

#include "wine/unixlib.h"

uint64_t cudart_invoke( const char *name, const uint64_t *args, uint32_t nargs )
{
    struct cudart_invoke_params params;
    uint32_t i;

    if (nargs > NVCUDART_MAX_ARGS) return NVCUDART_ERROR_INVALID_VALUE;

    memset( &params, 0, sizeof(params) );
    params.name  = name;
    params.nargs = nargs;

    for (i = 0; i < NVCUDART_MAX_ARGS; i++)
        params.args[i] = (i < nargs) ? args[i] : 0;

    if (__wine_init_unix_call()) return NVCUDART_ERROR_NOT_FOUND;
    if (WINE_UNIX_CALL( CUDART_UNIX_INVOKE, &params )) return NVCUDART_ERROR_NOT_FOUND;
    if (params.error) return NVCUDART_ERROR_NOT_FOUND;

    return params.result;
}

/* dim3 is three unsigned ints. On Win64 a 12-byte struct argument is passed by
 * reference (the caller supplies the address of its copy), while SysV splits it
 * into two registers. Declaring the parameter as a pointer therefore matches
 * what MSVC-compiled callers push, and the three components are rebuilt on the
 * Unix side before the host call. */
typedef struct
{
    unsigned int x, y, z;
} cudart_dim3;

static cudaError_t cudart_launch( const char *name, const void *func,
                                  const cudart_dim3 *grid, const cudart_dim3 *block,
                                  void **args, size_t shared_mem, cudaStream_t stream )
{
    struct cudart_launch_params params;

    memset( &params, 0, sizeof(params) );
    params.name       = name;
    params.func       = (uint64_t)(uintptr_t)func;
    params.grid[0]    = grid ? grid->x : 0;
    params.grid[1]    = grid ? grid->y : 0;
    params.grid[2]    = grid ? grid->z : 0;
    params.block[0]   = block ? block->x : 0;
    params.block[1]   = block ? block->y : 0;
    params.block[2]   = block ? block->z : 0;
    params.kernel_args = (uint64_t)(uintptr_t)args;
    params.shared_mem  = (uint64_t)shared_mem;
    params.stream      = (uint64_t)(uintptr_t)stream;

    if (__wine_init_unix_call()) return NVCUDART_ERROR_NOT_FOUND;
    if (WINE_UNIX_CALL( CUDART_UNIX_LAUNCH, &params )) return NVCUDART_ERROR_NOT_FOUND;
    if (params.error) return NVCUDART_ERROR_NOT_FOUND;

    return (cudaError_t)params.result;
}

cudaError_t CUDARTAPI cudaLaunchKernel( const void *func, const cudart_dim3 *grid,
                                        const cudart_dim3 *block, void **args,
                                        size_t shared_mem, cudaStream_t stream )
{
    return cudart_launch( "cudaLaunchKernel", func, grid, block, args, shared_mem, stream );
}

cudaError_t CUDARTAPI cudaLaunchCooperativeKernel( const void *func, const cudart_dim3 *grid,
                                                   const cudart_dim3 *block, void **args,
                                                   size_t shared_mem, cudaStream_t stream )
{
    return cudart_launch( "cudaLaunchCooperativeKernel", func, grid, block, args,
                          shared_mem, stream );
}
