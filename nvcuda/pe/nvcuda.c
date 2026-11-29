/*
 * nvcuda PE side: export table plumbing for the CUDA driver API bridge.
 *
 * The generated nvcuda_stubs.c provides one export per CUDA entry point; each
 * one calls nvcuda_invoke() below, which forwards the marshalled arguments to
 * the unix side (unix/nvcuda_unix.c) that dlopens the host libcuda.so.1.
 *
 * cuGetProcAddress is hand-written because TensorRT-RTX resolves the rest of
 * the driver API through it, and the pointers it returns are *called by PE
 * code*: the Win64 calling convention (rcx/rdx/r8/r9 plus 32-byte shadow
 * space) is not the SysV one (rdi/rsi/rdx/rcx/r8/r9), so a host function
 * address can never be handed out. We return our own PE thunks instead.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "windows.h"
#include <dxgi.h>
#include "nvcuda_cuda_abi.h"

#include "nvcuda.h"

#include "wine/unixlib.h"

/* cuda.h aliases these to versioned spellings; we define the exported names. */
#undef cuGetProcAddress
#undef cuGetExportTable

/* cuda.h: typedef struct CUuuid_st { char bytes[16]; } CUuuid;  The generated
 * ABI header only carries the by-value placeholder for CUuuid, so the layout
 * the export-table prototypes point at is spelled out here. */
struct CUuuid_st
{
    char bytes[16];
};

/* CUdriverProcAddressQueryResult values (cuda.h, CUDA 11.3+) */
#define NVCUDA_PROC_FOUND 0
#define NVCUDA_PROC_SYMBOL_NOT_FOUND 1

/* Opt-in compatibility mode: CUDA 12 runtimes resolve a host stub through
 * cuKernelGetFunction(stub) when their loaded-kernel map misses, and the host
 * driver rejects a PE stub with CUDA_ERROR_INVALID_HANDLE, which the runtime
 * treats as fatal. Reporting the CUDA 12 library/kernel entry points as absent
 * makes the runtime treat this as a pre-12 driver and use its classic
 * cuModuleLoadData / cuModuleGetFunction path, which the host driver serves.
 * Gated by NVCUDA_HIDE_CUDA12 so the default behaviour of the bridge is
 * unchanged until the mode is validated. */
static int hide_cuda12(void)
{
    static int cached = -1;

    if (cached < 0)
    {
        const char *value = getenv( "NVCUDA_HIDE_CUDA12" );
        cached = (value && value[0] && value[0] != '0') ? 1 : 0;
    }
    return cached;
}

static int cuda12_library_symbol( const char *symbol )
{
    static const char *const names[] =
    {
        "cuLibraryLoadData", "cuLibraryUnload", "cuLibraryGetModule",
        "cuLibraryGetKernel", "cuLibraryGetKernelCount",
        "cuLibraryEnumerateKernels", "cuLibraryGetGlobal",
        "cuLibraryGetManaged", "cuLibraryGetTexRef", "cuLibraryGetSurfRef",
        "cuLibraryGetUnifiedFunction",
    };
    unsigned int i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!strcmp( symbol, names[i] )) return 1;
    return 0;
}

static void caps_dump( const char *when );

uint64_t nvcuda_invoke( const char *name, const uint64_t *args, uint32_t nargs )
{
    struct nvcuda_invoke_params params;
    uint32_t i;

    if (nargs > NVCUDA_MAX_ARGS) return NVCUDA_ERROR_INVALID_VALUE;

    params.name  = name;
    params.nargs = nargs;
    params.error = 0;
    params.result = 0;
    for (i = 0; i < NVCUDA_MAX_ARGS; i++)
        params.args[i] = (i < nargs) ? args[i] : 0;

    if (__wine_init_unix_call()) return NVCUDA_ERROR_NOT_FOUND;
    if (WINE_UNIX_CALL( NVCUDA_UNIX_INVOKE, &params )) return NVCUDA_ERROR_NOT_FOUND;
    if (params.error) return NVCUDA_ERROR_NOT_FOUND;

    if (!strcmp( name, "cuKernelGetFunction" )) caps_dump( "kernel-get" );
    return params.result;
}

/* Announce a PE-side-only export to the Unix tracer (no host call is made). */
static void nvcuda_bridge_trace( const char *name )
{
    struct nvcuda_invoke_params params;

    memset( &params, 0, sizeof(params) );
    params.name = name;
    if (__wine_init_unix_call()) return;
    WINE_UNIX_CALL( NVCUDA_UNIX_TRACE, &params );
}

/* Diagnostic for handles the host driver rejects: resolve both the calling
 * code and a pointer argument to module + RVA, and show the first word behind
 * a readable pointer. Used by the cuKernelGetFunction stub while the CUkernel
 * origin is unknown; cheap enough to leave in place behind NVCUDA_TRACE. */
