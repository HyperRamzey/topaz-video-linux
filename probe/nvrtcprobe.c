/* NVRTC bridge test: compile a real kernel on the host NVRTC through wine.
 *
 * TensorRT-RTX builds the name "nvrtc64_%d_0.dll" from the driver version and
 * LoadLibrary's it, so this probe loads it the same way and runs the same call
 * sequence: create, compile, fetch PTX/CUBIN.
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>

typedef int nvrtcResult;
typedef void *nvrtcProgram;
typedef size_t nvrtcSize;

static const char *source =
    "extern \"C\" __global__ void scale(float *out, float k)\n"
    "{\n"
    "    int i = blockIdx.x * blockDim.x + threadIdx.x;\n"
    "    out[i] = out[i] * k;\n"
    "}\n";

int main(void)
{
    HMODULE lib = LoadLibraryA("nvrtc64_130_0.dll");
    nvrtcResult (*pVersion)(int *, int *);
    nvrtcResult (*pCreate)(nvrtcProgram *, const char *, const char *, int,
                           const char *const *, const char *const *);
    nvrtcResult (*pCompile)(nvrtcProgram, int, const char *const *);
    nvrtcResult (*pPTXSize)(nvrtcProgram, size_t *);
    nvrtcResult (*pPTX)(nvrtcProgram, char *);
    nvrtcResult (*pCUBINSize)(nvrtcProgram, size_t *);
    nvrtcResult (*pLogSize)(nvrtcProgram, size_t *);
    nvrtcResult (*pLog)(nvrtcProgram, char *);
    nvrtcResult (*pDestroy)(nvrtcProgram *);
    const char *(*pErrStr)(nvrtcResult);
    nvrtcProgram prog = NULL;
    size_t ptx_size = 0, cubin_size = 0, log_size = 0;
    char log[8192];
    int major = 0, minor = 0, rc;

    if (!lib) { printf("FAIL: nvrtc64_130_0.dll did not load (err %lu)\n", GetLastError()); return 1; }
    printf("nvrtc64_130_0.dll loaded at %p\n", (void *)lib);

    pVersion = (void *)GetProcAddress(lib, "nvrtcVersion");
    pCreate = (void *)GetProcAddress(lib, "nvrtcCreateProgram");
    pCompile = (void *)GetProcAddress(lib, "nvrtcCompileProgram");
    pPTXSize = (void *)GetProcAddress(lib, "nvrtcGetPTXSize");
    pPTX = (void *)GetProcAddress(lib, "nvrtcGetPTX");
    pCUBINSize = (void *)GetProcAddress(lib, "nvrtcGetCUBINSize");
    pLogSize = (void *)GetProcAddress(lib, "nvrtcGetProgramLogSize");
    pLog = (void *)GetProcAddress(lib, "nvrtcGetProgramLog");
    pDestroy = (void *)GetProcAddress(lib, "nvrtcDestroyProgram");
    pErrStr = (void *)GetProcAddress(lib, "nvrtcGetErrorString");
    if (!pVersion || !pCreate || !pCompile) { printf("FAIL: missing exports\n"); return 1; }

    rc = pVersion(&major, &minor);
    printf("nvrtcVersion -> rc=%d version=%d.%d\n", rc, major, minor);

    rc = pCreate(&prog, source, "scale.cu", 0, NULL, NULL);
    printf("nvrtcCreateProgram -> rc=%d prog=%p\n", rc, prog);
    if (rc) { printf("  error: %s\n", pErrStr ? pErrStr(rc) : "?"); return 1; }

    {
        const char *opts[] = { "--gpu-architecture=compute_90", "-default-device" };
        rc = pCompile(prog, 2, opts);
        printf("nvrtcCompileProgram -> rc=%d (%s)\n", rc, pErrStr ? pErrStr(rc) : "?");
        if (pLogSize && pLog && pLogSize(prog, &log_size) == 0 && log_size > 1 && log_size < sizeof(log)) {
            pLog(prog, log);
            printf("  compile log: %s\n", log);
        }
    }

    if (!rc && pPTXSize && pPTX) {
        rc = pPTXSize(prog, &ptx_size);
        printf("nvrtcGetPTXSize -> rc=%d bytes=%llu\n", rc, (unsigned long long)ptx_size);
        if (!rc && ptx_size > 0) {
            /* PTX for this kernel is a few KB; a fixed buffer keeps the probe
             * allocation-free */
            static char ptx[256 * 1024];
            if (ptx_size > sizeof(ptx)) {
                printf("nvrtcGetPTX skipped: %llu bytes exceeds buffer\n",
                       (unsigned long long)ptx_size);
            } else {
                rc = pPTX(prog, ptx);
                printf("nvrtcGetPTX -> rc=%d first line: %.40s\n", rc, ptx);
            }
        }
    }
    if (!rc && pCUBINSize) {
        rc = pCUBINSize(prog, &cubin_size);
        printf("nvrtcGetCUBINSize -> rc=%d bytes=%llu (0 means arch mismatch, PTX still valid)\n",
               rc, (unsigned long long)cubin_size);
    }

    if (pDestroy) { nvrtcResult d = pDestroy(&prog); printf("nvrtcDestroyProgram -> rc=%d\n", d); }
    printf("RESULT: %s\n", ptx_size > 0 ? "PASS" : "FAIL");
    return ptx_size > 0 ? 0 : 2;
}
