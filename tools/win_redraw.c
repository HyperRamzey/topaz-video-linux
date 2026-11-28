/* Force a repaint of an existing HWND from another process.
 * Usage: win_redraw.exe <hwnd_hex> [invalidate|erase|both] [nochildren]
 *
 * invalidate: RDW_INVALIDATE | RDW_UPDATENOW  (delivers WM_PAINT now)
 * erase:      RDW_ERASE | RDW_UPDATENOW       (WM_ERASEBKGND then WM_PAINT)
 * both:       RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW (default)
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
    HWND h;
    UINT flags = RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW;
    RECT r;

    if (argc < 2) { printf("usage: win_redraw.exe <hwnd> [invalidate|erase|both] [nochildren]\n"); return 2; }
    h = (HWND)(ULONG_PTR)strtoull(argv[1], NULL, 16);
    if (!IsWindow(h)) { printf("no such window %p\n", (void *)h); return 1; }

    if (argc >= 3) {
        if (!strcmp(argv[2], "invalidate")) flags = RDW_INVALIDATE | RDW_UPDATENOW;
        else if (!strcmp(argv[2], "erase")) flags = RDW_ERASE | RDW_UPDATENOW;
    }
    if (argc >= 4 && !strcmp(argv[3], "nochildren")) flags |= RDW_NOCHILDREN;

    GetWindowRect(h, &r);
    printf("redraw %p %ldx%ld @%ld,%ld flags=%#x\n", (void *)h,
           (long)(r.right - r.left), (long)(r.bottom - r.top),
           (long)r.left, (long)r.top, flags);
    SetLastError(0);
    if (!RedrawWindow(h, NULL, NULL, flags)) {
        printf("RedrawWindow failed: %lu\n", (unsigned long)GetLastError());
        return 1;
    }
    printf("ok\n");
    return 0;
}