void nvcuda_trace_ptr( const char *what, const void *pc, const void *ptr )
{
    char label[320];
    char path[MAX_PATH];
    HMODULE module;
    const char *name;
    uintptr_t offset;

    snprintf( label, sizeof(label), "%s caller=", what );

    module = NULL;
    if (pc && GetModuleHandleExA( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  (const char *)pc, &module ) && module)
    {
        offset = (uintptr_t)pc - (uintptr_t)module;
        GetModuleFileNameA( module, path, sizeof(path) );
        name = strrchr( path, '\\' );
        snprintf( label + strlen(label), sizeof(label) - strlen(label), "%s+%#lx",
                  name ? name + 1 : path, (unsigned long)offset );
    }
    else
        snprintf( label + strlen(label), sizeof(label) - strlen(label), "%p(no module)", pc );

    snprintf( label + strlen(label), sizeof(label) - strlen(label), " ptr=%p", ptr );

    module = NULL;
    if (ptr && GetModuleHandleExA( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   (const char *)ptr, &module ) && module)
    {
        offset = (uintptr_t)ptr - (uintptr_t)module;
        GetModuleFileNameA( module, path, sizeof(path) );
        name = strrchr( path, '\\' );
        snprintf( label + strlen(label), sizeof(label) - strlen(label), " in %s+%#lx",
                  name ? name + 1 : path, (unsigned long)offset );
    }
    else
    {
        MEMORY_BASIC_INFORMATION info;

        if (ptr && !((uintptr_t)ptr & 7) &&
            VirtualQuery( ptr, &info, sizeof(info) ) == sizeof(info) &&
            info.State == MEM_COMMIT && !(info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
            (((uintptr_t)ptr & 0xfff) <= 0xff0))
            snprintf( label + strlen(label), sizeof(label) - strlen(label),
                      " (not a module) data=%016llx",
                      (unsigned long long)*(const uint64_t *)ptr );
        else
            snprintf( label + strlen(label), sizeof(label) - strlen(label),
                      " (not a module)" );
    }

    nvcuda_bridge_trace( label );
}

CUresult CUDAAPI cuGetProcAddress( const char *symbol, void **pfn, int cuda_version,
                                   cuuint64_t flags, int *symbol_status )
{
    HMODULE module;
    FARPROC proc;

    (void)cuda_version;
    (void)flags;

    if (!symbol || !pfn) return CUDA_ERROR_INVALID_VALUE;

    if (hide_cuda12() && cuda12_library_symbol( symbol ))
    {
        char label[128];
        snprintf( label, sizeof(label),
                  "cuGetProcAddress(%s) -> hidden (NVCUDA_HIDE_CUDA12)", symbol );
        nvcuda_bridge_trace( label );
        if (symbol_status) *symbol_status = NVCUDA_PROC_SYMBOL_NOT_FOUND;
        return CUDA_ERROR_NOT_FOUND;
    }

    module = GetModuleHandleW( L"nvcuda.dll" );
    if (!module) return CUDA_ERROR_NOT_FOUND;

    proc = GetProcAddress( module, symbol );
    if (!proc)
    {
        char label[96];
        snprintf( label, sizeof(label), "cuGetProcAddress(%s) -> NOT FOUND", symbol );
        nvcuda_bridge_trace( label );
        if (symbol_status) *symbol_status = NVCUDA_PROC_SYMBOL_NOT_FOUND;
        return CUDA_ERROR_NOT_FOUND;
    }
    {
        char label[96];
        snprintf( label, sizeof(label), "cuGetProcAddress(%s) -> %p", symbol, (void *)proc );
        nvcuda_bridge_trace( label );
    }

    *pfn = (void *)proc;
    if (symbol_status) *symbol_status = NVCUDA_PROC_FOUND;
    return CUDA_SUCCESS;
}

/* cuda.h #defines the plain name onto this one, and callers such as cudart
 * resolve it under this spelling by name. It must answer with our own PE
 * thunks for the same reason cuGetProcAddress does: a host address is SysV and
 * cannot be called from PE code. */
CUresult CUDAAPI cuGetProcAddress_v2( const char *symbol, void **pfn, int cuda_version,
                                      cuuint64_t flags,
                                      CUdriverProcAddressQueryResult *symbol_status )
{
    return cuGetProcAddress( symbol, pfn, cuda_version, flags, (int *)symbol_status );
}

/* The export table is a UUID-keyed array of driver-internal function pointers.
 * Callers such as cudart fetch it before they will talk to the driver at all,
 * and a refusal is fatal (they report CUDA_ERROR_NOT_SUPPORTED and stop).
 * Host pointers cannot be handed to PE code, so serve a table of our own PE
 * thunks instead. Each slot answers "not supported", which tells the caller to
 * fall back to the exported entry points we do implement. */
#define NVCUDA_EXPORT_SLOTS 256

/* The table is a dispatch vtable, not an array of independent functions: a
 * caller fetches one table and then calls entry 1 as (int index, void *params),
 * where index is the id of the runtime function it wants (aiengine uses 84 =
 * cudaD3D11GetDevice and 440 = cudaGetDeviceProperties_v2) and params is a
 * 120-byte request block holding the argument vector, result slots, a name and
 * an error callback.
 *
 * Logging the (index, params) pair is what tells the bridge which runtime
 * entry points actually have to be implemented on the PE side; a slot that
 * just returns success leaves the caller's result buffer untouched, which is
 * precisely why the D3D11<->CUDA device match fails and the app reports
 * "CUDA ID: -1". */
static void trace_caller( char *label, size_t len, void *pc, const char *what )
{
    HMODULE module = NULL;
    char path[MAX_PATH];
    const char *name = "?";
    uintptr_t offset = 0;

    if (pc && GetModuleHandleExA( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  (const char *)pc, &module ) && module)
    {
        offset = (uintptr_t)pc - (uintptr_t)module;
        if (GetModuleFileNameA( module, path, sizeof(path) ))
        {
            char *base = strrchr( path, '\\' );
            name = base ? base + 1 : path;
        }
    }
    snprintf( label, len, "%s %s+%#lx", what, name, (unsigned long)offset );
}

/* Which slot a call came through cannot be told from a shared stub, but the
 * caller can: log the return address (module+offset) so the call site can be
 * looked up in the disassembly, plus both arguments. */

/* A slot argument is often a NUL-terminated symbol name ("cuDevicePrimaryCtxRetain")
 * or a request struct. Copying it when it looks like printable ASCII turns an
 * opaque index into the exact thing the consumer asked for. */
static int readable_range( const void *ptr, size_t size )
{
    MEMORY_BASIC_INFORMATION info;
    const char *p = ptr, *end = p + size;

    while (p < end)
    {
        if (VirtualQuery( p, &info, sizeof(info) ) != sizeof(info)) return 0;
        if (info.State != MEM_COMMIT) return 0;
        if (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
        p = (const char *)info.BaseAddress + info.RegionSize;
    }
    return 1;
}

static void append_hexdump( const void *ptr, size_t len, char *out, size_t size )
{
    const unsigned char *b = ptr;
    size_t i, n;

    if (size < 8 || !ptr || !readable_range( ptr, len )) return;
    n = strlen( out );
    for (i = 0; i < len && n + 4 < size; i++)
        n += snprintf( out + n, size - n, "%02x", b[i] );
}

static void append_describe( const void *ptr, char *out, size_t size )
{
    char text[64];
    size_t i;

    if (size < 8 || !ptr) return;
    if (!readable_range( ptr, sizeof(text) )) return;

    for (i = 0; i + 1 < sizeof(text); i++)
    {
        char ch = ((const char *)ptr)[i];
        if (!ch) break;
        if (ch < 0x20 || ch > 0x7e) return;
        text[i] = ch;
    }
    if (i < 4) return;
    text[i] = 0;
    snprintf( out + strlen(out), size - strlen(out), " \"%s\"", text );
}

static CUresult CUDAAPI export_table_slot( uint64_t a, uint64_t b )
{
    char label[160];
    void *caller = __builtin_return_address( 0 );

    snprintf( label, sizeof(label), "export_call(a=%#lx b=%#lx) from ",
              (unsigned long)a, (unsigned long)b );
    trace_caller( label + strlen(label), sizeof(label) - strlen(label), caller, "" );
    append_describe( (const void *)a, label, sizeof(label) );
    append_describe( (const void *)b, label, sizeof(label) );
    if (!strchr( label, '"' ))
    {
        snprintf( label + strlen(label), sizeof(label) - strlen(label), " A=" );
        append_hexdump( (const void *)a, 16, label, sizeof(label) );
        snprintf( label + strlen(label), sizeof(label) - strlen(label), " B=" );
        append_hexdump( (const void *)b, 16, label, sizeof(label) );
    }
    nvcuda_bridge_trace( label );
    return CUDA_SUCCESS;
}

static void *export_table[NVCUDA_EXPORT_SLOTS];

/* c693336e-1121-df11-a8c3-68f355d89593 is the shim's callback/worker table.
 * Its entry 2 is called as (out, 0, shim_side_object) and must hand back a
 * worker block that pairs with the shim's own bookkeeping - every direct CUDA
 * call is preceded by a slot-2 call and followed by a flush (sub_1800B6260)
 * that walks the worker's pending lists at +64/+80 and +88/+104 under the
 * caller's lock. A static zeroed block is the empty worker: nothing pending,
 * the flush does nothing, the direct call proceeds. The generic stub answered
 * success without storing the pointer, so the shim flushed a null worker and
 * faulted reading its critical section at +0x88. */
#define NVCUDA_C693_WORKER_SIZE 0x1000

static uint8_t c693_worker[NVCUDA_C693_WORKER_SIZE];
static void *c693_table[NVCUDA_EXPORT_SLOTS];

/* The worker carries its own lock at +136, used by the flush. A zero-filled
 * CRITICAL_SECTION is not a valid one under Wine - LockCount must start at -1 -
 * so it is initialized explicitly, once. */
static LONG c693_worker_lock_ready;

static CUresult CUDAAPI c693_get_worker( uint64_t *out, uint64_t unused, uint64_t obj )
{
    char label[128];

    (void)unused;
    (void)obj;
    if (out) *out = (uint64_t)(uintptr_t)c693_worker;
    snprintf( label, sizeof(label), "c693_get_worker(out=%p) -> %p",
              (void *)out, (void *)c693_worker );
    nvcuda_bridge_trace( label );
    return CUDA_SUCCESS;
}

static void c693_init( void )
{
    unsigned i;

    /* exactly once, whichever thread asks for the table first */
    if (InterlockedCompareExchange( &c693_worker_lock_ready, 1, 0 ) == 0)
        InitializeCriticalSection( (LPCRITICAL_SECTION)(c693_worker + 136) );

    for (i = 0; i < NVCUDA_EXPORT_SLOTS; i++)
        c693_table[i] = (void *)export_table_slot;
    c693_table[2] = (void *)c693_get_worker;   /* +0x10 */
}

/* Two UUID-keyed interface tables share one layout but not one meaning.
 *
 * 6bd5fb6c-5bf4-e74a-8987-d93912fd9df9 is cudart's own interface (the same one
 * ZLUDA calls CUDART_INTERFACE): slot 0 is the table size, 1/6/8 load a
 * CUmodule from a fatbin wrapper, 2 returns the primary context, 4 retains the
 * primary context, 7 and 12 are runtime helpers. Answering those slots with a
 * fake success hands cudart a bogus CUmodule: it then caches nothing, and the
 * first <<<>>> launch resolves the host stub through cuKernelGetFunction,
 * which the host driver rejects with 400. Every slot therefore reports
 * CUDA_ERROR_NOT_SUPPORTED, which sends cudart down its classic
 * cuModuleLoadData/cuModuleGetFunction path - the one the host driver does
 * serve.
 *
 * a094798c-2e74-2e74-93f2-0800200c0a66 is the table aiengine's statically
 * linked runtime checks before it will use CUDA at all. It reads it as:
 *
 *   cmp qword ptr [rax], 30h          ; table[0]  = interface version
 *   call qword ptr [rax+10h]          ; +0x10     = buffer query, size >= 487
 *   call qword ptr [rax+30h]          ; +0x30     = second buffer query (>= 14)
 *
 * so slots 2 and 6 there answer with a buffer pointer and a size. Returning
 * zero from those (what a plain stub does) makes the runtime report
 * CUDA_ERROR_INSUFFICIENT_DRIVER (35) and the app falls back to DirectML, which
 * is exactly the "CUDA ID: -1 / ComputeLevel: 0" it logs. */
#define NVCUDA_CTM_VERSION 12080u
#define NVCUDA_CTM_WORDS 64

static uint64_t ctm_table[NVCUDA_CTM_WORDS];     /* a094798c: aiengine checks */
static uint64_t cudart_table[NVCUDA_CTM_WORDS];  /* 6bd5fb6c: cudart interface */
/* What *table was set to the last time 6bd5fb6c was served - either the host
 * driver's own table image or cudart_table. The attestation HMAC hashes this
 * pointer, so it must track whichever table the shim actually received. */
static const void *cudart_table_served;

static int writable_u64( const void *p )
{
    MEMORY_BASIC_INFORMATION info;
    DWORD prot;

    if (!p || ((uintptr_t)p & 7)) return 0;
    if (VirtualQuery( p, &info, sizeof(info) ) != sizeof(info)) return 0;
    if (info.State != MEM_COMMIT) return 0;
    prot = info.Protect & 0xff;
    return prot == PAGE_READWRITE || prot == PAGE_WRITECOPY ||
           prot == PAGE_EXECUTE_READWRITE || prot == PAGE_EXECUTE_WRITECOPY;
}

/* Slots +0x10 and +0x30 are called as (out_ptr, out_version): the first
 * argument receives a pointer to a block the shim keeps, the second a version
 * number. The shim dereferences that block per CUDA entry point to decide
 * between the queued-callback path and the direct one:
 *
 *   mov rcx, [shim+0A8h]     ; the block from slot +0x10
 *   mov edx, [rcx+150h]      ; per-function flag
 *   test edx, edx
 *   jz   direct_call
 *
 * A zero-filled block therefore routes every call through the direct path,
 * which is the one this bridge serves. (Writing the version into the pointer
 * slot, as an earlier revision did, makes the shim dereference 12080 and
 * faults at 0x3080.) */
static uint8_t ctm_caps[0x1000];

/* Temporary diagnostic: show the first words of the buffer the runtime
 * receives from the a094798c table, so we can tell whether it publishes
 * host-stub registration data there. */
static void caps_dump( const char *when )
{
    char label[512];
    unsigned int i, n = 0;

    n += snprintf( label + n, sizeof(label) - n, "caps@%s", when );
    for (i = 0; i < 32 && n + 20 < sizeof(label); i++)
        n += snprintf( label + n, sizeof(label) - n, " %016llx",
                       (unsigned long long)((const uint64_t *)ctm_caps)[i] );
    nvcuda_bridge_trace( label );
}

static CUresult CUDAAPI ctm_caps_query( void *a, void *b )
{
    char label[128];

    if (writable_u64( a )) *(uint64_t *)a = (uint64_t)(uintptr_t)ctm_caps;
    if (writable_u64( b )) *(uint64_t *)b = NVCUDA_CTM_VERSION;
    snprintf( label, sizeof(label), "ctm_caps_query(out=%p ver=%p) -> caps=%p v=%u",
              a, b, (void *)ctm_caps, (unsigned)NVCUDA_CTM_VERSION );
    nvcuda_bridge_trace( label );
    caps_dump( "after-query" );
    return CUDA_SUCCESS;
}

/* ---- 6bd5fb6c (cudart interface) slots with real host behaviour ----
 *
 * Slot 2 is cudart's primary-context getter: it stores the returned CUcontext
 * in a field and hands that same pointer back to every later driver call, so
 * the address has to be the host's primary context (the address spaces are
 * shared, so the pointer can be passed straight through). Slots 4, 7 and 12
 * retain with flags / per-thread hook / compiler loader: the first forwards to
 * the host, the other two are safe no-ops on a driver that does not attach
 * device code through this table. The module loader slots (1, 6, 8) stay at
 * CUDA_ERROR_NOT_SUPPORTED so cudart uses cuModuleLoadData instead. */
static CUresult CUDAAPI cudart_get_primary_ctx( uint64_t pctx, uint64_t dev )
{
    uint64_t args[2];
    char label[128];
    CUresult result;

    args[0] = pctx;
    args[1] = (uint64_t)(int64_t)(int32_t)dev;
    result = (CUresult)nvcuda_invoke( "cuDevicePrimaryCtxRetain", args, 2 );

    snprintf( label, sizeof(label), "cudart_get_primary_ctx(out=%#lx dev=%d) -> %d",
              (unsigned long)pctx, (int)(int32_t)dev, (int)result );
    nvcuda_bridge_trace( label );
    return result;
}

static CUresult CUDAAPI cudart_retain_with_flags( uint64_t dev, uint64_t flags )
{
    uint64_t args[2], ctx = 0;
    char label[128];
    CUresult result;

    args[0] = (uint64_t)(uintptr_t)&ctx;
    args[1] = (uint64_t)(int64_t)(int32_t)dev;
    result = (CUresult)nvcuda_invoke( "cuDevicePrimaryCtxRetain", args, 2 );
    if (result == CUDA_SUCCESS)
    {
        args[0] = (uint64_t)(int64_t)(int32_t)dev;
        args[1] = flags;
        result = (CUresult)nvcuda_invoke( "cuDevicePrimaryCtxSetFlags", args, 2 );
    }

    snprintf( label, sizeof(label), "cudart_retain_with_flags(dev=%d flags=%#lx) -> %d",
              (int)(int32_t)dev, (unsigned long)flags, (int)result );
    nvcuda_bridge_trace( label );
    return result;
}

static CUresult CUDAAPI cudart_noop( void )
{
    nvcuda_bridge_trace( "cudart_noop" );
    return CUDA_SUCCESS;
}

/* ---- context handle translation ----
 *
 * The shim does not just keep the slot +0x10 block for its capability flags:
 * it treats it as its CUcontext and hands it back to cuCtxSetCurrent (the trace
 * shows the argument equals the block address). The host driver cannot use
 * that pointer, and a real host context cannot be given to the shim because
 * the shim reads callback flags out of it at +0x150..+0x6E0. So the two are
 * kept separate and translated at the boundary: the shim's block becomes the
 * host primary context on the way in; any host context on the way out becomes
 * the shim's block. */

static void *host_context;

static void *host_context_get( void )
{
    uint64_t args[2];
    void *ctx = NULL;

    if (host_context) return host_context;
    args[0] = (uint64_t)(uintptr_t)&ctx;
    args[1] = 0;
    if (nvcuda_invoke( "cuDevicePrimaryCtxRetain", args, 2 ) != CUDA_SUCCESS) return NULL;
    host_context = ctx;
    return host_context;
}

static void *context_to_host( void *ctx )
{
    if (ctx && ctx == (void *)ctm_caps) return host_context_get();
    return ctx;
}

static void *context_from_host( void *ctx )
{
    if (ctx && ctx == host_context) return (void *)ctm_caps;
    return ctx;
}

CUresult CUDAAPI cuCtxSetCurrent( CUcontext ctx )
{
    uint64_t args[1];

    args[0] = (uint64_t)(uintptr_t)context_to_host( ctx );
    return (CUresult)nvcuda_invoke( "cuCtxSetCurrent", args, 1 );
}

CUresult CUDAAPI cuCtxGetCurrent( CUcontext *pctx )
{
    uint64_t args[1];
    CUresult result;

    args[0] = (uint64_t)(uintptr_t)pctx;
    result = (CUresult)nvcuda_invoke( "cuCtxGetCurrent", args, 1 );
    if (result == CUDA_SUCCESS && pctx)
        *pctx = (CUcontext)context_from_host( (void *)*pctx );
    return result;
}

CUresult CUDAAPI cuCtxPushCurrent( CUcontext ctx )
{
    uint64_t args[1];

    args[0] = (uint64_t)(uintptr_t)context_to_host( ctx );
    return (CUresult)nvcuda_invoke( "cuCtxPushCurrent_v2", args, 1 );
}

CUresult CUDAAPI cuCtxPushCurrent_v2( CUcontext ctx )
{
    return cuCtxPushCurrent( ctx );
}

CUresult CUDAAPI cuCtxPopCurrent( CUcontext *pctx )
{
    uint64_t args[1];
    CUresult result;

    args[0] = (uint64_t)(uintptr_t)pctx;
    result = (CUresult)nvcuda_invoke( "cuCtxPopCurrent_v2", args, 1 );
    if (result == CUDA_SUCCESS && pctx)
        *pctx = (CUcontext)context_from_host( (void *)*pctx );
    return result;
}

CUresult CUDAAPI cuCtxPopCurrent_v2( CUcontext *pctx )
{
    return cuCtxPopCurrent( pctx );
}

CUresult CUDAAPI cuStreamGetCtx( CUstream hStream, CUcontext *pctx )
{
    uint64_t args[2];
    CUresult result;

    args[0] = (uint64_t)(uintptr_t)hStream;
    args[1] = (uint64_t)(uintptr_t)pctx;
    result = (CUresult)nvcuda_invoke( "cuStreamGetCtx", args, 2 );
    if (result == CUDA_SUCCESS && pctx)
        *pctx = (CUcontext)context_from_host( (void *)*pctx );
    return result;
}

CUresult CUDAAPI cuStreamGetCtx_v2( CUstream hStream, CUcontext *pctx, CUgreenCtx *pGreenCtx )
{
    uint64_t args[3];
    CUresult result;

    args[0] = (uint64_t)(uintptr_t)hStream;
    args[1] = (uint64_t)(uintptr_t)pctx;
    args[2] = (uint64_t)(uintptr_t)pGreenCtx;
    result = (CUresult)nvcuda_invoke( "cuStreamGetCtx_v2", args, 3 );
    if (result == CUDA_SUCCESS && pctx)
        *pctx = (CUcontext)context_from_host( (void *)*pctx );
    return result;
}

/* Which slot is this? A single shared stub cannot tell, and the consumer
 * dispatches by fixed offset, so each slot gets its own trampoline that records
 * its index before handing over to ctm_dispatch(). Args are passed through as
 * six opaque words: the arity per slot is unknown until observed, and reading
 * only what a slot needs is safe for the callee. */
static CUresult CUDAAPI ctm_dispatch( unsigned int index, uint64_t a, uint64_t b,
                                      uint64_t c, uint64_t d, uint64_t e, uint64_t f );

#define CTM_SLOT(n)                                                            \
    static CUresult CUDAAPI ctm_slot_##n( uint64_t a, uint64_t b, uint64_t c,   \
                                         uint64_t d, uint64_t e, uint64_t f )   \
    {                                                                          \
        return ctm_dispatch( n, a, b, c, d, e, f );                             \
    }
CTM_SLOT(1)  CTM_SLOT(2)  CTM_SLOT(3)  CTM_SLOT(4)  CTM_SLOT(5)  CTM_SLOT(6)
CTM_SLOT(7)  CTM_SLOT(8)  CTM_SLOT(9)  CTM_SLOT(10) CTM_SLOT(11) CTM_SLOT(12)
CTM_SLOT(13) CTM_SLOT(14) CTM_SLOT(15) CTM_SLOT(16) CTM_SLOT(17) CTM_SLOT(18)
CTM_SLOT(19) CTM_SLOT(20) CTM_SLOT(21) CTM_SLOT(22) CTM_SLOT(23) CTM_SLOT(24)
CTM_SLOT(25) CTM_SLOT(26) CTM_SLOT(27) CTM_SLOT(28) CTM_SLOT(29) CTM_SLOT(30)
CTM_SLOT(31) CTM_SLOT(32) CTM_SLOT(33) CTM_SLOT(34) CTM_SLOT(35) CTM_SLOT(36)
CTM_SLOT(37) CTM_SLOT(38) CTM_SLOT(39) CTM_SLOT(40) CTM_SLOT(41) CTM_SLOT(42)
CTM_SLOT(43) CTM_SLOT(44) CTM_SLOT(45) CTM_SLOT(46) CTM_SLOT(47) CTM_SLOT(48)
CTM_SLOT(49) CTM_SLOT(50) CTM_SLOT(51) CTM_SLOT(52) CTM_SLOT(53) CTM_SLOT(54)
CTM_SLOT(55) CTM_SLOT(56) CTM_SLOT(57) CTM_SLOT(58) CTM_SLOT(59) CTM_SLOT(60)
CTM_SLOT(61) CTM_SLOT(62) CTM_SLOT(63)

static const uintptr_t ctm_slots[NVCUDA_CTM_WORDS] =
{
    0,
    (uintptr_t)ctm_slot_1,  (uintptr_t)ctm_slot_2,  (uintptr_t)ctm_slot_3,
    (uintptr_t)ctm_slot_4,  (uintptr_t)ctm_slot_5,  (uintptr_t)ctm_slot_6,
    (uintptr_t)ctm_slot_7,  (uintptr_t)ctm_slot_8,  (uintptr_t)ctm_slot_9,
    (uintptr_t)ctm_slot_10, (uintptr_t)ctm_slot_11, (uintptr_t)ctm_slot_12,
    (uintptr_t)ctm_slot_13, (uintptr_t)ctm_slot_14, (uintptr_t)ctm_slot_15,
    (uintptr_t)ctm_slot_16, (uintptr_t)ctm_slot_17, (uintptr_t)ctm_slot_18,
    (uintptr_t)ctm_slot_19, (uintptr_t)ctm_slot_20, (uintptr_t)ctm_slot_21,
    (uintptr_t)ctm_slot_22, (uintptr_t)ctm_slot_23, (uintptr_t)ctm_slot_24,
    (uintptr_t)ctm_slot_25, (uintptr_t)ctm_slot_26, (uintptr_t)ctm_slot_27,
    (uintptr_t)ctm_slot_28, (uintptr_t)ctm_slot_29, (uintptr_t)ctm_slot_30,
    (uintptr_t)ctm_slot_31, (uintptr_t)ctm_slot_32, (uintptr_t)ctm_slot_33,
    (uintptr_t)ctm_slot_34, (uintptr_t)ctm_slot_35, (uintptr_t)ctm_slot_36,
    (uintptr_t)ctm_slot_37, (uintptr_t)ctm_slot_38, (uintptr_t)ctm_slot_39,
    (uintptr_t)ctm_slot_40, (uintptr_t)ctm_slot_41, (uintptr_t)ctm_slot_42,
    (uintptr_t)ctm_slot_43, (uintptr_t)ctm_slot_44, (uintptr_t)ctm_slot_45,
    (uintptr_t)ctm_slot_46, (uintptr_t)ctm_slot_47, (uintptr_t)ctm_slot_48,
    (uintptr_t)ctm_slot_49, (uintptr_t)ctm_slot_50, (uintptr_t)ctm_slot_51,
    (uintptr_t)ctm_slot_52, (uintptr_t)ctm_slot_53, (uintptr_t)ctm_slot_54,
    (uintptr_t)ctm_slot_55, (uintptr_t)ctm_slot_56, (uintptr_t)ctm_slot_57,
    (uintptr_t)ctm_slot_58, (uintptr_t)ctm_slot_59, (uintptr_t)ctm_slot_60,
    (uintptr_t)ctm_slot_61, (uintptr_t)ctm_slot_62, (uintptr_t)ctm_slot_63,
};

static CUresult CUDAAPI ctm_dispatch( unsigned int index, uint64_t a, uint64_t b,
                                      uint64_t c, uint64_t d, uint64_t e, uint64_t f )
{
    char label[192];

    snprintf( label, sizeof(label), "ctm_call idx=%u a=%#lx b=%#lx c=%#lx d=%#lx e=%#lx f=%#lx",
              index, (unsigned long)a, (unsigned long)b, (unsigned long)c,
              (unsigned long)d, (unsigned long)e, (unsigned long)f );
    nvcuda_bridge_trace( label );
    return CUDA_ERROR_NOT_SUPPORTED;
}

static void ctm_init( uint64_t *table, int with_buffer_queries )
{
    uint32_t i;

    memset( table, 0, NVCUDA_CTM_WORDS * sizeof(*table) );
    for (i = 1; i < NVCUDA_CTM_WORDS; i++) table[i] = (uint64_t)ctm_slots[i];
    /* [0] is a value, not a function pointer */
    table[0] = NVCUDA_CTM_VERSION;
    if (with_buffer_queries)
    {
        table[2] = (uint64_t)(uintptr_t)ctm_caps_query;   /* +0x10 */
        table[6] = (uint64_t)(uintptr_t)ctm_caps_query;   /* +0x30 */
    }
}

/* The 6bd5fb6c table: cudart's own interface. Its init path calls slot 2 for
 * the primary context before anything else and gives up on CUDA entirely if
 * that fails (torch then reports cuda_available False), so slots 2, 4, 7 and
 * 12 carry real behaviour. The module-loader slots 1, 6 and 8 stay at
 * CUDA_ERROR_NOT_SUPPORTED so cudart loads kernels through the classic
 * cuModuleLoadData / cuModuleGetFunction path instead of the fatbin wrapper,
 * which the bridge cannot parse yet. */
static void cudart_init( void )
{
    uint32_t i;

    memset( cudart_table, 0, sizeof(cudart_table) );
    for (i = 1; i < NVCUDA_CTM_WORDS; i++) cudart_table[i] = (uint64_t)ctm_slots[i];
    cudart_table[0] = NVCUDA_CTM_VERSION;
    cudart_table[2] = (uint64_t)(uintptr_t)cudart_get_primary_ctx;        /* +0x10 */
    cudart_table[4] = (uint64_t)(uintptr_t)cudart_retain_with_flags;      /* +0x20 */
    cudart_table[7] = (uint64_t)(uintptr_t)cudart_noop;                   /* +0x38 */
    cudart_table[12] = (uint64_t)(uintptr_t)cudart_noop;                  /* +0x60 */
}

/* ---- driver attestation table (d4082055-bde6-704b-8d34-ba123c66e1f2) ----
 *
 * aiengine's CUDA shim performs a driver-attestation handshake during init:
 * it calls entry 1 of this export table with 12090, 12091 and 12092 and
 * compares the third 16-byte answer with an HMAC it computes itself over the
 * shim state (driver version, pid, tid, this table and entry pointer, the
 * 6bd5fb6c table pointer, the time, and each device's uuid and PCI address).
 * A zero-filled stub fails that comparison with error 103; the shim records
 * state 2 and every later CUDA entry point - cuD3D11GetDevice included -
 * returns the error before it runs. That is what keeps the engine at
 * "CUDA ID: -1 / ComputeLevel: 0" and off the TensorRT backend.
 *
 * NVIDIA's own cudart (12.8) runs the same handshake with a different API
 * version triplet: it calls entry 1 with 12080, 12081 and 12082 and compares
 * the third answer, reporting cudaErrorSoftwareValidityNotEstablished (103,
 * "integrity checks failed") on a mismatch. The version is whatever the
 * caller passes in the first argument and is part of the hashed message, so
 * the slot answers any requested version rather than a fixed 12092. (The
 * check runs before cudart will call cuDeviceGetCount at all, which is why a
 * torch import failed before reaching the driver.)
 *
 * The hash reproduces aiengine's own construction (sub_1800A7E00 reset,
 * sub_1800A7F80/A7E40 update, sub_1800A7D90 final): a 16-byte block
 * accumulator feeding an 18-round byte S-box diffusion. The key schedule
 * walks attest_keytab by nibbles. Both are copied from the binary. */

static const uint8_t attest_keytab[64] =
{
    0x6b, 0xcf, 0x32, 0x0f, 0xa4, 0x49, 0xd3, 0xa8,
    0x33, 0xf8, 0xd0, 0x8e, 0x12, 0x4e, 0xa8, 0x00,
    0xeb, 0x94, 0x2c, 0x8f, 0x34, 0x49, 0xde, 0xf6,
    0xbf, 0x29, 0x91, 0x20, 0xc7, 0x65, 0xf6, 0xba,
    0x78, 0x5c, 0x66, 0x27, 0xa7, 0xb2, 0x73, 0x92,
    0xdb, 0x22, 0x1e, 0x20, 0x14, 0x6f, 0x87, 0xff,
    0xa5, 0xc3, 0x18, 0x01, 0x66, 0x64, 0xa5, 0x0e,
    0x70, 0x51, 0x52, 0xa7, 0x80, 0x4b, 0xdf, 0xef,
};

static const uint8_t attest_sbox[256] =
{
    0x29, 0x2e, 0x43, 0xc9, 0xa2, 0xd8, 0x7c, 0x01,
    0x3d, 0x36, 0x54, 0xa1, 0xec, 0xf0, 0x06, 0x13,
    0x62, 0xa7, 0x05, 0xf3, 0xc0, 0xc7, 0x73, 0x8c,
    0x98, 0x93, 0x2b, 0xd9, 0xbc, 0x4c, 0x82, 0xca,
    0x1e, 0x9b, 0x57, 0x3c, 0xfd, 0xd4, 0xe0, 0x16,
    0x67, 0x42, 0x6f, 0x18, 0x8a, 0x17, 0xe5, 0x12,
    0xbe, 0x4e, 0xc4, 0xd6, 0xda, 0x9e, 0xde, 0x49,
    0xa0, 0xfb, 0xf5, 0x8e, 0xbb, 0x2f, 0xee, 0x7a,
    0xa9, 0x68, 0x79, 0x91, 0x15, 0xb2, 0x07, 0x3f,
    0x94, 0xc2, 0x10, 0x89, 0x0b, 0x22, 0x5f, 0x21,
    0x80, 0x7f, 0x5d, 0x9a, 0x5a, 0x90, 0x32, 0x27,
    0x35, 0x3e, 0xcc, 0xe7, 0xbf, 0xf7, 0x97, 0x03,
    0xff, 0x19, 0x30, 0xb3, 0x48, 0xa5, 0xb5, 0xd1,
    0xd7, 0x5e, 0x92, 0x2a, 0xac, 0x56, 0xaa, 0xc6,
    0x4f, 0xb8, 0x38, 0xd2, 0x96, 0xa4, 0x7d, 0xb6,
    0x76, 0xfc, 0x6b, 0xe2, 0x9c, 0x74, 0x04, 0xf1,
    0x45, 0x9d, 0x70, 0x59, 0x64, 0x71, 0x87, 0x20,
    0x86, 0x5b, 0xcf, 0x65, 0xe6, 0x2d, 0xa8, 0x02,
    0x1b, 0x60, 0x25, 0xad, 0xae, 0xb0, 0xb9, 0xf6,
    0x1c, 0x46, 0x61, 0x69, 0x34, 0x40, 0x7e, 0x0f,
    0x55, 0x47, 0xa3, 0x23, 0xdd, 0x51, 0xaf, 0x3a,
    0xc3, 0x5c, 0xf9, 0xce, 0xba, 0xc5, 0xea, 0x26,
    0x2c, 0x53, 0x0d, 0x6e, 0x85, 0x28, 0x84, 0x09,
    0xd3, 0xdf, 0xcd, 0xf4, 0x41, 0x81, 0x4d, 0x52,
    0x6a, 0xdc, 0x37, 0xc8, 0x6c, 0xc1, 0xab, 0xfa,
    0x24, 0xe1, 0x7b, 0x08, 0x0c, 0xbd, 0xb1, 0x4a,
    0x78, 0x88, 0x95, 0x8b, 0xe3, 0x63, 0xe8, 0x6d,
    0xe9, 0xcb, 0xd5, 0xfe, 0x3b, 0x00, 0x1d, 0x39,
    0xf2, 0xef, 0xb7, 0x0e, 0x66, 0x58, 0xd0, 0xe4,
    0xa6, 0x77, 0x72, 0xf8, 0xeb, 0x75, 0x4b, 0x0a,
    0x31, 0x44, 0x50, 0xb4, 0x8f, 0xed, 0x1f, 0x1a,
    0xdb, 0x99, 0x8d, 0x33, 0x9f, 0x11, 0x83, 0x14,
};

typedef struct
{
    uint8_t b[96];
} attest_ctx;

/* sub_1800A7E00: the reset clears the digest, the accumulator and the block
 * position; the 16-byte input block at +0x10 and the xor block at +0x20 are
 * rewritten in full by every block, so they are not cleared here either. */
static void attest_reset( attest_ctx *c )
{
    memset( c->b, 0, 16 );
    memset( c->b + 48, 0, 16 );
    c->b[64] = 0;
    c->b[65] = 0;
}

/* The diffusion run after each complete 16-byte block: 18 rounds over the
 * 48-byte state at +0x00..+0x2f, six S-box substitutions at a time, with the
 * last substituted byte feeding the next one. */
static void attest_mix( attest_ctx *c )
{
    unsigned j, k, m;
    uint8_t v = 0;

    for (j = 0; j < 0x12; j++)
    {
        unsigned idx = 0;

        for (k = 0; k < 8; k++)
        {
            for (m = 0; m < 6; m++)
            {
                uint8_t t = c->b[idx + m] ^ attest_sbox[v];

                c->b[idx + m] = t;
                v = t;
            }
            idx += 6;
        }
        v = (uint8_t)(v + j);
    }
}

static void attest_update( attest_ctx *c, uint8_t x )
{
    unsigned pos = c->b[64];

    c->b[16 + pos] = x;
    c->b[32 + pos] = c->b[pos] ^ x;
    c->b[48 + pos] ^= attest_sbox[(uint8_t)(c->b[65] ^ x)];
    c->b[65] = c->b[48 + pos];
    pos = (pos + 1) & 0xf;
    c->b[64] = (uint8_t)pos;
    if (pos == 0) attest_mix( c );
}

/* sub_1800A7D90: pad to the next block with (16 - position) copies of that
 * length, run the 16-byte accumulator through one more update pass, and the
 * digest is the first 16 bytes of the state. */
static void attest_final( attest_ctx *c, uint8_t out[16] )
{
    unsigned pad = 16 - c->b[64];
    unsigned i;

    for (i = 0; i < pad; i++) attest_update( c, (uint8_t)pad );
    for (i = 0; i < 16; i++) attest_update( c, c->b[48 + i] );
    memcpy( out, c->b, 16 );
}

/* The nibble walk that turns the static key table into the 16-byte HMAC key;
 * it always writes every slot (verified: 16 steps). */
static void attest_key( uint8_t key[16] )
{
    uint8_t walk[16] = { 0 };
    unsigned v6 = 13;
    uint8_t v7 = 0x8b;

    do
    {
        uint8_t v8 = attest_keytab[v6 + 16];
        uint8_t v9 = attest_keytab[v6 + 32];
        uint8_t v10 = attest_keytab[v6 + 48];
        uint8_t v11 = (uint8_t)(v7 ^ attest_keytab[v6] ^ v8);
        uint8_t v12 = (uint8_t)(v8 ^ v9 ^ v10);

        walk[v11 >> 4] = v12;
        v6 = v11 & 0x0f;
        v7 = (uint8_t)~(v12 ^ v7);
    } while (v6 != 13);

    memcpy( key, walk, 16 );
}

static void attest_hmac( uint8_t out[16], const uint8_t *msg, unsigned len )
{
    attest_ctx c;
    uint8_t key[16];
    unsigned i;

    attest_key( key );

    memset( &c, 0, sizeof(c) );
    attest_reset( &c );
    for (i = 0; i < 16; i++) attest_update( &c, (uint8_t)(key[i] ^ 0x36) );
    for (i = 0; i < len; i++) attest_update( &c, msg[i] );
    attest_final( &c, out );

    memset( &c, 0, sizeof(c) );
    attest_reset( &c );
    for (i = 0; i < 16; i++) attest_update( &c, (uint8_t)(key[i] ^ 0x5c) );
    for (i = 0; i < 16; i++) attest_update( &c, out[i] );
    attest_final( &c, out );
}

static uint64_t attest_table[NVCUDA_CTM_WORDS];

static CUresult CUDAAPI attest_slot1( uint64_t index, uint64_t when, void *out )
{
    uint8_t msg[48 + 28 * 64];
    uint8_t digest[16];
    uint32_t driver_version = 0, version = (uint32_t)index, pid, tid;
    uint64_t args[3], value;
    int count = 0, i;
    unsigned len = 48;

    if (!out) return CUDA_SUCCESS;

    args[0] = (uint64_t)(uintptr_t)&driver_version;
    nvcuda_invoke( "cuDriverGetVersion", args, 1 );

    args[0] = (uint64_t)(uintptr_t)&count;
    if (nvcuda_invoke( "cuDeviceGetCount", args, 1 ) != 0) count = 0;
    if (count < 0) count = 0;
    if (count > 64) count = 64;

    pid = GetCurrentProcessId();
    tid = GetCurrentThreadId();

    memcpy( msg + 0, &driver_version, 4 );
    memcpy( msg + 4, &version, 4 );
    memcpy( msg + 8, &pid, 4 );
    memcpy( msg + 12, &tid, 4 );
    value = (uint64_t)(uintptr_t)(cudart_table_served ? cudart_table_served : (const void *)cudart_table);
    memcpy( msg + 16, &value, 8 );
    value = (uint64_t)(uintptr_t)attest_table;
    memcpy( msg + 24, &value, 8 );
    value = (uint64_t)(uintptr_t)attest_slot1;
    memcpy( msg + 32, &value, 8 );
    memcpy( msg + 40, &when, 8 );

    for (i = 0; i < count; i++)
    {
        unsigned char uuid[16] = { 0 };
        int domain = 0, bus = 0, device = 0;

        args[0] = (uint64_t)(uintptr_t)uuid;
        args[1] = (uint64_t)(int64_t)i;
        nvcuda_invoke( "cuDeviceGetUuid", args, 2 );

        args[0] = (uint64_t)(uintptr_t)&domain;
        args[1] = 50;  /* CU_DEVICE_ATTRIBUTE_PCI_DOMAIN_ID */
        args[2] = (uint64_t)(int64_t)i;
        nvcuda_invoke( "cuDeviceGetAttribute", args, 3 );

        args[0] = (uint64_t)(uintptr_t)&bus;
        args[1] = 33;  /* CU_DEVICE_ATTRIBUTE_PCI_BUS_ID */
        nvcuda_invoke( "cuDeviceGetAttribute", args, 3 );

        args[0] = (uint64_t)(uintptr_t)&device;
        args[1] = 34;  /* CU_DEVICE_ATTRIBUTE_PCI_DEVICE_ID */
        nvcuda_invoke( "cuDeviceGetAttribute", args, 3 );

        memcpy( msg + len, uuid, 16 );
        len += 16;
        memcpy( msg + len, &domain, 4 );
        len += 4;
        memcpy( msg + len, &bus, 4 );
        len += 4;
        memcpy( msg + len, &device, 4 );
        len += 4;
    }

    attest_hmac( digest, msg, len );
    memcpy( out, digest, 16 );
    {
        char label[64];

        snprintf( label, sizeof(label), "attest_slot1(%u)", (unsigned)version );
        nvcuda_bridge_trace( label );
    }
    return CUDA_SUCCESS;
}

static void attest_table_init( void )
{
    unsigned i;

    for (i = 0; i < NVCUDA_CTM_WORDS; i++)
        attest_table[i] = (uint64_t)(uintptr_t)export_table_slot;
    attest_table[1] = (uint64_t)(uintptr_t)attest_slot1;
}

/* The driver on Linux does not implement LUIDs (the host returns
 * CUDA_ERROR_NOT_SUPPORTED, which is what made aiengine report CUDA ID -1 and
 * fall back to DirectML). The LUID a Windows caller compares against is
 * DXGI_ADAPTER_DESC.AdapterLuid, and wine exposes exactly that, so answer from
 * DXGI: the CUDA device ordinal is the DXGI adapter ordinal. */
CUresult CUDAAPI cuDeviceGetLuid( char *luid, unsigned int *device_node_mask, CUdevice dev )
{
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter1 *adapter = NULL;
    DXGI_ADAPTER_DESC desc;
    HRESULT hr;

    if (!luid) return CUDA_ERROR_INVALID_VALUE;

    hr = CreateDXGIFactory1( &IID_IDXGIFactory1, (void **)&factory );
    if (FAILED(hr) || !factory) return CUDA_ERROR_NOT_SUPPORTED;

    hr = factory->lpVtbl->EnumAdapters1( factory, (UINT)dev, &adapter );
    if (FAILED(hr) || !adapter)
    {
        factory->lpVtbl->Release( factory );
        return NVCUDA_ERROR_INVALID_DEVICE;
    }

    hr = adapter->lpVtbl->GetDesc( adapter, &desc );
    adapter->lpVtbl->Release( adapter );
    factory->lpVtbl->Release( factory );
    if (FAILED(hr)) return CUDA_ERROR_NOT_SUPPORTED;

    memcpy( luid, &desc.AdapterLuid, sizeof(LUID) );
    if (device_node_mask) *device_node_mask = 1;
    {
        char label[64];
        snprintf( label, sizeof(label), "cuDeviceGetLuid(dev=%d luid=%08x%08x)", (int)dev,
                  (unsigned)desc.AdapterLuid.HighPart, (unsigned)desc.AdapterLuid.LowPart );
        nvcuda_bridge_trace( label );
    }
    return CUDA_SUCCESS;
}

/* aiengine's CUDA runtime shim calls cuD3D11GetDevice to learn which CUDA
 * device backs the DXGI adapter it enumerated, and passes that adapter (an
 * IDXGIAdapter3) rather than an ID3D11Device. The Linux driver has no D3D
 * interop at all, so answer from DXGI: resolve the adapter's LUID and match it
 * against the CUDA devices through the same LUID mapping cuDeviceGetLuid
 * serves. A refusal here is not benign - the shim records CUDA ID -1, the
 * engine concludes the GPU has no compute level, and it drops TensorRT and
 * falls back to DirectML. */
CUresult CUDAAPI cuDeviceGetCount( int *count );

static int luid_from_d3d_object( void *object, LUID *luid )
{
    IUnknown *unknown = object;
    IDXGIDevice *dxgi_device = NULL;
    IDXGIAdapter *adapter = NULL;
    DXGI_ADAPTER_DESC desc;
    HRESULT hr;
    int found = 0;

    if (!unknown || !luid) return 0;

    /* ID3D11Device / ID3D12Device: ask the DXGI device for its adapter. */
    hr = unknown->lpVtbl->QueryInterface( unknown, &IID_IDXGIDevice, (void **)&dxgi_device );
    if (SUCCEEDED(hr) && dxgi_device)
    {
        hr = dxgi_device->lpVtbl->GetAdapter( dxgi_device, &adapter );
        dxgi_device->lpVtbl->Release( dxgi_device );
    }
    else
    {
        /* Topaz passes its IDXGIAdapter3 directly. */
        hr = unknown->lpVtbl->QueryInterface( unknown, &IID_IDXGIAdapter, (void **)&adapter );
    }

    if (SUCCEEDED(hr) && adapter)
    {
        hr = adapter->lpVtbl->GetDesc( adapter, &desc );
        adapter->lpVtbl->Release( adapter );
        if (SUCCEEDED(hr))
        {
            *luid = desc.AdapterLuid;
            found = 1;
        }
    }
    return found;
}

static CUdevice cuda_device_for_luid( const LUID *luid )
{
    char device_luid[sizeof(LUID)];
    unsigned int node_mask;
    int count = 0, i;

    if (cuDeviceGetCount( &count ) != CUDA_SUCCESS || count <= 0) return 0;

    for (i = 0; i < count; i++)
    {
        memset( device_luid, 0, sizeof(device_luid) );
        node_mask = 0;
        if (cuDeviceGetLuid( device_luid, &node_mask, (CUdevice)i ) != CUDA_SUCCESS) continue;
        if (memcmp( device_luid, luid, sizeof(LUID) ) == 0) return (CUdevice)i;
    }
    return 0;
}

CUresult CUDAAPI cuD3D11GetDevice( CUdevice *device, void *d3d_object )
{
    LUID luid;
    CUdevice found = 0;
    char label[128];

    if (!device) return CUDA_ERROR_INVALID_VALUE;
    if (luid_from_d3d_object( d3d_object, &luid )) found = cuda_device_for_luid( &luid );
    *device = found;
    snprintf( label, sizeof(label), "cuD3D11GetDevice(obj=%p dev=%d)", d3d_object, (int)found );
    nvcuda_bridge_trace( label );
    return CUDA_SUCCESS;
}

CUresult CUDAAPI cuD3D11GetDevices( unsigned int *device_count, CUdevice *devices,
                                    unsigned int device_array_size, void *d3d_object, int list_type )
{
    CUdevice device;
    CUresult result;

    (void)list_type;
    result = cuD3D11GetDevice( &device, d3d_object );
    if (result != CUDA_SUCCESS) return result;
    if (devices && device_array_size) devices[0] = device;
    if (device_count) *device_count = 1;
    return CUDA_SUCCESS;
}

/* ---- forwarded export tables ------------------------------------------
 *
 * Besides the tables emulated above, the host driver serves UUID-keyed vtables
 * that this bridge does not reimplement - TensorRT fetches the NVRTC compute
 * cache interface here (da9151d3-3ae6-cc41-...) right before it prepares a
 * kernel. Serving those GUIDs with the generic stub returned success without
 * filling the caller's output, and the caller then built a string out of a
 * null pointer and crashed inside its own memcpy.
 *
 * The host table is a block of version words and SysV function pointers. Its
 * image is copied into PE memory with every code pointer replaced by a PE
 * thunk bound to (route, slot); a thunk forwards the call back through the
 * unix side, which invokes the host entry point with the marshalled argument
 * vector. Non-code words are copied through unchanged - both sides share one
 * address space, so a data pointer in the table stays usable. */

#define NVCUDA_FWD_TABLES 8

static uint64_t fwd_host[NVCUDA_FWD_TABLES];                        /* 0 = free */
static uint64_t fwd_image[NVCUDA_FWD_TABLES][NVCUDA_FWD_SLOTS];
static unsigned char fwd_uuid[NVCUDA_FWD_TABLES][16];
static CRITICAL_SECTION fwd_lock;
static LONG fwd_lock_ready;

/* 6e163fbe-b958-444d-835c-e182aff1991e is the driver's object-walk table.
 * Slot 7 enumerates a module's kernels and calls back into the caller for each
 * node. A Windows caller hands in a Win64 callback; the host walk is SysV, so
 * forwarding the slot verbatim calls PE code with the wrong register layout
 * and hangs inside cuFFT's plan setup. Keep the host walk and give it a SysV
 * adapter that re-enters the original Windows callback with its own ABI.
 *
 * The host invokes the callback as (out, function, node): the second argument
 * is the module's CUfunction and the third an internal node key. The Windows
 * callback stores its second Win64 argument (rdx) into *out, so the adapter
 * must preserve the argument order rather than swap the two. Swapping them
 * stores the node key instead, and every later cuFuncGetAttribute on that
 * value fails with CUDA_ERROR_INVALID_HANDLE inside cuFFT's plan setup. */
static uint64_t fft_slot_route = ~(uint64_t)0;
static uint64_t fft_pending_cb;
static volatile LONG fft_cb_count;
static CRITICAL_SECTION fft_lock;
static LONG fft_lock_ready;

/* Called from the host walk with SysV arguments while the host is inside our
 * NVCUDA_UNIX_EXPORT_CALL. Tracing from here would re-enter the unix side from
 * within a unix call, so only a counter is kept and reported once the slot
 * returns to PE. */
static uint64_t __attribute__((sysv_abi)) fft_cb_adapter( uint64_t out, uint64_t function, uint64_t node )
{
    uint64_t cb = fft_pending_cb;

    InterlockedIncrement( &fft_cb_count );
    if (!cb) return 0;
    return ((uint64_t (CUDAAPI *)(uint64_t, uint64_t, uint64_t))(uintptr_t)cb)( out, function, node );
}

static uint64_t nvcuda_export_forward( uint64_t route, uint32_t index,
                                       uint64_t a, uint64_t b, uint64_t c, uint64_t d,
                                       uint64_t e, uint64_t f, uint64_t g, uint64_t h,
                                       uint64_t i, uint64_t j )
{
    struct nvcuda_export_params params;
    char label[128];
    int fft_held = 0;

    if (route == fft_slot_route && index == 7 && c)
    {
        if (InterlockedCompareExchange( &fft_lock_ready, 1, 0 ) == 0)
            InitializeCriticalSection( &fft_lock );
        EnterCriticalSection( &fft_lock );
        fft_pending_cb = c;
        fft_cb_count = 0;
        c = (uint64_t)(uintptr_t)fft_cb_adapter;
        fft_held = 1;
    }

    memset( &params, 0, sizeof(params) );
    params.route = route;
    params.index = index;
    params.nargs = 10;
    params.args[0] = a;
    params.args[1] = b;
    params.args[2] = c;
    params.args[3] = d;
    params.args[4] = e;
    params.args[5] = f;
    params.args[6] = g;
    params.args[7] = h;
    params.args[8] = i;
    params.args[9] = j;

    snprintf( label, sizeof(label), "export[%llu:%u] a=%#llx b=%#llx c=%#llx",
              (unsigned long long)route, index, (unsigned long long)a,
              (unsigned long long)b, (unsigned long long)c );
    nvcuda_bridge_trace( label );

    if (__wine_init_unix_call()) { if (fft_held) { fft_pending_cb = 0; LeaveCriticalSection( &fft_lock ); } return NVCUDA_ERROR_NOT_FOUND; }
    if (WINE_UNIX_CALL( NVCUDA_UNIX_EXPORT_CALL, &params )) { if (fft_held) { fft_pending_cb = 0; LeaveCriticalSection( &fft_lock ); } return NVCUDA_ERROR_NOT_FOUND; }

    if (fft_held)
    {
        snprintf( label, sizeof(label), "export[%llu:%u] -> result=%#llx cb_calls=%ld",
                  (unsigned long long)route, index,
                  (unsigned long long)params.result, (long)fft_cb_count );
        nvcuda_bridge_trace( label );
        fft_pending_cb = 0;
        LeaveCriticalSection( &fft_lock );
    }
    else
    {
        snprintf( label, sizeof(label), "export[%llu:%u] -> result=%#llx error=%u",
                  (unsigned long long)route, index,
                  (unsigned long long)params.result, params.error );
        nvcuda_bridge_trace( label );
    }
    if (params.error) return NVCUDA_ERROR_NOT_FOUND;
    return params.result;
}

/* One entry point per (route, slot): the table image can only hold a function
 * pointer, so the binding has to live in the code. */
#define NVCUDA_FWD_THUNK(route, index)                                        \
static uint64_t CUDAAPI fwd_##route##_##index(                                \
    uint64_t a, uint64_t b, uint64_t c, uint64_t d, uint64_t e,               \
    uint64_t f, uint64_t g, uint64_t h, uint64_t i, uint64_t j )              \
{                                                                             \
    return nvcuda_export_forward( route, index, a, b, c, d, e, f, g, h, i, j );\
}

