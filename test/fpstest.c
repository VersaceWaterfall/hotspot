// Hotspot - test helper: a program whose frame rate is known.
// It presents frames on a schedule it controls and writes down how many it really presented, so the FPS counter
// (and PresentMon) can be checked against the truth. It closes by itself when the plan is done.
//
//   fpstest.exe [--api d3d11|blt|d3d9|gl] [--plan 60:8,144:8,0:8] [--log truth.csv]
//               [--hitch N,MS] [--jitter PCT] [--test-presents] [--second FPS] [--fullscreen]
//               [--size WxH] [--load N] [--draws D]
//
//   --api            d3d11 = DXGI flip model (default), blt = DXGI bit-blt model, d3d9, gl = OpenGL SwapBuffers
//   --plan           frame rate : seconds, one after another. 0 = as fast as it will go
//   --hitch N,MS     every Nth frame takes MS milliseconds longer (gives a known 1% low)
//   --jitter PCT     frame times vary by up to +-PCT percent
//   --test-presents  d3d11 / blt: also call Present(DXGI_PRESENT_TEST) once per frame. That is not a frame.
//   --second FPS     d3d11 / blt: a second swap chain in its own window presenting at about FPS
//   --load N         d3d11 / blt: a pixel shader with N loop steps per pixel, to load the GPU
//   --draws D        how many times that shader covers the window per frame (default 1)
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <d3d9.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

typedef HRESULT (WINAPI *CompileFn)(LPCVOID, SIZE_T, LPCSTR, const void*, void*, LPCSTR, LPCSTR, UINT, UINT, ID3D10Blob**, ID3D10Blob**);
enum { API_FLIP, API_BLT, API_D3D9, API_GL };

static int    s_api = API_FLIP, s_hitch_n, s_test_presents, s_fullscreen, s_w = 960, s_h = 540, s_load, s_draws = 1;
static double s_hitch_ms, s_jitter, s_second_fps;
static struct { double fps, seconds; } s_plan[32]; static int s_nplan;
static FILE*  s_log;
static double s_qpf;

