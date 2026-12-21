/* frames: copy what the program presents to shared memory, on request.
 *
 * A program that draws with Direct3D hands each finished frame to DXGI with
 * IDXGISwapChain::Present.  While the display is off Windows drops those
 * frames, so nothing outside the program can capture them.  Here Present is
 * hooked; when a reader has asked for a frame, the back buffer is copied
 * through a staging texture into "Local\vwin-frame-<pid>-<gen>" before the
 * real Present runs, so the copy never depends on the display or on the
 * desktop compositor (nor contains overlays drawn later in Present).
 *
 * Hooking: on a worker thread (never inside DllMain), a throwaway device and
 * swap chain are made for a hidden window, and the Present / Present1 slots of
 * the swap chain's vtable are replaced.  Every swap chain of that type shares
 * the vtable, however it is created.  As in vwin.c, the original is never
 * patched: the saved slot value is called.
 *
 * The factory's CreateSwapChain slots are deliberately left alone: replacing
 * them (even with a function that only calls the original) stopped DayZ's
 * editor viewer from reporting swapped models.
 *
 * Protocol (fields in VwinState): the reader increments frame_request and
 * waits for frame_served == frame_request (the "Local\vwin-frame-<pid>" event
 * is set after each stored frame).  Pixels are written while frame_seq is
 * odd.  Rows are frame_stride bytes, top row first, in frame_format.
 */
#define COBJMACROS
#include <windows.h>
#pragma warning(push)
#pragma warning(disable: 4201)   /* nameless unions in the SDK headers */
#include <d3d11.h>
#include <dxgi1_2.h>
#pragma warning(pop)
#include "vwin.h"

#define MAX_TYPES 4

typedef HRESULT (STDMETHODCALLTYPE *PresentFn)(IDXGISwapChain *, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE *Present1Fn)(IDXGISwapChain1 *, UINT, UINT, const DXGI_PRESENT_PARAMETERS *);
typedef HRESULT (WINAPI *CreateDevSCFn)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *,
                                        UINT, UINT, const DXGI_SWAP_CHAIN_DESC *, IDXGISwapChain **,
                                        ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

/* One hooked swap chain type: its vtable and the Present functions it had. */
typedef struct ScType { void *vtbl; PresentFn present; Present1Fn present1; } ScType;

static ScType            g_types[MAX_TYPES];
static volatile LONG     g_ntypes;
static CRITICAL_SECTION  g_lock;          /* adding a type */
static HANDLE            g_event;         /* set after each stored frame */
static HANDLE            g_pix_map;
static uint8_t          *g_pixels;
static ID3D11Device     *g_dev;           /* the device g_staging belongs to (one reference) */
static ID3D11Texture2D  *g_staging;
static ID3D11Texture2D  *g_resolve;      /* for a multisampled back buffer */
static D3D11_TEXTURE2D_DESC g_sdesc;

static int set_slot(void **slot, void *fn)
{
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void *), PAGE_READWRITE, &old)) return 0;
    *slot = fn;
    VirtualProtect(slot, sizeof(void *), old, &old);
    return 1;
}

static ScType *type_of(void *vtbl)
{
    LONG i, n = g_ntypes;
    for (i = 0; i < n; i++)
        if (g_types[i].vtbl == vtbl) return &g_types[i];
    return NULL;
}

/* ---- copying a frame ----------------------------------------------------- */

static void drop_staging(void)
{
    if (g_staging) { ID3D11Texture2D_Release(g_staging); g_staging = NULL; }
    if (g_resolve) { ID3D11Texture2D_Release(g_resolve); g_resolve = NULL; }
    if (g_dev) { ID3D11Device_Release(g_dev); g_dev = NULL; }
}

static UINT bytes_per_pixel(DXGI_FORMAT f)
{
    switch (f) {
    case DXGI_FORMAT_R16G16B16A16_TYPELESS: case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM: return 8;
    default: return 4;
    }
}

/* Make the pixel mapping at least `need` bytes: a new generation when it grows. */
static int ensure_pixels(uint32_t need)
{
    char name[64];
    HANDLE map;
    uint8_t *view;
    uint32_t size;

    if (g_pixels && g->frame_capacity >= need) return 1;
    size = (need + 0xFFFFu) & ~0xFFFFu;
    wsprintfA(name, "Local\\vwin-frame-%lu-%lu", GetCurrentProcessId(), (unsigned long)(g->frame_gen + 1));
    map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, size, name);
    if (!map) return 0;
    view = (uint8_t *)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!view) { CloseHandle(map); return 0; }
    if (g_pixels) UnmapViewOfFile(g_pixels);
    if (g_pix_map) CloseHandle(g_pix_map);   /* a reader may still hold the old one */
    g_pix_map = map;
    g_pixels = view;
    g->frame_capacity = size;
    g->frame_gen++;
    return 1;
}