#define NVCUDA_FWD_32(M, route)                                               \
    M(route, 0)   M(route, 1)   M(route, 2)   M(route, 3)                      \
    M(route, 4)   M(route, 5)   M(route, 6)   M(route, 7)                      \
    M(route, 8)   M(route, 9)   M(route, 10)  M(route, 11)                     \
    M(route, 12)  M(route, 13)  M(route, 14)  M(route, 15)                     \
    M(route, 16)  M(route, 17)  M(route, 18)  M(route, 19)                     \
    M(route, 20)  M(route, 21)  M(route, 22)  M(route, 23)                     \
    M(route, 24)  M(route, 25)  M(route, 26)  M(route, 27)                     \
    M(route, 28)  M(route, 29)  M(route, 30)  M(route, 31)                     \
    M(route, 32)  M(route, 33)  M(route, 34)  M(route, 35)                     \
    M(route, 36)  M(route, 37)  M(route, 38)  M(route, 39)                     \
    M(route, 40)  M(route, 41)  M(route, 42)  M(route, 43)                     \
    M(route, 44)  M(route, 45)  M(route, 46)  M(route, 47)                     \
    M(route, 48)  M(route, 49)  M(route, 50)  M(route, 51)                     \
    M(route, 52)  M(route, 53)  M(route, 54)  M(route, 55)                     \
    M(route, 56)  M(route, 57)  M(route, 58)  M(route, 59)                     \
    M(route, 60)  M(route, 61)  M(route, 62)  M(route, 63)                     \
    M(route, 64)  M(route, 65)  M(route, 66)  M(route, 67)                     \
    M(route, 68)  M(route, 69)  M(route, 70)  M(route, 71)                     \
    M(route, 72)  M(route, 73)  M(route, 74)  M(route, 75)                     \
    M(route, 76)  M(route, 77)  M(route, 78)  M(route, 79)                     \
    M(route, 80)  M(route, 81)  M(route, 82)  M(route, 83)                     \
    M(route, 84)  M(route, 85)  M(route, 86)  M(route, 87)                     \
    M(route, 88)  M(route, 89)  M(route, 90)  M(route, 91)                     \
    M(route, 92)  M(route, 93)  M(route, 94)  M(route, 95)                     \
    M(route, 96)  M(route, 97)  M(route, 98)  M(route, 99)                     \
    M(route, 100) M(route, 101) M(route, 102) M(route, 103)                    \
    M(route, 104) M(route, 105) M(route, 106) M(route, 107)                    \
    M(route, 108) M(route, 109) M(route, 110) M(route, 111)                    \
    M(route, 112) M(route, 113) M(route, 114) M(route, 115)                    \
    M(route, 116) M(route, 117) M(route, 118) M(route, 119)                    \
    M(route, 120) M(route, 121) M(route, 122) M(route, 123)                    \
    M(route, 124) M(route, 125) M(route, 126) M(route, 127)

