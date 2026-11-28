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
#include <fcntl.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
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
    unsigned int i;

    if (!trace_wanted()) return;
    fprintf( stderr, "nvcuda[%ld]: %s nargs=%u a0=%#llx a1=%#llx a2=%#llx a3=%#llx",
             (long)syscall( SYS_gettid ), params->name, params->nargs,
             (unsigned long long)params->args[0], (unsigned long long)params->args[1],
             (unsigned long long)params->args[2], (unsigned long long)params->args[3] );
    for (i = 4; i < params->nargs && i < NVCUDA_MAX_ARGS; i++)
        fprintf( stderr, " a%u=%#llx", i, (unsigned long long)params->args[i] );
    fprintf( stderr, " result=%lld error=%u\n", (long long)params->result, params->error );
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

/* CUDA_ERROR_INVALID_CONTEXT: what the host driver returns when a call needs a
 * current context and the calling thread has none. */
#define NVCUDA_ERROR_INVALID_CONTEXT 201

/* Windows nvcuda.dll attaches a device's primary context on the client's first
 * context-dependent driver call; the Linux driver only does so on an explicit
 * cuDevicePrimaryCtxRetain. NVIDIA's cudart depends on the Windows behaviour:
 * when its own thread-local current device already names device 0 (the case
 * for torch, which therefore never issues cudaSetDevice) it calls cuMemAlloc /
 * cuStreamCreate and friends without retaining anything, and every one of
 * them fails with 201 here.
 *
 * Reproduce the Windows behaviour at the driver boundary: a work call that
 * returns 201 gets the primary context attached and is retried once. Calls
 * whose 201 the client reads as "there is no context" are excluded, as are all
 * cuDevice* entries (enumeration and the primary-context family): answering
 * those from an implicitly attached context would change cudart's state
 * machine (cudaDeviceReset, cudaSetDevice, primary-context release). */
static int implicit_context_exempt( const char *name )
{
    static const char *const exact[] =
    {
        "cuInit", "cuDriverGetVersion",
        "cuCtxGetCurrent", "cuCtxGetDevice", "cuCtxGetApiVersion",
        "cuCtxGetFlags", "cuCtxGetLimit", "cuCtxGetCacheConfig",
        "cuCtxGetSharedMemConfig",
        "cuCtxSetCurrent", "cuCtxSetLimit", "cuCtxSetCacheConfig",
        "cuCtxSetSharedMemConfig",
        "cuCtxPushCurrent", "cuCtxPushCurrent_v2",
        "cuCtxPopCurrent", "cuCtxPopCurrent_v2",
        "cuCtxDestroy", "cuCtxDestroy_v2", "cuCtxDetach",
        "cuGetProcAddress", "cuGetProcAddress_v2", "cuGetExportTable",
    };
    unsigned int i;

    if (!strncmp( name, "cuDevice", 8 )) return 1;
    for (i = 0; i < sizeof(exact) / sizeof(exact[0]); i++)
        if (!strcmp( name, exact[i] )) return 1;
    return 0;
}

/* Make device 0's primary context current on this thread unless one already
 * is. The machine has a single GPU and CUDA's runtime API context is the
 * primary context, so device 0 is the one an implicit attach can mean. */
static int ensure_primary_context(void)
{
    static void *fn_get_current, *fn_retain, *fn_set_current;
    static int resolved;
    void *ctx = NULL;

    if (!resolved)
    {
        fn_get_current  = dlsym( cuda_library, "cuCtxGetCurrent" );
        fn_retain       = dlsym( cuda_library, "cuDevicePrimaryCtxRetain" );
        fn_set_current  = dlsym( cuda_library, "cuCtxSetCurrent" );
        resolved = 1;
    }
    if (!fn_retain || !fn_set_current) return 0;

    if (fn_get_current && ((uint64_t (*)(void *))fn_get_current)( &ctx ) == 0 && ctx)
        return 1;

    if (((uint64_t (*)(void **, int))fn_retain)( &ctx, 0 ) != 0 || !ctx) return 0;
    if (((uint64_t (*)(void *))fn_set_current)( ctx ) != 0) return 0;
    return 1;
}

