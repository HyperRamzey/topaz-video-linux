/* winshow: ask win32 to show the app's document window, from another process in
 * the same wine session.
 *
 * Topaz Video creates its 1920x1080 document window and never calls ShowWindow
 * on it, so Qt keeps its scene graph idle and the window stays unpainted. Mapping
 * the X11 window directly is not enough: the X server maps it, but win32 still
 * believes the window is hidden, so no expose turns into a Qt paint, and the
 * result is a black rectangle.
 *
 * This does the call win32 can see: ShowWindow(SW_SHOW) plus SetWindowPos with
 * SWP_SHOWWINDOW on the app's top-level windows. A cross-process ShowWindow is
 * permitted, and only windows whose owning image name contains the filter are
 * touched, so unrelated desktop windows cannot be affected.
 *
 * EnumWindows deadlocked under wine once, so every path is bounded: a watchdog
 * thread terminates the process if enumeration does not finish in time, and the
 * enumeration itself stops after a fixed number of windows.
 *
 *   winshow.exe [image-substring] [seconds-to-watch]
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_WINDOWS 512

static const char *g_filter = "topaz";
static int g_found = 0;
static int g_shown = 0;

static void watchdog(void *arg)
{
    Sleep((DWORD)(uintptr_t)arg * 1000);
    fputs("winshow: watchdog expired\n", stderr);
    ExitProcess(3);
}

static int image_matches(HWND hwnd)
{
    DWORD pid = 0;
    HANDLE proc;
    char path[MAX_PATH] = {0};
    DWORD size = sizeof(path);
    char *base;
    int i;

    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return 0;
    proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return 0;
    if (!QueryFullProcessImageNameA(proc, 0, path, &size))
    {
        CloseHandle(proc);
        return 0;
    }
    CloseHandle(proc);

    base = strrchr(path, '\\');
    base = base ? base + 1 : path;
    for (i = 0; base[i]; i++)
        if (base[i] >= 'A' && base[i] <= 'Z') base[i] += 'a' - 'A';
    return strstr(base, g_filter) != NULL;
}

static int g_list;

static BOOL CALLBACK visit(HWND hwnd, LPARAM lparam)
{
    RECT rect;
    char title[256] = {0};
    int *visited = (int *)lparam;

    if (++(*visited) > MAX_WINDOWS) return FALSE;
    if (!GetWindowRect(hwnd, &rect)) return TRUE;
    GetWindowTextA(hwnd, title, sizeof(title) - 1);
    if (g_list)
    {
        printf("  seen hwnd=%p own=%d %ldx%ld \"%s\"\n", (void *)hwnd,
               image_matches(hwnd), rect.right - rect.left, rect.bottom - rect.top, title);
        fflush(stdout);
    }
    if (!image_matches(hwnd)) return TRUE;
    /* the document window is large; helper surfaces here are 0x0 or tiny */
    if (rect.right - rect.left < 640 || rect.bottom - rect.top < 480) return TRUE;
    g_found++;
    printf("hwnd=%p visible=%d %ldx%ld \"%s\"\n", (void *)hwnd,
           IsWindowVisible(hwnd), rect.right - rect.left, rect.bottom - rect.top, title);
    ShowWindow(hwnd, SW_SHOW);
    SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                 SWP_SHOWWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (IsWindowVisible(hwnd))
    {
        g_shown++;
        printf("  -> now visible=%d\n", IsWindowVisible(hwnd));
    }
    else
    {
        printf("  -> still hidden (win32 refused the show)\n");
    }
    return TRUE;
}

int main(int argc, char **argv)
{
    int visited = 0;

    DWORD limit = 45;
    HANDLE thread;

    if (argc > 1) g_filter = argv[1];
    if (argc > 3) g_list = atoi(argv[3]);
    {
        char station[128] = {0}, desk[128] = {0};
        DWORD n;
        GetUserObjectInformationA(GetProcessWindowStation(), UOI_NAME, station, sizeof(station), &n);
        GetUserObjectInformationA(GetThreadDesktop(GetCurrentThreadId()), UOI_NAME, desk, sizeof(desk), &n);
        printf("winsta=%s desktop=%s\n", station, desk);
        fflush(stdout);
    }
    if (argc > 2 && atoi(argv[2]) > 0) limit = (DWORD)atoi(argv[2]);
    thread = CreateThread(NULL, 0, (LPTHREAD_START_ROUTINE)watchdog,
                          (void *)(uintptr_t)limit, 0, NULL);
    if (thread) CloseHandle(thread);

    /* Poll: the usual launch order starts this watcher before the app, so the
     * window does not exist yet. Every round reports what it saw, and the loop
     * stops as soon as a window was actually shown. */
    {
        int round;
        for (round = 0; round < 200; round++)
        {
            visited = 0;
            g_found = g_shown = 0;
            EnumWindows(visit, (LPARAM)&visited);
            printf("round=%d visited=%d matched=%d shown=%d\n", round, visited, g_found, g_shown);
            fflush(stdout);
            g_list = 0;
            if (g_shown) return 0;
            Sleep(500);
        }
    }
    return 1;
}