NVCUDA_FWD_32( NVCUDA_FWD_THUNK, 0 )
NVCUDA_FWD_32( NVCUDA_FWD_THUNK, 1 )
NVCUDA_FWD_32( NVCUDA_FWD_THUNK, 2 )
NVCUDA_FWD_32( NVCUDA_FWD_THUNK, 3 )
NVCUDA_FWD_32( NVCUDA_FWD_THUNK, 4 )
NVCUDA_FWD_32( NVCUDA_FWD_THUNK, 5 )
NVCUDA_FWD_32( NVCUDA_FWD_THUNK, 6 )
NVCUDA_FWD_32( NVCUDA_FWD_THUNK, 7 )

#define NVCUDA_FWD_ADDR(route, index) (uint64_t)(uintptr_t)fwd_##route##_##index,

static const uint64_t fwd_slot[NVCUDA_FWD_TABLES][NVCUDA_FWD_SLOTS] =
{
    { NVCUDA_FWD_32( NVCUDA_FWD_ADDR, 0 ) },
    { NVCUDA_FWD_32( NVCUDA_FWD_ADDR, 1 ) },
    { NVCUDA_FWD_32( NVCUDA_FWD_ADDR, 2 ) },
    { NVCUDA_FWD_32( NVCUDA_FWD_ADDR, 3 ) },
    { NVCUDA_FWD_32( NVCUDA_FWD_ADDR, 4 ) },
    { NVCUDA_FWD_32( NVCUDA_FWD_ADDR, 5 ) },
    { NVCUDA_FWD_32( NVCUDA_FWD_ADDR, 6 ) },
    { NVCUDA_FWD_32( NVCUDA_FWD_ADDR, 7 ) },
};

