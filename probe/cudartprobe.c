/* Does our cudart64_12.dll bridge reach the real GPU through the host runtime?
 * A device count, the device name and a real allocation round-trip are enough
 * to separate "bridge works" from "DLL merely loads". */
#include <stdio.h>
#include <windows.h>

typedef int cudaError_t;

int main(void)
{
    HMODULE lib = LoadLibraryA("cudart64_12.dll");
    if (!lib) { printf("LoadLibrary(cudart64_12.dll) failed: %lu\n", GetLastError()); return 1; }

    cudaError_t (__cdecl *runtime_version)(unsigned int *) = (void *)GetProcAddress(lib, "cudaRuntimeGetVersion");
    cudaError_t (__cdecl *driver_version)(int *) = (void *)GetProcAddress(lib, "cudaDriverGetVersion");
    cudaError_t (__cdecl *device_count)(int *) = (void *)GetProcAddress(lib, "cudaGetDeviceCount");
    cudaError_t (__cdecl *get_props)(void *, int) = (void *)GetProcAddress(lib, "cudaGetDeviceProperties");
    cudaError_t (__cdecl *malloc_fn)(void **, size_t) = (void *)GetProcAddress(lib, "cudaMalloc");
    cudaError_t (__cdecl *free_fn)(void *) = (void *)GetProcAddress(lib, "cudaFree");
    cudaError_t (__cdecl *memset_fn)(void *, int, size_t) = (void *)GetProcAddress(lib, "cudaMemset");
    cudaError_t (__cdecl *sync_fn)(void) = (void *)GetProcAddress(lib, "cudaDeviceSynchronize");

    if (!device_count) { printf("no cudaGetDeviceCount export\n"); return 1; }

    /* results are stored first: reading an out-parameter inside the same
     * printf() call prints it before the call has run */
    unsigned int rt = 0;
    int dv = -1, count = -1, rc;
    rc = runtime_version ? runtime_version(&rt) : -1;
    printf("cudaRuntimeGetVersion -> %d (%u)\n", rc, rt);
    rc = driver_version ? driver_version(&dv) : -1;
    printf("cudaDriverGetVersion  -> %d (%d)\n", rc, dv);
    rc = device_count(&count);
    printf("cudaGetDeviceCount    -> %d (count %d)\n", rc, count);
    if (count < 1) return 1;

    /* cudaDeviceProp is vendor-defined here; only the first bytes (name) are
     * read, and 1 KiB is more than any known layout */
    static unsigned char prop[1024];
    rc = get_props ? get_props(prop, 0) : -1;
    printf("cudaGetDeviceProperties -> %d (name %.32s)\n", rc, (char *)prop);

    void *buf = NULL;
    printf("cudaMalloc            -> %d\n", malloc_fn ? malloc_fn(&buf, 1 << 20) : -1);
    printf("cudaMemset            -> %d\n", memset_fn ? memset_fn(buf, 0x5a, 1 << 20) : -1);
    printf("cudaDeviceSynchronize -> %d\n", sync_fn ? sync_fn() : -1);
    printf("cudaFree              -> %d\n", free_fn ? free_fn(buf) : -1);
    return 0;
}
