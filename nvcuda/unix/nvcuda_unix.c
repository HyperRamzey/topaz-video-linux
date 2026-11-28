/*
 * nvcuda unix side: forward CUDA driver API calls to the host driver.
 *
 * Every CUDA driver entry point takes only integer and pointer arguments (no
 * structs by value, no floating point), so an entry point can be called
 * correctly by loading its arguments from a uint64_t array. The switch on the
 * argument count below covers the whole bridged surface (max 11 args in
 * cuda.h).
 */
/* makedep compiles a source carrying this pragma for Unix, not Windows: the
 * file talks to the host driver through dlopen and must never go through the
 * PE cross compiler. */
#pragma makedep unix

// pi-lens-ignore: unused-includes
#include "config.h"

#include <dlfcn.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>

#include "ntstatus.h"
#include "wine/unixlib.h"

#include "nvcuda.h"

/* SONAMEs to try, in order: the versioned driver library, then the dev symlink */
static const char *const cuda_sonames[] = { "libcuda.so.1", "libcuda.so" };

static void *cuda_library;

/* Opt-in call tracing: NVCUDA_TRACE=1 makes every bridged entry point log its
 * name, argument count, host result and bridge error to stderr, which is how a
 * caller such as cudart can be followed without a debugger (ptrace is
 * restricted here). Off by default so a normal run stays silent. */
static int trace_wanted(void)
{
    static int cached = -1;

    if (cached < 0)
    {
        const char *value = getenv( "NVCUDA_TRACE" );
        cached = (value && value[0] && value[0] != '0') ? 1 : 0;
    }
    return cached;
}

static void trace_call( const struct nvcuda_invoke_params *params )
{
    if (!trace_wanted()) return;
    fprintf( stderr, "nvcuda[%ld]: %s nargs=%u a0=%#llx a1=%#llx a2=%#llx a3=%#llx"
             " result=%lld error=%u\n", (long)syscall( SYS_gettid ), params->name, params->nargs,
             (unsigned long long)params->args[0], (unsigned long long)params->args[1],
             (unsigned long long)params->args[2], (unsigned long long)params->args[3],
             (long long)params->result, params->error );
    fflush( stderr );
}

static void *load_cuda_library(void)
{
    unsigned int i;
    void *handle;

    if (cuda_library) return cuda_library;

    for (i = 0; i < sizeof(cuda_sonames) / sizeof(cuda_sonames[0]); i++)
    {
        handle = dlopen( cuda_sonames[i], RTLD_NOW | RTLD_GLOBAL );
        if (handle)
        {
            cuda_library = handle;
            return cuda_library;
        }
    }
    return NULL;
}

/* Call an arbitrary host entry point with up to NVCUDA_MAX_ARGS integer or
 * pointer arguments. Used both for the named driver entry points and for the
 * slots of a forwarded export table. */
static uint64_t invoke_host( void *entry, const uint64_t *a, uint32_t nargs )
{
    switch (nargs)
    {
    case 0:  return ((uint64_t (*)(void))entry)();
    case 1:  return ((uint64_t (*)(uint64_t))entry)( a[0] );
    case 2:  return ((uint64_t (*)(uint64_t, uint64_t))entry)( a[0], a[1] );
    case 3:  return ((uint64_t (*)(uint64_t, uint64_t, uint64_t))entry)( a[0], a[1], a[2] );
    case 4:  return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t))entry)(
                          a[0], a[1], a[2], a[3] );
    case 5:  return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))entry)(
                          a[0], a[1], a[2], a[3], a[4] );
    case 6:  return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t))entry)(
                          a[0], a[1], a[2], a[3], a[4], a[5] );
    case 7:  return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t))entry)(
                          a[0], a[1], a[2], a[3], a[4], a[5], a[6] );
    case 8:  return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t))entry)(
                          a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7] );
    case 9:  return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t))entry)(
                          a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8] );
    case 10: return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t, uint64_t))entry)(
                          a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9] );
    case 11: return ((uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t, uint64_t, uint64_t, uint64_t, uint64_t,
                                   uint64_t))entry)(
                          a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10] );
    default:
        /* not reachable: the generator rejects any prototype wider than this */
        return 0;
    }
}