/* Return a bridged image of the host table for this GUID, or NULL when the
 * host driver does not serve it. */
static const void *forward_export_table( const struct CUuuid_st *uuid )
{
    struct nvcuda_export_params params;
    unsigned int route, i;
    const void *result = NULL;

    if (!uuid) return NULL;

    if (InterlockedCompareExchange( &fwd_lock_ready, 1, 0 ) == 0)
        InitializeCriticalSection( &fwd_lock );

    EnterCriticalSection( &fwd_lock );

    for (route = 0; route < NVCUDA_FWD_TABLES; route++)
        if (fwd_host[route] && !memcmp( fwd_uuid[route], uuid, sizeof(fwd_uuid[route]) )) break;

    if (route < NVCUDA_FWD_TABLES)
    {
        result = fwd_image[route];
        goto done;
    }

    for (route = 0; route < NVCUDA_FWD_TABLES; route++)
        if (!fwd_host[route]) break;
    if (route == NVCUDA_FWD_TABLES) goto done;

    memset( &params, 0, sizeof(params) );
    memcpy( params.uuid, uuid, sizeof(params.uuid) );
    params.route = route;
    params.image = (uint64_t)(uintptr_t)fwd_image[route];
    params.image_size = sizeof(fwd_image[route]);
    params.slots = NVCUDA_FWD_SLOTS;
    for (i = 0; i < NVCUDA_FWD_SLOTS; i++) params.slot_fn[i] = fwd_slot[route][i];

    if (!__wine_init_unix_call() &&
        !WINE_UNIX_CALL( NVCUDA_UNIX_EXPORT_LOOKUP, &params ) &&
        !params.error && params.table)
    {
        char label[128];

        fwd_host[route] = params.table;
        memcpy( fwd_uuid[route], uuid, sizeof(fwd_uuid[route]) );
        if (((const unsigned char *)uuid)[0] == 0x6e && ((const unsigned char *)uuid)[1] == 0x16 &&
            ((const unsigned char *)uuid)[2] == 0x3f && ((const unsigned char *)uuid)[3] == 0xbe)
            fft_slot_route = route;
        result = fwd_image[route];
        snprintf( label, sizeof(label), "bridged host export table route=%u table=%#llx",
                  route, (unsigned long long)params.table );
        nvcuda_bridge_trace( label );
    }

done:
    LeaveCriticalSection( &fwd_lock );
    return result;
}

