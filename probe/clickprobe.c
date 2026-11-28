/* Control experiment for the "shifted clicks" bug.
 *
 * Creates one ordinary top-level window at a caller-chosen screen position and
 * prints the client coordinates of every mouse move / button event wine
 * delivers, together with GetCursorPos at the time. That distinguishes a wine
 * coordinate-translation error (client coords wrong) from an application-layer
 * error (client coords right, app maps them wrong).
 *
 * Usage: clickprobe.exe <x> <y> [seconds]
 *   x, y   - requested position in wine virtual-screen coordinates (may be
 *            negative, e.g. -2650 for a monitor left of the primary one)
 *   secs   - run time before exiting (default 10)
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static int g_events;

static LRESULT CALLBACK wndproc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    switch (msg)
    {
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    {
        POINT cursor;
        RECT rect;
        const char *name = msg == WM_MOUSEMOVE ? "MOUSEMOVE" :
                           msg == WM_LBUTTONDOWN ? "LBUTTONDOWN" :
                           msg == WM_LBUTTONUP ? "LBUTTONUP" : "RBUTTONDOWN";

        GetCursorPos( &cursor );
        GetWindowRect( hwnd, &rect );
        printf( "EVENT %s client=(%d,%d) screen_lparam=(%d,%d) cursor=(%d,%d) "
                "window=(%ld,%ld)-(%ld,%ld)\n",
                name, (int)(short)LOWORD( lp ), (int)(short)HIWORD( lp ),
                (int)(short)LOWORD( lp ) + (int)rect.left,
                (int)(short)HIWORD( lp ) + (int)rect.top,
                (int)cursor.x, (int)cursor.y,
                (long)rect.left, (long)rect.top, (long)rect.right, (long)rect.bottom );
        fflush( stdout );
        g_events++;
        if (msg == WM_LBUTTONDOWN) PostQuitMessage( 0 );
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage( 0 );
        return 0;
    }
    return DefWindowProcW( hwnd, msg, wp, lp );
}

int main( int argc, char **argv )
{
    WNDCLASSW wc = {0};
    HWND hwnd;
    MSG msg;
    DWORD deadline;
    int x = argc > 1 ? atoi( argv[1] ) : 0;
    int y = argc > 2 ? atoi( argv[2] ) : 0;
    int seconds = argc > 3 ? atoi( argv[3] ) : 10;

    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW( NULL );
    wc.lpszClassName = L"ClickProbe";
    wc.hbrBackground = (HBRUSH)GetStockObject( WHITE_BRUSH );
    if (!RegisterClassW( &wc )) {
        printf( "RESULT: FAIL RegisterClass error=%lu\n", GetLastError() );
        return 1;
    }

    hwnd = CreateWindowExW( 0, L"ClickProbe", L"ClickProbe", WS_OVERLAPPEDWINDOW,
                            x, y, 640, 480, NULL, NULL, wc.hInstance, NULL );
    if (!hwnd) {
        printf( "RESULT: FAIL CreateWindowEx error=%lu\n", GetLastError() );
        return 1;
    }
    ShowWindow( hwnd, SW_SHOW );
    UpdateWindow( hwnd );

    {
        RECT rect;
        POINT cursor;
        GetWindowRect( hwnd, &rect );
        GetCursorPos( &cursor );
        printf( "hwnd=%p requested=(%d,%d) actual=(%ld,%ld)-(%ld,%ld) cursor=(%d,%d)\n",
                (void *)hwnd, x, y, (long)rect.left, (long)rect.top,
                (long)rect.right, (long)rect.bottom, (int)cursor.x, (int)cursor.y );
        fflush( stdout );
    }

    deadline = GetTickCount() + (DWORD)seconds * 1000;
    while (GetTickCount() < deadline) {
        while (PeekMessageW( &msg, NULL, 0, 0, PM_REMOVE )) {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage( &msg );
            DispatchMessageW( &msg );
        }
        Sleep( 10 );
    }

done:
    printf( "RESULT: %s events=%d\n", g_events > 0 ? "PASS" : "NO-EVENTS", g_events );
    return 0;
}
