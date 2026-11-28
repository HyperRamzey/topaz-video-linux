/*
 * cudart unix side: forward CUDA runtime calls to the host libcudart.so.
 *
 * Every generated entry point takes only scalars, pointers or handle typedefs,
 * so it can be called with the marshalled uint64_t slots. The launch functions
 * arrive through their own call because dim3 has to be rebuilt here.
 */
/* makedep compiles a source carrying this pragma for Unix, not Windows: this
 * file dlopens the host runtime and must never go through the PE compiler. */
#pragma makedep unix

// pi-lens-ignore: unused-includes
#include "config.h"

#include <dlfcn.h>
#include <stdint.h>
#include <string.h>

#include "ntstatus.h"
#include "wine/unixlib.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>

#include "cudart.h"

/* SONAMEs to try, in order. The versioned runtime first, then the dev symlink;
 * libcudart is not always in the ld.so cache (it lives in the CUDA toolkit
 * directory), so the explicit toolkit path is tried as well. */
static const char *const cudart_sonames[] =
{
    /* ABI-matched runtime first: the generated stubs were produced from the
     * CUDA 12.8 headers, and 13.x changed cudaDeviceProp, so libcudart.so.13
     * must never be reached through these thunks. */
    "libcudart.so.12",
    "/usr/lib/libcudart.so.12",
    "/opt/cuda/lib64/libcudart.so.12",
};

/* Where fetch_sdk12.sh puts the pinned runtime; dlopen does not expand $HOME. */
#define LOCAL_CUDART_12 "/.local/lib/topaz/libcudart.so.12"

static void *cudart_library;

static void *load_cudart_library(void)
{
    unsigned int i;
    void *handle;

    char local[PATH_MAX];
    const char *home = getenv( "HOME" );

    if (cudart_library) return cudart_library;

    if (home)
    {
        snprintf( local, sizeof(local), "%s%s", home, LOCAL_CUDART_12 );
        handle = dlopen( local, RTLD_NOW | RTLD_GLOBAL );
        if (handle)
        {
            cudart_library = handle;
            return cudart_library;
        }
    }

    for (i = 0; i < sizeof(cudart_sonames) / sizeof(cudart_sonames[0]); i++)
    {
        handle = dlopen( cudart_sonames[i], RTLD_NOW | RTLD_GLOBAL );
        if (handle)
        {
            cudart_library = handle;
            return cudart_library;
        }
    }
    return NULL;
}

static NTSTATUS unix_cudart_invoke( void *args )
{
    struct cudart_invoke_params *params = args;
    uint64_t *a = params->args;
    void *entry;

    params->result = 0;
    params->error  = 0;

    if (!load_cudart_library())
    {
        params->error = 1;  /* libcudart.so not present on the host */
        return STATUS_SUCCESS;
    }

    entry = dlsym( cudart_library, params->name );
    if (!entry)
    {
        params->error = 2;  /* host runtime does not export this symbol */
        return STATUS_SUCCESS;
    }

    switch (params->nargs)
    {
    case 0:  params->result = ((uint64_t (*)(void))entry)(); break;
    case 1:  params->result = ((uint64_t (*)(uint64_t))entry)( a[0] ); break;
    case 2:  params->result = ((uint64_t (*)(uint64_t, uint64_t))entry)( a[0], a[1] ); break;
    case 3:  params->result = ((uint64_t (*)(uint64_t, uint64_t, uint64_t))entry)( a[0], a[1], a[2] ); break;
    case 4:  params->result = ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))entry)(
                                  a[0], a[1], a[2], a[3] ); break;
    case 5:  params->result = ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))entry)(
                                  a[0], a[1], a[2], a[3], a[4] ); break;
    case 6:  params->result = ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t))entry)(
                                  a[0], a[1], a[2], a[3], a[4], a[5] ); break;
    case 7:  params->result = ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t))entry)(
                                  a[0], a[1], a[2], a[3], a[4], a[5], a[6] ); break;
    case 8:  params->result = ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t))entry)(
                                  a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7] ); break;
    default:
        params->error = 3;  /* wider than the generated surface */
        break;
    }

    /* NVCUDART_TRACE=1: one line per runtime call. Without this the only signal
     * a consumer leaves behind is an error code, which is how a struct-layout
     * mismatch and a genuine driver error look identical from the outside. */
    if (getenv( "NVCUDART_TRACE" ))
        fprintf( stderr, "cudart: %s nargs=%u result=%llu error=%u\n", params->name,
                 (unsigned)params->nargs, (unsigned long long)params->result,
                 (unsigned)params->error );

    return STATUS_SUCCESS;
}

/* dim3 is rebuilt here: on Win64 it arrived by reference and was unpacked into
 * three scalars, and the host runtime expects the Linux 12-byte struct. */
struct cudart_dim3
{
    unsigned int x, y, z;
};

static NTSTATUS unix_cudart_launch( void *args )
{
    struct cudart_launch_params *params = args;
    struct cudart_dim3 grid, block;
    void *entry;

    params->result = 0;
    params->error  = 0;

    if (!load_cudart_library())
    {
        params->error = 1;
        return STATUS_SUCCESS;
    }

    entry = dlsym( cudart_library, params->name );
    if (!entry)
    {
        params->error = 2;
        return STATUS_SUCCESS;
    }

    grid.x  = params->grid[0];
    grid.y  = params->grid[1];
    grid.z  = params->grid[2];
    block.x = params->block[0];
    block.y = params->block[1];
    block.z = params->block[2];

    params->result = ((uint64_t (*)(uint64_t, struct cudart_dim3, struct cudart_dim3,
                                    uint64_t, uint64_t, uint64_t))entry)(
                         params->func, grid, block, params->kernel_args,
                         params->shared_mem, params->stream );
    return STATUS_SUCCESS;
}

/* The two table names below are mandated by the wine unixlib ABI: they are
 * declared as exported symbols in include/wine/unixlib.h and looked up by the
 * loader, so the reserved-namespace spelling is required, not a defect. */
const unixlib_entry_t __wine_unix_call_funcs[] = // NOLINT
{
    unix_cudart_invoke,
    unix_cudart_launch,
};

#ifdef _WIN64 // NOLINT
/* 32-bit callers in a wow64 build go through the same table */
const unixlib_entry_t __wine_unix_call_wow64_funcs[] = // NOLINT
{
    unix_cudart_invoke,
    unix_cudart_launch,
};
#endif