/* ---- host-stub lookup -------------------------------------------------- */

/* CUDA 12 launches a <<<>>> through a host stub: cudaLaunchKernel hands the
 * runtime the stub address, the runtime looks it up in its own stub -> kernel
 * registry and only asks the driver when that registry misses, with
 * cuKernelGetFunction(stub). The driver can only answer that if the runtime
 * told it where the host functions live, through library option
 * CU_LIBRARY_HOST_UNIVERSAL_FUNCTION_AND_DATA_TABLE (0) at cuLibraryLoadData
 * time. Measured on this machine: the native 13.5 runtime and the 12.8 runtime
 * inside torch both load every fatbin with nlib=1 and that option absent, so
 * the registry is the only route and a miss there is fatal to the launch.
 *
 * The registry node lives in the runtime's own heap, which is this address
 * space, so a miss can still be answered by reading the node. NVCUDA_STUB_SCAN
 * dumps the candidate nodes around one stub so the node shape can be read out
 * of a live process instead of guessed. */
#define NVCUDA_ERROR_INVALID_HANDLE 400

/* Kernel names are NUL-terminated ASCII; host stubs are code addresses. */
/* A pointer is dereferenced only after its page is known to be mapped, so a
 * runtime that passes something unexpected in these option slots cannot take
 * the whole process down. */
static int page_mapped( const void *p )
{
    unsigned char vec;

    return p && mincore( (void *)((uintptr_t)p & ~(uintptr_t)0xfff), 0x1000, &vec ) == 0;
}

static void dump_options( const char *what, const void *keys, const void *values, unsigned int n )
{
    const uint32_t *key_array = keys;
    const uint64_t *value_array = values;
    unsigned int i, j;

    if (!trace_wanted() || !n) return;
    if (!page_mapped( key_array ) || !page_mapped( value_array )) return;
    for (i = 0; i < n && i < 8; i++)
    {
        fprintf( stderr, "nvcuda[%ld]: %s[%u] key=%u value=%#llx",
                 (long)syscall( SYS_gettid ), what, i, key_array[i],
                 (unsigned long long)value_array[i] );
        if (page_mapped( (const void *)(uintptr_t)value_array[i] ))
            for (j = 0; j < 4; j++)
                fprintf( stderr, " +%u=%#llx", 8 * j,
                         (unsigned long long)((const uint64_t *)(uintptr_t)value_array[i])[j] );
        fprintf( stderr, "\n" );
    }
    fflush( stderr );
}

/* Decode the fatbin image the runtime hands to cuLibraryLoadData: a version 2
 * wrapper is a NULL-terminated array of submodule headers, each holding a run
 * of FatbinFile records (kind 1 = PTX, 2 = ELF). Knowing whether a torch
 * module carries anything besides device code decides which route can map a
 * host stub. */
