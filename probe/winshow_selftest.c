/* winshow_selftest: a window that starts hidden, to prove the preload hook can
 * show a window in a target process.
 *
 * The application being instrumented creates its window and never shows it, so
 * a controlled target is needed to tell "the hook cannot show windows" apart
 * from "the application's window is not reachable this way".
 *
 *   WINEPRELOAD_DLL=...\winshow_hook.dll WINSHOW_IMAGE=winshow_selftest \
 *   wine winshow_selftest.exe
 */
#include <windows.h>
#include <stdio.h>

static const char g_class[] = "WinshowSelftestClass";

static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_PAINT)
    {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        HBRUSH brush = CreateSolidBrush(RGB(0, 160, 200));
        FillRect(dc, &ps.rcPaint, brush);
        DeleteObject(brush);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

int main(void)
{
    WNDCLASSA cls = {0};
    HWND hwnd;
    MSG msg;
    int i;

    cls.lpfnWndProc = proc;
    cls.hInstance = GetModuleHandleA(NULL);
    cls.lpszClassName = g_class;
    RegisterClassA(&cls);

    hwnd = CreateWindowExA(0, g_class, "winshow selftest", WS_OVERLAPPEDWINDOW,
                           100, 100, 800, 600, NULL, NULL, cls.hInstance, NULL);
    printf("hwnd=%p visible-after-create=%d\n", (void *)hwnd, IsWindowVisible(hwnd));
    fflush(stdout);

    for (i = 0; i < 100; i++)
    {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (IsWindowVisible(hwnd))
        {
            printf("RESULT: window became visible after %d ms\n", i * 100);
            fflush(stdout);
            Sleep(3000);
            return 0;
        }
        Sleep(100);
    }
    printf("RESULT: window stayed hidden (hook did not run)\n");
    return 1;
}
