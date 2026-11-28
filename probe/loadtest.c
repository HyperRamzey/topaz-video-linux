#include <stdio.h>
#include <windows.h>
int main(void)
{
    const char *cands[] = {
        "nvrtc64_130_0.dll",
        "Z:\\home\\sanjxz\\work\\wine-build\\wine-master\\dlls\\nvrtc64_130_0\\x86_64-windows\\nvrtc64_130_0.dll",
        "nvcuda.dll",
    };
    unsigned i;
    for (i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        HMODULE m = LoadLibraryA(cands[i]);
        printf("%-40s -> %p err=%lu\n", i == 1 ? "absolute path" : cands[i], (void *)m, m ? 0 : GetLastError());
        if (m) {
            void *p = (void *)GetProcAddress(m, i == 2 ? "cuInit" : "nvrtcVersion");
            printf("    probe export -> %p\n", p);
        }
    }
    return 0;
}
