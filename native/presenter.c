/* presenter: a stand-in Direct3D 11 program for the frame tests.
 *
 *   presenter.exe <ms> <mode> <r> <g> <b>
 *
 * Clears its window to the colour (r, g, b) and presents for <ms> milliseconds.
 * mode: 0 a blt-model swap chain (DISCARD, one buffer), 1 a flip-model one,
 *       2 blt with 4x multisampling, 3 blt that resizes its buffers to 320x200
 *       half way through.  The window is 256x192 unless resized.
 * Exits 0 after presenting, 2 when Direct3D cannot be set up.
 */
#define COBJMACROS
#include <windows.h>
#pragma warning(push)
#pragma warning(disable: 4201)
#include <d3d11.h>
#pragma warning(pop)
#include <stdlib.h>

int main(int argc, char **argv)
{
    WNDCLASSA wc;
    HWND hwnd;
    DXGI_SWAP_CHAIN_DESC d;
    IDXGISwapChain *sc = NULL;
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    ID3D11Texture2D *bb = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    float colour[4];
    DWORD ms, start;
    int mode, resized = 0;
    HRESULT hr;
    MSG msg;

    if (argc < 6) return 1;
    ms = (DWORD)atoi(argv[1]);
    mode = atoi(argv[2]);
    colour[0] = (float)atoi(argv[3]) / 255.0f;
    colour[1] = (float)atoi(argv[4]) / 255.0f;
    colour[2] = (float)atoi(argv[5]) / 255.0f;
    colour[3] = 1.0f;

    ZeroMemory(&wc, sizeof wc);
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "vwin.presenter";
    RegisterClassA(&wc);
    hwnd = CreateWindowExA(WS_EX_TOOLWINDOW, wc.lpszClassName, "presenter", WS_POPUP,
                           -32000, -32000, 256, 192, NULL, NULL, wc.hInstance, NULL);
    if (!hwnd) return 2;

    ZeroMemory(&d, sizeof d);
    d.BufferDesc.Width = 256; d.BufferDesc.Height = 192;
    d.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = mode == 2 ? 4 : 1;
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = mode == 1 ? 2 : 1;
    d.OutputWindow = hwnd;
    d.Windowed = TRUE;
    d.SwapEffect = mode == 1 ? (DXGI_SWAP_EFFECT)4 /* FLIP_DISCARD */ : DXGI_SWAP_EFFECT_DISCARD;
    hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                                       &d, &sc, &dev, NULL, &ctx);
    if (FAILED(hr))
        hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                                           &d, &sc, &dev, NULL, &ctx);
    if (FAILED(hr)) return 2;

    start = GetTickCount();
    while (GetTickCount() - start < ms) {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) DispatchMessageA(&msg);
        if (mode == 3 && !resized && GetTickCount() - start > ms / 2) {
            if (rtv) { ID3D11RenderTargetView_Release(rtv); rtv = NULL; }
            if (FAILED(IDXGISwapChain_ResizeBuffers(sc, 0, 320, 200, DXGI_FORMAT_UNKNOWN, 0))) return 2;
            resized = 1;
        }
        if (!rtv) {
            if (FAILED(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&bb))) return 2;
            hr = ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &rtv);
            ID3D11Texture2D_Release(bb);
            if (FAILED(hr)) return 2;
        }
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, colour);
        IDXGISwapChain_Present(sc, 1, 0);
    }
    if (rtv) ID3D11RenderTargetView_Release(rtv);
    IDXGISwapChain_Release(sc);
    ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);
    DestroyWindow(hwnd);
    return 0;
}