CUresult CUDAAPI cuGetExportTable( const void **table, const struct CUuuid_st *uuid )
{
    unsigned int i;

    if (!table) return CUDA_ERROR_INVALID_VALUE;

    {
        char label[64];
        const unsigned char *u = (const unsigned char *)uuid;
        int used = 0;

        if (uuid)
            used = snprintf( label, sizeof(label), "cuGetExportTable(uuid=%02x%02x%02x%02x-%02x%02x-"
                            "%02x%02x)", u[0], u[1], u[2], u[3], u[4], u[5], u[6], u[7] );
        if (!used) snprintf( label, sizeof(label), "cuGetExportTable(uuid=none)" );
        nvcuda_bridge_trace( label );
    }

    for (i = 0; i < NVCUDA_EXPORT_SLOTS; i++) export_table[i] = (void *)export_table_slot;

    /* 6bd5fb6c-5bf4-e74a-8987-d93912fd9df9 is cudart's private interface. The
     * Linux driver implements it too (cudart_mimir talks to it natively), and
     * its get_module_from_cubin registers the fatbin's host stubs with the
     * driver - which is exactly what cuKernelGetFunction needs to resolve a
     * kernel handle that equals a host stub address. So serve the bridged
     * host table when the driver has one, and fall back to cudart_table
     * (real primary-context helpers, module loading left unsupported). */
    if (uuid && ((const unsigned char *)uuid)[0] == 0x6b && ((const unsigned char *)uuid)[1] == 0xd5 &&
        ((const unsigned char *)uuid)[2] == 0xfb && ((const unsigned char *)uuid)[3] == 0x6c)
    {
        const void *host_table = forward_export_table( uuid );

        if (host_table)
        {
            *table = (void *)host_table;
            cudart_table_served = host_table;
            nvcuda_bridge_trace( "cuGetExportTable(served-cudart-host)" );
            return CUDA_SUCCESS;
        }
        cudart_init();
        *table = cudart_table;
        cudart_table_served = cudart_table;
        nvcuda_bridge_trace( "cuGetExportTable(served-cudart)" );
        return CUDA_SUCCESS;
    }

    /* a094798c-2e74-2e74-93f2-0800200c0a66 is the second interface table the
     * CUDA shim asks for, and its init check reads it as the same layout: word
     * +0x00 must exceed 0x30, the call at +0x10 must report at least 0x1E7
     * through its second out pointer, and the call at +0x30 must report at
     * least 0xE. A zero-filled stub table reports 0 for both, sub_1800B5620
     * returns error 35, the shim records state 2, and every later CUDA entry
     * point - cuD3D11GetDevice included - returns that error before running.
     * That is why aiengine logs "CUDA ID: -1 / ComputeLevel: 0" and drops
     * TensorRT. The CTM table answers the same three checks with 12080. */
    if (uuid && ((const unsigned char *)uuid)[0] == 0xa0 && ((const unsigned char *)uuid)[1] == 0x94 &&
        ((const unsigned char *)uuid)[2] == 0x79 && ((const unsigned char *)uuid)[3] == 0x8c)
    {
        ctm_init( ctm_table, 1 );
        *table = ctm_table;
        nvcuda_bridge_trace( "cuGetExportTable(served-ctm-a094)" );
        return CUDA_SUCCESS;
    }

    /* c693336e-1121-df11-a8c3-68f355d89593 is the worker table. The host
     * driver serves it, and its slot 2 returns the driver's own worker block,
     * which a CUDA 12 runtime stores device state in: the launch path reads
     * device properties at +8 and its kernel registry at +0x28/+0x38 from the
     * pointer slot 2 hands back. A zero-filled stand-in therefore makes the
     * runtime's registry look empty and its device properties null, and the
     * first <<<>>> launch either falls back to cuKernelGetFunction with a host
     * stub or faults. Forward the host table; keep the static worker only for
     * a host that does not serve the GUID. */
    if (uuid && ((const unsigned char *)uuid)[0] == 0xc6 && ((const unsigned char *)uuid)[1] == 0x93 &&
        ((const unsigned char *)uuid)[2] == 0x33 && ((const unsigned char *)uuid)[3] == 0x6e)
    {
        const void *host_table = forward_export_table( uuid );

        if (host_table)
        {
            *table = (void *)host_table;
            nvcuda_bridge_trace( "cuGetExportTable(served-c693-host)" );
            return CUDA_SUCCESS;
        }
        c693_init();
        *table = c693_table;
        nvcuda_bridge_trace( "cuGetExportTable(served-c693)" );
        return CUDA_SUCCESS;
    }

    /* d4082055-bde6-704b-8d34-ba123c66e1f2 is the driver-attestation table the
     * shim queries immediately after the interface checks. Entry 1 must answer
     * with the HMAC over the shim state; see attest_slot1 above. */
    if (uuid && ((const unsigned char *)uuid)[0] == 0xd4 && ((const unsigned char *)uuid)[1] == 0x08 &&
        ((const unsigned char *)uuid)[2] == 0x20 && ((const unsigned char *)uuid)[3] == 0x55)
    {
        attest_table_init();
        *table = attest_table;
        nvcuda_bridge_trace( "cuGetExportTable(served-attest-d408)" );
        return CUDA_SUCCESS;
    }

    /* Anything left is served by the host driver when it knows the GUID (the
     * NVRTC compute cache TensorRT fetches, da9151d3-3ae6-cc41-..., is the one
     * that matters): copy its table and forward the slots. A GUID the host
     * does not know keeps the generic stub table, which is what a caller that
     * only probes for an optional interface needs. */
    {
        const void *forwarded = forward_export_table( uuid );

        if (forwarded)
        {
            *table = forwarded;
            nvcuda_bridge_trace( "cuGetExportTable(served-host)" );
            return CUDA_SUCCESS;
        }
    }

    *table = export_table;
    nvcuda_bridge_trace( "cuGetExportTable(served-stub-slots)" );
    return CUDA_SUCCESS;
}