static void dump_fatbin_head( const void *code )
{
    const unsigned char *p = code;
    uint32_t magic, version, file;
    const uint64_t *subs;

    if (!page_mapped( p )) return;
    magic = *(const uint32_t *)p;
    version = *(const uint32_t *)(p + 4);
    fprintf( stderr, "nvcuda[%ld]:   wrapper magic=%#x version=%u\n",
             (long)syscall( SYS_gettid ), magic, version );
    if (magic != 0x466243B1u) return;
    if (version != 2)
    {
        fprintf( stderr, "nvcuda[%ld]:   v1 data=%#llx\n", (long)syscall( SYS_gettid ),
                 (unsigned long long)*(const uint64_t *)(p + 8) );
        return;
    }
    subs = *(const uint64_t *const *)(p + 16);
    for (file = 0; file < 4 && page_mapped( subs ) && subs[file]; file++)
    {
        const unsigned char *h = (const unsigned char *)(uintptr_t)subs[file];
        const unsigned char *f;
        uint64_t files_size;
        uint32_t hsize;
        unsigned int i;

        if (!page_mapped( h )) break;
        hsize = *(const uint16_t *)(h + 6);
        files_size = *(const uint64_t *)(h + 8);
        fprintf( stderr, "nvcuda[%ld]:   sub[%u] magic=%#x ver=%u hdr=%u files=%llu\n",
                 (long)syscall( SYS_gettid ), file, *(const uint32_t *)h,
                 *(const uint16_t *)(h + 4), hsize, (unsigned long long)files_size );
        if (*(const uint32_t *)h != 0xBA55ED50u || files_size > (16u << 20)) continue;
        f = h + hsize;
        for (i = 0; i < 6 && page_mapped( f ); i++)
        {
            uint32_t fhsize = *(const uint32_t *)(f + 4);
            uint32_t payload = *(const uint32_t *)(f + 8);
            uint32_t compressed = *(const uint32_t *)(f + 16);

            fprintf( stderr, "nvcuda[%ld]:     file[%u] kind=%u ver=%#x hdr=%u payload=%u "
                     "comp=%u flags=%#llx\n", (long)syscall( SYS_gettid ), i,
                     *(const uint16_t *)f, *(const uint16_t *)(f + 2), fhsize, payload,
                     compressed, (unsigned long long)*(const uint64_t *)(f + 40) );
            if (!fhsize) break;
            f += fhsize + (compressed ? compressed : payload);
        }
    }
}

static void inspect_library_load( const struct nvcuda_invoke_params *params )
{
    const uint64_t *a = params->args;
    static unsigned int loads;
    unsigned int seen = loads++;

    if ((uint32_t)params->result || !a[0]) return;
    if (!trace_wanted()) return;

    fprintf( stderr, "nvcuda[%ld]: fatbin#%u code=%#llx njit=%u nlib=%u\n",
             (long)syscall( SYS_gettid ), seen, (unsigned long long)a[1],
             (unsigned int)a[4], (unsigned int)a[7] );
    dump_options( "jitOption", (const void *)(uintptr_t)a[2], (const void *)(uintptr_t)a[3],
                  (unsigned int)a[4] );
    dump_options( "libraryOption", (const void *)(uintptr_t)a[5], (const void *)(uintptr_t)a[6],
                  (unsigned int)a[7] );
    if (seen < 3) dump_fatbin_head( (const void *)(uintptr_t)a[1] );
    fflush( stderr );
}

/* -------------------------------------------------------------------------
 * Host stub resolution.
 *
 * A CUDA 12 runtime can hand the address of a generated host stub
 * (__device_stub__...) to cuKernelGetFunction instead of a kernel handle: the
 * stub is the key it keeps in its own registration map. On Windows the driver
 * accepts that address because the same runtime registered it; the Linux
 * driver has never seen a Windows host address, so the call fails with 400
 * (CUDA_ERROR_INVALID_HANDLE) and the launch dies.
 *
 * The mapping stub -> kernel name is held by the runtime in the process heap,
 * which is the same address space this unix side runs in. For every kernel
 * registered with __cudaRegisterFunction the CUDA 12.8 runtime stores one
 * 0x30-byte value node:
 *
 *   +0  0
 *   +8  device function name (char *, points into the module's .rdata)
 *   +16 host stub address
 *   +24 device entry name (the same string)
 *   +32 fatbin record (the 0x68-byte block __cudaRegisterFatBinary returns)
 *   +40 status
 *
 * The record's +0 is the fatbin wrapper pointer, which is exactly the code
 * pointer the runtime passed to cuLibraryLoadData - a load this bridge
 * forwarded and can remember. With the name and the host library handle the
 * bridge asks the Linux driver for the kernel by name, which is how the
 * runtime itself resolves kernels, and returns that function.
 * ------------------------------------------------------------------------- */

struct nvcuda_library_load { uint64_t code, library; };
static struct nvcuda_library_load *library_loads;
static size_t library_load_count, library_load_cap;

struct nvcuda_stub_node { uint64_t stub, record, function; char *name; };
static struct nvcuda_stub_node *stub_nodes;
static size_t stub_node_count, stub_node_cap;
static int stub_nodes_built;

