/* Enumerate every top-level and child HWND in the running wine session,
 * with class, title, window/client rect and style. Used to identify which
 * Qt window is which when debugging the export-page layout. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void dump(HWND h, int depth)
{
    char cls[256], txt[256];
    RECT wr, cr;

    GetClassNameA(h, cls, sizeof cls);
    GetWindowTextA(h, txt, sizeof txt);
    GetWindowRect(h, &wr);
    GetClientRect(h, &cr);
    printf("%*s%p %-22s '%.40s' win=%ldx%ld@%ld,%ld client=%ldx%ld vis=%d style=%08lx parent=%p\n",
           depth * 2, "", (void *)h, cls, txt,
           (long)(wr.right - wr.left), (long)(wr.bottom - wr.top),
           (long)wr.left, (long)wr.top,
           (long)cr.right, (long)cr.bottom, IsWindowVisible(h),
           (unsigned long)GetWindowLongPtrA(h, GWL_STYLE), (void *)GetParent(h));
}

static BOOL CALLBACK child_cb(HWND h, LPARAM lp)
{
    dump(h, (int)lp);
    return TRUE;
}

static BOOL CALLBACK top_cb(HWND h, LPARAM lp)
{
    (void)lp;
    dump(h, 0);
    EnumChildWindows(h, child_cb, 1);
    return TRUE;
}

int main(int argc, char **argv)
{
    int i = 1;
    if (i + 1 < argc && strcmp(argv[i], "--delay") == 0) {
        Sleep((DWORD)atoi(argv[i + 1]));
        i += 2;
    }
    if (i + 1 < argc) {
        POINT pt;
        HWND hit, fg = GetForegroundWindow(), cap = GetCapture();
        pt.x = atoi(argv[i]);
        pt.y = atoi(argv[i + 1]);
        hit = WindowFromPoint(pt);
        printf("point (%ld,%ld): hit=%p vis=%d foreground=%p capture=%p\n",
               (long)pt.x, (long)pt.y, (void *)hit, IsWindowVisible(hit),
               (void *)fg, (void *)cap);
        for (HWND h = hit; h; h = GetParent(h))
            dump(h, 0);
        printf("---\n");
    }
    EnumWindows(top_cb, 0);
    return 0;
}