static NTSTATUS nvcuda_invoke( void *args )
{
    struct nvcuda_invoke_params *params = args;
    void *entry;

    params->result = 0;
    params->error  = 0;

    if (!load_cuda_library())
    {
        params->error = 1;  /* libcuda.so.1 not present on the host */
        trace_call( params );
        return STATUS_SUCCESS;
    }

    entry = dlsym( cuda_library, params->name );
    if (!entry)
    {
        params->error = 2;  /* host driver does not export this symbol */
        trace_call( params );
        return STATUS_SUCCESS;
    }

    if (params->nargs > NVCUDA_MAX_ARGS)
        params->error = 3;
    else
        params->result = invoke_host( entry, params->args, params->nargs );

    trace_call( params );
    return STATUS_SUCCESS;
}

/* The one by-value float entry point (cuParamSetf) gets a separate Unix call:
 * a float travels in an XMM register on Win64 and in xmm0 under SysV, so it
 * cannot ride the uint64_t argument slots. */
static NTSTATUS nvcuda_invoke_f32( void *args )
{
    struct nvcuda_invoke_params *params = args;
    void *entry;

    params->result = 0;
    params->error  = 0;

    if (!load_cuda_library())
    {
        params->error = 1;
        trace_call( params );
        return STATUS_SUCCESS;
    }

    entry = dlsym( cuda_library, params->name );
    if (!entry)
    {
        params->error = 2;
        trace_call( params );
        return STATUS_SUCCESS;
    }

    /* the bridged by-value float prototypes put the float last:
     *   cuParamSetf( CUfunction hfunc, int offset, float value )
     *   cuTexRefSetMipmapLevelBias( CUtexref hTexRef, float bias ) */
    if (params->nargs == 2)
        params->result = ((uint64_t (*)(uint64_t, float))entry)( params->args[0], params->f32 );
    else if (params->nargs == 3)
        params->result = ((uint64_t (*)(uint64_t, uint64_t, float))entry)(
                             params->args[0], params->args[1], params->f32 );
    else
        params->error = 3;  /* no bridged prototype has a float elsewhere */
    trace_call( params );
    return STATUS_SUCCESS;
}

/* PE-side-only exports announce themselves through this Unix call so that
 * NVCUDA_TRACE shows them in order with the forwarded calls. */
static NTSTATUS nvcuda_trace( void *args )
{
    struct nvcuda_invoke_params *params = args;

    params->result = 0;
    params->error  = 0;
    trace_call( params );
    return STATUS_SUCCESS;
}

/* ---- forwarded export tables ------------------------------------------ */

/* Host tables remembered per route: NVCUDA_UNIX_EXPORT_LOOKUP fills one, and
 * the slot thunks of that route call back through NVCUDA_UNIX_EXPORT_CALL. */
static const void *export_host_table[NVCUDA_FWD_ROUTES];

struct exec_range
{
    uintptr_t entry;  /* in: an address inside the object to describe */
    uintptr_t lo;     /* out: bounds of that object's executable segments */
    uintptr_t hi;
};

static int exec_range_cb( struct dl_phdr_info *info, size_t size, void *data )
{
    struct exec_range *range = data;
    uintptr_t base = info->dlpi_addr;
    unsigned int i;

    (void)size;
    for (i = 0; i < info->dlpi_phnum; i++)
    {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        uintptr_t start;

        if (ph->p_type != PT_LOAD) continue;
        start = base + ph->p_vaddr;
        if (range->entry < start || range->entry >= start + ph->p_memsz) continue;

        range->lo = ~(uintptr_t)0;
        range->hi = 0;
        for (i = 0; i < info->dlpi_phnum; i++)
        {
            ph = &info->dlpi_phdr[i];
            if (ph->p_type != PT_LOAD || !(ph->p_flags & PF_X)) continue;
            start = base + ph->p_vaddr;
            if (start < range->lo) range->lo = start;
            if (start + ph->p_memsz > range->hi) range->hi = start + ph->p_memsz;
        }
        return 1;
    }
    return 0;
}

