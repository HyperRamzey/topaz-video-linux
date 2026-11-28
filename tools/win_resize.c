/* Resize an existing HWND from another process, to test whether wine applies
 * SetWindowPos to Qt's embedded child windows. Usage: win_resize.exe <hwnd> <w> <h> */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    HWND h;
    int w, hh;
    RECT before, after;

    if (argc < 4) {
        printf("usage: win_resize.exe <hwnd> <w> <h>\n");
        return 2;
    }
    h = (HWND)(ULONG_PTR)strtoull(argv[1], NULL, 16);
    w = atoi(argv[2]);
    hh = atoi(argv[3]);

    if (!IsWindow(h)) { printf("no such window %p\n", (void *)h); return 1; }
    GetWindowRect(h, &before);
    printf("before: %ldx%ld @%ld,%ld\n",
           (long)(before.right - before.left), (long)(before.bottom - before.top),
           (long)before.left, (long)before.top);
    SetLastError(0);
    if (!SetWindowPos(h, NULL, 0, 0, w, hh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) {
        printf("SetWindowPos failed: %lu\n", (unsigned long)GetLastError());
        return 1;
    }
    GetWindowRect(h, &after);
    printf("after:  %ldx%ld @%ld,%ld\n",
           (long)(after.right - after.left), (long)(after.bottom - after.top),
           (long)after.left, (long)after.top);
    return 0;
}
