/* winshow_hook: show the application's own document window from inside its
 * process.
 *
 * Topaz Video creates its 1920x1080 document window and then never calls
 * ShowWindow on it, so win32 keeps the window hidden and Qt never runs a paint
 * pass for it: the X window stays unmapped, or a black rectangle if it is
 * mapped from outside.
 *
 * Nothing outside the process can fix that. Wine handles are per-process (two
 * different windows in two processes both report handle 0x1003c), so a
 * cross-process ShowWindow targets the wrong window, and mapping the X11 window
 * directly only changes X server state without telling win32.
 *
 * This module is loaded into the target process before its entry point by the
 * patched wine loader (WINEPRELOAD_DLL) and then does the win32 call the
 * application does not do. It runs from a window timer rather than a thread,
 * because the target pumps messages while a thread created during loader
 * initialisation stalled there; the timer callback runs on the target's own
 * main thread, which is where windows must be enumerated anyway.
 *
 *   WINEPRELOAD_DLL=C:\path\to\winshow_hook.dll
 *   WINSHOW_IMAGE   image name substring to act on (default "topaz")
 *   WINSHOW_LOG     log path (default %TEMP%\winshow_hook.log)
 *   WINSHOW_ROUNDS  timer rounds before giving up (default 600, 500 ms each)
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define MAX_WINDOWS 4096
#define DONE_WINDOWS 6 /* document window, host and title surfaces */

static char g_log[MAX_PATH];
static int g_shown;
static int g_rounds;
static int g_total;
static UINT_PTR g_timer;

static void logf_(const char *fmt, ...)
{
    char line[512];
    va_list args;
    int n;
    HANDLE file;
    DWORD written;

    va_start(args, fmt);
    n = vsnprintf(line, sizeof(line) - 3, fmt, args);
    va_end(args);
    if (n < 0) return;
    if (n > (int)sizeof(line) - 3) n = (int)sizeof(line) - 3;
    line[n++] = '\r';
    line[n++] = '\n';

    if (!g_log[0]) return;
    file = CreateFileA(g_log, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                       NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    WriteFile(file, line, (DWORD)n, &written, NULL);
    CloseHandle(file);
}

static int image_matches(void)
{
    char exe[MAX_PATH] = {0};
    char filter[64] = "topaz";
    char *base;
    int i;

    GetEnvironmentVariableA("WINSHOW_IMAGE", filter, sizeof(filter));
    if (!GetModuleFileNameA(NULL, exe, sizeof(exe) - 1)) return 0;
    base = exe;
    for (i = 0; exe[i]; i++)
        if (exe[i] == '\\') base = exe + i + 1;
    for (i = 0; filter[i]; i++)
        if (filter[i] >= 'A' && filter[i] <= 'Z') filter[i] += 'a' - 'A';
    for (i = 0; base[i]; i++)
        if (base[i] >= 'A' && base[i] <= 'Z') base[i] += 'a' - 'A';
    return strstr(base, filter) != NULL;
}

/* Show one window, after showing any hidden ancestors: a child of a hidden host
 * stays invisible no matter what is done to the child. */
static void show_with_ancestors(HWND hwnd)
{
    HWND ancestor;
    HWND chain[16];
    int count = 0;
    int i;

    for (ancestor = GetParent(hwnd); ancestor && count < 16; ancestor = GetParent(ancestor))
        chain[count++] = ancestor;
    for (i = count - 1; i >= 0; i--)
    {
        if (IsWindowVisible(chain[i])) continue;
        ShowWindow(chain[i], SW_SHOWNORMAL);
        logf_("  showed ancestor %p -> visible=%d", (void *)chain[i], IsWindowVisible(chain[i]));
    }
    ShowWindow(hwnd, SW_SHOWNORMAL);
    SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0,
                 SWP_SHOWWINDOW | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    logf_("  showed %p -> visible=%d", (void *)hwnd, IsWindowVisible(hwnd));
    if (IsWindowVisible(hwnd)) g_shown++;
}

static void walk(HWND parent, int depth)
{
    HWND child = NULL;
    int guard = 0;

    if (depth > 8) return;
    while ((child = FindWindowExA(parent, child, NULL, NULL)) != NULL && guard++ < MAX_WINDOWS)
    {
        RECT rect;

        if (GetWindowRect(child, &rect))
        {
            if (rect.right - rect.left >= 640 && rect.bottom - rect.top >= 480)
            {
                char title[256] = {0};
                char cls[128] = {0};

                GetWindowTextA(child, title, sizeof(title) - 1);
                GetClassNameA(child, cls, sizeof(cls) - 1);
                logf_("window %p %ldx%ld visible=%d class=\"%s\" title=\"%s\"",
                      (void *)child, rect.right - rect.left, rect.bottom - rect.top,
                      IsWindowVisible(child), cls, title);
                if (!IsWindowVisible(child)) show_with_ancestors(child);
            }
        }
        walk(child, depth + 1);
    }
}

static BOOL CALLBACK visit(HWND hwnd, LPARAM lparam)
{
    RECT rect;
    int *visited = (int *)lparam;

    if (++(*visited) > MAX_WINDOWS) return FALSE;
    if (!GetWindowRect(hwnd, &rect)) return TRUE;
    if (rect.right - rect.left < 640 || rect.bottom - rect.top < 480) return TRUE;
    if (!IsWindowVisible(hwnd)) show_with_ancestors(hwnd);
    return TRUE;
}

static VOID CALLBACK on_timer(HWND hwnd, UINT msg, UINT_PTR id, DWORD tick)
{
    int visited = 0;

    g_shown = 0;
    g_rounds++;
    if (g_rounds <= 3) logf_("tick %d enter", g_rounds);
    EnumWindows(visit, (LPARAM)&visited);
    if (g_rounds <= 3) logf_("tick %d enum done visited=%d", g_rounds, visited);
    walk(GetDesktopWindow(), 0);
    if (g_rounds <= 3) logf_("tick %d walk done showed=%d", g_rounds, g_shown);
    g_total += g_shown;
    if (g_shown) logf_("round %d: showed %d window(s)", g_rounds, g_shown);
    if (g_total >= DONE_WINDOWS || g_rounds > 600)
    {
        KillTimer(NULL, id);
        g_timer = 0;
        logf_("done: showed %d window(s) in %d round(s)", g_total, g_rounds);
    }
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(instance);

    if (!GetEnvironmentVariableA("WINSHOW_LOG", g_log, sizeof(g_log)))
    {
        GetTempPathA(sizeof(g_log), g_log);
        strncat(g_log, "winshow_hook.log", sizeof(g_log) - strlen(g_log) - 1);
    }

    if (!image_matches()) return TRUE;

    logf_("attach pid=%lu", GetCurrentProcessId());
    g_timer = SetTimer(NULL, 0, 500, on_timer);
    if (!g_timer) logf_("SetTimer failed: %lu", GetLastError());
    else logf_("timer armed");
    return TRUE;
}