/* Copy a UUID-keyed host export table into the caller's PE buffer and replace
 * every entry that points into the driver's code with the PE thunk the caller
 * supplied for that slot. Non-code values are copied through unchanged: PE and
 * unix code share one address space, so a data pointer stays valid. */
static NTSTATUS nvcuda_export_lookup( void *args )
{
    struct nvcuda_export_params *params = args;
    struct exec_range range;
    void *entry;
    const void *table = NULL;
    uint64_t size;
    unsigned int i;

    params->table = 0;
    params->error = 1;

    if (!load_cuda_library()) return STATUS_SUCCESS;
    entry = dlsym( cuda_library, "cuGetExportTable" );
    if (!entry)
    {
        params->error = 2;
        return STATUS_SUCCESS;
    }

    if (((int (*)(const void **, const void *))entry)( &table, params->uuid ) || !table)
    {
        params->error = 3;
        return STATUS_SUCCESS;
    }

    range.entry = (uintptr_t)entry;
    range.lo = 0;
    range.hi = 0;
    dl_iterate_phdr( exec_range_cb, &range );

    size = params->image_size;
    if (size > NVCUDA_FWD_SLOTS * sizeof(uint64_t)) size = NVCUDA_FWD_SLOTS * sizeof(uint64_t);
    memcpy( (void *)(uintptr_t)params->image, table, size );

    for (i = 0; i < params->slots && (uint64_t)(i + 1) * sizeof(uint64_t) <= size; i++)
    {
        uint64_t *slot = (uint64_t *)(uintptr_t)params->image + i;

        if (*slot >= range.lo && *slot < range.hi) *slot = params->slot_fn[i];
    }

    if (params->route < NVCUDA_FWD_ROUTES) export_host_table[params->route] = table;
    params->table = (uint64_t)(uintptr_t)table;
    params->error = 0;
    return STATUS_SUCCESS;
}

/* Call one slot of a host table copied by NVCUDA_UNIX_EXPORT_LOOKUP. */
static NTSTATUS nvcuda_export_call( void *args )
{
    struct nvcuda_export_params *params = args;
    const void *table;
    void *entry;

    params->result = 0;
    params->error = 4;

    if (!load_cuda_library()) return STATUS_SUCCESS;
    if (params->route >= NVCUDA_FWD_ROUTES || params->index >= NVCUDA_FWD_SLOTS) return STATUS_SUCCESS;

    table = export_host_table[params->route];
    if (!table) return STATUS_SUCCESS;

    entry = ((void **)(uintptr_t)table)[params->index];
    if (!entry)
    {
        params->error = 5;
        return STATUS_SUCCESS;
    }

    params->error = 0;
    params->result = invoke_host( entry, params->args, params->nargs );
    return STATUS_SUCCESS;
}

/* The two table names below are mandated by the wine unixlib ABI: they are
 * declared as exported symbols in include/wine/unixlib.h and looked up by the
 * loader, so the reserved-namespace spelling is required, not a defect. */
const unixlib_entry_t __wine_unix_call_funcs[] = // NOLINT
{
    nvcuda_invoke,
    nvcuda_invoke_f32,
    nvcuda_trace,
    nvcuda_export_lookup,
    nvcuda_export_call,
};

#ifdef _WIN64 // NOLINT
/* 32-bit callers in a wow64 build go through the same table */
const unixlib_entry_t __wine_unix_call_wow64_funcs[] = // NOLINT
{
    nvcuda_invoke,
    nvcuda_invoke_f32,
    nvcuda_trace,
    nvcuda_export_lookup,
    nvcuda_export_call,
};
#endif
