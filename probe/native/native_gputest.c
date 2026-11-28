/* Same sequence as gputest.c, but linked straight against libcuda.so.1 on the
 * host. A/B control: if this fails too, the launch arguments are wrong; if it
 * passes, the bridge is at fault. */
#include <stdio.h>
#include <string.h>
#include <dlfcn.h>

#include "ptx/ptx_blob.h"

typedef int CUresult;
typedef int CUdevice;
typedef void *CUcontext;
typedef void *CUmodule;
typedef void *CUfunction;
typedef void *CUstream;
typedef unsigned long long CUdeviceptr;

#define N 1024

static void *lib;
static void *fn(const char *n) { void *p = dlsym(lib, n); if (!p) printf("MISSING %s\n", n); return p; }

int main(void)
{
    CUresult (*p_cuInit)(unsigned int);
    CUresult (*p_cuCtxCreate)(CUcontext *, unsigned int, CUdevice);
    CUresult (*p_cuCtxDestroy)(CUcontext);
    CUresult (*p_cuModuleLoadDataEx)(CUmodule *, const void *, unsigned int, void *, void *);
    CUresult (*p_cuModuleGetFunction)(CUfunction *, CUmodule, const char *);
    CUresult (*p_cuMemAlloc)(CUdeviceptr *, size_t);
    CUresult (*p_cuMemcpyHtoD)(CUdeviceptr, const void *, size_t);
    CUresult (*p_cuMemcpyDtoH)(void *, CUdeviceptr, size_t);
    CUresult (*p_cuLaunchKernel)(CUfunction, unsigned, unsigned, unsigned, unsigned, unsigned,
                                 unsigned, unsigned, CUstream, void **, void **);
    CUresult (*p_cuCtxSynchronize)(void);
    CUresult (*p_cuGetErrorString)(CUresult, const char **);

    float in[N], out[N];
    CUcontext ctx = NULL; CUmodule mod_ = NULL; CUfunction k = NULL;
    CUdeviceptr d_in = 0, d_out = 0;
    void *args[3];
    int i, bad = 0, rc;
    const char *err = "";

    lib = dlopen("libcuda.so.1", RTLD_NOW);
    if (!lib) { printf("no libcuda\n"); return 1; }

    p_cuInit = fn("cuInit");
    p_cuCtxCreate = fn("cuCtxCreate_v2");
    p_cuCtxDestroy = fn("cuCtxDestroy_v2");
    p_cuModuleLoadDataEx = fn("cuModuleLoadDataEx");
    p_cuModuleGetFunction = fn("cuModuleGetFunction");
    p_cuMemAlloc = fn("cuMemAlloc_v2");
    p_cuMemcpyHtoD = fn("cuMemcpyHtoD_v2");
    p_cuMemcpyDtoH = fn("cuMemcpyDtoH_v2");
    p_cuLaunchKernel = fn("cuLaunchKernel");
    p_cuCtxSynchronize = fn("cuCtxSynchronize");
    p_cuGetErrorString = fn("cuGetErrorString");

    p_cuInit(0);
    rc = p_cuCtxCreate(&ctx, 0, 0); printf("ctx rc=%d\n", rc);
    rc = p_cuModuleLoadDataEx(&mod_, test_ptx, 0, NULL, NULL);
    printf("module rc=%d\n", rc);
    if (rc && p_cuGetErrorString) { p_cuGetErrorString(rc, &err); printf("  %s\n", err); }
    rc = p_cuModuleGetFunction(&k, mod_, "double_it"); printf("func rc=%d\n", rc);
    p_cuMemAlloc(&d_in, sizeof(in)); p_cuMemAlloc(&d_out, sizeof(out));
    for (i = 0; i < N; i++) { in[i] = (float)i; out[i] = -1.0f; }
    p_cuMemcpyHtoD(d_in, in, sizeof(in));
    args[0] = &d_in; args[1] = &d_out; { int n = N; args[2] = &n; }
    rc = p_cuLaunchKernel(k, N/64, 1, 1, 64, 1, 1, 0, NULL, args, NULL);
    printf("launch rc=%d\n", rc);
    if (rc && p_cuGetErrorString) { p_cuGetErrorString(rc, &err); printf("  %s\n", err); }
    p_cuCtxSynchronize();
    p_cuMemcpyDtoH(out, d_out, sizeof(out));
    for (i = 0; i < N; i++) if (out[i] != (float)i * 2.0f + 1.0f) bad++;
    printf("native VERIFY: %d/%d correct (out[0]=%f out[1023]=%f)\nRESULT: %s\n",
           N - bad, N, out[0], out[N-1], bad ? "FAIL" : "PASS");
    return bad ? 2 : 0;
}
