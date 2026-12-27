/* grabber: a stand-in for a badly behaved game, used to test vwin.
 *
 * It opens a window and, many times a second, moves the pointer, confines
 * it, hides it, reads it back and tries to take the focus.  It refuses to
 * run unless the vwin DLL is loaded, and only exercises the groups of calls
 * named in <flags> (the same bits as vwin's), so it can never touch the
 * real pointer or focus.
 *
 *   grabber.exe <report-file> <milliseconds> <flags>
 */
#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

#define F_POINTER 1
#define F_FOCUS   4

static int g_active;            /* what a game would believe */
static int g_activate_msgs, g_deactivate_msgs, g_killfocus_msgs, g_minimized_seen;
static int g_setfocus_msgs, g_activateapp_on, g_activateapp_off;

static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ACTIVATE:
        /* The usual game logic: active only if not minimized. */
        if (HIWORD(wp)) g_minimized_seen++;
        if (LOWORD(wp) == WA_INACTIVE) { g_active = 0; g_deactivate_msgs++; }
        else { g_active = !HIWORD(wp); g_activate_msgs++; }
        return 0;
    case WM_ACTIVATEAPP:
        if (wp) g_activateapp_on++; else g_activateapp_off++;
        return 0;
    case WM_SETFOCUS:
        g_setfocus_msgs++;
        return 0;
    case WM_KILLFOCUS:
        g_killfocus_msgs++;
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

int main(int argc, char **argv)
{
    WNDCLASSA wc = {0};
    HWND hwnd, splash = NULL;
    MSG msg;
    DWORD start, run_ms;
    int flags;
    int sets = 0, reads_matched = 0, info_matched = 0, clips = 0, clip_matched = 0;
    int clamp_ok = -1, fg_is_me = 0, fg_asked = 0, capture_ok = -1, focus_ok = -1;
    int sent_deactivate = 0;
    FILE *out;

    if (argc < 4) return 2;
    run_ms = (DWORD)atoi(argv[2]);
    flags = atoi(argv[3]);
    if (!GetModuleHandleA("vwin64.dll")) return 3;   /* never run unshimmed */

    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "vwin-grabber";
    RegisterClassA(&wc);
    /* With the focus shimmed, open the windows the way a game does: a splash that is
     * created visible, then the main window, each one shown and raised normally. */
    if (flags & F_FOCUS) {
        splash = CreateWindowExA(WS_EX_TOOLWINDOW, wc.lpszClassName, "splash", WS_POPUP | WS_VISIBLE,
                                 -32000, -32000, 32, 32, NULL, NULL, wc.hInstance, NULL);
        if (!splash || !IsWindowVisible(splash)) return 6;
        Sleep(50);
    }
    hwnd = CreateWindowExA(WS_EX_TOOLWINDOW | (splash ? 0 : WS_EX_NOACTIVATE), wc.lpszClassName, "grabber",
                           WS_POPUP, -32000, -32000, 320, 240, NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) return 4;
    ShowWindow(hwnd, splash ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (splash) {
        Sleep(50);
        BringWindowToTop(hwnd);
        Sleep(50);
        SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        Sleep(50);
        ShowWindow(hwnd, SW_MINIMIZE);
        ShowWindow(hwnd, SW_RESTORE);
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return 7;
        DestroyWindow(splash);
    }

    start = GetTickCount();
    while (GetTickCount() - start < run_ms) {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        /* Half way through, the window is told it was minimized and lost the focus. */
        if (!sent_deactivate && GetTickCount() - start > run_ms / 2) {
            SendMessageA(hwnd, WM_ACTIVATE, MAKEWPARAM(WA_ACTIVE, 1), 0);
            SendMessageA(hwnd, WM_ACTIVATEAPP, FALSE, 0);
            SendMessageA(hwnd, WM_ACTIVATE, WA_INACTIVE, 0);
            SendMessageA(hwnd, WM_KILLFOCUS, 0, 0);
            sent_deactivate = 1;
        }
        if (flags & F_POINTER) {
            POINT p = {0, 0};
            RECT want = {40, 40, 50, 50}, got = {0, 0, 0, 0};
            CURSORINFO ci;

            ClipCursor(&want);
            clips++;
            if (GetClipCursor(&got) && EqualRect(&want, &got)) clip_matched++;
            if (clamp_ok < 0) {         /* a confined pointer stays inside */
                SetCursorPos(500, 500);
                clamp_ok = GetCursorPos(&p) && p.x == 49 && p.y == 49;
            }
            SetCursorPos(45, 45);
            sets++;
            if (GetCursorPos(&p) && p.x == 45 && p.y == 45) reads_matched++;
            ci.cbSize = sizeof ci;
            if (GetCursorInfo(&ci) && ci.ptScreenPos.x == 45 && ci.ptScreenPos.y == 45)
                info_matched++;
            ShowCursor(FALSE);
        }
        if (flags & F_FOCUS) {
            fg_asked++;
            if (GetForegroundWindow() == hwnd && GetActiveWindow() == hwnd) fg_is_me++;
            if (fg_is_me == 1 && capture_ok < 0) {
                SetForegroundWindow(hwnd);
                SetActiveWindow(hwnd);
                SetCapture(hwnd);
                capture_ok = GetCapture() == hwnd;
                ReleaseCapture();
                capture_ok = capture_ok && GetCapture() == NULL;
                focus_ok = GetFocus() == hwnd;      /* defaults to the main window */
                SetFocus(hwnd);
                focus_ok = focus_ok && GetFocus() == hwnd;
            }
        }
        Sleep(5);
    }

    out = fopen(argv[1], "w");
    if (!out) return 5;
    fprintf(out,
            "{\"sets\": %d, \"reads_matched\": %d, \"info_matched\": %d, \"clips\": %d, "
            "\"clip_matched\": %d, \"clamp_ok\": %d, \"active\": %d, \"activate_msgs\": %d, "
            "\"deactivate_msgs\": %d, \"killfocus_msgs\": %d, \"minimized_seen\": %d, "
            "\"setfocus_msgs\": %d, \"activateapp_on\": %d, \"activateapp_off\": %d, "
            "\"fg_asked\": %d, \"fg_is_me\": %d, \"capture_ok\": %d, \"focus_ok\": %d}\n",
            sets, reads_matched, info_matched, clips, clip_matched, clamp_ok, g_active,
            g_activate_msgs, g_deactivate_msgs, g_killfocus_msgs, g_minimized_seen,
            g_setfocus_msgs, g_activateapp_on, g_activateapp_off, fg_asked, fg_is_me,
            capture_ok, focus_ok);
    fclose(out);
    DestroyWindow(hwnd);
    return 0;
}