static int read_mem( uint64_t addr, void *buf, size_t len )
{
    static int mem = -2;
    ssize_t got;

    if (mem == -2) mem = open( "/proc/self/mem", O_RDONLY );
    if (mem < 0) return 0;
    got = pread( mem, buf, len, (off_t)addr );
    return got == (ssize_t)len;
}

static int plausible_ptr( uint64_t v )
{
    return v >= 0x10000 && v < 0x0000800000000000ull;
}

static void remember_library_load( uint64_t code, uint64_t library )
{
    if (!code || !library) return;
    if (library_load_count == library_load_cap)
    {
        size_t cap = library_load_cap ? library_load_cap * 2 : 256;
        struct nvcuda_library_load *grown = realloc( library_loads, cap * sizeof(*grown) );
        if (!grown) return;
        library_loads = grown;
        library_load_cap = cap;
    }
    library_loads[library_load_count].code = code;
    library_loads[library_load_count].library = library;
    library_load_count++;
}

static uint64_t library_for_code( uint64_t code )
{
    size_t i;

    for (i = library_load_count; i-- > 0; )
        if (library_loads[i].code == code) return library_loads[i].library;
    return 0;
}

/* Load a fatbin wrapper that the runtime has registered but, under lazy module
 * loading, has not handed to the driver yet. The wrapper is the same
 * __cudaFatBinaryWrapper the runtime passes to cuLibraryLoadData; loading it
 * here gives the bridge a library the kernel name can be resolved in. */
static uint64_t load_fatbin_library( uint64_t code )
{
    int (*library_load_data)( void **, const void *, int *, void **, unsigned int,
                              int *, void **, unsigned int );
    uint32_t magic = 0;
    void *library = NULL;
    int option = 1;
    void *value = (void *)(uintptr_t)1;
    int rc;

    if (!read_mem( code, &magic, sizeof(magic) ) || magic != 0x466243B1u) return 0;
    library_load_data = (int (*)( void **, const void *, int *, void **, unsigned int,
                                  int *, void **, unsigned int ))
        dlsym( cuda_library, "cuLibraryLoadData" );
    if (!library_load_data) return 0;

    rc = library_load_data( &library, (const void *)(uintptr_t)code, NULL, NULL, 0,
                            &option, &value, 1 );
    if (rc || !library) return 0;
    remember_library_load( code, (uint64_t)(uintptr_t)library );
    if (trace_wanted())
    {
        fprintf( stderr, "nvcuda[%ld]: loaded fatbin %#llx -> library %#llx\n",
                 (long)syscall( SYS_gettid ), (unsigned long long)code,
                 (unsigned long long)(uintptr_t)library );
        fflush( stderr );
    }
    return (uint64_t)(uintptr_t)library;
}

static int looks_like_kernel_name( uint64_t ptr, char **name )
{
    char buf[1024];
    unsigned int i;
    size_t len = 0;

    if (!read_mem( ptr, buf, sizeof(buf) )) return 0;
    if (buf[0] != '_') return 0;
    for (i = 0; i < sizeof(buf); i++)
    {
        unsigned char c = (unsigned char)buf[i];
        if (!c) break;
        if (c < 0x21 || c > 0x7e) return 0;
    }
    if (i < 8 || i == sizeof(buf)) return 0;
    len = i;
    *name = malloc( len + 1 );
    if (!*name) return 0;
    memcpy( *name, buf, len );
    (*name)[len] = 0;
    return 1;
}

static void add_stub_node( uint64_t stub, uint64_t record, char *name )
{
    if (stub_node_count == stub_node_cap)
    {
        size_t cap = stub_node_cap ? stub_node_cap * 2 : 512;
        struct nvcuda_stub_node *grown = realloc( stub_nodes, cap * sizeof(*grown) );
        if (!grown) { free( name ); return; }
        stub_nodes = grown;
        stub_node_cap = cap;
    }
    stub_nodes[stub_node_count].stub = stub;
    stub_nodes[stub_node_count].record = record;
    stub_nodes[stub_node_count].function = 0;
    stub_nodes[stub_node_count].name = name;
    stub_node_count++;
}