static double now_s(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart / s_qpf; }
static unsigned long long unix_ms(void) {
    FILETIME ft; GetSystemTimePreciseAsFileTime(&ft);
    return (((unsigned long long)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000ull - 11644473600000ull;
}
static void wait_until(double t) {                   // a high-resolution timer most of the way, then spin: sub-0.1 ms pacing
    static HANDLE timer;
    if (!timer) timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
    for (;;) {
        double left = t - now_s();
        if (left <= 0) return;
        if (left > 0.0015 && timer) {
            LARGE_INTEGER due; due.QuadPart = -(LONGLONG)((left - 0.001) * 1e7);
            if (SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) WaitForSingleObject(timer, 100); else Sleep(1);
        } else YieldProcessor();
    }
}
static int cmp_d(const void* a, const void* b) { double x = *(const double*)a, y = *(const double*)b; return x < y ? -1 : x > y; }

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}
static HWND make_window(HINSTANCE inst, const wchar_t* title, int x, int y, int w, int h, int borderless) {
    static int reg;
    if (!reg) {
        WNDCLASSW wc = {0};
        wc.style = CS_OWNDC; wc.lpfnWndProc = wndproc; wc.hInstance = inst; wc.lpszClassName = L"HotspotFpsTest";
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
        RegisterClassW(&wc); reg = 1;
    }
    DWORD style = borderless ? WS_POPUP : (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU);
    RECT r = { 0, 0, w, h }; AdjustWindowRect(&r, style, FALSE);
    HWND hwnd = CreateWindowExW(WS_EX_NOACTIVATE, L"HotspotFpsTest", title, style, x, y, r.right - r.left, r.bottom - r.top, NULL, NULL, inst, NULL);
    if (hwnd) ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    return hwnd;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show) {
    (void)prev; (void)cmdline; (void)show;
    int argc = 0; wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const wchar_t* log_path = NULL;
    for (int i = 1; i < argc; i++) {
        const wchar_t* a = argv[i]; const wchar_t* v = i + 1 < argc ? argv[i + 1] : L"";
        if (!lstrcmpiW(a, L"--api")) { s_api = !lstrcmpiW(v, L"blt") ? API_BLT : !lstrcmpiW(v, L"d3d9") ? API_D3D9 : !lstrcmpiW(v, L"gl") ? API_GL : API_FLIP; i++; }
        else if (!lstrcmpiW(a, L"--plan")) {
            for (const wchar_t* q = v; *q && s_nplan < 32; ) {
                wchar_t* e; double f = (double)wcstol(q, &e, 10), sec = 8;
                if (*e == L':') sec = (double)wcstol(e + 1, &e, 10);
                s_plan[s_nplan].fps = f; s_plan[s_nplan].seconds = sec; s_nplan++;
                q = *e == L',' ? e + 1 : e; if (q == v && !*e) break;
            }
            i++;
        }
        else if (!lstrcmpiW(a, L"--log")) { log_path = v; i++; }
        else if (!lstrcmpiW(a, L"--hitch")) { wchar_t* e; s_hitch_n = (int)wcstol(v, &e, 10); s_hitch_ms = *e == L',' ? wcstod(e + 1, NULL) : 30; i++; }
        else if (!lstrcmpiW(a, L"--jitter")) { s_jitter = wcstod(v, NULL) / 100.0; i++; }
        else if (!lstrcmpiW(a, L"--second")) { s_second_fps = wcstod(v, NULL); i++; }
        else if (!lstrcmpiW(a, L"--size")) { wchar_t* e; s_w = (int)wcstol(v, &e, 10); if (*e == L'x') s_h = (int)wcstol(e + 1, NULL, 10); i++; }
        else if (!lstrcmpiW(a, L"--load")) { s_load = _wtoi(v); i++; }
        else if (!lstrcmpiW(a, L"--draws")) { s_draws = _wtoi(v); if (s_draws < 1) s_draws = 1; i++; }
        else if (!lstrcmpiW(a, L"--test-presents")) s_test_presents = 1;
        else if (!lstrcmpiW(a, L"--fullscreen")) s_fullscreen = 1;
    }
    if (!s_nplan) { s_plan[0].fps = 60; s_plan[0].seconds = 8; s_nplan = 1; }
    double total = 0; for (int i = 0; i < s_nplan; i++) total += s_plan[i].seconds;
    if (total > 900) return 1;                       // a test helper, not something to leave running
    LARGE_INTEGER f; QueryPerformanceFrequency(&f); s_qpf = (double)f.QuadPart;
    {   // 1 ms sleeps, so the pacing below lands within a fraction of a millisecond
        HMODULE mm = LoadLibraryExW(L"winmm.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        UINT (WINAPI *begin)(UINT) = mm ? (UINT (WINAPI*)(UINT))(void*)GetProcAddress(mm, "timeBeginPeriod") : NULL;
        if (begin) begin(1);
    }
    if (log_path) s_log = _wfopen(log_path, L"w");

    int x = 80, y = 80;
    if (s_fullscreen) { x = y = 0; s_w = GetSystemMetrics(SM_CXSCREEN); s_h = GetSystemMetrics(SM_CYSCREEN); }
    HWND hwnd = make_window(inst, L"Hotspot - FPS test (closes by itself)", x, y, s_w, s_h, s_fullscreen);
    if (!hwnd) return 2;

    IDXGISwapChain *sc = NULL, *sc2 = NULL; ID3D11Device* dev = NULL; ID3D11DeviceContext* ctx = NULL;
    ID3D11RenderTargetView *rtv = NULL, *rtv2 = NULL; ID3D11VertexShader* vs = NULL; ID3D11PixelShader* ps = NULL;
    IDirect3D9* d9 = NULL; IDirect3DDevice9* d9dev = NULL;
    HDC gdc = NULL; UINT present_flags = 0;

    if (s_api == API_FLIP || s_api == API_BLT) {
        DXGI_SWAP_CHAIN_DESC sd = {0};
        sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.OutputWindow = hwnd; sd.SampleDesc.Count = 1; sd.Windowed = TRUE;
        if (s_api == API_FLIP) { sd.BufferCount = 2; sd.SwapEffect = (DXGI_SWAP_EFFECT)4; sd.Flags = 2048; present_flags = 0x200; }   // FLIP_DISCARD, ALLOW_TEARING
        else { sd.BufferCount = 1; sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD; }
        if (FAILED(D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &sd, &sc, &dev, NULL, &ctx))) return 3;
        ID3D11Texture2D* back = NULL;
        IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void**)&back);
        ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource*)back, NULL, &rtv);
        if (!rtv) return 4;
        if (s_second_fps > 0) {
            HWND hwnd2 = make_window(inst, L"Hotspot - FPS test, second swap chain", x + 40, y + s_h + 60, 320, 180, 0);
            IDXGIDevice* xd = NULL; IDXGIAdapter* ad = NULL; IDXGIFactory* fac = NULL;
            ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void**)&xd);
            if (xd) IDXGIDevice_GetAdapter(xd, &ad);
            if (ad) IDXGIAdapter_GetParent(ad, &IID_IDXGIFactory, (void**)&fac);
            sd.OutputWindow = hwnd2;
            if (fac) IDXGIFactory_CreateSwapChain(fac, (IUnknown*)dev, &sd, &sc2);
            if (sc2) { IDXGISwapChain_GetBuffer(sc2, 0, &IID_ID3D11Texture2D, (void**)&back); ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource*)back, NULL, &rtv2); }
            if (!rtv2) return 5;
        }
        if (s_load > 0) {
            static const char VS[] = "float4 main(uint id : SV_VertexID) : SV_Position {"
                                     "  float2 p = float2(id & 2, (id << 1) & 2); return float4(p * 2 - 1, 0, 1); }";   // clockwise: front-facing
            char PS[512];
            snprintf(PS, sizeof PS, "float4 main(float4 pos : SV_Position) : SV_Target { float a = 0;"
                     " for (int i = 0; i < %d; i++) a += sin(pos.x * 0.013 + i) * cos(pos.y * 0.017 + a);"
                     " return float4(frac(a) * 0.25, 0.10, 0.16, 1); }", s_load);
            HMODULE comp = LoadLibraryExW(L"d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
            CompileFn compile = comp ? (CompileFn)(void*)GetProcAddress(comp, "D3DCompile") : NULL;
            ID3D10Blob *vb = NULL, *pb = NULL;
            if (!compile || FAILED(compile(VS, sizeof VS - 1, NULL, NULL, NULL, "main", "vs_4_0", 0, 0, &vb, NULL))
                         || FAILED(compile(PS, strlen(PS), NULL, NULL, NULL, "main", "ps_4_0", 0, 0, &pb, NULL))) return 6;
            ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vb), ID3D10Blob_GetBufferSize(vb), NULL, &vs);
            ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(pb), ID3D10Blob_GetBufferSize(pb), NULL, &ps);
            if (!vs || !ps) return 7;
        }
    } else if (s_api == API_D3D9) {
        d9 = Direct3DCreate9(D3D_SDK_VERSION);
        if (!d9) return 3;
        D3DPRESENT_PARAMETERS pp = {0};
        pp.Windowed = TRUE; pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = hwnd;
        pp.BackBufferFormat = D3DFMT_UNKNOWN; pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
        if (FAILED(IDirect3D9_CreateDevice(d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, hwnd, D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &d9dev))) return 4;
    } else {
        gdc = GetDC(hwnd);
        PIXELFORMATDESCRIPTOR pfd = {0};
        pfd.nSize = sizeof pfd; pfd.nVersion = 1; pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
        pfd.iPixelType = PFD_TYPE_RGBA; pfd.cColorBits = 32;
        int pf = ChoosePixelFormat(gdc, &pfd);
        if (!pf || !SetPixelFormat(gdc, pf, &pfd)) return 3;
        HGLRC glrc = wglCreateContext(gdc);
        if (!glrc || !wglMakeCurrent(gdc, glrc)) return 4;
        BOOL (WINAPI *swap_interval)(int) = (BOOL (WINAPI*)(int))(void*)wglGetProcAddress("wglSwapIntervalEXT");
        if (swap_interval) swap_interval(0);
    }

    if (s_log) {
        fprintf(s_log, "# pid=%lu api=%s swapchain=0x%p second=0x%p size=%dx%d load=%d draws=%d hitch=%d,%.1f jitter=%.0f%% test_presents=%d\n",
                GetCurrentProcessId(), s_api == API_FLIP ? "d3d11-flip" : s_api == API_BLT ? "d3d11-blt" : s_api == API_D3D9 ? "d3d9" : "opengl",
                (void*)sc, (void*)sc2, s_w, s_h, s_load, s_draws, s_hitch_n, s_hitch_ms, s_jitter * 100, s_test_presents);
        fprintf(s_log, "unix_ms,target_fps,frames_this_second\n");
        fflush(s_log);
    }

    static double times[1 << 21];                    // present times of the phase being measured
    D3D11_VIEWPORT vp = { 0, 0, (float)s_w, (float)s_h, 0, 1 };
    unsigned long long frame = 0; unsigned rng = 12345;
    int quit = 0;
    for (int p = 0; p < s_nplan && !quit; p++) {
        double target = s_plan[p].fps, t0 = now_s(), t_end = t0 + s_plan[p].seconds, next = t0, sec_mark = t0 + 1.0;
        int n = 0, in_sec = 0; double second_next = t0;
        while (!quit) {
            MSG msg;
            while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) { if (msg.message == WM_QUIT) quit = 1; DispatchMessageW(&msg); }
            if (target > 0) {
                double dt = 1.0 / target;
                if (s_jitter > 0) { rng = rng * 1664525u + 1013904223u; dt *= 1.0 + s_jitter * (((rng >> 8) & 0xFFFF) / 32767.5 - 1.0); }
                next += dt;
                if (s_hitch_n > 0 && frame % (unsigned)s_hitch_n == (unsigned)s_hitch_n - 1) next += s_hitch_ms / 1000.0;
                if (next < now_s() - 0.25) next = now_s();          // fell far behind: do not burst to catch up
                wait_until(next);
            } else if (s_hitch_n > 0 && frame % (unsigned)s_hitch_n == (unsigned)s_hitch_n - 1) wait_until(now_s() + s_hitch_ms / 1000.0);
            double t = now_s();
            if (t >= t_end) break;
            float c = (float)(0.5 + 0.5 * sin(t * 2.0));
            if (s_api == API_FLIP || s_api == API_BLT) {
                float col[4] = { 0.05f, 0.10f + 0.25f * c, 0.16f, 1 };
                ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
                ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, col);
                if (ps) {
                    ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
                    ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
                    ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
                    for (int i = 0; i < s_draws; i++) ID3D11DeviceContext_Draw(ctx, 3, 0);
                }
                if (s_test_presents) IDXGISwapChain_Present(sc, 0, DXGI_PRESENT_TEST);
                t = now_s();
                IDXGISwapChain_Present(sc, 0, present_flags);
                if (sc2 && t >= second_next) {
                    float c2[4] = { 0.3f, 0.1f, 0.1f, 1 };
                    second_next += 1.0 / s_second_fps; if (second_next < t) second_next = t;
                    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv2, NULL);
                    ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv2, c2);
                    IDXGISwapChain_Present(sc2, 0, present_flags);
                }
            } else if (s_api == API_D3D9) {
                IDirect3DDevice9_Clear(d9dev, 0, NULL, D3DCLEAR_TARGET, D3DCOLOR_XRGB(12, (int)(30 + 60 * c), 40), 1.0f, 0);
                t = now_s();
                IDirect3DDevice9_Present(d9dev, NULL, NULL, NULL, NULL);
            } else {
                glClearColor(0.05f, 0.10f + 0.25f * c, 0.16f, 1); glClear(GL_COLOR_BUFFER_BIT);
                t = now_s();
                SwapBuffers(gdc);
            }
            frame++; in_sec++;
            if (n < (int)(sizeof times / sizeof times[0])) times[n++] = t;
            if (t >= sec_mark) {
                if (s_log) { fprintf(s_log, "%llu,%.0f,%d\n", unix_ms(), target, in_sec); fflush(s_log); }
                in_sec = 0; sec_mark += 1.0;
            }
        }
        // The truth for this phase. Frames per second leaves out the first second; the 1% low is the frame rate of
        // the 99th-percentile frame time over the phase's last ten seconds (the overlay's own window).
        if (s_log && n > 4) {
            static double iv[1 << 21]; int k = 0, k10 = 0; double first = 0, last = 0, tn = times[n - 1], sum10 = 0;
            for (int i = 1; i < n; i++) if (times[i - 1] >= t0 + 1.0) { if (!k) first = times[i - 1]; k++; last = times[i]; }
            for (int i = n - 1; i >= 1 && sum10 < 10.0; i--) { iv[k10] = (times[i] - times[i - 1]) * 1000.0; sum10 += iv[k10] / 1000.0; k10++; }
            (void)tn;
            if (k > 2 && k10 > 2) {
                qsort(iv, k10, sizeof iv[0], cmp_d);
                int idx = (k10 * 99 + 99) / 100 - 1; if (idx < 0) idx = 0; if (idx > k10 - 1) idx = k10 - 1;
                fprintf(s_log, "# phase %d target=%.0f seconds=%.0f end_unix_ms=%llu true_fps=%.2f p99_ms=%.3f true_low=%.2f\n",
                        p, target, s_plan[p].seconds, unix_ms(), k / (last - first), iv[idx], 1000.0 / iv[idx]);
                fflush(s_log);
            }
        }
    }
    if (s_log) fclose(s_log);
    return 0;
}