static void capture(IDXGISwapChain *sc)
{
    ID3D11Texture2D *bb = NULL;
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    D3D11_TEXTURE2D_DESC d;
    D3D11_MAPPED_SUBRESOURCE m;
    LARGE_INTEGER t0, t1, f;
    int32_t req = g->frame_request;
    uint32_t row, y;
    HRESULT hr;

    QueryPerformanceCounter(&t0);
    hr = IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&bb);
    if (FAILED(hr)) { g->frame_capture_error = (uint32_t)hr; return; }   /* not D3D11 */
    ID3D11Texture2D_GetDesc(bb, &d);
    ID3D11Texture2D_GetDevice(bb, &dev);
    ID3D11Device_GetImmediateContext(dev, &ctx);

    if (!g_staging || g_dev != dev || g_sdesc.Width != d.Width || g_sdesc.Height != d.Height
        || g_sdesc.Format != d.Format || g_sdesc.SampleDesc.Count != d.SampleDesc.Count) {
        D3D11_TEXTURE2D_DESC s = d;
        drop_staging();
        s.MipLevels = 1; s.ArraySize = 1; s.SampleDesc.Count = 1; s.SampleDesc.Quality = 0; s.MiscFlags = 0;
        if (d.SampleDesc.Count > 1) {
            s.Usage = D3D11_USAGE_DEFAULT; s.BindFlags = D3D11_BIND_RENDER_TARGET; s.CPUAccessFlags = 0;
            hr = ID3D11Device_CreateTexture2D(dev, &s, NULL, &g_resolve);
            if (FAILED(hr)) { g->frame_capture_error = (uint32_t)hr; goto done; }
        }
        s.Usage = D3D11_USAGE_STAGING; s.BindFlags = 0; s.CPUAccessFlags = D3D11_CPU_ACCESS_READ; s.MiscFlags = 0;
        hr = ID3D11Device_CreateTexture2D(dev, &s, NULL, &g_staging);
        if (FAILED(hr)) { g->frame_capture_error = (uint32_t)hr; drop_staging(); goto done; }
        g_dev = dev;
        ID3D11Device_AddRef(g_dev);
        g_sdesc = d;
    }
    if (d.SampleDesc.Count > 1) {
        ID3D11DeviceContext_ResolveSubresource(ctx, (ID3D11Resource *)g_resolve, 0, (ID3D11Resource *)bb, 0, d.Format);
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)g_staging, (ID3D11Resource *)g_resolve);
    } else
        ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)g_staging, (ID3D11Resource *)bb);
    hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)g_staging, 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) {                       /* device lost: start again next time */
        g->frame_capture_error = (uint32_t)hr;
        drop_staging();
        goto done;
    }
    row = d.Width * bytes_per_pixel(d.Format);
    if (!ensure_pixels(row * d.Height)) {
        g->frame_capture_error = (uint32_t)E_OUTOFMEMORY;
    } else {
        InterlockedIncrement((volatile LONG *)&g->frame_seq);
        g->frame_width = d.Width; g->frame_height = d.Height;
        g->frame_stride = row; g->frame_format = (uint32_t)d.Format;
        for (y = 0; y < d.Height; y++)
            memcpy(g_pixels + (size_t)y * row, (uint8_t *)m.pData + (size_t)y * m.RowPitch, row);
        g->frame_number = g->frame_presents;
        g->frame_captures++;
        g->frame_capture_error = 0;
        InterlockedIncrement((volatile LONG *)&g->frame_seq);
        InterlockedExchange((volatile LONG *)&g->frame_served, req);
        if (g_event) SetEvent(g_event);
    }
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)g_staging, 0);
done:
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&f);
    g->frame_capture_us = (uint32_t)((t1.QuadPart - t0.QuadPart) * 1000000 / f.QuadPart);
    if (ctx) ID3D11DeviceContext_Release(ctx);
    if (dev) ID3D11Device_Release(dev);
    if (bb) ID3D11Texture2D_Release(bb);
}

static void presenting(IDXGISwapChain *sc, UINT flags)
{
    if (flags & DXGI_PRESENT_TEST) return;   /* asks about occlusion, shows nothing */
    g->frame_presents++;
    g->frames_state |= VWIN_FR_SEEN;
    if (g->frame_request != g->frame_served) capture(sc);
}

static HRESULT STDMETHODCALLTYPE my_Present(IDXGISwapChain *sc, UINT sync, UINT flags)
{
    ScType *t = type_of((void *)sc->lpVtbl);
    presenting(sc, flags);
    return t && t->present ? t->present(sc, sync, flags) : E_FAIL;
}

