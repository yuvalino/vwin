/* vwin: a virtual window environment for one process.
 *
 * Loaded into a process before its first instruction runs.  It does nothing
 * unless the launcher has created the shared state block named
 * "Local\vwin-<pid>" and set flags in it, so loading this DLL by any other
 * route is inert.
 *
 * VWIN_POINTER      the process can no longer move, confine, hide or restyle
 *                   the real pointer.  Its calls succeed against a private,
 *                   virtual pointer that it reads back as if it were real.
 * VWIN_KEEP_ACTIVE  the process's top-level windows are told they are active
 *                   and never hear that they stopped being active.
 * VWIN_FOCUS        "which window has the focus / is in front / has the
 *                   mouse?" is answered with the process's own window, and
 *                   its attempts to take the real focus, foreground or mouse
 *                   capture succeed only virtually.
 * VWIN_FRAMES       every frame the program presents through DXGI can be
 *                   copied to shared memory on request (frames.c), so its
 *                   pictures can be read even while the display is off.
 *
 * Most hooked functions are replaced outright.  The few that still need the
 * original are system-call stubs, and call a private copy of the stub, so no
 * trampolines and no disassembler are needed.
 *
 * The set of functions and window messages covered, and several edge cases
 * (marked "ProtoInput:" below), follow ProtoInput by Ilyaki.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

#include "vwin.h"

typedef BOOL (WINAPI *GetCursorInfoFn)(CURSORINFO *);

static VwinState  g_local;        /* used when the mapping is missing */
VwinState *g = &g_local;
static HANDLE     g_map;
static LONG       g_cursor_count; /* virtual ShowCursor display count */
static HCURSOR    g_cursor;       /* virtual SetCursor value */
static HWND       g_focus;        /* virtual keyboard focus */
static HWND       g_capture;      /* virtual mouse capture */
static GetCursorInfoFn g_real_cursor_info; /* NULL: user32's own is unhooked */
static const char PROP_ORIG[] = "vwin.orig";
static const char PROP_SEEN[] = "vwin.seen";

#define COUNT(field) InterlockedIncrement((volatile LONG *)&g->field)

/* ---- pointer ----------------------------------------------------------- */

static BOOL real_cursor_info(CURSORINFO *ci)
{
    return g_real_cursor_info ? g_real_cursor_info(ci) : GetCursorInfo(ci);
}

static void clamp_to_clip(void)
{
    /* ProtoInput: a confined pointer cannot be put outside its rectangle. */
    if (!g->clip_set) return;
    if (g->virt_x < g->clip_l) g->virt_x = g->clip_l;
    if (g->virt_y < g->clip_t) g->virt_y = g->clip_t;
    if (g->virt_x > g->clip_r - 1) g->virt_x = g->clip_r - 1;
    if (g->virt_y > g->clip_b - 1) g->virt_y = g->clip_b - 1;
}

static BOOL WINAPI my_SetCursorPos(int x, int y)
{
    g->virt_x = x;
    g->virt_y = y;
    clamp_to_clip();
    g->virt_set = 1;
    COUNT(set_pos_blocked);
    return TRUE;
}

static BOOL WINAPI my_GetCursorPos(POINT *pt)
{
    if (!pt) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (g->virt_set) {
        pt->x = g->virt_x;
        pt->y = g->virt_y;
        COUNT(get_pos_faked);
        return TRUE;
    }
    /* Until the process moves its pointer, tell it the truth. */
    {
        CURSORINFO ci;
        ci.cbSize = sizeof ci;
        if (!real_cursor_info(&ci)) return FALSE;
        *pt = ci.ptScreenPos;
        return TRUE;
    }
}

/* ProtoInput: GetCursorInfo is a second way to read the position. */
static BOOL WINAPI my_GetCursorInfo(CURSORINFO *ci)
{
    if (!real_cursor_info(ci)) return FALSE;
    if (g->virt_set) {
        ci->ptScreenPos.x = g->virt_x;
        ci->ptScreenPos.y = g->virt_y;
        COUNT(get_pos_faked);
    }
    return TRUE;
}

static BOOL WINAPI my_ClipCursor(const RECT *rc)
{
    if (rc) {
        g->clip_l = rc->left;  g->clip_t = rc->top;
        g->clip_r = rc->right; g->clip_b = rc->bottom;
        g->clip_set = 1;
        if (g->virt_set) clamp_to_clip();
    } else {
        g->clip_set = 0;
    }
    COUNT(clip_blocked);
    return TRUE;
}

