/* Device-enumeration probe for the nvcuda bridge.
 *
 * Loads nvcuda.dll the way TensorRT-RTX does (static import of the driver API)
 * and asks the driver what hardware is present. A working bridge reports the
 * host GPU; a broken one reports the bogus entry the app showed before
 * ("NVIDIA GeForce GTX 470", cudaId -1). */
#include <stdio.h>
#include <windows.h>

typedef int CUresult;
typedef int CUdevice;
typedef void *CUcontext;
typedef unsigned long long CUdeviceptr;

static CUresult (WINAPI *p_cuInit)(unsigned int);
static CUresult (WINAPI *p_cuDriverGetVersion)(int *);
static CUresult (WINAPI *p_cuDeviceGetCount)(int *);
static CUresult (WINAPI *p_cuDeviceGet)(CUdevice *, int);
static CUresult (WINAPI *p_cuDeviceGetName)(char *, int, CUdevice);
static CUresult (WINAPI *p_cuDeviceTotalMem)(size_t *, CUdevice);
static CUresult (WINAPI *p_cuGetProcAddress)(const char *, void **, int, unsigned long long, int *);

static void *resolve(HMODULE mod, const char *name)
{
    void *fn = (void *)GetProcAddress(mod, name);
    if (!fn) printf("MISSING export: %s\n", name);
    return fn;
}

int main(void)
{
    HMODULE mod = LoadLibraryA("nvcuda.dll");
    int version = 0, count = 0, i, rc;

    if (!mod) { printf("FAIL: nvcuda.dll did not load (err %lu)\n", GetLastError()); return 1; }
    printf("nvcuda.dll loaded at %p\n", (void *)mod);

    p_cuInit = resolve(mod, "cuInit");
    p_cuDriverGetVersion = resolve(mod, "cuDriverGetVersion");
    p_cuDeviceGetCount = resolve(mod, "cuDeviceGetCount");
    p_cuDeviceGet = resolve(mod, "cuDeviceGet");
    p_cuDeviceGetName = resolve(mod, "cuDeviceGetName");
    p_cuDeviceTotalMem = resolve(mod, "cuDeviceTotalMem_v2");
    if (!p_cuDeviceTotalMem) p_cuDeviceTotalMem = resolve(mod, "cuDeviceTotalMem");
    p_cuGetProcAddress = resolve(mod, "cuGetProcAddress");
    if (!p_cuInit) return 1;

    rc = p_cuInit(0);
    printf("cuInit(0) -> %d\n", rc);
    if (rc) return 1;

    if (p_cuDriverGetVersion) {
        rc = p_cuDriverGetVersion(&version);
        printf("cuDriverGetVersion -> rc=%d version=%d\n", rc, version);
    }

    rc = p_cuDeviceGetCount(&count);
    printf("cuDeviceGetCount -> rc=%d count=%d\n", rc, count);
    if (rc) return 1;

    for (i = 0; i < count; i++) {
        CUdevice dev = -1;
        char name[256] = {0};
        size_t mem = 0;
        rc = p_cuDeviceGet(&dev, i);
        printf("cuDeviceGet(%d) -> rc=%d handle=%d\n", i, rc, dev);
        if (rc) continue;
        rc = p_cuDeviceGetName(name, sizeof(name), dev);
        printf("cuDeviceGetName -> rc=%d name=\"%s\"\n", rc, name);
        if (p_cuDeviceTotalMem) {
            rc = p_cuDeviceTotalMem(&mem, dev);
            printf("cuDeviceTotalMem -> rc=%d bytes=%llu\n", rc, (unsigned long long)mem);
        }
    }

    if (p_cuGetProcAddress) {
        void *fn = NULL;
        int status = -1;
        rc = p_cuGetProcAddress("cuMemAlloc_v2", &fn, 12000, 0, &status);
        printf("cuGetProcAddress(cuMemAlloc_v2) -> rc=%d fn=%p status=%d\n", rc, fn, status);
    }
    return 0;
}
