/* qt_show_hook: ask the application's own Qt to show its windows.
 *
 * The application creates its document window and never shows it: the QML
 * declares `visible: false` and the vendor commented out the line that would
 * set it true, so QWindow::setVisible(true) never runs. win32-level fixes
 * (ShowWindow, or mapping the X11 window) only map the window: Qt still
 * considers it hidden, so its render loop never runs and the window stays black.
 *
 * This module is loaded into the process before its entry point by the patched
 * wine loader (WINEPRELOAD_DLL). A watcher thread finds one of the app's
 * top-level windows (FindWindowEx is answered by the wineserver, so it sees
 * other threads' windows) and subclasses its window procedure. A private
 * message posted to that window then runs the Qt code on the GUI thread,
 * which is mandatory: Qt objects are thread-affine, and show() from any other
 * thread deadlocks while creating the platform window.
 *
 *   WINEPRELOAD_DLL=C:\path\to\qt_show_hook.dll
 *   WINSHOW_IMAGE   image name substring to act on (default "topaz")
 *   WINSHOW_LOG     log path (default %TEMP%\qt_show_hook.log)
 *   WINSHOW_ROUNDS  polls before giving up (default 240, 500 ms each)
 */
#include <windows.h>
#include <psapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void (*request_update_fn)(void *window);
typedef int (*window_type_fn)(void *window);
typedef unsigned long long (*win_id_fn)(void *window);
typedef int (*is_visible_fn)(void *window);
typedef int (*width_fn)(void *window);
typedef int (*height_fn)(void *window);

static char g_log[MAX_PATH];
static request_update_fn p_request_update;
static int g_shown;
static void (*p_show)(void *window);
static void (*p_all_windows)(void *ret);
static window_type_fn p_window_type;
static win_id_fn p_win_id;
static is_visible_fn p_is_visible;
static width_fn p_width;
static height_fn p_height;
static volatile LONG g_show_done;

static HWND g_hwnd;
static WNDPROC g_old_proc;

#define WM_TOPAZ_SHOW (WM_APP + 0x51)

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

static int resolve_qt(void)
{
    HMODULE gui;

    if (p_all_windows) return 1;
    gui = GetModuleHandleA("Qt6Gui.dll");
    if (!gui) return 0;
    p_show = (void (*)(void *))GetProcAddress(gui, "?show@QWindow@@QEAAXXZ");
    p_request_update = (request_update_fn)GetProcAddress(gui, "?requestUpdate@QWindow@@QEAAXXZ");
    p_all_windows = (void (*)(void *))GetProcAddress(gui, "?allWindows@QGuiApplication@@SA?AV?$QList@PEAVQWindow@@@@XZ");
    p_window_type = (window_type_fn)GetProcAddress(gui, "?type@QWindow@@QEBA?AW4WindowType@Qt@@XZ");
    p_win_id = (win_id_fn)GetProcAddress(gui, "?winId@QWindow@@QEBA_KXZ");
    p_is_visible = (is_visible_fn)GetProcAddress(gui, "?isVisible@QWindow@@QEBA_NXZ");
    p_width = (width_fn)GetProcAddress(gui, "?width@QWindow@@QEBAHXZ");
    p_height = (height_fn)GetProcAddress(gui, "?height@QWindow@@QEBAHXZ");
    logf_("qt resolved show=%p allWindows=%p type=%p winId=%p visible=%p size=%p/%p",
          (void *)p_show, (void *)p_all_windows, (void *)p_window_type, (void *)p_win_id,
          (void *)p_is_visible, (void *)p_width, (void *)p_height);
    return p_show && p_all_windows && p_window_type && p_win_id && p_is_visible &&
           p_width && p_height;
}

/* Calling into Qt must not touch a bogus pointer: every candidate is first
 * checked to live inside memory the process has committed. */
