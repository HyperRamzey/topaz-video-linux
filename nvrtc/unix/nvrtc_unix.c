/*
 * nvrtc unix side: forward calls to the host CUDA runtime-compilation library.
 *
 * Every NVRTC entry point takes only integer and pointer arguments, so the
 * argument-slot switch below covers the whole surface (max 9 arguments in
 * nvrtc.h). The host soname is versioned; the unversioned name is the fallback
 * for a system where the dev symlink is what exists.
 */
#pragma makedep unix

#include "config.h"

#include <dlfcn.h>
#include <stdint.h>

#include "ntstatus.h"
#include "wine/unixlib.h"

#include "nvrtc_bridge.h"

/* Candidates in order: the soname as the driver's ld.so cache would have it,
 * then the CUDA toolkit location, because libnvrtc lives in the toolkit's lib
 * dir (/opt/cuda/lib here) which is not on the default search path. */
static const char *const nvrtc_sonames[] =
{
    "libnvrtc.so.13",
    "libnvrtc.so",
    "/opt/cuda/lib/libnvrtc.so.13",
    "/usr/local/cuda/lib64/libnvrtc.so.13",
};

static void *nvrtc_library;

static void *load_nvrtc_library(void)
{
    unsigned int i;
    void *handle;

    if (nvrtc_library) return nvrtc_library;

    for (i = 0; i < sizeof(nvrtc_sonames) / sizeof(nvrtc_sonames[0]); i++)
    {
        handle = dlopen( nvrtc_sonames[i], RTLD_NOW | RTLD_GLOBAL );
        if (handle)
        {
            nvrtc_library = handle;
            return nvrtc_library;
        }
    }
    return NULL;
}

static NTSTATUS nvrtc_bridge_invoke( void *args )
{
    struct nvrtc_bridge_params *params = args;
    uint64_t *a = params->args;
    void *entry;

    params->result = 0;
    params->error  = 0;

    if (!load_nvrtc_library())
    {
        params->error = 1;  /* libnvrtc not present on the host */
        return STATUS_SUCCESS;
    }

    entry = dlsym( nvrtc_library, params->name );
    if (!entry)
    {
        params->error = 2;  /* host library does not export this symbol */
        return STATUS_SUCCESS;
    }

    switch (params->nargs)
    {
    case 0:  params->result = ((uint64_t (*)(void))entry)(); break;
    case 1:  params->result = ((uint64_t (*)(uint64_t))entry)( a[0] ); break;
    case 2:  params->result = ((uint64_t (*)(uint64_t, uint64_t))entry)( a[0], a[1] ); break;
    case 3:  params->result = ((uint64_t (*)(uint64_t, uint64_t, uint64_t))entry)(
                                  a[0], a[1], a[2] ); break;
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
    case 9:  params->result = ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                            uint64_t, uint64_t, uint64_t, uint64_t))entry)(
                                  a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8] ); break;
    default:
        /* not reachable: the generator rejects any prototype wider than this */
        params->error = 3;
        break;
    }

    return STATUS_SUCCESS;
}

const unixlib_entry_t __wine_unix_call_funcs[] = // NOLINT
{
    nvrtc_bridge_invoke,
};

#ifdef _WIN64 // NOLINT
const unixlib_entry_t __wine_unix_call_wow64_funcs[] = // NOLINT
{
    nvrtc_bridge_invoke,
};
#endif