static BOOL WINAPI my_GetClipCursor(RECT *rc)
{
    if (!rc) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    if (g->clip_set) {
        rc->left = g->clip_l;  rc->top = g->clip_t;
        rc->right = g->clip_r; rc->bottom = g->clip_b;
    } else {
        rc->left   = GetSystemMetrics(SM_XVIRTUALSCREEN);
        rc->top    = GetSystemMetrics(SM_YVIRTUALSCREEN);
        rc->right  = rc->left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
        rc->bottom = rc->top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
    }
    return TRUE;
}

static int WINAPI my_ShowCursor(BOOL show)
{
    COUNT(show_cursor_blocked);
    return show ? InterlockedIncrement(&g_cursor_count)
                : InterlockedDecrement(&g_cursor_count);
}

static HCURSOR WINAPI my_SetCursor(HCURSOR cur)
{
    HCURSOR prev = g_cursor;
    g_cursor = cur;
    return prev;
}

/* ProtoInput: this one replaces the pointer image for the whole desktop. */
static BOOL WINAPI my_SetSystemCursor(HCURSOR cur, DWORD id)
{
    (void)id;
    if (cur) DestroyCursor(cur);   /* the real call takes ownership of it */
    COUNT(show_cursor_blocked);
    return TRUE;
}

/* ---- focus ------------------------------------------------------------- */

static HWND main_window(void)
{
    /* ProtoInput: the window may have been destroyed and made again. */
    HWND h = (HWND)(uintptr_t)g->main_hwnd;
    return (h && IsWindow(h)) ? h : NULL;
}

static HWND WINAPI my_GetForegroundWindow(void)
{
    COUNT(focus_faked);
    return main_window();
}

static HWND WINAPI my_GetFocus(void)
{
    COUNT(focus_faked);
    return (g_focus && IsWindow(g_focus)) ? g_focus : main_window();
}

static HWND WINAPI my_WindowFromPoint(POINT pt)
{
    (void)pt;
    COUNT(focus_faked);
    return main_window();
}

static HWND WINAPI my_GetCapture(void)
{
    COUNT(focus_faked);
    return (g_capture && IsWindow(g_capture)) ? g_capture : NULL;
}

static HWND WINAPI my_SetCapture(HWND hwnd)
{
    HWND prev = g_capture;
    g_capture = hwnd;
    COUNT(focus_blocked);
    return prev;
}

static BOOL WINAPI my_ReleaseCapture(void)
{
    g_capture = NULL;
    COUNT(focus_blocked);
    return TRUE;
}

static HWND WINAPI my_SetFocus(HWND hwnd)
{
    HWND prev = (g_focus && IsWindow(g_focus)) ? g_focus : main_window();
    g_focus = hwnd;
    COUNT(focus_blocked);
    return prev;
}

static HWND WINAPI my_SetActiveWindow(HWND hwnd)
{
    (void)hwnd;
    COUNT(focus_blocked);
    return main_window();
}

static BOOL WINAPI my_SetForegroundWindow(HWND hwnd)
{
    (void)hwnd;
    COUNT(focus_blocked);
    return TRUE;
}

static void WINAPI my_SwitchToThisWindow(HWND hwnd, BOOL alt_tab)
{
    (void)hwnd; (void)alt_tab;
    COUNT(focus_blocked);
}

/* ---- opening windows without taking the foreground ---------------------- */

/* Showing or raising a window also activates it, and Windows may then make it
 * the real foreground window.  The user's window loses the mouse capture at
 * that moment, which ends a drag, and handing the foreground back later does
 * not restore it.  So these calls go through in their "do not activate" form.
 * (Refusing the activation in a CBT hook is not enough: Windows has already
 * taken the foreground away from the user's window by then.) */

typedef BOOL (WINAPI *ShowWindowFn)(HWND, int);
typedef BOOL (WINAPI *SetWindowPosFn)(HWND, HWND, int, int, int, int, UINT);
typedef uintptr_t A;
typedef HWND (WINAPI *CreateWindowFn)(A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A, A);

static ShowWindowFn   g_real_show, g_real_show_async;
static SetWindowPosFn g_real_set_pos;
static CreateWindowFn g_real_create;
static volatile LONG  g_shown;      /* a main window has been shown */

static BOOL is_child(HWND hwnd)
{
    return (GetWindowLongPtrA(hwnd, GWL_STYLE) & WS_CHILD) != 0;
}