static int compare_stub_nodes( const void *a, const void *b )
{
    uint64_t x = ((const struct nvcuda_stub_node *)a)->stub;
    uint64_t y = ((const struct nvcuda_stub_node *)b)->stub;

    return x < y ? -1 : x > y;
}

/* Walk the writable heap once and collect every runtime registration node. The
 * node shape is specific enough (name string in a module image, stub address,
 * fatbin record) that unrelated heap words do not pass it. */
static void build_stub_map(void)
{
    FILE *maps;
    char line[512];
    unsigned char *buf;
    size_t chunk = 1u << 18;
    unsigned int regions = 0, candidates = 0;

    stub_nodes_built = 1;
    maps = fopen( "/proc/self/maps", "r" );
    if (!maps) return;
    buf = malloc( chunk );
    if (!buf) { fclose( maps ); return; }

    while (fgets( line, sizeof(line), maps ))
    {
        unsigned long long start, end;
        char perms[8] = "", path[256] = "";
        size_t len, off;

        if (sscanf( line, "%llx-%llx %7s %*s %*s %*s %255s",
                    &start, &end, perms, path ) < 3) continue;
        if (perms[0] != 'r' || perms[1] != 'w') continue;
        /* Wine backs the Windows heap and its own mappings with memfd
         * mappings that carry a path; plain anon and [heap] are included. */
        if (path[0] && strcmp( path, "[heap]" ) &&
            !strstr( path, "memfd" ) && !strstr( path, "wine-mapping" )) continue;
        len = (size_t)(end - start);
        if (len > (1ull << 32)) continue;
        regions++;

        for (off = 0; off < len; off += chunk)
        {
            size_t want = len - off < chunk ? len - off : chunk, i;
            ssize_t got = read_mem( start + off, buf, want ) ? (ssize_t)want : 0;

            if (got < 0x40) continue;
            for (i = 0x10; i + 0x20 <= (size_t)got; i += 8)
            {
                uint64_t stub = *(uint64_t *)(buf + i);
                uint64_t name_ptr = *(uint64_t *)(buf + i - 8);
                uint64_t record = *(uint64_t *)(buf + i + 0x10);
                char *name;

                if (!plausible_ptr( stub ) || !plausible_ptr( name_ptr ) ||
                    !plausible_ptr( record )) continue;
                if (*(uint64_t *)(buf + i - 0x10) != 0) continue;
                candidates++;
                if (!looks_like_kernel_name( name_ptr, &name )) continue;
                add_stub_node( stub, record, name );
            }
        }
    }
    free( buf );
    fclose( maps );
    qsort( stub_nodes, stub_node_count, sizeof(*stub_nodes), compare_stub_nodes );
    /* one entry per stub: later copies of the same key are dropped so the
     * binary search always lands on the first occurrence */
    if (stub_node_count)
    {
        size_t i, kept = 1;

        for (i = 1; i < stub_node_count; i++)
        {
            if (stub_nodes[i].stub == stub_nodes[kept - 1].stub)
            {
                free( stub_nodes[i].name );
                continue;
            }
            stub_nodes[kept++] = stub_nodes[i];
        }
        stub_node_count = kept;
    }
    if (trace_wanted())
    {
        fprintf( stderr, "nvcuda[%ld]: stub map: %u regions, %u candidates, %zu kernels\n",
                 (long)syscall( SYS_gettid ), regions, candidates, stub_node_count );
        fflush( stderr );
    }
}

/* Resolve a host stub through the runtime's registration node: name from the
 * node, library from the fatbin record, kernel and function from the host
 * driver. Returns 0 when the stub is not in the map or the driver cannot
 * resolve the name. */
