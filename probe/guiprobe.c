/* Print the GUI state wine reports for the Topaz window's UI thread.
 *
 * Diagnoses the shifted-click bug: process_mouse_message() in win32u skips
 * screen_to_client() for a thread in GUI_INMENUMODE, which would leave screen
 * coordinates in lParam. This shows whether the window thread is in that
 * state, plus the window rect / client origin wine believes in.
 *
 * Usage: guiprobe.exe ["window title"]
 *        guiprobe.exe --move <x> <y>     move the window via SetWindowPos first
 *                                        (in-sync geometry: wine asks the host)
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main( int argc, char **argv )
{
    const WCHAR *title = argc > 1 ? NULL : L"Video 1 - Default";
    WCHAR title_buf[256];
    HWND hwnd;
    DWORD pid = 0, tid;
    GUITHREADINFO gti = {0};
    RECT rect;
    POINT origin = {0, 0};

    if (argc > 3 && !strcmp( argv[1], "--move" )) {
        MultiByteToWideChar( CP_ACP, 0, "Video 1 - Default", -1, title_buf, 256 );
        title = title_buf;
        hwnd = FindWindowW( NULL, title );
        if (!hwnd) {
            printf( "RESULT: FAIL window not found\n" );
            return 1;
        }
        if (!SetWindowPos( hwnd, NULL, atoi( argv[2] ), atoi( argv[3] ), 0, 0,
                           SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE )) {
            printf( "RESULT: FAIL SetWindowPos error=%lu\n", GetLastError() );
            return 1;
        }
        printf( "moved to (%s,%s)\n", argv[2], argv[3] );
    }
    else if (argc > 1) {
        MultiByteToWideChar( CP_ACP, 0, argv[1], -1, title_buf, 256 );
        title = title_buf;
    }

    hwnd = FindWindowW( NULL, title );
    if (!hwnd) {
        printf( "RESULT: FAIL window not found\n" );
        return 1;
    }
    tid = GetWindowThreadProcessId( hwnd, &pid );
    gti.cbSize = sizeof(gti);
    if (!GetGUIThreadInfo( tid, &gti )) {
        printf( "RESULT: FAIL GetGUIThreadInfo error=%lu\n", GetLastError() );
        return 1;
    }

    printf( "hwnd=%p pid=%lu tid=%lu\n", (void *)hwnd, pid, tid );
    printf( "flags=0x%lx%s%s%s\n", (unsigned long)gti.flags,
            (gti.flags & GUI_INMENUMODE) ? " GUI_INMENUMODE" : "",
            (gti.flags & GUI_INMOVESIZE) ? " GUI_INMOVESIZE" : "",
            (gti.flags & GUI_SYSTEMMENUMODE) ? " GUI_SYSTEMMENUMODE" : "" );
    printf( "active=%p focus=%p capture=%p menu_owner=%p movesize=%p caret=%p\n",
            (void *)gti.hwndActive, (void *)gti.hwndFocus, (void *)gti.hwndCapture,
            (void *)gti.hwndMenuOwner, (void *)gti.hwndMoveSize, (void *)gti.hwndCaret );

    {
        LONG style = GetWindowLongW( hwnd, GWL_STYLE );
        LONG ex_style = GetWindowLongW( hwnd, GWL_EXSTYLE );
        printf( "style=0x%08lx%s%s%s%s%s%s exstyle=0x%08lx%s%s%s\n",
                (unsigned long)style,
                (style & WS_CAPTION) == WS_CAPTION ? " WS_CAPTION" : "",
                (style & WS_THICKFRAME) ? " WS_THICKFRAME" : "",
                (style & WS_POPUP) ? " WS_POPUP" : "",
                (style & WS_CHILD) ? " WS_CHILD" : "",
                (style & WS_SYSMENU) ? " WS_SYSMENU" : "",
                (style & WS_VISIBLE) ? " WS_VISIBLE" : "",
                (unsigned long)ex_style,
                (ex_style & WS_EX_APPWINDOW) ? " WS_EX_APPWINDOW" : "",
                (ex_style & WS_EX_TOOLWINDOW) ? " WS_EX_TOOLWINDOW" : "",
                (ex_style & WS_EX_LAYERED) ? " WS_EX_LAYERED" : "" );
    }
    GetWindowRect( hwnd, &rect );
    ClientToScreen( hwnd, &origin );
    printf( "window_rect=(%ld,%ld)-(%ld,%ld) client_origin=(%ld,%ld)\n",
            (long)rect.left, (long)rect.top, (long)rect.right, (long)rect.bottom,
            (long)origin.x, (long)origin.y );
    return 0;
}
