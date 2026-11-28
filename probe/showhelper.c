/* showhelper: force-show the app's document window and report whether Qt then
 * renders.
 *
 * Topaz Video creates its 1920x1080 document window and never calls
 * ShowWindow on it (Win32 trace: NtUserCreateWindowEx for the window, then no
 * show_window entry for its handle, while a control probe in the same session
 * shows and animates a window normally). That leaves two possibilities: the
 * window contents would render fine and only the show call is missing, or the
 * scene graph is broken anyway. This decides it by showing the window from the
 * outside - a cross-process ShowWindow is allowed - so the answer does not
 * depend on reading the app's compiled QML.
 *
 * Only windows of processes whose image name matches the filter are touched, so
 * it cannot interfere with unrelated windows on the desktop.
 *
 *   showhelper.exe [image-substring] [seconds]
 */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static const char *filter = "Topaz Video.exe";
static int min_width = 1200, min_height = 700;

static int matches( DWORD pid )
{
    char path[MAX_PATH];
    char *base;
    HANDLE proc;
    DWORD size = sizeof(path);

    proc = OpenProcess( PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid );
    if (!proc) return 0;
    if (!QueryFullProcessImageNameA( proc, 0, path, &size ))
    {
        CloseHandle( proc );
        return 0;
    }
    CloseHandle( proc );
    base = strrchr( path, '\\' );
    base = base ? base + 1 : path;
    return strstr( base, filter ) != NULL;
}

static BOOL CALLBACK visit( HWND hwnd, LPARAM ignored )
{
    DWORD pid = 0;
    RECT rc;
    char title[128];

    (void)ignored;
    GetWindowThreadProcessId( hwnd, &pid );
    if (!pid || !matches( pid )) return TRUE;
    if (!GetClientRect( hwnd, &rc )) return TRUE;
    if (rc.right - rc.left < min_width || rc.bottom - rc.top < min_height) return TRUE;
    if (IsWindowVisible( hwnd )) return TRUE;

    GetWindowTextA( hwnd, title, sizeof(title) );
    printf( "show %p pid=%lu %ldx%ld \"%s\"\n", (void *)hwnd, (unsigned long)pid,
            rc.right - rc.left, rc.bottom - rc.top, title );
    fflush( stdout );

    ShowWindow( hwnd, SW_SHOWNORMAL );
    SetWindowPos( hwnd, HWND_TOP, 0, 0, 0, 0,
                  SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE );
    UpdateWindow( hwnd );
    return TRUE;
}

int main( int argc, char **argv )
{
    DWORD start;
    int seconds = 30;
    int passes = 0;

    if (argc > 1) filter = argv[1];
    if (argc > 2) seconds = atoi( argv[2] );
    start = GetTickCount();

    for (passes = 0; GetTickCount() - start < (DWORD)seconds * 1000; passes++)
    {
        EnumWindows( visit, 0 );
        Sleep( 500 );
    }
    printf( "RESULT: passes=%d\n", passes );
    return 0;
}