static int quiet_show(HWND hwnd, int cmd)
{
    if (is_child(hwnd)) return cmd;
    /* Windows replaces the first of these by what the launcher asked for. */
    if (cmd == SW_SHOWDEFAULT || ((cmd == SW_SHOW || cmd == SW_SHOWNORMAL)
            && !(GetWindowLongPtrA(hwnd, GWL_STYLE) & WS_POPUP)
            && !InterlockedExchange(&g_shown, 1))) {
        STARTUPINFOA si;
        GetStartupInfoA(&si);
        if (si.dwFlags & STARTF_USESHOWWINDOW) cmd = si.wShowWindow;
        if (cmd == SW_SHOWDEFAULT) cmd = SW_SHOWNORMAL;
    }
    switch (cmd) {
    case SW_SHOW:          cmd = SW_SHOWNA; break;
    case SW_SHOWNORMAL:
    case SW_RESTORE:       cmd = SW_SHOWNOACTIVATE; break;
    case SW_SHOWMINIMIZED:
    case SW_MINIMIZE:      cmd = SW_SHOWMINNOACTIVE; break;
    default:               return cmd;
    }
    COUNT(focus_blocked);
    return cmd;
}

static BOOL WINAPI my_ShowWindow(HWND hwnd, int cmd)
{
    return g_real_show(hwnd, quiet_show(hwnd, cmd));
}

static BOOL WINAPI my_ShowWindowAsync(HWND hwnd, int cmd)
{
    return g_real_show_async(hwnd, quiet_show(hwnd, cmd));
}

/* BringWindowToTop ends up here too. */
static BOOL WINAPI my_SetWindowPos(HWND hwnd, HWND after, int x, int y, int w, int h, UINT flags)
{
    if (!(flags & SWP_NOACTIVATE) && !is_child(hwnd)) {
        flags |= SWP_NOACTIVATE;
        COUNT(focus_blocked);
    }
    return g_real_set_pos(hwnd, after, x, y, w, h, flags);
}

/* The system call behind CreateWindowEx and the dialog functions.  Its fifth
 * argument is the style.  How many follow depends on the Windows version, so
 * more than enough are passed on. */
static HWND WINAPI my_CreateWindow(A a, A b, A c, A d, A style, A f, A e7, A h, A i, A j,
                                   A k, A l, A m, A n, A o, A p, A q, A r, A s, A t)
{
    BOOL quiet = (style & WS_VISIBLE) && !(style & WS_CHILD);
    HWND hwnd = g_real_create(a, b, c, d, quiet ? style & ~(A)WS_VISIBLE : style,
                              f, e7, h, i, j, k, l, m, n, o, p, q, r, s, t);
    if (hwnd && quiet) {
        COUNT(focus_blocked);
        g_real_show(hwnd, SW_SHOWNA);
    }
    return hwnd;
}

/* ---- staying active ---------------------------------------------------- */

static LRESULT CALLBACK my_WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    WNDPROC orig = (WNDPROC)GetPropA(hwnd, PROP_ORIG);
    BOOL unicode = IsWindowUnicode(hwnd);

    switch (msg) {
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) { COUNT(deactivations_swallowed); return 0; }
        /* ProtoInput: always plainly active.  The high word says "minimized",
         * which programs treat as not active. */
        wp = WA_ACTIVE;
        break;
    case WM_ACTIVATEAPP:
        if (!wp) { COUNT(deactivations_swallowed); return 0; }
        break;
    case WM_NCACTIVATE:
        if (!wp) { COUNT(deactivations_swallowed); wp = TRUE; }
        break;
    case WM_KILLFOCUS:
        COUNT(deactivations_swallowed);
        return 0;
    case WM_NCDESTROY:
        RemovePropA(hwnd, PROP_ORIG);
        RemovePropA(hwnd, PROP_SEEN);
        if (g->main_hwnd == (uint64_t)(uintptr_t)hwnd) g->main_hwnd = 0;
        if (g_focus == hwnd) g_focus = NULL;
        if (g_capture == hwnd) g_capture = NULL;
        break;
    }
    if (!orig)
        return unicode ? DefWindowProcW(hwnd, msg, wp, lp) : DefWindowProcA(hwnd, msg, wp, lp);
    return unicode ? CallWindowProcW(orig, hwnd, msg, wp, lp)
                   : CallWindowProcA(orig, hwnd, msg, wp, lp);
}

