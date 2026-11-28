/* windowtest: does this wine session actually show a window and keep
 * repainting it?
 *
 * The app's window is created but never made visible, so the question "is the
 * app at fault, or is windowing broken in this session" needs a control whose
 * only job is to show and animate. This probe creates an ordinary top-level
 * window with WS_VISIBLE, paints a moving bar from a 30 ms timer, and prints
 * the frame counter, so a screenshot pair can prove whether pixels change over
 * time (animation) rather than merely appearing once.
 *
 *   wine windowtest.exe [seconds]
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

static volatile LONG frames;
static int width = 640, height = 400;

static void paint( HWND hwnd )
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint( hwnd, &ps );
    RECT rc;
    HBRUSH back = CreateSolidBrush( RGB( 24, 32, 48 ) );
    HBRUSH bar = CreateSolidBrush( RGB( 220, 60, 40 ) );
    int phase, x;

    GetClientRect( hwnd, &rc );
    FillRect( dc, &rc, back );

    /* a bar whose position depends on the frame counter: two screenshots taken
     * seconds apart differ only if the window really repaints */
    phase = (int)( frames % 100 );
    x = ( rc.right - 80 ) * phase / 100;
    SetRect( &rc, x, rc.bottom / 3, x + 80, rc.bottom * 2 / 3 );
    FillRect( dc, &rc, bar );
    SetBkMode( dc, TRANSPARENT );
    SetTextColor( dc, RGB( 240, 240, 240 ) );
    TextOutA( dc, 16, 16, "topaz-linux window probe", 24 );

    DeleteObject( back );
    DeleteObject( bar );
    EndPaint( hwnd, &ps );
}

static LRESULT CALLBACK proc( HWND hwnd, UINT msg, WPARAM wp, LPARAM lp )
{
    switch (msg)
    {
    case WM_TIMER:
        InterlockedIncrement( &frames );
        InvalidateRect( hwnd, NULL, FALSE );
        return 0;
    case WM_PAINT:
        paint( hwnd );
        return 0;
    case WM_DESTROY:
        PostQuitMessage( 0 );
        return 0;
    }
    return DefWindowProcA( hwnd, msg, wp, lp );
}

int main( int argc, char **argv )
{
    WNDCLASSA wc = {0};
    HWND hwnd;
    MSG msg;
    int seconds = argc > 1 ? atoi( argv[1] ) : 20;
    DWORD start, last_report;

    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleA( NULL );
    wc.lpszClassName = "topaz_window_probe";
    wc.hCursor = LoadCursorA( NULL, IDC_ARROW );
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassA( &wc );

    hwnd = CreateWindowExA( 0, wc.lpszClassName, "window probe", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                            CW_USEDEFAULT, CW_USEDEFAULT, width, height, NULL, NULL,
                            wc.hInstance, NULL );
    if (!hwnd)
    {
        printf( "RESULT: FAIL CreateWindowEx error=%lu\n", GetLastError() );
        return 1;
    }
    ShowWindow( hwnd, SW_SHOW );
    UpdateWindow( hwnd );
    SetTimer( hwnd, 1, 30, NULL );

    printf( "hwnd=%p visible=%d\n", (void *)hwnd, IsWindowVisible( hwnd ) );
    fflush( stdout );

    start = last_report = GetTickCount();
    while (GetTickCount() - start < (DWORD)seconds * 1000)
    {
        while (PeekMessageA( &msg, NULL, 0, 0, PM_REMOVE ))
        {
            if (msg.message == WM_QUIT) goto done;
            TranslateMessage( &msg );
            DispatchMessageA( &msg );
        }
        if (GetTickCount() - last_report > 2000)
        {
            last_report = GetTickCount();
            printf( "frames=%ld\n", (long)frames );
            fflush( stdout );
        }
        Sleep( 5 );
    }

done:
    printf( "RESULT: %s frames=%ld\n", frames > 10 ? "PASS" : "FAIL", (long)frames );
    DestroyWindow( hwnd );
    return frames > 10 ? 0 : 1;
}