static uint64_t resolve_host_stub( uint64_t stub )
{
    struct nvcuda_stub_node key = { .stub = stub }, *node;
    int (*library_get_kernel)( void **, void *, const char * );
    int (*kernel_get_function)( void **, void * );
    uint64_t code = 0, library, kernel = 0, function = 0;
    int rc;

    if (!stub_nodes_built) build_stub_map();
    node = bsearch( &key, stub_nodes, stub_node_count, sizeof(*stub_nodes),
                    compare_stub_nodes );
    if (!node)
    {
        if (trace_wanted())
        {
            fprintf( stderr, "nvcuda[%ld]: stub %#llx not in stub map (%zu entries)\n",
                     (long)syscall( SYS_gettid ), (unsigned long long)stub, stub_node_count );
            fflush( stderr );
        }
        return 0;
    }
    if (node->function) return node->function;

    read_mem( node->record, &code, sizeof(code) );
    library = library_for_code( code );
    if (!library) library = load_fatbin_library( code );
    if (!library) read_mem( node->record + 8, &library, sizeof(library) );
    if (trace_wanted())
    {
        fprintf( stderr, "nvcuda[%ld]: stub %#llx node name=%s record=%#llx fatbin=%#llx "
                 "library=%#llx loads=%zu\n", (long)syscall( SYS_gettid ),
                 (unsigned long long)stub, node->name, (unsigned long long)node->record,
                 (unsigned long long)code, (unsigned long long)library, library_load_count );
        fflush( stderr );
    }
    if (!library) return 0;

    library_get_kernel = (int (*)( void **, void *, const char * ))
        dlsym( cuda_library, "cuLibraryGetKernel" );
    kernel_get_function = (int (*)( void **, void * ))
        dlsym( cuda_library, "cuKernelGetFunction" );
    if (!library_get_kernel || !kernel_get_function) return 0;

    rc = library_get_kernel( (void **)&kernel, (void *)(uintptr_t)library, node->name );
    if (rc || !kernel)
    {
        if (trace_wanted())
        {
            fprintf( stderr, "nvcuda[%ld]: cuLibraryGetKernel(library=%#llx, %s) -> %d\n",
                     (long)syscall( SYS_gettid ), (unsigned long long)library, node->name, rc );
            fflush( stderr );
        }
        return 0;
    }
    rc = kernel_get_function( (void **)&function, (void *)(uintptr_t)kernel );
    if (rc || !function)
    {
        if (trace_wanted())
        {
            fprintf( stderr, "nvcuda[%ld]: cuKernelGetFunction(kernel=%#llx) -> %d\n",
                     (long)syscall( SYS_gettid ), (unsigned long long)kernel, rc );
            fflush( stderr );
        }
        return 0;
    }

    node->function = function;
    if (trace_wanted())
    {
        fprintf( stderr, "nvcuda[%ld]: stub %#llx -> %s (library %#llx)\n",
                 (long)syscall( SYS_gettid ), (unsigned long long)stub,
                 node->name, (unsigned long long)library );
        fflush( stderr );
    }
    return function;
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

    if ((uint32_t)params->result == NVCUDA_ERROR_INVALID_CONTEXT &&
        !implicit_context_exempt( params->name ) &&
        ensure_primary_context())
    {
        if (trace_wanted())
        {
            fprintf( stderr, "nvcuda[%ld]: %s -> 201, attached primary context, retrying\n",
                     (long)syscall( SYS_gettid ), params->name );
            fflush( stderr );
        }
        params->result = invoke_host( entry, params->args, params->nargs );
    }

    if (!strcmp( params->name, "cuLibraryLoadData" ) && !(uint32_t)params->result &&
        params->args[0] && params->args[1])
        remember_library_load( params->args[1], *(uint64_t *)(uintptr_t)params->args[0] );

    if (!strcmp( params->name, "cuLibraryLoadData" ))
        inspect_library_load( params );

    if ((uint32_t)params->result == NVCUDA_ERROR_INVALID_HANDLE &&
        !strcmp( params->name, "cuKernelGetFunction" ) && params->nargs == 2 && params->args[0])
    {
        /* The runtime can pass a host stub address where the driver expects
         * one of its own kernel handles. Resolve it through the runtime's
         * registration node and return the function it names. */
        uint64_t function = resolve_host_stub( params->args[1] );

        if (function)
        {
            *(uint64_t *)(uintptr_t)params->args[0] = function;
            params->result = 0;
        }
    }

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