/* cuParamSetf is the one driver entry point that takes a float by value, so it
 * cannot use the generated integer-slot thunk (a float travels in an XMM
 * register, not in an integer one). Its own Unix call carries the float in the
 * params struct. */
CUresult CUDAAPI cuTexRefSetMipmapLevelBias( CUtexref hTexRef, float bias )
{
    struct nvcuda_invoke_params params;

    memset( &params, 0, sizeof(params) );
    params.name      = "cuTexRefSetMipmapLevelBias";
    params.nargs     = 2;
    params.args[0]   = (uint64_t)(uintptr_t)hTexRef;
    params.f32       = bias;

    if (__wine_init_unix_call()) return CUDA_ERROR_NOT_FOUND;
    if (WINE_UNIX_CALL( NVCUDA_UNIX_INVOKE_F32, &params )) return CUDA_ERROR_NOT_FOUND;
    if (params.error) return CUDA_ERROR_NOT_FOUND;

    return (CUresult)params.result;
}

CUresult CUDAAPI cuParamSetf( CUfunction hfunc, int offset, float value )
{
    struct nvcuda_invoke_params params;

    memset( &params, 0, sizeof(params) );
    params.name     = "cuParamSetf";
    params.nargs    = 2;
    params.args[0]  = (uint64_t)(uintptr_t)hfunc;
    params.args[1]  = (uint64_t)(int64_t)offset;
    params.f32      = value;

    if (__wine_init_unix_call()) return CUDA_ERROR_NOT_FOUND;
    if (WINE_UNIX_CALL( NVCUDA_UNIX_INVOKE_F32, &params )) return CUDA_ERROR_NOT_FOUND;
    if (params.error) return CUDA_ERROR_NOT_FOUND;

    return (CUresult)params.result;
}

BOOL WINAPI DllMain( HINSTANCE instance, DWORD reason, void *reserved )
{
    (void)reserved;

    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls( instance );
        __wine_init_unix_call();
    }
    return TRUE;
}
