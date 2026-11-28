/* Force-show an existing HWND from another process.
 * Usage: win_show.exe <hwnd_hex> [x y w h] */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    HWND h;
    RECT r;

    if (argc < 2) { printf("usage: win_show.exe <hwnd> [x y w h] | <hwnd> hide\n"); return 2; }
    h = (HWND)(ULONG_PTR)strtoull(argv[1], NULL, 16);
    if (!IsWindow(h)) { printf("no such window %p\n", (void *)h); return 1; }

    if (argc >= 3 && strcmp(argv[2], "hide") == 0) {
        ShowWindow(h, SW_HIDE);
        printf("hidden %p vis=%d\n", (void *)h, IsWindowVisible(h));
        return 0;
    }

    if (argc >= 6) {
        SetWindowPos(h, HWND_TOP, atoi(argv[2]), atoi(argv[3]),
                     atoi(argv[4]), atoi(argv[5]),
                     SWP_NOACTIVATE);
    }
    ShowWindow(h, SW_SHOWNORMAL);
    SetForegroundWindow(h);
    GetWindowRect(h, &r);
    printf("shown %p %ldx%ld@%ld,%ld vis=%d\n", (void *)h,
           (long)(r.right - r.left), (long)(r.bottom - r.top),
           (long)r.left, (long)r.top, IsWindowVisible(h));
    return 0;
}
