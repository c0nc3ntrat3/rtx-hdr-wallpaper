// dxgi.dll proxy for Wallpaper Engine -> NVIDIA RTX TrueHDR (scRGB FP16)
//
// Architecture:
// 1. Intercept IDXGIFactory::CreateSwapChain / IDXGIFactory2::CreateSwapChainForHwnd.
// 2. For D3D11 desktop wallpaper windows (WPEDesktopDX11Window / WPEVideoWallpaper / WorkerW),
//    upgrade the REAL swap chain to R16G16B16A16_FLOAT + scRGB (G10_NONE_P709),
//    and return a full IDXGISwapChain4 wrapper (ScWrapper).
// 3. ScWrapper::GetBuffer() hands Wallpaper Engine a persistent shadow ID3D11Texture2D in WE's
//    EXACT original requested SDR format (e.g. R8G8B8A8_UNORM). This prevents silent failures in
//    CopyResource, ResolveSubresource, explicit-format CreateRenderTargetView, and DXVA
//    VideoProcessorBlt, and also preserves content for static wallpapers under FLIP_DISCARD.
// 4. Before Present/Present1, save full D3D11 context state, feed shadowTex -> NGX TrueHDR
//    (or neutral sRGB->scRGB when HDR is disabled), copy output to the real FP16 back buffer,
//    restore full D3D11 context state, and present.

#include "proxy_internal.h"
#include "../shared/crash_log.h"

// ---------------------------------------------------------------- Forwarded system dxgi.dll
typedef HRESULT(WINAPI* PFN_CreateDXGIFactory)(REFIID, void**);
typedef HRESULT(WINAPI* PFN_CreateDXGIFactory1)(REFIID, void**);
typedef HRESULT(WINAPI* PFN_CreateDXGIFactory2)(UINT, REFIID, void**);
typedef HRESULT(WINAPI* PFN_GetDebugInterface1)(UINT, REFIID, void**);
typedef HRESULT(WINAPI* PFN_DeclareAdapterRemovalSupport)();

static HMODULE g_realDxgi = nullptr;
static PFN_CreateDXGIFactory pCreateDXGIFactory = nullptr;
static PFN_CreateDXGIFactory1 pCreateDXGIFactory1 = nullptr;
static PFN_CreateDXGIFactory2 pCreateDXGIFactory2 = nullptr;
static PFN_GetDebugInterface1 pGetDebugInterface1 = nullptr;
static PFN_DeclareAdapterRemovalSupport pDeclareAdapterRemovalSupport = nullptr;

bool g_enabled = true;
bool g_hdr10 = false;
static bool g_factoryHooked = false;
static double g_windowsSdrWhiteNits = 200.0;
static bool g_windowsHdrEnabled = false; // fail safe to neutral SDR until the first display query succeeds

typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateSwapChain)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateSwapChainForHwnd)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                              const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);

static PFN_CreateSwapChain pOrigCreateSwapChain = nullptr;
static PFN_CreateSwapChainForHwnd pOrigCreateSwapChainForHwnd = nullptr;

// ---------------------------------------------------------------- Logging & paths
// Process-wide data directory. Resolved once (the environment does not change
// while the game/Wallpaper Engine runs) so hot paths such as the 250 ms config
// poll or FlagExists() do not issue CreateDirectoryW syscalls repeatedly.
std::wstring DataDir() {
    static const std::wstring dir = []() {
        wchar_t base[MAX_PATH] = {0};
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
        std::wstring d = (n > 0 ? std::wstring(base) : std::wstring(L".")) + L"\\RtxHdrWallpaper";
        CreateDirectoryW(d.c_str(), nullptr);
        return d;
    }();
    return dir;
}

// SAL-annotated so MSVC validates every call site's format string / arguments
// at compile time (the same annotation is on the declaration in the header).
void HdrLog(_In_z_ _Printf_format_string_ const char* fmt, ...) {
    const std::wstring file = DataDir() + L"\\dxgi-proxy.log";
    RtxRotateLogIfNeeded(file);
    HANDLE h = CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    char buf[1024];
    SYSTEMTIME st;
    GetLocalTime(&st);
    int len = snprintf(buf, sizeof(buf), "[%02d:%02d:%02d.%03d pid=%lu] ",
                       st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, GetCurrentProcessId());
    va_list ap;
    va_start(ap, fmt);
    len += vsnprintf(buf + len, sizeof(buf) - len - 2, fmt, ap);
    va_end(ap);
    if (len < 0) len = 0;
    if (len > (int)sizeof(buf) - 2) len = (int)sizeof(buf) - 2;
    buf[len++] = '\r';
    buf[len++] = '\n';
    DWORD wrote = 0;
    WriteFile(h, buf, (DWORD)len, &wrote, nullptr);
    CloseHandle(h);
}

