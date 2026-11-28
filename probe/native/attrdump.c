/*
 * attrdump: dump the CUDA device identity and attributes the app relies on.
 *
 * Under wine this goes through the nvcuda bridge, so comparing its output with
 * probe/native/attrdump on the host shows exactly which values the bridge
 * reports differently. Those differences are what make the app decide a device
 * is unusable (computeLevel 0 / cudaId -1) even though enumeration succeeds.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

typedef int CUresult;
typedef int CUdevice;
typedef int CUattribute;

typedef CUresult (*p_cuInit)(unsigned int);
typedef CUresult (*p_cuDeviceGetCount)(int *);
typedef CUresult (*p_cuDeviceGet)(CUdevice *, int);
typedef CUresult (*p_cuDeviceGetName)(char *, int, CUdevice);
typedef CUresult (*p_cuDeviceGetAttribute)(int *, CUattribute, CUdevice);
typedef CUresult (*p_cuDeviceGetLuid)(char *, unsigned int *, CUdevice);

#define LOAD(var, type, name)                                        \
    do {                                                             \
        var = (type)dlsym(h, name);                         \
        if (!var) printf("MISSING %s\n", name);                      \
    } while (0)

/* attributes that decide device usability on the app's side */
static const struct { int id; const char *name; } key_attrs[] = {
    { 0x01, "MAX_THREADS_PER_BLOCK" },
    { 0x02, "MAX_BLOCK_DIM_X" },
    { 0x03, "MAX_BLOCK_DIM_Y" },
    { 0x04, "MAX_BLOCK_DIM_Z" },
    { 0x05, "MAX_GRID_DIM_X" },
    { 0x06, "MAX_GRID_DIM_Y" },
    { 0x07, "MAX_GRID_DIM_Z" },
    { 0x08, "MAX_SHARED_MEMORY_PER_BLOCK" },
    { 0x0c, "MAX_THREADS_PER_MULTIPROCESSOR" },
    { 0x10, "WARP_SIZE" },
    { 0x12, "MAX_PITCH" },
    { 0x13, "MAX_TEXTURE_1D_WIDTH" },
    { 0x1a, "MAX_TEXTURE_2D_WIDTH" },
    { 0x21, "CLOCK_RATE" },
    { 0x26, "TEXTURE_ALIGNMENT" },
    { 0x27, "GPU_OVERLAP" },
    { 0x2c, "MAX_TEXTURE_2D_LAYERED_WIDTH" },
    { 0x39, "MAX_THREADS_PER_BLOCK_OPTIN" },
    { 0x4b, "COMPUTE_CAPABILITY_MAJOR" },
    { 0x4c, "COMPUTE_CAPABILITY_MINOR" },
    { 0x4d, "COMPUTE_MODE" },
    { 0x51, "MAXIMUM_TEXTURE1D_LINEAR_WIDTH" },
    { 0x54, "UNIFIED_ADDRESSING" },
    { 0x55, "MAX_TEXTURE_1D_LAYERED_WIDTH" },
    { 0x56, "MAX_TEXTURE_1D_LAYERED_LAYERS" },
    { 0x57, "MAX_TEXTURE_2D_GATHER_WIDTH" },
    { 0x58, "MAX_TEXTURE_2D_GATHER_HEIGHT" },
    { 0x59, "MAX_TEXTURE_3D_WIDTH" },
    { 0x5a, "MAX_TEXTURE_3D_HEIGHT" },
    { 0x5b, "MAX_TEXTURE_3D_DEPTH" },
    { 0x5c, "MAX_TEXTURE_3D_ALT_WIDTH" },
    { 0x5e, "MAX_TEXTURE_3D_ALT_DEPTH" },
    { 0x5f, "MAXIMUM_TEXTURE2D_LINEAR_WIDTH" },
    { 0x60, "MAXIMUM_TEXTURE2D_LINEAR_HEIGHT" },
    { 0x61, "MAXIMUM_TEXTURE2D_LINEAR_PITCH" },
    { 0x62, "MAXIMUM_TEXTURE2D_MIPMAPPED_WIDTH" },
    { 0x63, "MAXIMUM_TEXTURE2D_MIPMAPPED_HEIGHT" },
    { 0x64, "MAXIMUM_TEXTURE2D_ARRAY_WIDTH" },
    { 0x65, "MAXIMUM_TEXTURE2D_ARRAY_HEIGHT" },
    { 0x66, "MAXIMUM_TEXTURE2D_ARRAY_NUMSLICES" },
    { 0x67, "MAXIMUM_TEXTURE2D_ARRAY_MIPMAPPED_LAYERS" },
    { 0x68, "MAXIMUM_TEXTURE2D_ARRAY_MIPMAPPED_WIDTH" },
    { 0x69, "MAXIMUM_TEXTURE2D_ARRAY_MIPMAPPED_HEIGHT" },
    { 0x6a, "MAXIMUM_TEXTURE2D_LINEAR_BYTES" },
    { 0x6c, "SURFACE_ALIGNMENT" },
    { 0x6d, "CONCURRENT_KERNELS" },
    { 0x6e, "ECC_ENABLED" },
    { 0x6f, "PCI_BUS_ID" },
    { 0x70, "PCI_DEVICE_ID" },
    { 0x71, "TCI_DOMAIN_ID" },
    { 0x72, "TCI_BUS_ID" },
    { 0x73, "ASYNC_ENGINE_COUNT" },
    { 0x74, "UNIFIED_ADDRESSING" },
    { 0x75, "MANAGED_MEMORY" },
    { 0x76, "IS_MULTI_GPU_BOARD" },
    { 0x77, "MULTI_GPU_BOARD_GROUP_ID" },
    { 0x80, "HOST_NATIVE_ATOMIC_SUPPORTED" },
    { 0x81, "SINGLE_TO_DOUBLE_PRECISION_PERF_RATIO" },
    { 0x82, "PAGEABLE_MEMORY_ACCESS" },
    { 0x83, "PAGEABLE_MEMORY_ACCESS_USES_HOST_PAGE_TABLES" },
    { 0x84, "COMPUTE_PREEMPTION_SUPPORTED" },
};