static int readable(const void *ptr, size_t size)
{
    MEMORY_BASIC_INFORMATION info;
    const char *p = (const char *)ptr;
    const char *end = p + size;

    if (!ptr || (ULONG_PTR)ptr < 0x10000) return 0;
    while (p < end)
    {
        if (!VirtualQuery(p, &info, sizeof(info))) return 0;
        if (info.State != MEM_COMMIT) return 0;
        if (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
        p = (const char *)info.BaseAddress + info.RegionSize;
    }
    return 1;
}

static int in_qt_module(const void *ptr)
{
    static const char *names[] = { "Qt6Gui.dll", "Qt6Quick.dll", "Qt6QuickControls2.dll", "Qt6Core.dll" };
    unsigned int i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
    {
        HMODULE module = GetModuleHandleA(names[i]);
        MODULEINFO info;
        const char *base, *p = (const char *)ptr;

        if (!module) continue;
        if (!GetModuleInformation(GetCurrentProcess(), module, &info, sizeof(info))) continue;
        base = (const char *)info.lpBaseOfDll;
        if (p >= base && p < base + info.SizeOfImage) return 1;
    }
    return 0;
}

/* Runs on the GUI thread. QList<QWindow*> comes back by value as a
 * QArrayDataPointer<QWindow*>: { Data *header; QWindow **elements; size }. */
static void show_windows(void)
{
    unsigned char ret[32] = {0};
    void *header;
    void **elements;
    long long size;
    long long i;
    int shown = 0;

    p_all_windows(ret);
    header = *(void **)ret;
    elements = *(void ***)(ret + 8);
    size = *(long long *)(ret + 16);
    logf_("gui: list header=%p elements=%p size=%lld", header, (void *)elements, size);
    if (size < 1 || size > 256) return;
    if (!readable(elements, (size_t)(size * 8))) return;
    for (i = 0; i < size; i++)
    {
        void *window = elements[i];
        int type, visible, width, height;
        unsigned long long wid;

        if (!readable(window, 16)) continue;
        if (!in_qt_module(*(void **)window)) continue;
        type = p_window_type(window);
        if (type != 1) continue; /* Qt::Window: the document / main windows */
        visible = !!p_is_visible(window);
        width = p_width(window);
        height = p_height(window);
        logf_("gui: i=%lld %p type=%d visible=%d %dx%d", i, window, type, visible, width, height);
        if (visible || width < 640 || height < 480) continue;
        p_show(window); /* creates the platform window and starts the render loop */
        if (p_request_update) p_request_update(window);
        shown++;
        wid = p_win_id(window);
        logf_("  -> shown winId=0x%llx visible=%d", wid,
              wid ? IsWindowVisible((HWND)(ULONG_PTR)wid) : -1);
    }
    if (shown)
    {
        g_shown += shown;
        InterlockedExchange(&g_show_done, 1);
    }
}

static LRESULT CALLBACK app_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    static int entries;

    if (msg == WM_TOPAZ_SHOW && entries < 3)
        logf_("app_proc entered (call %d)", ++entries);
    if (msg == WM_TOPAZ_SHOW && !g_show_done)
    {
        show_windows();
        if (g_show_done)
        {
            if (g_old_proc) SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)g_old_proc);
            return 0;
        }
    }
    return CallWindowProcW(g_old_proc, hwnd, msg, wparam, lparam);
}

/* FindWindowEx is answered by the wineserver (get_class_windows), unlike
 * EnumWindows walking, so it sees the app's other-thread windows from here. */
static HWND find_our_window(const WCHAR *title)
{
    HWND hwnd = NULL;

    while ((hwnd = FindWindowExW(NULL, hwnd, NULL, title)) != NULL)
    {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == GetCurrentProcessId()) return hwnd;
    }
    return NULL;
}

static void subclass_and_post(void)
{
    DWORD pid = 0, tid;
    LRESULT ret;
    static int sends;

    if (g_show_done) return;
    if (!g_hwnd)
    {
        g_hwnd = find_our_window(L"Video 1 - Untitled");
        if (!g_hwnd) g_hwnd = find_our_window(L"Topaz Video");
        if (!g_hwnd)
        {
            logf_("no app window found yet");
            return;
        }
        tid = GetWindowThreadProcessId(g_hwnd, &pid);
        g_old_proc = (WNDPROC)SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)app_proc);
        logf_("subclassed hwnd=%p pid=%lu tid=%lu oldproc=%p err=%lu",
              (void *)g_hwnd, pid, tid, (void *)g_old_proc, GetLastError());
        if (!g_old_proc) { g_hwnd = NULL; return; }
    }
    sends++;
    {
        DWORD_PTR result = 0;
        BOOL ok = SendMessageTimeoutW(g_hwnd, WM_TOPAZ_SHOW, 0, 0,
                                      SMTO_ABORTIFHUNG | SMTO_BLOCK, 2000, &result);
        ret = (LRESULT)result;
        if (sends <= 5)
            logf_("send#%d ok=%d result=%ld err=%lu hung=%d done=%ld",
                  sends, ok, (long)ret, GetLastError(), IsHungAppWindow(g_hwnd),
                  (long)g_show_done);
    }
}

static DWORD WINAPI watch(LPVOID unused)
{
    int round;
    DWORD rounds = 240;

    {
        char value[16];
        if (GetEnvironmentVariableA("WINSHOW_ROUNDS", value, sizeof(value)))
            rounds = (DWORD)atoi(value);
    }
    for (round = 0; round < (int)rounds; round++)
    {
        if (g_show_done) break;
        if (resolve_qt()) subclass_and_post();
        Sleep(500);
    }
    if (g_hwnd && g_old_proc && !g_show_done)
    {
        SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)g_old_proc);
        logf_("restored wndproc on hwnd=%p", (void *)g_hwnd);
    }
    logf_("done: shown=%d hwnd=%p done=%ld", g_shown, (void *)g_hwnd, (long)g_show_done);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    HANDLE thread;

    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    DisableThreadLibraryCalls(instance);

    if (!GetEnvironmentVariableA("WINSHOW_LOG", g_log, sizeof(g_log)))
    {
        GetTempPathA(sizeof(g_log), g_log);
        strncat(g_log, "qt_show_hook.log", sizeof(g_log) - strlen(g_log) - 1);
    }
    if (!image_matches()) return TRUE;

    logf_("attach pid=%lu", GetCurrentProcessId());
    thread = CreateThread(NULL, 0, watch, NULL, 0, NULL);
    if (!thread) logf_("CreateThread failed: %lu", GetLastError());
    else
    {
        logf_("thread started");
        CloseHandle(thread);
    }
    return TRUE;
}
