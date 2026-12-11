// Hotspot Overlay - test helper: a harmless, self-terminating GPU load.
// Used only to prove the kill switch finds and closes whatever is loading the GPU.
//   gpuload.exe [seconds]     (default 30, then it exits on its own)
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <stdlib.h>

typedef HRESULT (WINAPI *CompileFn)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT, ID3D10Blob**, ID3D10Blob**);

static const char VS[] =
    "float4 main(uint id : SV_VertexID) : SV_Position {"
    "  float2 p = float2((id << 1) & 2, id & 2); return float4(p * 2 - 1, 0, 1); }";
static const char PS[] =
    "float4 main(float4 pos : SV_Position) : SV_Target {"
    "  float a = 0;"
    "  for (int i = 0; i < 900; i++) a += sin(pos.x * 0.013 + i) * cos(pos.y * 0.017 + a);"
    "  return float4(frac(a) * 0.25, 0.10, 0.16, 1); }";

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show) {
    (void)prev; (void)show;
    int seconds = atoi(cmd); if (seconds <= 0 || seconds > 300) seconds = 30;

    WNDCLASSW wc = {0};
    wc.lpfnWndProc = wndproc; wc.hInstance = inst; wc.lpszClassName = L"HotspotGpuLoadTest";
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE, wc.lpszClassName, L"Hotspot Overlay - GPU load test (closes by itself)",
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, 60, 60, 1280, 720, NULL, NULL, inst, NULL);
    if (!hwnd) return 2;
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);

    DXGI_SWAP_CHAIN_DESC sd = {0};
    sd.BufferCount = 1; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain* sc = NULL; ID3D11Device* dev = NULL; ID3D11DeviceContext* ctx = NULL;
    if (FAILED(D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                                             &sd, &sc, &dev, NULL, &ctx))) return 3;

    HMODULE comp = LoadLibraryExW(L"d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    CompileFn compile = comp ? (CompileFn)(void*)GetProcAddress(comp, "D3DCompile") : NULL;
    if (!compile) return 4;
    ID3D10Blob *vb = NULL, *pb = NULL;
    if (FAILED(compile(VS, sizeof VS - 1, NULL, NULL, NULL, "main", "vs_4_0", 0, 0, &vb, NULL))) return 5;
    if (FAILED(compile(PS, sizeof PS - 1, NULL, NULL, NULL, "main", "ps_4_0", 0, 0, &pb, NULL))) return 6;
    ID3D11VertexShader* vs = NULL; ID3D11PixelShader* ps = NULL;
    ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &vs);
    ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &ps);
    if (!vs || !ps) return 7;

    ID3D11Texture2D* back = NULL; ID3D11RenderTargetView* rtv = NULL;
    IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void**)&back);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource*)back, NULL, &rtv);
    if (!rtv) return 8;
    RECT rc; GetClientRect(hwnd, &rc);
    D3D11_VIEWPORT vp = { 0, 0, (float)rc.right, (float)rc.bottom, 0, 1 };

    DWORD end = GetTickCount() + (DWORD)seconds * 1000;
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return 0;
            DispatchMessageW(&msg);
        }
        if ((LONG)(GetTickCount() - end) >= 0) break;
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
        for (int i = 0; i < 4; i++) ID3D11DeviceContext_Draw(ctx, 3, 0);
        IDXGISwapChain_Present(sc, 0, 0);
    }
    return 0;
}