int main(void)
{
    void *h;
    p_cuInit cuInit;
    p_cuDeviceGetCount cuDeviceGetCount;
    p_cuDeviceGet cuDeviceGet;
    p_cuDeviceGetName cuDeviceGetName;
    p_cuDeviceGetAttribute cuDeviceGetAttribute;
    p_cuDeviceGetLuid cuDeviceGetLuid;
    int count = 0, i, rc, v;
    unsigned int node;
    char luid[16];

    h = dlopen("libcuda.so.1", RTLD_NOW);
    if (!h) { printf("FAIL dlopen libcuda: %s\n", dlerror()); return 1; }
    LOAD(cuInit, p_cuInit, "cuInit");
    LOAD(cuDeviceGetCount, p_cuDeviceGetCount, "cuDeviceGetCount");
    LOAD(cuDeviceGet, p_cuDeviceGet, "cuDeviceGet");
    LOAD(cuDeviceGetName, p_cuDeviceGetName, "cuDeviceGetName");
    LOAD(cuDeviceGetAttribute, p_cuDeviceGetAttribute, "cuDeviceGetAttribute");
    LOAD(cuDeviceGetLuid, p_cuDeviceGetLuid, "cuDeviceGetLuid");

    printf("cuInit             = %d\n", cuInit(0));
    rc = cuDeviceGetCount(&count);
    printf("cuDeviceGetCount   = %d count=%d\n", rc, count);

    for (i = 0; i < count; i++) {
        char name[256] = {0};
        CUdevice dev;
        memset(luid, 0, sizeof(luid));
        node = 0;
        rc = cuDeviceGet(&dev, i);
        printf("device %d: cuDeviceGet=%d handle=%d\n", i, rc, dev);
        if (cuDeviceGetName(name, sizeof(name), dev) == 0) printf("  name=%s\n", name);
        rc = cuDeviceGetLuid(luid, &node, dev);
        printf("  cuDeviceGetLuid rc=%d nodeMask=%u luid=%02x%02x%02x%02x%02x%02x%02x%02x\n",
               rc, node, luid[7], luid[6], luid[5], luid[4], luid[3], luid[2], luid[1], luid[0]);
        for (unsigned k = 0; k < sizeof(key_attrs) / sizeof(key_attrs[0]); k++) {
            v = -1;
            rc = cuDeviceGetAttribute(&v, key_attrs[k].id, dev);
            printf("  attr 0x%02x %-45s rc=%d value=%d\n", key_attrs[k].id, key_attrs[k].name, rc, v);
        }
    }
    return 0;
}