static HRESULT STDMETHODCALLTYPE my_Present1(IDXGISwapChain1 *sc, UINT sync, UINT flags,
                                             const DXGI_PRESENT_PARAMETERS *pp)
{
    ScType *t = type_of((void *)sc->lpVtbl);
    presenting((IDXGISwapChain *)sc, flags);
    return t && t->present1 ? t->present1(sc, sync, flags, pp) : E_FAIL;
}

/* ---- hooking ------------------------------------------------------------- */

/* Hook the Present slots of this swap chain's type, once per type. */
static void adopt(IDXGISwapChain *sc)
{
    IDXGISwapChain1 *sc1 = NULL;
    void *vtbl = (void *)sc->lpVtbl;
    ScType *t;

    if (type_of(vtbl)) return;
    EnterCriticalSection(&g_lock);
    if (!type_of(vtbl) && g_ntypes < MAX_TYPES) {
        t = &g_types[g_ntypes];
        t->vtbl = vtbl;
        t->present = sc->lpVtbl->Present;
        if (SUCCEEDED(IDXGISwapChain_QueryInterface(sc, &IID_IDXGISwapChain1, (void **)&sc1))) {
            if ((void *)sc1->lpVtbl == vtbl) t->present1 = sc1->lpVtbl->Present1;
            IDXGISwapChain1_Release(sc1);
        }
        InterlockedIncrement(&g_ntypes);    /* visible before the slots point at us */
        if (set_slot((void **)&sc->lpVtbl->Present, (void *)my_Present)) {
            g->frames_state |= VWIN_FR_HOOKED;
            g->frame_swap_chains++;
        }
        if (t->present1)
            set_slot((void **)&((IDXGISwapChain1 *)sc)->lpVtbl->Present1, (void *)my_Present1);
    }
    LeaveCriticalSection(&g_lock);
}

static DWORD WINAPI setup(void *arg)
{
    static const char CLS[] = "vwin.frames";
    WNDCLASSA wc;
    HWND hwnd;
    HMODULE d3d11;
    CreateDevSCFn create;
    DXGI_SWAP_CHAIN_DESC d;
    IDXGISwapChain *sc = NULL;
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    HRESULT hr = E_FAIL;
    (void)arg;

    /* Kept loaded for the life of the process: the hooked vtables live in dxgi.dll. */
    LoadLibraryA("dxgi.dll");
    d3d11 = LoadLibraryA("d3d11.dll");
    create = d3d11 ? (CreateDevSCFn)(void *)GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain") : NULL;
    ZeroMemory(&wc, sizeof wc);
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = CLS;
    RegisterClassA(&wc);
    hwnd = CreateWindowExA(0, CLS, "", WS_POPUP, 0, 0, 64, 64, NULL, NULL, wc.hInstance, NULL);
    if (create && hwnd) {
        ZeroMemory(&d, sizeof d);
        d.BufferDesc.Width = 64; d.BufferDesc.Height = 64;
        d.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.SampleDesc.Count = 1;
        d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        d.BufferCount = 1;
        d.OutputWindow = hwnd;
        d.Windowed = TRUE;
        d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        hr = create(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &d, &sc, &dev, NULL, &ctx);
        if (FAILED(hr))
            hr = create(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &d, &sc, &dev, NULL, &ctx);
    }
    if (SUCCEEDED(hr) && sc) {
        adopt(sc);
    }
    if (sc) IDXGISwapChain_Release(sc);
    if (ctx) ID3D11DeviceContext_Release(ctx);
    if (dev) ID3D11Device_Release(dev);
    if (hwnd) DestroyWindow(hwnd);
    UnregisterClassA(CLS, wc.hInstance);
    g->frames_error = (g->frames_state & VWIN_FR_HOOKED) ? 0 : (uint32_t)(FAILED(hr) ? hr : E_FAIL);
    g->frames_state |= VWIN_FR_READY;
    return 0;
}

/* Called from DllMain: only starts the worker (no DLL may be loaded under the loader lock). */
void frames_install(void)
{
    char name[64];
    HANDLE t;
    InitializeCriticalSection(&g_lock);
    wsprintfA(name, "Local\\vwin-frame-%lu", GetCurrentProcessId());
    g_event = CreateEventA(NULL, FALSE, FALSE, name);
    t = CreateThread(NULL, 0, setup, NULL, 0, NULL);
    if (t) CloseHandle(t);
    else { g->frames_error = (uint32_t)HRESULT_FROM_WIN32(GetLastError()); g->frames_state |= VWIN_FR_READY; }
}