bool FlagExists(const wchar_t* name) {
    std::wstring f = DataDir() + L"\\" + name;
    return GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES;
}


// Query the Windows HDR/SDR state of the monitor that hosts `hwnd`. `hdrOn` and
// `sdrWhite` are in/out: on any query failure the caller's previous values are kept.
// Wallpaper Engine can render a different wallpaper on every monitor, so each
// swapchain must track its own monitor instead of always following the primary one.
void QueryWindowsDisplayState(HWND hwnd, bool& hdrOn, double& sdrWhite, bool logChanges) {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS || pathCount == 0) return;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS || pathCount == 0) return;

    UINT32 chosen = 0;
    bool matched = false;
    HMONITOR hmon = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) : nullptr;
    if (hmon) {
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hmon, &mi)) {
            for (UINT32 i = 0; i < pathCount; i++) {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME sn{};
                sn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                sn.header.size = sizeof(sn);
                sn.header.adapterId = paths[i].sourceInfo.adapterId;
                sn.header.id = paths[i].sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&sn.header) == ERROR_SUCCESS &&
                    _wcsicmp(sn.viewGdiDeviceName, mi.szDevice) == 0) {
                    chosen = i;
                    matched = true;
                    break;
                }
            }
        }
    }
    if (!matched) {
        // Fallback when the window/monitor cannot be resolved: prefer the primary
        // monitor (source position 0,0), otherwise the first active path.
        for (UINT32 i = 0; i < pathCount; i++) {
            UINT32 smIdx = paths[i].sourceInfo.modeInfoIdx;
            if (smIdx < modeCount && modes[smIdx].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
                const POINTL& pos = modes[smIdx].sourceMode.position;
                if (pos.x == 0 && pos.y == 0) { chosen = i; break; }
            }
        }
    }

    bool newHdrOn = hdrOn;
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO adv{};
    adv.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
    adv.header.size = sizeof(adv);
    adv.header.adapterId = paths[chosen].targetInfo.adapterId;
    adv.header.id = paths[chosen].targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&adv.header) == ERROR_SUCCESS) {
        newHdrOn = (adv.advancedColorEnabled != 0);
    }

    double newSdrWhite = newHdrOn ? sdrWhite : 80.0;
    if (newHdrOn) {
        DISPLAYCONFIG_SDR_WHITE_LEVEL w{};
        w.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        w.header.size = sizeof(w);
        w.header.adapterId = paths[chosen].targetInfo.adapterId;
        w.header.id = paths[chosen].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&w.header) == ERROR_SUCCESS && w.SDRWhiteLevel) {
            newSdrWhite = w.SDRWhiteLevel * 80.0 / 1000.0;
        }
        if (newSdrWhite < 80.0) newSdrWhite = 80.0;
    } else {
        // In Windows SDR mode, scRGB 1.0 == 100% SDR white (80 nits reference).
        newSdrWhite = 80.0;
    }

    const bool changed = (newHdrOn != hdrOn) || (fabs(newSdrWhite - sdrWhite) > 0.5);
    hdrOn = newHdrOn;
    sdrWhite = newSdrWhite;
    if (logChanges && changed) {
        HdrLog("display state changed: hwnd=%p path=%u winHdr=%d sdrWhite=%.1f nits",
               (void*)hwnd, (unsigned)chosen, hdrOn ? 1 : 0, sdrWhite);
    }
}

static bool IsSdrSwapChainFormat(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_R8G8B8A8_UNORM ||
           f == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
           f == DXGI_FORMAT_B8G8R8A8_UNORM ||
           f == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
}

static bool IsWallpaperWindow(HWND h, std::string* chainOut) {
    if (!h) return false;
    char cls[128] = {0};
    HWND cur = h;
    for (int depth = 0; depth < 10 && cur; depth++) {
        cls[0] = 0;
        GetClassNameA(cur, cls, sizeof(cls) - 1);
        if (chainOut) {
            if (!chainOut->empty()) chainOut->append(" -> ");
            chainOut->append(cls);
        }
        if (!_stricmp(cls, "WPEVideoWallpaper") ||
            !_stricmp(cls, "WPEDesktopDX11Window") ||
            !_stricmp(cls, "WPEDesktopWindow") ||
            !_stricmp(cls, "WorkerW") ||
            !_stricmp(cls, "Progman")) {
            return true;
        }
        cur = GetParent(cur);
    }
    return false;
}