static BOOL CALLBACK adopt_window(HWND hwnd, LPARAM lp)
{
    DWORD pid = 0;
    RECT rc;
    LONG_PTR prev;
    (void)lp;

    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != GetCurrentProcessId()) return TRUE;
    /* ProtoInput: top level, visible, not owned by another window. */
    if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER)) return TRUE;
    if (GetPropA(hwnd, PROP_SEEN)) return TRUE;
    if (!GetClientRect(hwnd, &rc) || rc.right < 64 || rc.bottom < 64) return TRUE;

    if (g->flags & VWIN_KEEP_ACTIVE) {
        if (IsWindowUnicode(hwnd)) {
            prev = GetWindowLongPtrW(hwnd, GWLP_WNDPROC);
            if (!prev || !SetPropA(hwnd, PROP_ORIG, (HANDLE)prev)) return TRUE;
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)my_WndProc);
        } else {
            prev = GetWindowLongPtrA(hwnd, GWLP_WNDPROC);
            if (!prev || !SetPropA(hwnd, PROP_ORIG, (HANDLE)prev)) return TRUE;
            SetWindowLongPtrA(hwnd, GWLP_WNDPROC, (LONG_PTR)my_WndProc);
        }
        /* ProtoInput: the full set a window gets when it really comes to the front. */
        PostMessageA(hwnd, WM_ACTIVATEAPP, TRUE, 0);
        PostMessageA(hwnd, WM_NCACTIVATE, TRUE, 0);
        PostMessageA(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
        PostMessageA(hwnd, WM_SETFOCUS, 0, 0);
        COUNT(activations_sent);
    }
    SetPropA(hwnd, PROP_SEEN, (HANDLE)1);   /* adopt each window once */
    COUNT(windows_adopted);
    /* The newest large window is the main one: a splash comes first. */
    g->main_hwnd = (uint64_t)(uintptr_t)hwnd;
    return TRUE;
}

static DWORD WINAPI watcher(void *arg)
{
    (void)arg;
    for (;;) {
        EnumWindows(adopt_window, 0);
        Sleep(50);
    }
}

/* ---- patching ---------------------------------------------------------- */

/* Follow "jmp" stubs to the real body so the patch lands on enough bytes. */
static uint8_t *resolve(uint8_t *p)
{
    int i;
    for (i = 0; i < 4; i++) {
        if (p[0] == 0xE9) {                               /* jmp rel32 */
            p = p + 5 + *(int32_t *)(p + 1);
        } else if (p[0] == 0xEB) {                        /* jmp rel8 */
            p = p + 2 + (int8_t)p[1];
        } else if (p[0] == 0xFF && p[1] == 0x25) {        /* jmp [rip+d] */
            p = *(uint8_t **)(p + 6 + *(int32_t *)(p + 2));
        } else if (p[0] == 0x48 && p[1] == 0xFF && p[2] == 0x25) {
            p = *(uint8_t **)(p + 7 + *(int32_t *)(p + 3));
        } else {
            break;
        }
    }
    return p;
}

static void patch(const char *module, const char *name, uintptr_t replacement)
{
    HMODULE mod = GetModuleHandleA(module);
    uint8_t *p = mod ? (uint8_t *)GetProcAddress(mod, name) : NULL;
    uint8_t code[12];
    DWORD old;

    if (!p) return;                 /* not exported on this Windows: fine */
    p = resolve(p);
    code[0] = 0x48; code[1] = 0xB8;                        /* mov rax, imm64 */
    *(uintptr_t *)(code + 2) = replacement;
    code[10] = 0xFF; code[11] = 0xE0;                      /* jmp rax */
    if (!VirtualProtect(p, sizeof code, PAGE_EXECUTE_READWRITE, &old)) {
        COUNT(hooks_failed);
        return;
    }
    memcpy(p, code, sizeof code);
    VirtualProtect(p, sizeof code, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, sizeof code);
    COUNT(hooks_installed);
}

#define PATCH(module, name, fn) patch(module, name, (uintptr_t)(fn))

/* A private copy of a win32u system-call stub, which keeps working after the
 * original is replaced.  The stub is position independent ("mov r10,rcx; mov
 * eax,<number>; ...; syscall; ret").  NULL if it does not look like that: the
 * function is then left alone. */
static void *copy_stub(const char *name)
{
    HMODULE win32u = GetModuleHandleA("win32u.dll");
    uint8_t *stub = win32u ? (uint8_t *)GetProcAddress(win32u, name) : NULL;
    uint8_t *copy;
    DWORD old;

    if (!stub || stub[0] != 0x4C || stub[1] != 0x8B || stub[2] != 0xD1 || stub[3] != 0xB8) return NULL;
    copy = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!copy) return NULL;
    memcpy(copy, stub, 32);
    VirtualProtect(copy, 64, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), copy, 32);
    return copy;
}

