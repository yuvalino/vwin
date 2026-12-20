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
 *
 * Every hooked function is replaced outright (the original is never called),
 * so no trampolines and no disassembler are needed.
 *
 * The set of functions and window messages covered, and several edge cases
 * (marked "ProtoInput:" below), follow ProtoInput by Ilyaki, MIT licence.
 * See THIRD_PARTY_NOTICES.md.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>

#define VWIN_MAGIC        0x4E495756u /* "VWIN" */
#define VWIN_VERSION      2u

#define VWIN_POINTER      0x1u
#define VWIN_KEEP_ACTIVE  0x2u
#define VWIN_FOCUS        0x4u

/* Shared with the launcher.  Fixed layout: only 32- and 64-bit integers. */
typedef struct VwinState {
    uint32_t magic;
    uint32_t version;
    uint32_t flags;               /* written by the launcher before load */
    uint32_t loaded;              /* set to 1 by the DLL once hooks are in */
    int32_t  hooks_installed;
    int32_t  hooks_failed;
    int32_t  set_pos_blocked;     /* pointer moves swallowed */
    int32_t  clip_blocked;        /* pointer confinements swallowed */
    int32_t  get_pos_faked;       /* pointer reads answered virtually */
    int32_t  show_cursor_blocked; /* show/hide/restyle cursor calls swallowed */
    int32_t  deactivations_swallowed;
    int32_t  activations_sent;
    int32_t  windows_adopted;
    int32_t  focus_faked;         /* focus questions answered virtually */
    int32_t  focus_blocked;       /* take-focus/foreground/capture calls swallowed */
    int32_t  virt_set;            /* 1 once the process has set its pointer */
    int32_t  virt_x, virt_y;
    int32_t  clip_set;            /* 1 while the process believes it is confined */
    int32_t  clip_l, clip_t, clip_r, clip_b;
    uint64_t main_hwnd;
} VwinState;

typedef BOOL (WINAPI *GetCursorInfoFn)(CURSORINFO *);

static VwinState  g_local;        /* used when the mapping is missing */
static VwinState *g = &g_local;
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
         * to a system-call stub in win32u.  That stub is position independent
         * ("mov r10,rcx; mov eax,<number>; ...; syscall; ret"), so a private
         * copy of it keeps working after the original is replaced.  If the
         * stub does not look like that, GetCursorInfo is left alone. */
        HMODULE win32u = GetModuleHandleA("win32u.dll");
        uint8_t *stub = win32u ? (uint8_t *)GetProcAddress(win32u, "NtUserGetCursorInfo") : NULL;
        if (stub && stub[0] == 0x4C && stub[1] == 0x8B && stub[2] == 0xD1 && stub[3] == 0xB8) {
            uint8_t *copy = (uint8_t *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE,
                                                    PAGE_EXECUTE_READWRITE);
            if (copy) {
                DWORD old;
                memcpy(copy, stub, 32);
                VirtualProtect(copy, 64, PAGE_EXECUTE_READ, &old);
                FlushInstructionCache(GetCurrentProcess(), copy, 32);
                g_real_cursor_info = (GetCursorInfoFn)(uintptr_t)copy;
                PATCH("user32.dll", "GetCursorInfo", my_GetCursorInfo);
            }
        }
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
    }
    if (g->flags & (VWIN_KEEP_ACTIVE | VWIN_FOCUS)) {
        HANDLE t = CreateThread(NULL, 0, watcher, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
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