static bool ShouldUpgradeSwapChain(IUnknown* device, HWND hwnd, DXGI_FORMAT origFmt,
                                   std::string* wpIdOut, std::string* chainOut, int* knownOut) {
    if (!g_enabled || !device || !hwnd) return false;
    if (!IsSdrSwapChainFormat(origFmt)) return false;

    // Only upgrade D3D11 devices
    ID3D11Device* d3d11 = nullptr;
    if (FAILED(device->QueryInterface(__uuidof(ID3D11Device), (void**)&d3d11)) || !d3d11) {
        return false;
    }
    d3d11->Release();

    if (!IsWallpaperWindow(hwnd, chainOut)) return false;

    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = exe;
    size_t slash = dir.find_last_of(L'\\');
    if (slash != std::wstring::npos) dir = dir.substr(0, slash);

    std::string wpId = CurrentWallpaperId(dir.c_str(), hwnd);
    int known = LookupWallpaper(wpId);
    if (wpIdOut) *wpIdOut = wpId;
    if (knownOut) *knownOut = known;

    // Always upgrade D3D11 desktop wallpaper chains using Shadow Back Buffer;
    // per-wallpaper disable (known == 0) and master switch (hdrEnabled == 0)
    // take effect live via PSNeutral without needing to restart WE.
    return true;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateSwapChainForHwnd(IDXGIFactory2* self, IUnknown* device, HWND hwnd,
                                                            const DXGI_SWAP_CHAIN_DESC1* desc,
                                                            const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fs,
                                                            IDXGIOutput* restrictTo, IDXGISwapChain1** out) {
    if (!pOrigCreateSwapChainForHwnd) return E_FAIL;

    DXGI_SWAP_CHAIN_DESC1 d = {};
    if (desc) d = *desc;
    const DXGI_FORMAT before = d.Format;

    std::string wpId, winChain;
    int known = -1;
    bool upgrade = ShouldUpgradeSwapChain(device, hwnd, before, &wpId, &winChain, &known);
    if (upgrade) {
        d.Format = WrapperHdrFormat();
    }

    HRESULT hr = pOrigCreateSwapChainForHwnd(self, device, hwnd, desc ? &d : nullptr, fs, restrictTo, out);
    HdrLog("CreateSwapChainForHwnd hwnd=%p chain=[%s] wp=%s known=%d upgrade=%d fmt %d->%d %ux%u buf=%u flags=0x%X hr=0x%08lX",
           (void*)hwnd, winChain.c_str(), wpId.c_str(), known, upgrade ? 1 : 0,
           (int)before, (int)d.Format, d.Width, d.Height, d.BufferCount, d.Flags, (unsigned long)hr);

    if (SUCCEEDED(hr) && out && *out && upgrade && !FlagExists(L"dxgi-proxy-nohook")) {
        ApplyColorSpace(*out, "hwnd");
        IDXGISwapChain* real = nullptr;
        if (SUCCEEDED((*out)->QueryInterface(__uuidof(IDXGISwapChain), (void**)&real)) && real) {
            IDXGISwapChain* w = CreateScWrapper(real, before, true, hwnd);
            (*out)->Release();
            *out = static_cast<IDXGISwapChain1*>(w);
            HdrLog("wrapped swapchain -> %p (real %p, origFmt=%d)", (void*)w, (void*)real, (int)before);
        }
    }
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_CreateSwapChain(IDXGIFactory* self, IUnknown* device, DXGI_SWAP_CHAIN_DESC* desc,
                                                      IDXGISwapChain** out) {
    if (!pOrigCreateSwapChain) return E_FAIL;

    DXGI_SWAP_CHAIN_DESC d = {};
    DXGI_FORMAT before = DXGI_FORMAT_UNKNOWN;
    std::string wpId, winChain;
    int known = -1;
    bool upgrade = false;

    if (desc) {
        d = *desc;
        before = d.BufferDesc.Format;
        upgrade = ShouldUpgradeSwapChain(device, d.OutputWindow, before, &wpId, &winChain, &known);
        if (upgrade) {
            d.BufferDesc.Format = WrapperHdrFormat();
        }
    }

    HRESULT hr = pOrigCreateSwapChain(self, device, desc ? &d : nullptr, out);
    HdrLog("CreateSwapChain hwnd=%p chain=[%s] wp=%s known=%d upgrade=%d fmt %d->%d hr=0x%08lX",
           desc ? (void*)d.OutputWindow : nullptr, winChain.c_str(), wpId.c_str(), known, upgrade ? 1 : 0,
           (int)before, (int)d.BufferDesc.Format, (unsigned long)hr);

    if (SUCCEEDED(hr) && out && *out && upgrade && !FlagExists(L"dxgi-proxy-nohook")) {
        ApplyColorSpace(*out, "legacy");
        IDXGISwapChain* real = *out;
        IDXGISwapChain* w = CreateScWrapper(real, before, true, d.OutputWindow);
        *out = static_cast<IDXGISwapChain*>(w);
        HdrLog("wrapped legacy swapchain -> %p (real %p, origFmt=%d)", (void*)w, (void*)real, (int)before);
    }
    return hr;
}

static void HookFactory(void* factory) {
    if (!factory || g_factoryHooked) return;
    void** vt = *reinterpret_cast<void***>(factory);
    if (!vt) return;
    DWORD old = 0;
    if (!VirtualProtect(vt, sizeof(void*) * 32, PAGE_READWRITE, &old)) return;
    if (!pOrigCreateSwapChain && vt[10]) pOrigCreateSwapChain = (PFN_CreateSwapChain)vt[10];
    if (!pOrigCreateSwapChainForHwnd && vt[15]) pOrigCreateSwapChainForHwnd = (PFN_CreateSwapChainForHwnd)vt[15];
    if (vt[10]) vt[10] = (void*)&Hook_CreateSwapChain;
    if (vt[15]) vt[15] = (void*)&Hook_CreateSwapChainForHwnd;
    VirtualProtect(vt, sizeof(void*) * 32, old, &old);
    g_factoryHooked = true;
    HdrLog("factory vtable patched");
}

static void EnsureReal() {
    static std::once_flag once;
    std::call_once(once, []() {
        wchar_t sys[MAX_PATH] = {0};
        GetSystemDirectoryW(sys, MAX_PATH);
        std::wstring path = std::wstring(sys) + L"\\dxgi.dll";
        g_realDxgi = LoadLibraryW(path.c_str());
        if (!g_realDxgi) return;

        pCreateDXGIFactory = (PFN_CreateDXGIFactory)GetProcAddress(g_realDxgi, "CreateDXGIFactory");
        pCreateDXGIFactory1 = (PFN_CreateDXGIFactory1)GetProcAddress(g_realDxgi, "CreateDXGIFactory1");
        pCreateDXGIFactory2 = (PFN_CreateDXGIFactory2)GetProcAddress(g_realDxgi, "CreateDXGIFactory2");
        pGetDebugInterface1 = (PFN_GetDebugInterface1)GetProcAddress(g_realDxgi, "DXGIGetDebugInterface1");
        pDeclareAdapterRemovalSupport = (PFN_DeclareAdapterRemovalSupport)GetProcAddress(g_realDxgi, "DXGIDeclareAdapterRemovalSupport");

        RtxInstallCrashHandlers(DataDir(), "proxy", "1.2.7", false);
        g_enabled = !FlagExists(L"dxgi-proxy.off");
        g_hdr10 = FlagExists(L"dxgi-proxy-hdr10");
        QueryWindowsDisplayState(nullptr, g_windowsHdrEnabled, g_windowsSdrWhiteNits, false);
        HdrLog("proxy loaded (v1.2.7 shadow-bb v2, %s): real=%p enabled=%d hdr10=%d winHdr=%d sdrWhite=%.1f",
               RtxQueryWindowsBuildString().c_str(), (void*)g_realDxgi,
               g_enabled ? 1 : 0, g_hdr10 ? 1 : 0, g_windowsHdrEnabled ? 1 : 0, g_windowsSdrWhiteNits);
    });
}

extern "C" {
HRESULT WINAPI CreateDXGIFactory(REFIID riid, void** f) {
    EnsureReal();
    if (!pCreateDXGIFactory) return E_FAIL;
    HRESULT hr = pCreateDXGIFactory(riid, f);
    if (SUCCEEDED(hr) && f && *f) HookFactory(*f);
    return hr;
}
HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** f) {
    EnsureReal();
    if (!pCreateDXGIFactory1) return E_FAIL;
    HRESULT hr = pCreateDXGIFactory1(riid, f);
    if (SUCCEEDED(hr) && f && *f) HookFactory(*f);
    return hr;
}
HRESULT WINAPI CreateDXGIFactory2(UINT flags, REFIID riid, void** f) {
    EnsureReal();
    if (!pCreateDXGIFactory2) return E_FAIL;
    HRESULT hr = pCreateDXGIFactory2(flags, riid, f);
    if (SUCCEEDED(hr) && f && *f) HookFactory(*f);
    return hr;
}
HRESULT WINAPI DXGIGetDebugInterface1(UINT flags, REFIID riid, void** d) {
    EnsureReal();
    return pGetDebugInterface1 ? pGetDebugInterface1(flags, riid, d) : E_NOINTERFACE;
}
HRESULT WINAPI DXGIDeclareAdapterRemovalSupport() {
    EnsureReal();
    return pDeclareAdapterRemovalSupport ? pDeclareAdapterRemovalSupport() : S_OK;
}
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(hinst);
    return TRUE;
}