static void install(void)
{
    char name[64];
    VwinState *shared;

    wsprintfA(name, "Local\\vwin-%lu", GetCurrentProcessId());
    g_map = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, name);
    if (!g_map) return;             /* not started by the launcher: inert */
    shared = (VwinState *)MapViewOfFile(g_map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(VwinState));
    if (!shared || shared->magic != VWIN_MAGIC || shared->version != VWIN_VERSION) return;
    g = shared;

    if (g->flags & VWIN_POINTER) {
        /* GetCursorInfo is a second way to read the position, and we need the
         * real one ourselves.  On current Windows user32's function is a jump
         * to the system-call stub. */
        g_real_cursor_info = (GetCursorInfoFn)copy_stub("NtUserGetCursorInfo");
        if (g_real_cursor_info) PATCH("user32.dll", "GetCursorInfo", my_GetCursorInfo);
        PATCH("user32.dll", "SetCursorPos", my_SetCursorPos);
        PATCH("user32.dll", "SetPhysicalCursorPos", my_SetCursorPos);
        PATCH("user32.dll", "GetCursorPos", my_GetCursorPos);
        PATCH("user32.dll", "GetPhysicalCursorPos", my_GetCursorPos);
        PATCH("user32.dll", "ClipCursor", my_ClipCursor);
        PATCH("user32.dll", "GetClipCursor", my_GetClipCursor);
        PATCH("user32.dll", "ShowCursor", my_ShowCursor);
        PATCH("user32.dll", "SetCursor", my_SetCursor);
        PATCH("user32.dll", "SetSystemCursor", my_SetSystemCursor);
        /* The same doors one level down, for callers that skip user32. */
        PATCH("win32u.dll", "NtUserSetCursorPos", my_SetCursorPos);
        PATCH("win32u.dll", "NtUserClipCursor", my_ClipCursor);
    }
    if (g->flags & VWIN_FOCUS) {
        PATCH("user32.dll", "GetForegroundWindow", my_GetForegroundWindow);
        PATCH("user32.dll", "GetActiveWindow", my_GetForegroundWindow);
        PATCH("user32.dll", "GetFocus", my_GetFocus);
        PATCH("user32.dll", "WindowFromPoint", my_WindowFromPoint);
        PATCH("user32.dll", "GetCapture", my_GetCapture);
        PATCH("user32.dll", "SetCapture", my_SetCapture);
        PATCH("user32.dll", "ReleaseCapture", my_ReleaseCapture);
        PATCH("user32.dll", "SetFocus", my_SetFocus);
        PATCH("user32.dll", "SetActiveWindow", my_SetActiveWindow);
        PATCH("user32.dll", "SetForegroundWindow", my_SetForegroundWindow);
        PATCH("user32.dll", "SwitchToThisWindow", my_SwitchToThisWindow);
        /* user32's own dialog code calls these directly. */
        PATCH("win32u.dll", "NtUserSetFocus", my_SetFocus);
        PATCH("win32u.dll", "NtUserSetActiveWindow", my_SetActiveWindow);
        g_real_show = (ShowWindowFn)copy_stub("NtUserShowWindow");
        g_real_show_async = (ShowWindowFn)copy_stub("NtUserShowWindowAsync");
        g_real_set_pos = (SetWindowPosFn)copy_stub("NtUserSetWindowPos");
        g_real_create = (CreateWindowFn)copy_stub("NtUserCreateWindowEx");
        if (g_real_show) PATCH("win32u.dll", "NtUserShowWindow", my_ShowWindow);
        if (g_real_show_async) PATCH("win32u.dll", "NtUserShowWindowAsync", my_ShowWindowAsync);
        if (g_real_set_pos) PATCH("win32u.dll", "NtUserSetWindowPos", my_SetWindowPos);
        if (g_real_create && g_real_show) PATCH("win32u.dll", "NtUserCreateWindowEx", my_CreateWindow);
    }
    if (g->flags & (VWIN_KEEP_ACTIVE | VWIN_FOCUS)) {
        HANDLE t = CreateThread(NULL, 0, watcher, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    if (g->flags & VWIN_FRAMES) frames_install();
    g->loaded = 1;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        install();
    }
    return TRUE;
}
