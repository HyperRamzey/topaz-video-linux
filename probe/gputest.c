/* End-to-end GPU test for the nvcuda bridge.
 *
 * Runs a real compute sequence through the driver API the way TensorRT-RTX
 * does: create a context, load a PTX module, allocate device memory, copy in,
 * launch, copy back, and check the numbers. A bridge that only pretended to
 * work would fail at cuCtxCreate_v2 or produce wrong output, so the check is
 * the arithmetic itself.
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>

#include "ptx/ptx_blob.h"

typedef int CUresult;
typedef int CUdevice;
typedef void *CUcontext;
typedef void *CUmodule;
typedef void *CUfunction;
typedef void *CUstream;
typedef unsigned long long CUdeviceptr;

static HMODULE mod;

static void *fn(const char *name)
{
    void *p = (void *)GetProcAddress(mod, name);
    if (!p) printf("MISSING export: %s\n", name);
    return p;
}

#define N 1024

int main(void)
{
    CUresult (WINAPI *p_cuInit)(unsigned int);
    CUresult (WINAPI *p_cuCtxCreate)(CUcontext *, unsigned int, CUdevice);
    CUresult (WINAPI *p_cuCtxDestroy)(CUcontext);
    CUresult (WINAPI *p_cuModuleLoadDataEx)(CUmodule *, const void *, unsigned int, void *, void *);
    CUresult (WINAPI *p_cuModuleGetFunction)(CUfunction *, CUmodule, const char *);
    CUresult (WINAPI *p_cuMemAlloc)(CUdeviceptr *, size_t);
    CUresult (WINAPI *p_cuMemFree)(CUdeviceptr);
    CUresult (WINAPI *p_cuMemcpyHtoD)(CUdeviceptr, const void *, size_t);
    CUresult (WINAPI *p_cuMemcpyDtoH)(void *, CUdeviceptr, size_t);
    CUresult (WINAPI *p_cuLaunchKernel)(CUfunction, unsigned int, unsigned int, unsigned int,
                                        unsigned int, unsigned int, unsigned int,
                                        unsigned int, CUstream, void **, void **);
    CUresult (WINAPI *p_cuCtxSynchronize)(void);
    CUresult (WINAPI *p_cuModuleUnload)(CUmodule);

    float in[N], out[N];
    CUdevice dev = 0;
    CUcontext ctx = NULL;
    CUmodule module = NULL;
    CUfunction kernel = NULL;
    CUdeviceptr d_in = 0, d_out = 0;
    void *args[3];
    int n = N;
    int i, bad = 0, rc;

    mod = LoadLibraryA("nvcuda.dll");
    if (!mod) { printf("FAIL: nvcuda.dll did not load\n"); return 1; }

    p_cuInit = fn("cuInit");
    p_cuCtxCreate = fn("cuCtxCreate_v2");
    p_cuCtxDestroy = fn("cuCtxDestroy_v2");
    p_cuModuleLoadDataEx = fn("cuModuleLoadDataEx");
    p_cuModuleGetFunction = fn("cuModuleGetFunction");
    p_cuMemAlloc = fn("cuMemAlloc_v2");
    p_cuMemFree = fn("cuMemFree_v2");
    p_cuMemcpyHtoD = fn("cuMemcpyHtoD_v2");
    p_cuMemcpyDtoH = fn("cuMemcpyDtoH_v2");
    p_cuLaunchKernel = fn("cuLaunchKernel");
    p_cuCtxSynchronize = fn("cuCtxSynchronize");
    p_cuModuleUnload = fn("cuModuleUnload");
    if (!p_cuInit || !p_cuCtxCreate || !p_cuModuleLoadDataEx || !p_cuLaunchKernel) return 1;

    if ((rc = p_cuInit(0))) { printf("cuInit -> %d\n", rc); return 1; }

    rc = p_cuCtxCreate(&ctx, 0, dev);
    printf("cuCtxCreate_v2 -> rc=%d ctx=%p\n", rc, ctx);
    if (rc) return 1;

    rc = p_cuModuleLoadDataEx(&module, test_ptx, 0, NULL, NULL);
    printf("cuModuleLoadDataEx(PTX %u bytes) -> rc=%d module=%p\n",
           (unsigned)strlen(test_ptx), rc, module);
    if (rc) return 1;

    rc = p_cuModuleGetFunction(&kernel, module, "double_it");
    printf("cuModuleGetFunction(double_it) -> rc=%d fn=%p\n", rc, kernel);
    if (rc) return 1;

    for (i = 0; i < N; i++) { in[i] = (float)i; out[i] = -1.0f; }

    printf("cuMemAlloc_v2 -> rc=%d/%d", p_cuMemAlloc(&d_in, sizeof(in)),
           p_cuMemAlloc(&d_out, sizeof(out)));
    printf(" d_in=%llx d_out=%llx\n",
           (unsigned long long)d_in, (unsigned long long)d_out);

    rc = p_cuMemcpyHtoD(d_in, in, sizeof(in));
    printf("cuMemcpyHtoD_v2 -> rc=%d\n", rc);

    args[0] = &d_in;
    args[1] = &d_out;
    args[2] = &n;  /* must stay alive across the launch: a block-scoped copy here
                    * gave the kernel a dangling stack pointer and silently wrote
                    * nothing, which looked like a bridge failure */

    rc = p_cuLaunchKernel(kernel, N / 64, 1, 1, 64, 1, 1, 0, NULL, args, NULL);
    printf("cuLaunchKernel(1024 threads) -> rc=%d\n", rc);

    rc = p_cuCtxSynchronize();
    printf("cuCtxSynchronize -> rc=%d\n", rc);

    rc = p_cuMemcpyDtoH(out, d_out, sizeof(out));
    printf("cuMemcpyDtoH_v2 -> rc=%d\n", rc);

    for (i = 0; i < N; i++)
        if (out[i] != (float)i * 2.0f + 1.0f) {
            if (!bad) printf("first mismatch at %d: got %f want %f\n", i, out[i], (float)i * 2.0f + 1.0f);
            bad++;
        }

    printf("VERIFY: %d/%d elements correct (sample out[0]=%f out[1023]=%f)\n",
           N - bad, N, out[0], out[N - 1]);

    p_cuMemFree(d_in);
    p_cuMemFree(d_out);
    if (p_cuModuleUnload) p_cuModuleUnload(module);
    if (p_cuCtxSynchronize) p_cuCtxSynchronize();
    if (p_cuCtxDestroy) p_cuCtxDestroy(ctx);
    printf("RESULT: %s\n", bad ? "FAIL" : "PASS");
    return bad ? 2 : 0;
}
