// 最小 HDR 窗口测试：600x400 普通窗口，scRGB(16F) 交换链，画满品红
// 用途：确认“HDR 交换链的窗口到底有没有被 DWM 合成出来”（小窗口不会触发 direct flip，桌面复制能抓到）
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <cstdio>
#include <string>
#include <cstdarg>

static ID3D11Device* g_dev;
static ID3D11DeviceContext* g_ctx;
static IDXGISwapChain* g_sc;
static ID3D11RenderTargetView* g_rtv;

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(h, m, w, l);
}

static void Log(const char* fmt, ...) {
    wchar_t base[MAX_PATH] = {0};
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::wstring p = std::wstring(base) + L"\\RtxHdrWallpaper\\hdrwin.log";
    HANDLE h = CreateFileW(p.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    char buf[512];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
    va_end(ap);
    buf[n++] = '\r'; buf[n++] = '\n';
    DWORD w; WriteFile(h, buf, (DWORD)n, &w, nullptr); CloseHandle(h);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int);

// MinGW -mwindows 的入口是 WinMain，需要转发
int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int) {
    return wWinMain(inst, nullptr, GetCommandLineW(), SW_SHOW);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"HdrWinTest";
    RegisterClassW(&wc);

    bool child2 = wcsstr(GetCommandLineW(), L"--child2") != nullptr;
    bool child3 = wcsstr(GetCommandLineW(), L"--child3") != nullptr;
    bool detach = wcsstr(GetCommandLineW(), L"--detach") != nullptr;
    bool late = wcsstr(GetCommandLineW(), L"--late") != nullptr;
    HWND hwnd = nullptr;
    if (child2) {
        // 模拟 WE：直接创建成 WorkerW 的 WS_CHILD 子窗口，尺寸 0x0，之后靠 ResizeBuffers 定尺寸
        HWND progman = FindWindowW(L"Progman", nullptr);
        HWND worker = progman ? FindWindowExW(progman, nullptr, L"WorkerW", nullptr) : nullptr;
        if (!worker) worker = progman;
        hwnd = CreateWindowExW(0, L"HdrWinTest", L"", WS_CHILD | WS_VISIBLE, 100, 100, 0, 0, worker, nullptr, inst, nullptr);
        Log("child2: worker=%p hwnd=%p", worker, hwnd);
    } else if (late) {
        // 关键实验：先做成 WorkerW 的子窗口，然后再创建 HDR 交换链（顺序反过来）
        HWND progman = FindWindowW(L"Progman", nullptr);
        HWND worker = progman ? FindWindowExW(progman, nullptr, L"WorkerW", nullptr) : nullptr;
        hwnd = CreateWindowExW(WS_EX_TOPMOST, L"HdrWinTest", L"HDRWIN", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                               100, 100, 600, 400, nullptr, nullptr, inst, nullptr);
        if (worker) {
            SetParent(hwnd, worker);
            SetWindowPos(hwnd, nullptr, 100, 100, 600, 400, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        Log("late: worker=%p hwnd=%p", worker, hwnd);
    } else if (detach) {
        // 先做成 WorkerW 子窗口（模拟 WE），再"脱离"成顶层窗口，插到图标窗口下面
        HWND progman = FindWindowW(L"Progman", nullptr);
        HWND worker = progman ? FindWindowExW(progman, nullptr, L"WorkerW", nullptr) : nullptr;
        hwnd = CreateWindowExW(0, L"HdrWinTest", L"", WS_CHILD | WS_VISIBLE, 100, 100, 600, 400, worker ? worker : progman, nullptr, inst, nullptr);
        // 找承载图标的 WorkerW（有 SHELLDLL_DefView 子窗口的那个）
        HWND icons = nullptr;
        EnumWindows([](HWND top, LPARAM lp) -> BOOL {
            HWND sh = FindWindowExW(top, nullptr, L"SHELLDLL_DefView", nullptr);
            if (sh) { *(HWND*)lp = top; return FALSE; }
            return TRUE;
        }, (LPARAM)&icons);

        SetParent(hwnd, nullptr);
        SetWindowLongPtrW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(hwnd, icons ? icons : HWND_TOP, 100, 100, 600, 400, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        Log("detach: icons=%p hwnd=%p err=%lu", icons, hwnd, GetLastError());
    } else if (child3) {
        HWND progman = FindWindowW(L"Progman", nullptr);
        HWND worker = progman ? FindWindowExW(progman, nullptr, L"WorkerW", nullptr) : nullptr;
        if (!worker) worker = progman;
        hwnd = CreateWindowExW(0, L"HdrWinTest", L"", WS_CHILD | WS_VISIBLE, 100, 100, 600, 400, worker, nullptr, inst, nullptr);
        Log("child3: worker=%p hwnd=%p", worker, hwnd);
    } else {
        hwnd = CreateWindowExW(WS_EX_TOPMOST, L"HdrWinTest", L"HDRWIN", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                               100, 100, 600, 400, nullptr, nullptr, inst, nullptr);
    }
    if (!hwnd) { Log("CreateWindow failed %lu", GetLastError()); return 1; }

    // 可选：把它变成 WorkerW 的子窗口，模拟 WE 壁纸窗口的层级
    if (wcsstr(GetCommandLineW(), L"--child")) {
        HWND progman = FindWindowW(L"Progman", nullptr);
        HWND worker = nullptr;
        if (progman) {
            worker = FindWindowExW(progman, nullptr, L"WorkerW", nullptr);
            if (!worker) worker = progman;
        }
        Log("child mode: progman=%p worker=%p", progman, worker);
        if (worker) {
            SetParent(hwnd, worker);
            SetWindowPos(hwnd, nullptr, 100, 100, 600, 400, SWP_NOACTIVATE | SWP_SHOWWINDOW);
            Log("reparented to WorkerW, err=%lu", GetLastError());
        }
    }

    D3D_FEATURE_LEVEL fl;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &g_dev, &fl, &g_ctx))) {
        Log("D3D11CreateDevice failed"); return 1;
    }
    IDXGIDevice* dxdev; g_dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxdev);
    IDXGIAdapter* ad; dxdev->GetAdapter(&ad);
    IDXGIFactory2* fac; ad->GetParent(__uuidof(IDXGIFactory2), (void**)&fac);

    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width = child2 ? 0 : 600; d.Height = child2 ? 0 : 400; d.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    d.SampleDesc = {1, 0}; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = 2;
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    IDXGISwapChain1* sc1 = nullptr;
    HRESULT hr = fac->CreateSwapChainForHwnd(g_dev, hwnd, &d, nullptr, nullptr, &sc1);
    Log("CreateSwapChain hr=0x%08lX", (unsigned long)hr);
    if (FAILED(hr)) return 1;
    sc1->QueryInterface(__uuidof(IDXGISwapChain), (void**)&g_sc);
    IDXGISwapChain3* sc3 = nullptr;
    if (SUCCEEDED(sc1->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3))) {
        HRESULT h2 = sc3->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709);
        Log("SetColorSpace1 hr=0x%08lX", (unsigned long)h2);
    }

    if (child2) {
        HRESULT hr2 = g_sc->ResizeBuffers(0, 600, 400, DXGI_FORMAT_UNKNOWN, 0);
        Log("child2 ResizeBuffers hr=0x%08lX", (unsigned long)hr2);
        SetWindowPos(hwnd, nullptr, 100, 100, 600, 400, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    ID3D11Texture2D* back = nullptr;
    g_sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();

    for (int i = 0; i < 600; i++) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        const float c[4] = {2.5f, 0.0f, 2.5f, 1.0f};   // 品红，scRGB 里 >1 = HDR 亮
        g_ctx->ClearRenderTargetView(g_rtv, c);
        g_sc->Present(1, 0);
        if (i == 0) Log("first present done");
        Sleep(16);
    }
    Log("done");
    return 0;
}
