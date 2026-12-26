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

#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <cstdio>
#include <cstdarg>
#include <cmath>
#include <cstring>
#include <cctype>
#include <cerrno>
#include <cfloat>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <vector>
#include <mutex>
#include <algorithm>
#include "sc_wrapper.h"
#include "ngx_hdr.h"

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

static bool g_enabled = true;
static bool g_hdr10 = false;
static bool g_factoryHooked = false;
static double g_windowsSdrWhiteNits = 200.0;
static bool g_windowsHdrEnabled = false; // fail safe to neutral SDR until the first display query succeeds

typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateSwapChain)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateSwapChainForHwnd)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                              const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);

static PFN_CreateSwapChain pOrigCreateSwapChain = nullptr;
static PFN_CreateSwapChainForHwnd pOrigCreateSwapChainForHwnd = nullptr;

// ---------------------------------------------------------------- Logging & paths
static std::wstring DataDir() {
    wchar_t base[MAX_PATH] = {0};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    std::wstring d = (n > 0 ? std::wstring(base) : std::wstring(L".")) + L"\\RtxHdrWallpaper";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

static void HdrLog(const char* fmt, ...) {
    std::wstring file = DataDir() + L"\\dxgi-proxy.log";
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

static bool FlagExists(const wchar_t* name) {
    std::wstring f = DataDir() + L"\\" + name;
    return GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static std::string ReadFileA(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return "";
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (1 << 20)) {
        CloseHandle(h);
        return "";
    }
    std::string out((size_t)sz.QuadPart, '\0');
    DWORD rd = 0;
    ReadFile(h, &out[0], (DWORD)out.size(), &rd, nullptr);
    CloseHandle(h);
    out.resize(rd);
    return out;
}

// Query the Windows HDR/SDR state of the monitor that hosts `hwnd`. `hdrOn` and
// `sdrWhite` are in/out: on any query failure the caller's previous values are kept.
// Wallpaper Engine can render a different wallpaper on every monitor, so each
// swapchain must track its own monitor instead of always following the primary one.
static void QueryWindowsDisplayState(HWND hwnd, bool& hdrOn, double& sdrWhite, bool logChanges) {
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

// ---------------------------------------------------------------- Config hot-reload
struct HdrRegion {
    float x = 0.0f, y = 0.0f, w = 0.5f, h = 1.0f;
    // v2 layer fields. All *Pct values are in config percent units and are
    // converted to cbuffer units when RegionP is packed.
    int mode = 0;          // 0 = HDR enhance, 1 = SDR exclude, 2 = eye-care dim
    int shape = 0;         // 0 = rounded/rotated rect, 1 = ellipse, 2 = linear gradient, 3 = polygon
    float angle = 0.0f;    // degrees [-180, 180]
    float radius = 0.0f;   // percent [0, 100] (100 = capsule)
    float feather = 0.0f;  // percent [0, 20]
    bool featherInherit = true; // true => inherit top-level legacy regionFeather
    float strength = 100.0f; // percent; range depends on mode (150 / 100 / 80)
    float lumaMin = 0.0f;  // percent [0, 95]
    int hueEnabled = 0;
    float hueCenter = 180.0f; // degrees [0, 360]
    float hueRange = 35.0f;   // degrees [5, 90]
    std::vector<float> pts; // flat x,y pairs in normalized UV, 3..12 points
    // v1.2.1 per-layer local colour grade (all [-50, +50], 0 = neutral)
    float temp = 0.0f;         // local colour temperature
    float contrast = 0.0f;     // local contrast
    float saturation = 0.0f;   // local saturation
};

struct Params {
    int hdrEnabled = 1;
    int wpHdrEnabled = 1;
    double contrast = 0.50;
    double saturation = 0.50;
    double middleGray = 45.0;
    double peak = 1260.0;

    // Post-processing parameters
    int postEnabled = 0;
    double highlightRolloff = 0.0; // 0..100
    double shadowLift = 0.0;       // -50..+50
    double vibrance = 0.0;         // -100..+100
    int skinProtect = 1;           // 0 or 1
    std::string lutPath;           // UTF-8 path to .cube 3D LUT
    double lutStrength = 100.0;    // 0..100
    // v1.2.1 professional grade / selective bloom
    int whiteBalanceTemp = 0;      // -50..+50 (negative = cool blue, positive = warm gold)
    int whiteBalanceTint = 0;      // -50..+50 (negative = green, positive = magenta)
    int curveEnabled = 0;          // 0/1: 5-point HDR luminance curve
    float curvePoints[5] = { 0.0f, 0.25f, 0.50f, 0.75f, 1.0f };
    int bloomStrength = 0;         // 0..100 %, 0 = completely off
    int bloomThreshold = 150;      // 100..300 % of the SDR white level
    int bloomRadius = 50;          // 10..100 %

    // Custom region HDR parameters (shared schema with config.json / wallpaper-profiles.json)
    // v2 layered engine. regionInvert / regionFeather are legacy v1 fields that
    // are only used for config migration and as the default per-layer feather.
    int regionEnabled = 0;
    int regionBaseHdr = 0;         // 0 = native SDR base, 1 = global HDR base
    int regionInvert = 0;          // legacy v1 flag (migration only)
    double regionFeather = 3.0;    // legacy top-level default feather, 0..20 (% of screen height)
    int regionShowBorder = 0;
    int regionBrushEnabled = 0;
    double regionBrushStrength = 100.0; // 0..150 (%)
    double regionBrushLumaMin = 0.0;    // 0..95 (%) 0 = gate off
    double regionBrushExcludeStrength = 100.0; // 0..100 (%) SDR-exclude brush blend strength
    std::string regionMaskFile;    // safe basename under DataDir\masks
    int regionMaskRev = 0;         // bumped by the panel to trigger a mask reload
    std::vector<HdrRegion> regions; // 1..8 layers bottom->top; empty => default left half (v1 fallback)
};

// RegionP constant buffer: exactly 91 float4 = 1,456 bytes in the HLSL order.
struct alignas(16) RegionCB {
    float meta[4];        // float4 slot 0
    float screen[4];      // slot 1
    float brush[4];       // slot 2
    float rects[8][4];    // slots 3..10
    float style[8][4];    // slots 11..18
    float effect[8][4];   // slots 19..26
    float hue[8][4];      // slots 27..34
    float polyPts[48][4]; // slots 35..82 (96 vertex slots, 2 per float4)
    float color[8][4];    // slots 83..90 (local temp / contrast / saturation, reserved)
};
static_assert(sizeof(RegionCB) == 1456, "RegionP must be 1456 bytes");
static_assert(sizeof(RegionCB) == 91 * 16, "RegionP must be 91 float4");
static_assert(offsetof(RegionCB, meta) == 0 * 16, "g_regMeta slot");
static_assert(offsetof(RegionCB, screen) == 1 * 16, "g_regScreen slot");
static_assert(offsetof(RegionCB, brush) == 2 * 16, "g_regBrush slot");
static_assert(offsetof(RegionCB, rects) == 3 * 16, "g_regRects base slot");
static_assert(offsetof(RegionCB, style) == 11 * 16, "g_regStyle base slot");
static_assert(offsetof(RegionCB, effect) == 19 * 16, "g_regEffect base slot");
static_assert(offsetof(RegionCB, hue) == 27 * 16, "g_regHue base slot");
static_assert(offsetof(RegionCB, polyPts) == 35 * 16, "g_regPolyPts base slot");
static_assert(offsetof(RegionCB, color) == 83 * 16, "g_regColor base slot");
static_assert(sizeof(RegionCB::rects) == 8 * 16, "8 region rects");
static_assert(sizeof(RegionCB::polyPts) == 48 * 16, "96 packed vertices");
static_assert(sizeof(RegionCB::color) == 8 * 16, "8 local colour slots");

// PostP constant buffer: exactly 4 float4 = 64 bytes in the HLSL order.
struct alignas(16) PostCB {
    float pp0[4]; // sdrWhite, peak, rolloff, shadowLift
    float pp1[4]; // vibrance, skinProtect, lutStrength, lutSize
    float pp2[4]; // wbTemp [-1..1], wbTint [-1..1], curveEnabled [0/1], bloomStrength [0..1]
    float pp3[4]; // bloomThreshold [1..3], bloomRadius [0.1..1], hasBloomTex [0/1], reserved
};
static_assert(sizeof(PostCB) == 64, "PostP must be 64 bytes");
static_assert(sizeof(PostCB) == 4 * 16, "PostP must be 4 float4");
static_assert(offsetof(PostCB, pp0) == 0 * 16, "g_pp0 slot");
static_assert(offsetof(PostCB, pp1) == 1 * 16, "g_pp1 slot");
static_assert(offsetof(PostCB, pp2) == 2 * 16, "g_pp2 slot");
static_assert(offsetof(PostCB, pp3) == 3 * 16, "g_pp3 slot");

static std::string CurrentWallpaperId(const wchar_t* weDir);
static int LookupWallpaper(const std::string& id);
static std::string ExtractBraceBlock(const std::string& s, size_t openBrace);

static bool IsJsonWs(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// Returns the index right after the ':' that follows "key", or npos; matches
// only keys that are direct members of the
// root JSON object: nested objects/arrays (e.g. a region's local "contrast" or
// "saturation" inside "regions") are skipped. This prevents a monitor override
// or profile block from accidentally picking up nested layer fields as its
// top-level grade parameters.
static size_t FindTopLevelKeyColon(const std::string& s, const char* key) {
    const std::string k = std::string("\"") + key + "\"";
    size_t i = 0;
    while (i < s.size() && IsJsonWs(s[i])) i++;
    if (i + 2 < s.size() && (unsigned char)s[i] == 0xEF && (unsigned char)s[i + 1] == 0xBB && (unsigned char)s[i + 2] == 0xBF) {
        i += 3; // tolerate a UTF-8 BOM written by an external editor
        while (i < s.size() && IsJsonWs(s[i])) i++;
    }
    if (i >= s.size() || s[i] != '{') return std::string::npos;
    i++;
    int depth = 0; // nesting depth inside the root object
    while (i < s.size()) {
        const char c = s[i];
        if (c == '"') {
            const size_t start = i;
            i++;
            while (i < s.size()) {
                if (s[i] == '\\' && i + 1 < s.size()) { i += 2; continue; }
                if (s[i] == '"') { i++; break; }
                i++;
            }
            if (depth == 0) {
                size_t j = i;
                while (j < s.size() && IsJsonWs(s[j])) j++;
                if (j < s.size() && s[j] == ':' && i - start == k.size() && s.compare(start, k.size(), k) == 0) {
                    return j + 1;
                }
            }
            continue;
        }
        if (c == '{' || c == '[') { depth++; i++; continue; }
        if (c == '}' || c == ']') {
            if (depth == 0) break; // closing brace of the root object
            depth--;
            i++;
            continue;
        }
        i++;
    }
    return std::string::npos;
}

static bool HasJsonKey(const std::string& s, const char* key) {
    return FindTopLevelKeyColon(s, key) != std::string::npos;
}

static bool ReadJsonBool(const std::string& s, const char* key, int& out) {
    size_t i = FindTopLevelKeyColon(s, key);
    if (i == std::string::npos) return false;
    while (i < s.size() && IsJsonWs(s[i])) i++;
    if (i >= s.size()) return false;
    auto wordAt = [&](const char* word) -> bool {
        size_t n = strlen(word);
        if (i + n > s.size()) return false;
        for (size_t q = 0; q < n; q++)
            if (tolower((unsigned char)s[i + q]) != (unsigned char)word[q]) return false;
        return (i + n >= s.size()) || !isalnum((unsigned char)s[i + n]);
    };
    if (wordAt("true")) { out = 1; return true; }
    if (wordAt("false")) { out = 0; return true; }
    if (s[i] == '1' || s[i] == '0') {
        const char next = (i + 1 < s.size()) ? s[i + 1] : '\0';
        if (next == '\0' || !isalnum((unsigned char)next) && next != '.') { out = (s[i] == '1') ? 1 : 0; return true; }
    }
    return false;
}

// Strict number read: finite only, must be a complete numeric token. A missing
// or non-finite value returns false so the caller keeps its sanitized default.
static bool ReadJsonNumber(const std::string& s, const char* key, double& out) {
    size_t p = FindTopLevelKeyColon(s, key);
    if (p == std::string::npos) return false;
    while (p < s.size() && IsJsonWs(s[p])) p++;
    if (p >= s.size()) return false;
    const char* start = s.c_str() + p;
    char* end = nullptr;
    errno = 0;
    const double v = strtod(start, &end);
    if (end == start || errno == ERANGE || !std::isfinite(v)) return false;
    if (*end != '\0' && *end != ',' && *end != '}' && *end != ']' && !IsJsonWs(*end)) return false;
    out = v;
    return true;
}

static bool ReadJsonString(const std::string& s, const char* key, std::string& out) {
    size_t i = FindTopLevelKeyColon(s, key);
    if (i == std::string::npos) return false;
    while (i < s.size() && IsJsonWs(s[i])) i++;
    if (i >= s.size() || s[i] != '"') return false;
    std::string res;
    for (size_t p = i + 1; p < s.size(); p++) {
        char c = s[p];
        if (c == '\\' && p + 1 < s.size()) {
            char nxt = s[++p];
            switch (nxt) {
            case 'n': res.push_back('\n'); break;
            case 'r': res.push_back('\r'); break;
            case 't': res.push_back('\t'); break;
            case 'b': res.push_back('\b'); break;
            case 'f': res.push_back('\f'); break;
            case '"': res.push_back('"'); break;
            case '\\': res.push_back('\\'); break;
            case '/': res.push_back('/'); break;
            default: res.push_back(nxt); break;
            }
        } else if (c == '"') {
            out = res;
            return true;
        } else {
            res.push_back(c);
        }
    }
    return false;
}

// Double -> float with saturation to the finite float range (so a huge finite
// JSON number is clamped by the sanitizer instead of turning into +inf).
static float ClampToFloat(double v, float fallback) {
    if (!std::isfinite(v)) return fallback;
    if (v > (double)FLT_MAX) return FLT_MAX;
    if (v < -(double)FLT_MAX) return -FLT_MAX;
    return (float)v;
}

// Round-to-nearest and clamp in the double domain *before* any integer cast, so
// huge finite JSON numbers (e.g. 1e100) can never trigger float->int UB.
static int ClampRoundToInt(double v, int lo, int hi) {
    if (!std::isfinite(v) || v <= (double)lo) return lo;
    if (v >= (double)hi) return hi;
    return (int)std::floor(v + 0.5); // safe: lo < v < hi and hi is small
}

// Clamp a parsed region into the valid v2 ranges. Non-finite numeric values fall
// back to neutral defaults; finite out-of-range values are clamped.
//   shape 0/1/3: w,h in [0.02,1] and x+w<=1, y+h<=1 (shape 3 keeps the bbox but
//                geometry comes from pts)
//   shape 2 (gradient): (x,y)=p0, (w,h)=p1; all four only clamped to [0,1]
//                (direction is free, x+w<=1 is NOT enforced)
static HdrRegion SanitizeHdrRegion(const HdrRegion& in) {
    auto fin = [](float v, float fb) { return std::isfinite(v) ? v : fb; };
    auto cl = [](float v, float lo, float hi) { return (std::max)(lo, (std::min)(hi, v)); };
    HdrRegion r = in;

    r.mode = (std::max)(0, (std::min)(2, r.mode));
    r.shape = (std::max)(0, (std::min)(3, r.shape));

    r.x = cl(fin(r.x, 0.0f), 0.0f, 1.0f);
    r.y = cl(fin(r.y, 0.0f), 0.0f, 1.0f);
    if (r.shape == 2) {
        r.w = cl(fin(r.w, 0.5f), 0.0f, 1.0f);
        r.h = cl(fin(r.h, 1.0f), 0.0f, 1.0f);
    } else {
        r.w = cl(fin(r.w, 0.5f), 0.02f, 1.0f);
        r.h = cl(fin(r.h, 1.0f), 0.02f, 1.0f);
        r.x = (std::max)(0.0f, (std::min)(r.x, 1.0f - r.w));
        r.y = (std::max)(0.0f, (std::min)(r.y, 1.0f - r.h));
    }

    r.angle = cl(fin(r.angle, 0.0f), -180.0f, 180.0f);
    r.radius = cl(fin(r.radius, 0.0f), 0.0f, 100.0f);
    if (r.featherInherit || !std::isfinite(r.feather)) {
        r.featherInherit = true;
        r.feather = 0.0f;
    } else {
        r.feather = cl(r.feather, 0.0f, 20.0f);
    }
    const float maxStrength = (r.mode == 0) ? 150.0f : (r.mode == 1) ? 100.0f : 80.0f;
    r.strength = cl(fin(r.strength, 100.0f), 0.0f, maxStrength);
    r.lumaMin = cl(fin(r.lumaMin, 0.0f), 0.0f, 95.0f);
    r.hueEnabled = r.hueEnabled ? 1 : 0;
    r.hueCenter = cl(fin(r.hueCenter, 180.0f), 0.0f, 360.0f);
    r.hueRange = cl(fin(r.hueRange, 35.0f), 5.0f, 90.0f);
    r.temp = cl(fin(r.temp, 0.0f), -50.0f, 50.0f);
    r.contrast = cl(fin(r.contrast, 0.0f), -50.0f, 50.0f);
    r.saturation = cl(fin(r.saturation, 0.0f), -50.0f, 50.0f);

    // Polygon vertices: flat x,y UV pairs; drop non-finite pairs, clamp to [0,1],
    // truncate to 12. A polygon with fewer than 3 valid points falls back to a
    // 4-point diamond inscribed in the (already sanitized) bounding box.
    std::vector<float> pts;
    pts.reserve(24);
    for (size_t i = 0; i + 1 < r.pts.size() && pts.size() < 24; i += 2) {
        const float px = r.pts[i], py = r.pts[i + 1];
        if (!std::isfinite(px) || !std::isfinite(py)) continue;
        pts.push_back(cl(px, 0.0f, 1.0f));
        pts.push_back(cl(py, 0.0f, 1.0f));
    }
    if (r.shape == 3 && pts.size() < 6) {
        pts.clear();
        const float dx[4] = { 0.5f, 1.0f, 0.5f, 0.0f };
        const float dy[4] = { 0.0f, 0.5f, 1.0f, 0.5f };
        for (int i = 0; i < 4; i++) {
            pts.push_back(cl(r.x + r.w * dx[i], 0.0f, 1.0f));
            pts.push_back(cl(r.y + r.h * dy[i], 0.0f, 1.0f));
        }
    }
    r.pts.swap(pts);
    return r;
}

static size_t FindMatchingBracket(const std::string& s, size_t openPos) {
    if (openPos >= s.size() || s[openPos] != '[') return std::string::npos;
    int depth = 0;
    bool inStr = false;
    for (size_t i = openPos; i < s.size(); i++) {
        char c = s[i];
        if (inStr) {
            if (c == '\\' && i + 1 < s.size()) { i++; continue; }
            if (c == '"') inStr = false;
        } else {
            if (c == '"') inStr = true;
            else if (c == '[') depth++;
            else if (c == ']') {
                depth--;
                if (depth == 0) return i;
            }
        }
    }
    return std::string::npos;
}

// Parse a region's "pts" array. Accepts [[x,y],...], a flat [x0,y0,x1,y1,...]
// list, and {"x":..,"y":..} objects: all numbers are collected in order and
// consumed as x,y pairs. At most 12 points (24 floats) are kept.
static bool ParsePtsArray(const std::string& block, std::vector<float>& out) {
    out.clear();
    size_t p = FindTopLevelKeyColon(block, "pts");
    if (p == std::string::npos) return false;
    while (p < block.size() && IsJsonWs(block[p])) p++;
    if (p >= block.size() || block[p] != '[') return false;
    const size_t close = FindMatchingBracket(block, p);
    if (close == std::string::npos) return false;
    size_t i = p + 1;
    while (i < close && out.size() < 24) {
        const char c = block[i];
        if (IsJsonWs(c) || c == ',' || c == '[' || c == ']' || c == '{' || c == '}') { i++; continue; }
        if (c == '"') { // skip object key strings
            size_t q = block.find('"', i + 1);
            if (q == std::string::npos || q >= close) break;
            i = q + 1;
            continue;
        }
        const char* start = block.c_str() + i;
        char* end = nullptr;
        errno = 0;
        const double v = strtod(start, &end);
        if (end == start) { i++; continue; }
        if (std::isfinite(v)) out.push_back(ClampToFloat(v, 0.0f));
        i = (size_t)(end - block.c_str());
    }
    return true;
}

// Locate "regions" -> '[' ... matching ']' and parse each inner {...} block independently.
// Returns true when a regions array was found (out may be empty for an empty array).
// legacyMode1 forces mode=1 for all parsed layers (v1 regionInvert=true migration).
static bool ParseRegionsArray(const std::string& json, std::vector<HdrRegion>& out, bool legacyMode1) {
    out.clear();
    size_t colon = FindTopLevelKeyColon(json, "regions");
    if (colon == std::string::npos) return false;
    size_t open = colon;
    while (open < json.size() && IsJsonWs(json[open])) open++;
    if (open >= json.size() || json[open] != '[') return false;
    size_t close = FindMatchingBracket(json, open);
    if (close == std::string::npos) return false;

    size_t p = open + 1;
    while (p < close && out.size() < 8) {
        size_t brace = json.find('{', p);
        if (brace == std::string::npos || brace >= close) break;
        std::string block = ExtractBraceBlock(json, brace);
        if (block.empty() || brace + block.size() > close + 1) break;
        HdrRegion r; // fresh defaults: no field leaks from previous layers/configs
        double v = 0.0;
        int b = 0;
        bool any = false;
        if (ReadJsonNumber(block, "x", v)) { r.x = ClampToFloat(v, r.x); any = true; }
        if (ReadJsonNumber(block, "y", v)) { r.y = ClampToFloat(v, r.y); any = true; }
        if (ReadJsonNumber(block, "w", v)) { r.w = ClampToFloat(v, r.w); any = true; }
        if (ReadJsonNumber(block, "h", v)) { r.h = ClampToFloat(v, r.h); any = true; }
        if (ReadJsonNumber(block, "mode", v)) { r.mode = ClampRoundToInt(v, 0, 2); any = true; }
        if (ReadJsonNumber(block, "shape", v)) { r.shape = ClampRoundToInt(v, 0, 3); any = true; }
        if (ReadJsonNumber(block, "angle", v)) { r.angle = ClampToFloat(v, 0.0f); any = true; }
        if (ReadJsonNumber(block, "radius", v)) { r.radius = ClampToFloat(v, 0.0f); any = true; }
        if (ReadJsonNumber(block, "feather", v)) {
            r.feather = ClampToFloat(v, 0.0f);
            r.featherInherit = false;
            any = true;
        }
        if (ReadJsonNumber(block, "strength", v)) { r.strength = ClampToFloat(v, 100.0f); any = true; }
        if (ReadJsonNumber(block, "lumaMin", v)) { r.lumaMin = ClampToFloat(v, 0.0f); any = true; }
        if (ReadJsonBool(block, "hueEnabled", b)) { r.hueEnabled = b; any = true; }
        if (ReadJsonNumber(block, "hueCenter", v)) { r.hueCenter = ClampToFloat(v, 180.0f); any = true; }
        if (ReadJsonNumber(block, "hueRange", v)) { r.hueRange = ClampToFloat(v, 35.0f); any = true; }
        if (ReadJsonNumber(block, "temp", v)) { r.temp = ClampToFloat(v, 0.0f); any = true; }
        if (ReadJsonNumber(block, "contrast", v)) { r.contrast = ClampToFloat(v, 0.0f); any = true; }
        if (ReadJsonNumber(block, "saturation", v)) { r.saturation = ClampToFloat(v, 0.0f); any = true; }
        std::vector<float> rawPts;
        if (ParsePtsArray(block, rawPts)) { r.pts.swap(rawPts); any = true; }
        if (legacyMode1) r.mode = 1;
        if (any) out.push_back(SanitizeHdrRegion(r));
        p = brace + block.size();
    }
    return true;
}

// ---- v1.2.1 5-point HDR luminance curve ----------------------------------
// The five control points are evenly spaced on the x axis (black, shadow,
// midtone, highlight, peak). Only their output y values are stored.
static void SanitizeCurvePoints(float pts[5]) {
    auto cl = [](float v, float lo, float hi) { return (std::max)(lo, (std::min)(hi, v)); };
    for (int i = 0; i < 5; i++) pts[i] = cl(std::isfinite(pts[i]) ? pts[i] : (float)i * 0.25f, 0.0f, 1.0f);
    // Fritsch-Carlson needs monotone data: keep the curve non-decreasing.
    for (int i = 1; i < 5; i++) pts[i] = (std::max)(pts[i], pts[i - 1]);
}

static bool CurveIsIdentity(const float pts[5]) {
    for (int i = 0; i < 5; i++) {
        if (fabsf(pts[i] - (float)i * 0.25f) > 1e-4f) return false;
    }
    return true;
}

// Monotone cubic Hermite (Fritsch-Carlson) sampled at 256 points.
static void BakeCurveLut(const float in[5], float out[256]) {
    float y[5];
    for (int i = 0; i < 5; i++) y[i] = in[i];
    SanitizeCurvePoints(y);
    if (CurveIsIdentity(y)) {
        for (int i = 0; i < 256; i++) out[i] = (float)i / 255.0f; // exact identity
        return;
    }
    const float h = 0.25f;
    float d[4];
    for (int i = 0; i < 4; i++) d[i] = (y[i + 1] - y[i]) / h;
    float m[5];
    m[0] = d[0];
    m[4] = d[3];
    for (int i = 1; i < 4; i++) m[i] = (d[i - 1] * d[i] <= 0.0f) ? 0.0f : (d[i - 1] + d[i]) * 0.5f;
    for (int i = 0; i < 4; i++) {
        if (fabsf(d[i]) < 1e-7f) {
            m[i] = 0.0f;
            m[i + 1] = 0.0f;
            continue;
        }
        const float a = m[i] / d[i];
        const float b = m[i + 1] / d[i];
        const float s = a * a + b * b;
        if (s > 9.0f) {
            const float t = 3.0f / sqrtf(s);
            m[i] = t * a * d[i];
            m[i + 1] = t * b * d[i];
        }
    }
    for (int k = 0; k < 256; k++) {
        const float x = (float)k / 255.0f;
        int seg = (int)(x / h);
        if (seg > 3) seg = 3;
        const float u = (x - (float)seg * h) / h;
        const float u2 = u * u, u3 = u2 * u;
        const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
        const float h10 = u3 - 2.0f * u2 + u;
        const float h01 = -2.0f * u3 + 3.0f * u2;
        const float h11 = u3 - u2;
        float v = h00 * y[seg] + h10 * h * m[seg] + h01 * y[seg + 1] + h11 * h * m[seg + 1];
        out[k] = (std::max)(0.0f, (std::min)(1.0f, v));
    }
}

// Parse "curvePoints": [y0, y1, y2, y3, y4]. Missing/invalid entries keep the
// linear default so old v1.2.0 files and partial configs stay compatible.
static bool ParseCurvePoints(const std::string& json, float pts[5]) {
    size_t p = FindTopLevelKeyColon(json, "curvePoints");
    if (p == std::string::npos) return false;
    while (p < json.size() && IsJsonWs(json[p])) p++;
    if (p >= json.size() || json[p] != '[') return false;
    const size_t close = FindMatchingBracket(json, p);
    if (close == std::string::npos) return false;
    float vals[5] = { 0.0f, 0.25f, 0.50f, 0.75f, 1.0f };
    int n = 0;
    size_t i = p + 1;
    while (i < close && n < 5) {
        const char c = json[i];
        if (IsJsonWs(c) || c == ',') { i++; continue; }
        if (c == '"') { size_t q = json.find('"', i + 1); if (q == std::string::npos || q >= close) break; i = q + 1; continue; }
        const char* start = json.c_str() + i;
        char* end = nullptr;
        errno = 0;
        const double v = strtod(start, &end);
        if (end == start) { i++; continue; }
        vals[n] = ClampToFloat(v, (float)n * 0.25f);
        n++;
        i = (size_t)(end - json.c_str());
    }
    if (n == 0) return false;
    SanitizeCurvePoints(vals);
    for (int k = 0; k < 5; k++) pts[k] = vals[k];
    return true;
}

static void ApplyParamsFromJson(const std::string& json, Params& p, bool includeGlobalMaster) {
    int b = 0;
    double v = 0;
    std::string str;
    if (includeGlobalMaster && ReadJsonBool(json, "hdrEnabled", b)) p.hdrEnabled = b;
    if (ReadJsonNumber(json, "contrast", v)) p.contrast = v;
    if (ReadJsonNumber(json, "saturation", v)) p.saturation = v;
    if (ReadJsonNumber(json, "middleGrayNits", v)) p.middleGray = v;
    if (ReadJsonNumber(json, "peakNits", v)) p.peak = v;

    if (ReadJsonBool(json, "postEnabled", b)) p.postEnabled = b;
    if (ReadJsonNumber(json, "highlightRolloff", v)) p.highlightRolloff = v;
    if (ReadJsonNumber(json, "shadowLift", v)) p.shadowLift = v;
    if (ReadJsonNumber(json, "vibrance", v)) p.vibrance = v;
    if (ReadJsonBool(json, "skinProtect", b)) p.skinProtect = b;
    if (ReadJsonString(json, "lutPath", str)) p.lutPath = str;
    if (ReadJsonNumber(json, "lutStrength", v)) p.lutStrength = v;

    // ---- v1.2.1 professional grade / selective bloom ----
    if (ReadJsonNumber(json, "whiteBalanceTemp", v)) p.whiteBalanceTemp = ClampRoundToInt(v, -50, 50);
    if (ReadJsonNumber(json, "whiteBalanceTint", v)) p.whiteBalanceTint = ClampRoundToInt(v, -50, 50);
    if (ReadJsonBool(json, "curveEnabled", b)) p.curveEnabled = b ? 1 : 0;
    ParseCurvePoints(json, p.curvePoints);
    if (ReadJsonNumber(json, "bloomStrength", v)) p.bloomStrength = ClampRoundToInt(v, 0, 100);
    if (ReadJsonNumber(json, "bloomThreshold", v)) p.bloomThreshold = ClampRoundToInt(v, 100, 300);
    if (ReadJsonNumber(json, "bloomRadius", v)) p.bloomRadius = ClampRoundToInt(v, 10, 100);

    // ---- region v2 top-level fields ----
    if (ReadJsonNumber(json, "regionFeather", v)) { // legacy top-level default feather
        p.regionFeather = (std::max)(0.0, (std::min)(20.0, v));
    }
    if (ReadJsonBool(json, "regionShowBorder", b)) p.regionShowBorder = b;
    if (ReadJsonBool(json, "regionBrushEnabled", b)) p.regionBrushEnabled = b;
    if (ReadJsonNumber(json, "regionBrushStrength", v)) {
        p.regionBrushStrength = (std::max)(0.0, (std::min)(150.0, v));
    }
    if (ReadJsonNumber(json, "regionBrushLumaMin", v)) {
        p.regionBrushLumaMin = (std::max)(0.0, (std::min)(95.0, v));
    }
    if (ReadJsonNumber(json, "regionBrushExcludeStrength", v)) {
        p.regionBrushExcludeStrength = (std::max)(0.0, (std::min)(100.0, v));
    }
    if (ReadJsonString(json, "regionMaskFile", str)) p.regionMaskFile = str;
    if (ReadJsonNumber(json, "regionMaskRev", v)) {
        const double rv = (std::max)(0.0, (std::min)(2147483647.0, std::floor(v + 0.5)));
        p.regionMaskRev = (int)rv;
    }
    if (ReadJsonBool(json, "regionEnabled", b)) p.regionEnabled = b;

    // v1 -> v2 migration, decided per JSON object so wallpaper profiles migrate
    // exactly like config.json. A block that carries regionInvert but no
    // regionBaseHdr holds v1 semantics: invert=true == global HDR everywhere
    // except the regions; invert=false == SDR base with HDR inside the regions.
    const bool hasBaseKey = HasJsonKey(json, "regionBaseHdr");
    int inv = 0;
    const bool hasInvert = ReadJsonBool(json, "regionInvert", inv);
    if (hasInvert) p.regionInvert = inv;
    bool legacyInvertTrue = false;
    if (hasBaseKey) {
        if (ReadJsonBool(json, "regionBaseHdr", b)) p.regionBaseHdr = b;
    } else if (hasInvert) {
        p.regionBaseHdr = inv ? 1 : 0;
        legacyInvertTrue = (inv != 0);
    }

    std::vector<HdrRegion> regs;
    if (ParseRegionsArray(json, regs, legacyInvertTrue)) {
        // Freshly parsed layers replace the whole list: no stale layer fields
        // from config.json survive a profile override (and vice versa).
        // Missing/empty regions fall back to the renderer's default left-half region.
        p.regions = regs;
    }
    if (legacyInvertTrue) {
        // v1 "invert" excluded the regions. If this block had no regions of its
        // own, the inherited (global) regions must still become SDR exclusions.
        for (HdrRegion& r : p.regions) r.mode = 1;
    }
}

static ULONGLONG GetFileStamp(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    return ((ULONGLONG)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
}

// Resolve the CCD monitor device path (normalized the same way Wallpaper Engine
// stores monitormap keys: '\' -> '/', high byte stripped) for the monitor that
// hosts `hwnd`. Falls back to the primary monitor when the window/monitor cannot
// be resolved.
static std::string GetMonitorPathForWindow(HWND hwnd) {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS || pathCount == 0)
        return "";
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
        return "";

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
        for (UINT32 i = 0; i < pathCount; i++) {
            UINT32 smIdx = paths[i].sourceInfo.modeInfoIdx;
            if (smIdx < modeCount && modes[smIdx].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
                const POINTL& pos = modes[smIdx].sourceMode.position;
                if (pos.x == 0 && pos.y == 0) { chosen = i; break; }
            }
        }
    }

    DISPLAYCONFIG_TARGET_DEVICE_NAME tn{};
    tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    tn.header.size = sizeof(tn);
    tn.header.adapterId = paths[chosen].targetInfo.adapterId;
    tn.header.id = paths[chosen].targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&tn.header) != ERROR_SUCCESS) return "";

    std::string out;
    for (const wchar_t* p = tn.monitorDevicePath; *p; ++p) {
        char c = (*p == L'\\') ? '/' : (char)(*p & 0x7F);
        out.push_back(c);
    }
    return out;
}

static size_t FindCaseInsensitive(const std::string& hay, const std::string& needle, size_t start = 0) {
    if (needle.empty() || start >= hay.size()) return std::string::npos;
    auto toLower = [](unsigned char c) -> char { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c; };
    for (size_t i = start; i + needle.size() <= hay.size(); i++) {
        size_t j = 0;
        while (j < needle.size() && toLower((unsigned char)hay[i + j]) == toLower((unsigned char)needle[j])) j++;
        if (j == needle.size()) return i;
    }
    return std::string::npos;
}

static std::string ExtractBraceBlock(const std::string& s, size_t openBrace) {
    if (openBrace >= s.size() || s[openBrace] != '{') return "";
    int depth = 0;
    bool inStr = false;
    for (size_t i = openBrace; i < s.size(); i++) {
        char c = s[i];
        if (inStr) {
            if (c == '\\' && i + 1 < s.size()) { i++; continue; }
            if (c == '"') inStr = false;
        } else {
            if (c == '"') inStr = true;
            else if (c == '{') depth++;
            else if (c == '}') {
                depth--;
                if (depth == 0) return s.substr(openBrace, i - openBrace + 1);
            }
        }
    }
    return "";
}

// Parse Wallpaper Engine config.json's "monitormap" -> "location" for a CCD
// monitor device path and return its "MonitorN" key ("" when unmatched).
static std::string MonitorKeyFromWeConfig(const std::string& j, const std::string& monPath) {
    if (j.empty() || monPath.empty()) return "";
    size_t mm = j.find("\"monitormap\"");
    if (mm == std::string::npos) return "";
    size_t mmOpen = j.find('{', mm);
    std::string mmBlock = ExtractBraceBlock(j, mmOpen);
    if (mmBlock.empty()) return "";
    std::string keyToken = "\"" + monPath + "\"";
    size_t hit = FindCaseInsensitive(mmBlock, keyToken);
    if (hit == std::string::npos) return "";
    size_t colon = mmBlock.find(':', hit + keyToken.size());
    size_t objOpen = (colon != std::string::npos) ? mmBlock.find('{', colon) : std::string::npos;
    std::string obj = ExtractBraceBlock(mmBlock, objOpen);
    double loc = -1;
    if (ReadJsonNumber(obj, "location", loc) && loc >= 0 && loc < 64) {
        return "Monitor" + std::to_string((int)(loc + 0.5));
    }
    return "";
}

// Return the raw "file" value of selectedwallpapers[monitorKey], falling back
// to the file entry of the selectedwallpapers object itself (old primary logic).
static std::string WallpaperFileFromWeConfig(const std::string& j, const std::string& monitorKey) {
    if (j.empty()) return "";
    size_t wc = j.find("\"wallpaperconfig\"");
    size_t sel = j.find("\"selectedwallpapers\"", wc != std::string::npos ? wc : 0);
    if (sel == std::string::npos) return "";
    size_t selOpen = j.find('{', sel);
    std::string selBlock = ExtractBraceBlock(j, selOpen);
    if (selBlock.empty()) return "";
    std::string targetBlock = selBlock;
    if (!monitorKey.empty()) {
        size_t mk = selBlock.find("\"" + monitorKey + "\"");
        if (mk != std::string::npos) {
            size_t mOpen = selBlock.find('{', mk);
            std::string mBlock = ExtractBraceBlock(selBlock, mOpen);
            if (!mBlock.empty()) targetBlock = mBlock;
        }
    }
    size_t f = targetBlock.find("\"file\"");
    if (f == std::string::npos) return "";
    size_t colon = targetBlock.find(':', f);
    if (colon == std::string::npos) return "";
    size_t q1 = targetBlock.find('"', colon);
    if (q1 == std::string::npos) return "";
    size_t q2 = targetBlock.find('"', q1 + 1);
    if (q2 == std::string::npos) return "";
    return targetBlock.substr(q1 + 1, q2 - q1 - 1);
}

static std::string WallpaperIdFromFileValue(const std::string& val) {
    size_t w = val.find("431960/");
    if (w == std::string::npos) w = val.find("431960\\");
    if (w != std::string::npos) {
        size_t a = w + 7, b = a;
        while (b < val.size() && isdigit((unsigned char)val[b])) b++;
        if (b > a) return val.substr(a, b - a);
    }
    for (size_t i = 0; i + 6 <= val.size();) {
        if (isdigit((unsigned char)val[i])) {
            size_t b = i;
            while (b < val.size() && isdigit((unsigned char)val[b])) b++;
            if (b - i >= 8 && b - i <= 12) return val.substr(i, b - i);
            i = b;
        } else i++;
    }
    return "";
}

// Wallpaper id selected for a given monitor key (primary fallback when the
// key is empty / not present in selectedwallpapers).
static std::string WallpaperIdFromWeConfig(const std::string& j, const std::string& monitorKey) {
    return WallpaperIdFromFileValue(WallpaperFileFromWeConfig(j, monitorKey));
}

// Legacy helper (primary monitor or an explicit window's monitor).
static std::string CurrentWallpaperId(const wchar_t* weDir, HWND hwnd = nullptr) {
    if (!weDir) return "";
    std::string j = ReadFileA(std::wstring(weDir) + L"\\config.json");
    if (j.empty()) return "";
    std::string monPath = GetMonitorPathForWindow(hwnd);
    std::string monitorKey = MonitorKeyFromWeConfig(j, monPath);
    return WallpaperIdFromWeConfig(j, monitorKey);
}

// Extract config.json["monitors"]["MonitorN"] as its own JSON object block.
static std::string ExtractMonitorOverride(const std::string& cfgJson, const std::string& monitorKey) {
    if (cfgJson.empty() || monitorKey.empty()) return "";
    size_t i = FindTopLevelKeyColon(cfgJson, "monitors");
    if (i == std::string::npos) return "";
    while (i < cfgJson.size() && IsJsonWs(cfgJson[i])) i++;
    if (i >= cfgJson.size() || cfgJson[i] != '{') return "";
    std::string monitors = ExtractBraceBlock(cfgJson, i);
    if (monitors.empty()) return "";
    size_t k = FindTopLevelKeyColon(monitors, monitorKey.c_str());
    if (k == std::string::npos) return "";
    while (k < monitors.size() && IsJsonWs(monitors[k])) k++;
    if (k >= monitors.size() || monitors[k] != '{') return "";
    return ExtractBraceBlock(monitors, k);
}

// Extract wallpaper-profiles.json[wpId] as a JSON object block.
static std::string ExtractProfileBlock(const std::string& profJson, const std::string& wpId) {
    if (profJson.empty() || wpId.empty()) return "";
    size_t i = FindTopLevelKeyColon(profJson, wpId.c_str());
    if (i == std::string::npos) return "";
    while (i < profJson.size() && IsJsonWs(profJson[i])) i++;
    if (i >= profJson.size() || profJson[i] != '{') return "";
    return ExtractBraceBlock(profJson, i);
}

// Merge one swap-chain's effective parameters:
//   top-level config.json -> config.json["monitors"][monitorKey] -> wallpaper profile
// wpKnown is the wallpapers.json switch value for this monitor's wallpaper.
static Params BuildParamsForMonitor(const std::string& cfgJson, const std::string& monitorKey,
                                    const std::string& profJson, const std::string& wpId, int wpKnown) {
    Params p;
    if (!cfgJson.empty()) ApplyParamsFromJson(cfgJson, p, true);
    if (!monitorKey.empty() && !cfgJson.empty()) {
        std::string monBlock = ExtractMonitorOverride(cfgJson, monitorKey);
        if (!monBlock.empty()) ApplyParamsFromJson(monBlock, p, true);
    }
    p.wpHdrEnabled = (wpKnown == 0) ? 0 : 1;
    if (!wpId.empty() && !profJson.empty()) {
        std::string block = ExtractProfileBlock(profJson, wpId);
        if (!block.empty()) ApplyParamsFromJson(block, p, false);
    }
    return p;
}

static int LookupWallpaper(const std::string& id) {
    if (id.empty()) return -1;
    std::string j = ReadFileA(DataDir() + L"\\wallpapers.json");
    std::string key = "\"" + id + "\"";
    size_t k = j.find(key);
    if (k == std::string::npos) return -1;
    size_t c = j.find(':', k + key.size());
    if (c == std::string::npos) return -1;
    return atoi(j.c_str() + c + 1) != 0 ? 1 : 0;
}

// ---------------------------------------------------------------- HLSL Shaders
static const char* kShadersHlslPartA = R"(
Texture2D src : register(t0);
Texture3D lutTex : register(t1);
Texture2D sdrSrc : register(t2);
Texture2D brushMaskTex : register(t3);
Texture1D curveTex : register(t4);
Texture2D bloomTex : register(t5);
SamplerState smp : register(s0);
cbuffer P : register(b0) {
    float g_white;
    float g_peak;
    float g_contrast;
    float g_saturation;
};
cbuffer PostP : register(b1) {
    float4 g_pp0; // sdrWhite, peak, rolloff, shadowLift
    float4 g_pp1; // vibrance, skinProtect, lutStrength, lutSize
    float4 g_pp2; // wbTemp [-1..1], wbTint [-1..1], curveEnabled [0/1], bloomStrength [0..1]
    float4 g_pp3; // bloomThreshold [1..3], bloomRadius [0.1..1], hasBloomTex [0/1], reserved
};
#define g_ppSdrWhite g_pp0.x
#define g_ppPeak g_pp0.y
#define g_ppRolloff g_pp0.z
#define g_ppShadowLift g_pp0.w
#define g_ppVibrance g_pp1.x
#define g_ppSkinProtect g_pp1.y
#define g_ppLutStrength g_pp1.z
#define g_ppLutSize g_pp1.w
// Layered region HDR v2 engine. RegionP is exactly 91 float4 = 1,456 bytes:
//   slot 0      g_regMeta      x: regionEnabled(0/1), y: count(0..8), z: baseHdr(0/1), w: showBorder(0/1)
//   slot 1      g_regScreen    x: aspect(w/h), y: invHeight(1.0/H px), z: postActive(0/1), w: brushEnabled(0/1)
//   slot 2      g_regBrush     x: brushStrength(0..1.5), y: brushLumaMin(0..0.95), z: hasBrushTex(0/1), w: excludeStrength(0..1)
//   slots 3..10 g_regRects[8]  rect/ellipse:(x,y,w,h); gradient:(p0.x,p0.y,p1.x,p1.y)
//   slots 11..18 g_regStyle[8] x: mode(0/1/2), y: shape(0/1/2/3), z: angleRad, w: cornerRadiusNorm(0..1)
//   slots 19..26 g_regEffect[8] x: feather(0..0.20), y: strength(0..1.5), z: lumaMin(0..0.95), w: hueEnabled(0/1)
//   slots 27..34 g_regHue[8]   x: hueCenterDeg, y: hueRangeDeg, z: polyOffset(vertex slots, 0..96), w: polyCount(0..12)
//   slots 35..82 g_regPolyPts[48] two vertices per float4 (x0,y0,x1,y1), up to 96 vertices
//   slots 83..90 g_regColor[8] x: local temp [-1..1], y: contrast [-1..1], z: saturation [-1..1], w: reserved
cbuffer RegionP : register(b2) {
    float4 g_regMeta;
    float4 g_regScreen;
    float4 g_regBrush;
    float4 g_regRects[8];
    float4 g_regStyle[8];
    float4 g_regEffect[8];
    float4 g_regHue[8];
    float4 g_regPolyPts[48];
    float4 g_regColor[8];
};
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    // Clockwise fullscreen triangle: (-1,-1) -> (-1,3) -> (3,-1)
    float2 p = float2(vid & 2, (vid << 1) & 2);
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = float2(p.x, 1.0 - p.y);
    return o;
}

float3 srgbToLinear(float3 c) {
    return (c <= 0.04045) ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

float3 linearToSrgb(float3 c) {
    c = max(c, 0.0);
    return (c <= 0.0031308) ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

// ================= Layered region HDR v2 =================
// All geometry is evaluated in "aspect space": p = (uv.x * aspect, uv.y). Both
// axes are measured in screen heights, so SDF distances, feather widths and the
// pixel-based border are uniform horizontally and vertically on any aspect ratio.

float2 RegionRotateMinus(float2 dp, float angleRad) {
    float s = sin(angleRad), c = cos(angleRad);
    // R(-angle) applied to the query offset: local->screen rotation is R(+angle),
    // i.e. positive angle is visually clockwise with y pointing down.
    return float2(dp.x * c + dp.y * s, -dp.x * s + dp.y * c);
}

// Rounded, rotated rectangle: exact rounded-box SDF in aspect space.
float RegionRoundedBoxSdf(float2 p, float4 rect, float angleRad, float radiusNorm) {
    float aspect = max(g_regScreen.x, 1e-3);
    float2 c = (rect.xy + rect.zw * 0.5) * float2(aspect, 1.0);
    float2 ha = max(rect.zw * 0.5 * float2(aspect, 1.0), 1e-4);
    float2 dp = RegionRotateMinus(p - c, angleRad);
    float rad = saturate(radiusNorm) * min(ha.x, ha.y);
    float2 q = abs(dp) - (ha - rad);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - rad;
}

// Rotated ellipse with a gradient-normalized (approximate distance) SDF.
float RegionEllipseSdf(float2 p, float4 rect, float angleRad) {
    float aspect = max(g_regScreen.x, 1e-3);
    float2 c = (rect.xy + rect.zw * 0.5) * float2(aspect, 1.0);
    float2 ha = max(rect.zw * 0.5 * float2(aspect, 1.0), 1e-4);
    float2 dp = RegionRotateMinus(p - c, angleRad);
    float2 invHa = 1.0 / ha;
    float2 e = dp * invHa;
    float k0 = length(e);
    float k1 = length(e * invHa);
    return (k1 > 1e-6) ? (k0 - 1.0) / k1 : -min(ha.x, ha.y);
}

// g_regPolyPts packs two vertices per float4; polyOffset is a vertex slot index.
float2 RegionPolyVertex(int idx) {
    float4 v = g_regPolyPts[idx >> 1];
    float2 q = ((idx & 1) != 0) ? v.zw : v.xy;
    // Config vertices are normalized UV; like all other geometry, convert them to
    // aspect space so polygon SDF distances, feather and border are uniform.
    return q * float2(max(g_regScreen.x, 1e-3), 1.0);
}

// Exact 2D polygon SDF: works for concave and convex polygons and either winding.
float RegionPolygonSdf(float2 p, int polyOffset, int polyCount) {
    float2 v0 = RegionPolyVertex(polyOffset);
    float2 d0 = p - v0;
    float dist2 = dot(d0, d0);
    float sgn = 1.0;
    int j = polyCount - 1;
    [loop] for (int i = 0; i < polyCount; i++) {
        float2 vi = RegionPolyVertex(polyOffset + i);
        float2 vj = RegionPolyVertex(polyOffset + j);
        float2 e = vj - vi;
        float2 w = p - vi;
        float2 b = w - e * clamp(dot(w, e) / max(dot(e, e), 1e-9), 0.0, 1.0);
        dist2 = min(dist2, dot(b, b));
        bool c1 = p.y >= vi.y;
        bool c2 = p.y < vj.y;
        bool c3 = e.x * w.y > e.y * w.x;
        if ((c1 && c2 && c3) || (!c1 && !c2 && !c3)) sgn = -sgn;
        j = i;
    }
    return sgn * sqrt(max(dist2, 0.0));
}

int RegionLayerMode(int k) {
    return (int)clamp(floor(g_regStyle[k].x + 0.5), 0.0, 2.0);
}

int RegionLayerShape(int k) {
    return (int)clamp(floor(g_regStyle[k].y + 0.5), 0.0, 3.0);
}

float RegionLayerSdf(float2 uv, int k, float aspect) {
    float2 p = uv * float2(aspect, 1.0);
    float4 rect = g_regRects[k];
    float4 style = g_regStyle[k];
    int shape = RegionLayerShape(k);
    float sdf;
    if (shape == 1) {
        sdf = RegionEllipseSdf(p, rect, style.z);
    } else if (shape == 3) {
        int polyOffset = (int)clamp(floor(g_regHue[k].z + 0.5), 0.0, 96.0);
        int polyCount = (int)clamp(floor(g_regHue[k].w + 0.5), 0.0, 12.0);
        if (polyCount >= 3 && polyOffset + polyCount <= 96) {
            sdf = RegionPolygonSdf(p, polyOffset, polyCount);
        } else {
            // Defensive fallback: config sanitization already supplies a 4-point diamond.
            sdf = RegionRoundedBoxSdf(p, rect, 0.0, style.w);
        }
    } else {
        sdf = RegionRoundedBoxSdf(p, rect, style.z, style.w);
    }
    return sdf;
}

// Gradient parameter: p0 = 100% effect, p1 = 0% effect, both in aspect space.
float RegionGradientT(float2 p, float4 rect) {
    float aspect = max(g_regScreen.x, 1e-3);
    float2 p0 = rect.xy * float2(aspect, 1.0);
    float2 p1 = rect.zw * float2(aspect, 1.0);
    float2 v = p1 - p0;
    return saturate(dot(p - p0, v) / max(dot(v, v), 1e-6));
}

float RegionLayerSpatialMask(float2 uv, int k, float aspect) {
    float mask = 1.0;
    int shape = RegionLayerShape(k);
    if (shape == 2) {
        float t = RegionGradientT(uv * float2(aspect, 1.0), g_regRects[k]);
        mask = 1.0 - smoothstep(0.0, 1.0, t);
    } else {
        float feather = clamp(g_regEffect[k].x, 0.0, 0.20);
        float sdf = RegionLayerSdf(uv, k, aspect);
        if (feather <= 1e-4) mask = (sdf <= 0.0) ? 1.0 : 0.0; // hard edge at 0%
        else mask = 1.0 - smoothstep(-feather * 0.5, feather * 0.5, sdf);
    }
    return mask;
}

float3 RegionRgbToHsv(float3 c) {
    float4 K = float4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    float4 p = lerp(float4(c.bg, K.wz), float4(c.gb, K.xy), step(c.b, c.g));
    float4 q = lerp(float4(p.xyw, c.r), float4(c.r, p.yzx), step(p.x, c.r));
    float d = q.x - min(q.w, q.y);
    float e = 1.0e-10;
    return float3(abs(q.z + (q.w - q.y) / (6.0 * d + e)), d / (q.x + e), q.x);
}

// Per-layer content gate: lumaMin and optional hue window (computed on the SDR
// source). gate == 1 when neither is enabled, so modes 0/1/2 are unaffected.
float RegionLayerGate(float3 sdrSrgb, int k) {
    float gate = 1.0;
    float lumaMin = clamp(g_regEffect[k].z, 0.0, 0.95);
    if (lumaMin > 0.005) {
        float luma = dot(sdrSrgb, float3(0.2126, 0.7152, 0.0722));
        gate *= smoothstep(lumaMin - 0.08, lumaMin + 0.08, luma);
    }
    if (g_regEffect[k].w > 0.5) {
        float3 hsv = RegionRgbToHsv(sdrSrgb);
        float hueDeg = hsv.x * 360.0;
        float dh = abs(hueDeg - g_regHue[k].x);
        dh = min(dh, 360.0 - dh);
        float hueRange = clamp(g_regHue[k].y, 5.0, 90.0);
        gate *= (1.0 - smoothstep(hueRange * 0.7, hueRange, dh)) * smoothstep(0.08, 0.22, hsv.y);
    }
    return gate;
}

float RegionBrushLumaGate(float3 sdrSrgb) {
    float lumaMin = clamp(g_regBrush.y, 0.0, 0.95);
    if (lumaMin <= 0.005) return 1.0;
    float luma = dot(sdrSrgb, float3(0.2126, 0.7152, 0.0722));
    return smoothstep(lumaMin - 0.08, lumaMin + 0.08, luma);
}

float3 EvalHdrStrength(float3 sdrLin, float3 hdrCol, float strength, float peakW) {
    float s = max(strength, 0.0);
    if (s <= 1.0) return lerp(sdrLin, hdrCol, s);
    return min(hdrCol + max(hdrCol - sdrLin, 0.0) * ((s - 1.0) * 1.4), peakW);
}

// v1.2.1 per-layer local colour grade, applied to the layer's target colour
// before it is blended into the composite. lc = (temp, contrast, saturation)
// normalized to [-1, 1]; all three near zero => fast path returns c unchanged.
float3 RegionLocalColor(float3 c, int k, float sdrW) {
    float3 lc = g_regColor[k].xyz;
    if (max(max(abs(lc.x), abs(lc.y)), abs(lc.z)) < 1e-4) return c;
    if (abs(lc.x) > 1e-4) {
        // Same energy-conserving linear RGB gain as the global white balance.
        float3 gain = float3(1.0 + lc.x * 0.18, 1.0, 1.0 - lc.x * 0.18);
        gain /= max(dot(gain, float3(0.2126, 0.7152, 0.0722)), 1e-4);
        c *= gain;
    }
    if (abs(lc.y) > 1e-4) {
        // HDR-safe contrast around the SDR mid-grey pivot; negative values
        // compress toward the pivot, positive values expand, never below 0.
        float pivot = max(sdrW * 0.5, 1e-3);
        float slope = 1.0 + lc.y * 0.75;
        c = max((c - pivot) * slope + pivot, 0.0);
    }
    if (abs(lc.z) > 1e-4) {
        float y = dot(c, float3(0.2126, 0.7152, 0.0722));
        c = max(lerp(float3(y, y, y), c, 1.0 + lc.z), 0.0);
    }
    return max(c, 0.0);
}

)";
static const char* kShadersHlslPartB = R"(
// Mode colors (sRGB -> linear scRGB, scaled to the active SDR white level):
// HDR enhance = #76B900 green, SDR exclude = #F59E0B amber, eye-care dim = #60A5FA blue.
float3 RegionBorderColor(int mode, float sdrW) {
    if (mode == 1) return srgbToLinear(float3(245.0, 158.0, 11.0) / 255.0) * sdrW;
    if (mode == 2) return srgbToLinear(float3(96.0, 165.0, 250.0) / 255.0) * sdrW;
    return srgbToLinear(float3(118.0, 185.0, 0.0) / 255.0) * sdrW;
}

// ~2px core plus anti-aliased falloff (strictly proportional to 1/H pixel units).
float RegionStrokeAlpha(float dist, float invHeight) {
    float hwOuter = 2.2 * invHeight;
    float hwInner = min(1.0 * invHeight, hwOuter);
    return saturate((hwOuter - dist) / max(hwOuter - hwInner, 1e-9));
}

// Gradient preview: t=0.5 middle line plus ring markers at p0 / p1.
float RegionGradientBorderAlpha(float2 uv, int k, float invHeight) {
    float aspect = max(g_regScreen.x, 1e-3);
    float2 p = uv * float2(aspect, 1.0);
    float4 rect = g_regRects[k];
    float2 p0 = rect.xy * float2(aspect, 1.0);
    float2 p1 = rect.zw * float2(aspect, 1.0);
    float2 v = p1 - p0;
    float len = length(v);
    float a = 0.0;
    if (len > 1e-4) {
        float2 dir = v / len;
        float2 mid = (p0 + p1) * 0.5;
        a = RegionStrokeAlpha(abs(dot(p - mid, dir)), invHeight);
    }
    float ringR = 6.0 * invHeight;
    a = max(a, RegionStrokeAlpha(abs(length(p - p0) - ringR), invHeight));
    a = max(a, RegionStrokeAlpha(abs(length(p - p1) - ringR), invHeight));
    return a;
}

float RegionLayerBorderAlpha(float2 uv, int k, float aspect, float invHeight) {
    float a;
    if (RegionLayerShape(k) == 2) a = RegionGradientBorderAlpha(uv, k, invHeight);
    else a = RegionStrokeAlpha(abs(RegionLayerSdf(uv, k, aspect)), invHeight);
    return a;
}

// Shared region + brush + border compositor, used by both PSPostProcess and
// PSHdrFallback. sdrSrgb is saturate(sdrSrc.Sample); hdrCol is the HDR candidate
// (post-graded in the PS path). Called only when g_regMeta.x > 0.5.
float3 ComposeRegions(float2 uv, float3 sdrSrgb, float3 hdrCol, float sdrW, float peakW) {
    float aspect = max(g_regScreen.x, 1e-3);
    float invHeight = max(g_regScreen.y, 1e-9);
    float3 sdrLin = srgbToLinear(sdrSrgb) * sdrW;
    int count = (int)clamp(floor(g_regMeta.y + 0.5), 0.0, 8.0);
    float3 cur = (g_regMeta.z > 0.5) ? hdrCol : sdrLin; // baseHdr selects the starting point

    // Layers are composited in array order: index 0 (bottom) -> count-1 (top).
    [loop] for (int k = 0; k < 8; k++) {
        if (k >= count) break;
        float spatialMask = RegionLayerSpatialMask(uv, k, aspect);
        float gate = RegionLayerGate(sdrSrgb, k); // 1 when lumaMin == 0 && hue disabled
        float w = spatialMask * gate;
        int mode = RegionLayerMode(k);
        float strength = g_regEffect[k].y;
        float3 target;
        if (mode == 0) {
            target = EvalHdrStrength(sdrLin, hdrCol, strength, peakW);
        } else if (mode == 1) {
            target = sdrLin;
            w *= saturate(strength);
        } else {
            target = sdrLin * (1.0 - clamp(strength, 0.0, 0.85));
        }
        // v1.2.1 local colour grade (temp / contrast / saturation) on this
        // layer's target colour; a zero-grade layer skips the work entirely.
        target = RegionLocalColor(target, k, sdrW);
        cur = lerp(cur, target, saturate(w));
    }

    // Freehand RG8 mask: R = HDR enhance weight (subject to brushLumaMin),
    // G = SDR exclude weight (direct). Both are sampled in normalized screen UV.
    if (g_regScreen.w > 0.5 && g_regBrush.z > 0.5) {
        float2 b = brushMaskTex.Sample(smp, uv).rg;
        float rWeight = saturate(b.r * RegionBrushLumaGate(sdrSrgb));
        float3 hdrBrush = EvalHdrStrength(sdrLin, hdrCol, g_regBrush.x, peakW);
        cur = lerp(cur, hdrBrush, rWeight);
        cur = lerp(cur, sdrLin, saturate(b.g * g_regBrush.w));
    }

    // Borders are drawn last (after all layers and the brush), colored by mode.
    if (g_regMeta.w > 0.5) {
        [loop] for (int kb = 0; kb < 8; kb++) {
            if (kb >= count) break;
            float a = RegionLayerBorderAlpha(uv, kb, aspect, invHeight);
            if (a > 0.0) cur = lerp(cur, RegionBorderColor(RegionLayerMode(kb), sdrW), a);
        }
    }
    return max(cur, 0.0);
}

// Format conversion copy (e.g. BGRA8 -> RGBA8)
float4 PSCopy(VSOut i) : SV_Target {
    return float4(saturate(src.Sample(smp, i.uv).rgb), 1.0);
}

// Neutral sRGB -> linear scRGB scaled by Windows SDR white level (when HDR master switch is OFF)
float4 PSNeutral(VSOut i) : SV_Target {
    float3 s = saturate(src.Sample(smp, i.uv).rgb);
    float3 lin = srgbToLinear(s);
    return float4(max(lin * g_white, 0.0), 1.0);
}

// Analytical HDR fallback (only if NGX TrueHDR is unavailable)
float4 PSHdrFallback(VSOut i) : SV_Target {
    float3 s = saturate(src.Sample(smp, i.uv).rgb);
    float3 lin = srgbToLinear(s);
    float3 c = pow(max(lin, 1e-6) / 0.18, lerp(0.85, 1.35, g_contrast)) * 0.18;
    float3 hdr = c * g_white;
    float y = dot(hdr, float3(0.2126, 0.7152, 0.0722));
    hdr = lerp(float3(y, y, y), hdr, 1.0 + (g_saturation - 0.5) * 1.25);
    float mx = max(max(hdr.r, hdr.g), hdr.b);
    if (mx > g_peak) hdr *= g_peak / mx;
    hdr = max(hdr, 0.0);

    if (g_regMeta.x > 0.5) {
        // Same region/brush/border compositor as PSPostProcess. In the fallback
        // pass t0 and t2 are both bound to the SDR shadow buffer.
        float sdrW = max(g_ppSdrWhite, 0.5);
        float peakW = max(g_ppPeak, sdrW * 1.2);
        hdr = ComposeRegions(i.uv, s, hdr, sdrW, peakW);
    }
    return float4(max(hdr, 0.0), 1.0);
}

// Linear scRGB Post-Processing (applied after NGX TrueHDR)
float4 PSPostProcess(VSOut i) : SV_Target {
    float3 hdr = max(src.Sample(smp, i.uv).rgb, 0.0);
    float sdrW = max(g_ppSdrWhite, 0.5);
    float peakW = max(g_ppPeak, sdrW * 1.2);

    // g_regScreen.z = postActive: run grading only when post is enabled AND has effective parameters.
    // (When post is inactive but region HDR is on, hdr stays untouched TrueHDR output here.)
    if (g_regScreen.z > 0.5) {
    // 1. Shadow Lift / Black Level (dark toe only, preserves pure black & midtones)
    if (abs(g_ppShadowLift) > 0.001) {
        float y = dot(hdr, float3(0.2126, 0.7152, 0.0722));
        float yn = y / sdrW;
        float wShadow = 1.0 - smoothstep(0.0, 0.35, yn);
        if (y > 1e-5 && wShadow > 0.001) {
            float gamma = (g_ppShadowLift > 0.0)
                ? (1.0 - g_ppShadowLift * 0.65)
                : (1.0 + (-g_ppShadowLift) * 0.75);
            float yTarget = pow(max(yn, 1e-5), gamma) * sdrW;
            float yNew = lerp(y, yTarget, wShadow * 0.85);
            hdr *= (yNew / y);
        }
    }

    // 2. Highlight Roll-off (smooth C1 Reinhard knee above knee threshold)
    if (g_ppRolloff > 0.001) {
        float mx = max(hdr.r, max(hdr.g, hdr.b));
        float knee = sdrW * lerp(1.25, 0.75, g_ppRolloff);
        float targetMax = lerp(peakW, max(sdrW * 1.45, peakW * 0.55), g_ppRolloff);
        if (mx > knee) {
            float over = mx - knee;
            float headroom = max(targetMax - knee, 0.15);
            float compressed = knee + headroom * (over / (over + headroom));
            hdr *= (compressed / mx);
        }
    }

    // 3. Vibrance + Skin-Tone Protection
    if (abs(g_ppVibrance) > 0.001) {
        float3 cn = hdr / max(hdr + sdrW * 0.5, 1e-5);
        float cMax = max(cn.r, max(cn.g, cn.b));
        float cMin = min(cn.r, min(cn.g, cn.b));
        float sat = (cMax > 1e-5) ? (cMax - cMin) / cMax : 0.0;

        float skinMask = 0.0;
        if (g_ppSkinProtect > 0.5 && cMax > 0.02) {
            float3 nr = cn / cMax;
            float rDom = smoothstep(0.82, 0.98, nr.r);
            float gRange = smoothstep(0.35, 0.55, nr.g) * (1.0 - smoothstep(0.82, 0.96, nr.g));
            float bBelow = smoothstep(0.03, 0.16, nr.g - nr.b);
            skinMask = rDom * gRange * bBelow;
        }

        float vibWeight = (1.0 - sat * 0.75) * (1.0 - skinMask * 0.85);
        float satScale = max(0.0, 1.0 + g_ppVibrance * 0.75 * vibWeight);
        float y = dot(hdr, float3(0.2126, 0.7152, 0.0722));
        hdr = max(lerp(float3(y, y, y), hdr, satScale), 0.0);
    }

    // 4. HDR-safe 3D LUT (.cube) grading
    if (g_ppLutSize > 1.5 && g_ppLutStrength > 0.001) {
        float mx = max(hdr.r, max(hdr.g, hdr.b));
        float scale = max(mx, sdrW);
        float3 lin01 = saturate(hdr / scale);
        float3 srgb01 = saturate(linearToSrgb(lin01));
        float invN = 1.0 / g_ppLutSize;
        float3 uvw = srgb01 * (1.0 - invN) + 0.5 * invN;
        float3 gradedSrgb = saturate(lutTex.SampleLevel(smp, uvw, 0).rgb);
        float3 gradedHdr = srgbToLinear(gradedSrgb) * scale;
        hdr = lerp(hdr, gradedHdr, g_ppLutStrength);
    }

    // 5. Energy-conserving global white balance (linear RGB gain normalized so
    //    that neutral grey keeps its exact luminance).
    if (abs(g_pp2.x) + abs(g_pp2.y) > 0.001) {
        float wbT = g_pp2.x, wbTint = g_pp2.y;
        float3 wbGain = float3(1.0 + wbT * 0.18 + wbTint * 0.06,
                               1.0 - wbTint * 0.12,
                               1.0 - wbT * 0.18 + wbTint * 0.06);
        wbGain /= max(dot(wbGain, float3(0.2126, 0.7152, 0.0722)), 1e-4);
        hdr *= wbGain;
    }

    // 6. Five-point HDR luminance curve: perceptual log2 mapping [0,1] through
    //    the 256-entry 1D LUT, inverse mapping back to linear, hue preserved.
    if (g_pp2.z > 0.5) {
        float y = dot(hdr, float3(0.2126, 0.7152, 0.0722));
        if (y > 1e-5) {
            float denom = max(log2(1.0 + peakW / sdrW * 4.0), 1e-5);
            float t = saturate(log2(1.0 + y / sdrW * 4.0) / denom);
            float tNew = saturate(curveTex.SampleLevel(smp, t, 0).r);
            float yNew = max(pow(2.0, tNew * denom) - 1.0, 0.0) * sdrW * 0.25;
            hdr *= yNew / y;
        }
    }

    // 7. Selective HDR bloom composite (t5 holds the blurred quarter-res glow).
    //    Added before ComposeRegions so SDR-exclude / dim regions naturally
    //    suppress bloom spill.
    if (g_pp3.z > 0.5 && g_pp2.w > 0.001) {
        float3 glow = max(bloomTex.Sample(smp, i.uv).rgb, 0.0);
        hdr += glow * (g_pp2.w * 0.65);
    }
    }

    // Region compositing runs after post-processing so hdrCol is the graded HDR
    // candidate. When regionEnabled is off this branch is skipped entirely: no
    // sdrSrc sample, no luma/hue gate and no region/brush work (v1 behavior).
    if (g_regMeta.x > 0.5) {
        float3 sdrSrgb = saturate(sdrSrc.Sample(smp, i.uv).rgb);
        hdr = ComposeRegions(i.uv, sdrSrgb, hdr, sdrW, peakW);
    }
    return float4(max(hdr, 0.0), 1.0);
}

// ================= Selective HDR Bloom passes (v1.2.1) =================
// Soft-knee bright pass: energy above sdrW * bloomThreshold (g_pp3.x).
float4 PSBloomExtract(VSOut i) : SV_Target {
    float3 c = max(src.Sample(smp, i.uv).rgb, 0.0);
    float sdrW = max(g_pp0.x, 0.5);
    float threshold = sdrW * clamp(g_pp3.x, 1.0, 3.0);
    float knee = max(threshold * 0.5, 1e-3);
    float br = max(c.r, max(c.g, c.b));
    float over = max(br - threshold, 0.0);          // hard zero below the threshold
    float soft = saturate(over / knee);             // smoothstep soft knee above it
    float kneeWeight = soft * soft * (3.0 - 2.0 * soft);
    float contrib = over * kneeWeight / max(br, 1e-5);
    return float4(max(c * contrib, 0.0), 1.0);
}

// 9-tap separable Gaussian blur, quarter resolution, step scaled by bloomRadius.
float4 PSBloomBlurH(VSOut i) : SV_Target {
    float2 texel = float2(g_regScreen.y / max(g_regScreen.x, 1e-3), g_regScreen.y) * 4.0;
    float stepPx = lerp(0.6, 2.4, saturate(g_pp3.y));
    float2 d = float2(texel.x * stepPx, 0.0);
    float3 c = src.Sample(smp, i.uv).rgb * 0.2270270270;
    c += (src.Sample(smp, i.uv + d * 1.0).rgb + src.Sample(smp, i.uv - d * 1.0).rgb) * 0.1945945946;
    c += (src.Sample(smp, i.uv + d * 2.0).rgb + src.Sample(smp, i.uv - d * 2.0).rgb) * 0.1216216216;
    c += (src.Sample(smp, i.uv + d * 3.0).rgb + src.Sample(smp, i.uv - d * 3.0).rgb) * 0.0540540541;
    c += (src.Sample(smp, i.uv + d * 4.0).rgb + src.Sample(smp, i.uv - d * 4.0).rgb) * 0.0162162162;
    return float4(max(c, 0.0), 1.0);
}

float4 PSBloomBlurV(VSOut i) : SV_Target {
    float2 texel = float2(g_regScreen.y / max(g_regScreen.x, 1e-3), g_regScreen.y) * 4.0;
    float stepPx = lerp(0.6, 2.4, saturate(g_pp3.y));
    float2 d = float2(0.0, texel.y * stepPx);
    float3 c = src.Sample(smp, i.uv).rgb * 0.2270270270;
    c += (src.Sample(smp, i.uv + d * 1.0).rgb + src.Sample(smp, i.uv - d * 1.0).rgb) * 0.1945945946;
    c += (src.Sample(smp, i.uv + d * 2.0).rgb + src.Sample(smp, i.uv - d * 2.0).rgb) * 0.1216216216;
    c += (src.Sample(smp, i.uv + d * 3.0).rgb + src.Sample(smp, i.uv - d * 3.0).rgb) * 0.0540540541;
    c += (src.Sample(smp, i.uv + d * 4.0).rgb + src.Sample(smp, i.uv - d * 4.0).rgb) * 0.0162162162;
    return float4(max(c, 0.0), 1.0);
}
)";

// Split into two literals: MSVC's per-literal length limit is smaller than the
// full v2 shader source. The parts are concatenated once per resource rebuild.
static std::string ShaderSource() {
    return std::string(kShadersHlslPartA) + kShadersHlslPartB;
}

// ---------------------------------------------------------------- Full D3D11 State Guard
struct D3D11StateGuard {
    ID3D11DeviceContext* ctx = nullptr;

    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    ID3D11BlendState* bs = nullptr;
    FLOAT blendFactor[4] = {};
    UINT sampleMask = 0xFFFFFFFF;
    ID3D11DepthStencilState* dss = nullptr;
    UINT stencilRef = 0;

    ID3D11RasterizerState* rs = nullptr;
    UINT numVps = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
    UINT numScissors = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_RECT scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};

    ID3D11InputLayout* il = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11ComputeShader* cs = nullptr;
    ID3D11GeometryShader* gs = nullptr;
    ID3D11HullShader* hs = nullptr;
    ID3D11DomainShader* ds = nullptr;

    ID3D11ShaderResourceView* psSrvs[8] = {};
    ID3D11SamplerState* psSmps[4] = {};
    ID3D11Buffer* psCbs[4] = {};

    ID3D11ShaderResourceView* csSrvs[8] = {};
    ID3D11UnorderedAccessView* csUavs[8] = {};
    ID3D11SamplerState* csSmps[4] = {};
    ID3D11Buffer* csCbs[4] = {};

    explicit D3D11StateGuard(ID3D11DeviceContext* c) : ctx(c) {
        if (!ctx) return;
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
        ctx->OMGetBlendState(&bs, blendFactor, &sampleMask);
        ctx->OMGetDepthStencilState(&dss, &stencilRef);

        ctx->RSGetState(&rs);
        ctx->RSGetViewports(&numVps, vps);
        ctx->RSGetScissorRects(&numScissors, scissors);

        ctx->IAGetInputLayout(&il);
        ctx->IAGetPrimitiveTopology(&topo);

        ctx->VSGetShader(&vs, nullptr, nullptr);
        ctx->PSGetShader(&ps, nullptr, nullptr);
        ctx->CSGetShader(&cs, nullptr, nullptr);
        ctx->GSGetShader(&gs, nullptr, nullptr);
        ctx->HSGetShader(&hs, nullptr, nullptr);
        ctx->DSGetShader(&ds, nullptr, nullptr);

        ctx->PSGetShaderResources(0, 8, psSrvs);
        ctx->PSGetSamplers(0, 4, psSmps);
        ctx->PSGetConstantBuffers(0, 4, psCbs);

        ctx->CSGetShaderResources(0, 8, csSrvs);
        ctx->CSGetUnorderedAccessViews(0, 8, csUavs);
        ctx->CSGetSamplers(0, 4, csSmps);
        ctx->CSGetConstantBuffers(0, 4, csCbs);
    }

    void SetCleanFullscreenState(UINT w, UINT h) {
        if (!ctx) return;
        // Unbind RTVs/UAVs/SRVs first to prevent D3D11 hazard warnings
        ID3D11RenderTargetView* nullRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
        ID3D11UnorderedAccessView* nullUavs[8] = {};
        ID3D11ShaderResourceView* nullSrvs[8] = {};
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, nullRtvs, nullptr);
        ctx->CSSetUnorderedAccessViews(0, 8, nullUavs, nullptr);
        ctx->CSSetShaderResources(0, 8, nullSrvs);
        ctx->PSSetShaderResources(0, 8, nullSrvs);

        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->RSSetState(nullptr);
        ctx->RSSetScissorRects(0, nullptr);
        D3D11_VIEWPORT vp{0.f, 0.f, (float)w, (float)h, 0.f, 1.f};
        ctx->RSSetViewports(1, &vp);

        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->GSSetShader(nullptr, nullptr, 0);
        ctx->HSSetShader(nullptr, nullptr, 0);
        ctx->DSSetShader(nullptr, nullptr, 0);
        ctx->CSSetShader(nullptr, nullptr, 0);
    }

    ~D3D11StateGuard() {
        if (!ctx) return;
        // Clear hazards before restoring
        ID3D11ShaderResourceView* nullSrvs[8] = {};
        ID3D11UnorderedAccessView* nullUavs[8] = {};
        ctx->PSSetShaderResources(0, 8, nullSrvs);
        ctx->CSSetShaderResources(0, 8, nullSrvs);
        ctx->CSSetUnorderedAccessViews(0, 8, nullUavs, nullptr);

        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
        ctx->OMSetBlendState(bs, blendFactor, sampleMask);
        ctx->OMSetDepthStencilState(dss, stencilRef);

        ctx->RSSetState(rs);
        ctx->RSSetViewports(numVps, vps);
        ctx->RSSetScissorRects(numScissors, scissors);

        ctx->IASetInputLayout(il);
        if (topo != D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED) ctx->IASetPrimitiveTopology(topo);

        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->CSSetShader(cs, nullptr, 0);
        ctx->GSSetShader(gs, nullptr, 0);
        ctx->HSSetShader(hs, nullptr, 0);
        ctx->DSSetShader(ds, nullptr, 0);

        ctx->PSSetShaderResources(0, 8, psSrvs);
        ctx->PSSetSamplers(0, 4, psSmps);
        ctx->PSSetConstantBuffers(0, 4, psCbs);

        ctx->CSSetShaderResources(0, 8, csSrvs);
        ctx->CSSetUnorderedAccessViews(0, 8, csUavs, nullptr);
        ctx->CSSetSamplers(0, 4, csSmps);
        ctx->CSSetConstantBuffers(0, 4, csCbs);

        for (auto* p : rtvs) if (p) p->Release();
        if (dsv) dsv->Release();
        if (bs) bs->Release();
        if (dss) dss->Release();
        if (rs) rs->Release();
        if (il) il->Release();
        if (vs) vs->Release();
        if (ps) ps->Release();
        if (cs) cs->Release();
        if (gs) gs->Release();
        if (hs) hs->Release();
        if (ds) ds->Release();
        for (auto* p : psSrvs) if (p) p->Release();
        for (auto* p : psSmps) if (p) p->Release();
        for (auto* p : psCbs) if (p) p->Release();
        for (auto* p : csSrvs) if (p) p->Release();
        for (auto* p : csUavs) if (p) p->Release();
        for (auto* p : csSmps) if (p) p->Release();
        for (auto* p : csCbs) if (p) p->Release();
    }
};

// ---------------------------------------------------------------- Per-swapchain state
struct ScState {
    IDXGISwapChain* sc = nullptr;
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;

    // Shadow back buffer exposed to Wallpaper Engine in its original requested SDR format
    ID3D11Texture2D* shadowTex = nullptr;
    ID3D11ShaderResourceView* shadowSrv = nullptr;
    DXGI_FORMAT shadowFmt = DXGI_FORMAT_UNKNOWN;
    UINT shadowW = 0, shadowH = 0;

    // Processing resources
    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* psCopy = nullptr;
    ID3D11PixelShader* psNeutral = nullptr;
    ID3D11PixelShader* psHdrFallback = nullptr;
    ID3D11PixelShader* psPost = nullptr;
    ID3D11PixelShader* psBloomExtract = nullptr;
    ID3D11PixelShader* psBloomBlurH = nullptr;
    ID3D11PixelShader* psBloomBlurV = nullptr;
    ID3D11Buffer* cb = nullptr;
    ID3D11Buffer* postCb = nullptr;
    ID3D11Buffer* regionCb = nullptr; // 1456-byte DYNAMIC constant buffer (RegionP, b2)
    ID3D11SamplerState* smp = nullptr;
    ID3D11RasterizerState* rsNoCull = nullptr;

    ID3D11Texture2D* inTex = nullptr;
    ID3D11RenderTargetView* rtvIn = nullptr;
    ID3D11Texture2D* outTex = nullptr;
    ID3D11ShaderResourceView* outSrv = nullptr;
    NgxHdrContext* ngx = nullptr;

    // 3D LUT (.cube) state
    ID3D11Texture3D* lutTex = nullptr;
    ID3D11ShaderResourceView* lutSrv = nullptr;
    UINT lutSize = 0;
    std::string loadedLutPath;

    // Freehand brush mask (.rhm -> 512x288 R8G8_UNORM, t3). Owned per swapchain
    // and only touched on the Present thread under g_statesMtx.
    ID3D11Texture2D* brushTex = nullptr;
    ID3D11ShaderResourceView* brushSrv = nullptr;
    std::string maskKeyFile;   // last regionMaskFile we attempted to load
    int maskKeyRev = 0;        // last regionMaskRev we attempted to load
    bool maskKeyValid = false;

    // v1.2.1 5-point HDR luminance curve LUT (t4). Re-baked only when the five
    // control points change. Owned per swapchain.
    ID3D11Texture1D* curveTex = nullptr;
    ID3D11ShaderResourceView* curveSrv = nullptr;
    float curveKey[5] = {};
    bool curveKeyValid = false;

    // v1.2.1 selective bloom quarter-resolution ping-pong pair (t5).
    // Lazily allocated only while postEnabled && bloomStrength > 0.
    ID3D11Texture2D* bloomTexA = nullptr;
    ID3D11Texture2D* bloomTexB = nullptr;
    ID3D11ShaderResourceView* bloomSrvA = nullptr;
    ID3D11ShaderResourceView* bloomSrvB = nullptr;
    ID3D11RenderTargetView* bloomRtvA = nullptr;
    ID3D11RenderTargetView* bloomRtvB = nullptr;
    UINT bloomW = 0, bloomH = 0;
    bool bloomUsed = false;    // bloom passes ran successfully for this frame

    // v1.2.1 per-swapchain configuration (monitor-specific Params) and the
    // throttled hot-reload bookkeeping for this chain.
    Params params;
    std::string monitorKey;    // "MonitorN" resolved from WE monitormap ("" if unknown)
    std::string wpId;          // wallpaper id selected for this chain's monitor
    bool paramsValid = false;
    DWORD paramsTick = 0;
    ULONGLONG stampCfg = 0, stampWp = 0, stampProf = 0, stampWe = 0;

    UINT w = 0, h = 0;
    DXGI_FORMAT realFmt = DXGI_FORMAT_UNKNOWN;
    bool ready = false;
    bool failed = false;
    bool loggedShadow = false;
    long long frames = 0;

    // Per-swapchain monitor state (refreshed once per second for the window's monitor)
    HWND hwnd = nullptr;
    bool dispValid = false;
    DWORD dispTick = 0;
    bool winHdrEnabled = false;
    double winSdrWhiteNits = 80.0;
};

static std::mutex g_statesMtx;
static std::vector<ScState*> g_states;

// Per-swapchain hot reload: every 250 ms check the four file timestamps and
// re-resolve this chain's monitor via its HWND. Rebuilds ScState::params using
// top-level config.json -> config.json["monitors"][monitorKey] -> wallpaper profile.
static void ReloadParamsForState(ScState* s) {
    if (!s) return;
    const DWORD now = GetTickCount();
    if (s->paramsTick && now - s->paramsTick < 250) return;
    s->paramsTick = now;

    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring weDir = exe;
    size_t slash = weDir.find_last_of(L'\\');
    if (slash != std::wstring::npos) weDir = weDir.substr(0, slash);

    const std::wstring cfgPath = DataDir() + L"\\config.json";
    const std::wstring wpPath = DataDir() + L"\\wallpapers.json";
    const std::wstring profPath = DataDir() + L"\\wallpaper-profiles.json";
    const std::wstring weCfgPath = weDir + L"\\config.json";

    const ULONGLONG cfgStamp = GetFileStamp(cfgPath);
    const ULONGLONG wpStamp = GetFileStamp(wpPath);
    const ULONGLONG profStamp = GetFileStamp(profPath);
    const ULONGLONG weStamp = GetFileStamp(weCfgPath);

    // The monitor hosting the window can change at any time (the wallpaper
    // window is dragged / display layout changes), so resolve it on every
    // throttled check rather than only when a file changed.
    const std::string monPath = GetMonitorPathForWindow(s->hwnd);
    const std::string weJson = ReadFileA(weCfgPath);
    std::string monKey = MonitorKeyFromWeConfig(weJson, monPath);
    // A transient CCD query failure returns no path at all: keep the last known
    // monitor key instead of flickering to the top-level-only config.
    if (monKey.empty() && monPath.empty() && s->paramsValid) monKey = s->monitorKey;

    if (s->paramsValid && cfgStamp == s->stampCfg && wpStamp == s->stampWp &&
        profStamp == s->stampProf && weStamp == s->stampWe && monKey == s->monitorKey) {
        return;
    }
    s->stampCfg = cfgStamp;
    s->stampWp = wpStamp;
    s->stampProf = profStamp;
    s->stampWe = weStamp;

    const std::string cfgJson = ReadFileA(cfgPath);
    const std::string wpId = WallpaperIdFromWeConfig(weJson, monKey);
    const int known = LookupWallpaper(wpId);
    const std::string profJson = ReadFileA(profPath);
    s->params = BuildParamsForMonitor(cfgJson, monKey, profJson, wpId, known);
    s->monitorKey = monKey;
    s->wpId = wpId;
    s->paramsValid = true;
    HdrLog("params reloaded: hwnd=%p monitor=%s wp=%s known=%d hdr=%d wb=%d/%d curve=%d bloom=%d/%d/%d exclude=%d",
           (void*)s->hwnd, monKey.c_str(), wpId.c_str(), known,
           s->params.hdrEnabled, s->params.whiteBalanceTemp, s->params.whiteBalanceTint,
           s->params.curveEnabled, s->params.bloomStrength, s->params.bloomThreshold,
           s->params.bloomRadius, (int)(s->params.regionBrushExcludeStrength + 0.5));
}

static void ReleaseLut3D(ScState* s) {
    if (!s) return;
    if (s->lutSrv) { s->lutSrv->Release(); s->lutSrv = nullptr; }
    if (s->lutTex) { s->lutTex->Release(); s->lutTex = nullptr; }
    s->lutSize = 0;
    s->loadedLutPath.clear();
}

static void ReleaseBrushMask(ScState* s) {
    if (!s) return;
    if (s->brushSrv) { s->brushSrv->Release(); s->brushSrv = nullptr; }
    if (s->brushTex) { s->brushTex->Release(); s->brushTex = nullptr; }
}

static void ReleaseCurveLut(ScState* s) {
    if (!s) return;
    if (s->curveSrv) { s->curveSrv->Release(); s->curveSrv = nullptr; }
    if (s->curveTex) { s->curveTex->Release(); s->curveTex = nullptr; }
    s->curveKeyValid = false;
}

static void ReleaseBloom(ScState* s) {
    if (!s) return;
    if (s->bloomSrvA) { s->bloomSrvA->Release(); s->bloomSrvA = nullptr; }
    if (s->bloomSrvB) { s->bloomSrvB->Release(); s->bloomSrvB = nullptr; }
    if (s->bloomRtvA) { s->bloomRtvA->Release(); s->bloomRtvA = nullptr; }
    if (s->bloomRtvB) { s->bloomRtvB->Release(); s->bloomRtvB = nullptr; }
    if (s->bloomTexA) { s->bloomTexA->Release(); s->bloomTexA = nullptr; }
    if (s->bloomTexB) { s->bloomTexB->Release(); s->bloomTexB = nullptr; }
    s->bloomW = s->bloomH = 0;
    s->bloomUsed = false;
}

static void ReleaseProcessingResources(ScState* s) {
    if (!s) return;
    NgxHdrDestroy(s->ngx); s->ngx = nullptr;
    ReleaseLut3D(s);
    ReleaseBrushMask(s);
    ReleaseCurveLut(s);
    ReleaseBloom(s);
    s->maskKeyValid = false;
    s->maskKeyRev = 0;
    s->maskKeyFile.clear();
    if (s->outSrv) { s->outSrv->Release(); s->outSrv = nullptr; }
    if (s->rtvIn) { s->rtvIn->Release(); s->rtvIn = nullptr; }
    if (s->inTex) { s->inTex->Release(); s->inTex = nullptr; }
    if (s->outTex) { s->outTex->Release(); s->outTex = nullptr; }
    if (s->regionCb) { s->regionCb->Release(); s->regionCb = nullptr; }
    if (s->postCb) { s->postCb->Release(); s->postCb = nullptr; }
    if (s->cb) { s->cb->Release(); s->cb = nullptr; }
    if (s->rsNoCull) { s->rsNoCull->Release(); s->rsNoCull = nullptr; }
    if (s->smp) { s->smp->Release(); s->smp = nullptr; }
    if (s->psBloomExtract) { s->psBloomExtract->Release(); s->psBloomExtract = nullptr; }
    if (s->psBloomBlurH) { s->psBloomBlurH->Release(); s->psBloomBlurH = nullptr; }
    if (s->psBloomBlurV) { s->psBloomBlurV->Release(); s->psBloomBlurV = nullptr; }
    if (s->psPost) { s->psPost->Release(); s->psPost = nullptr; }
    if (s->psHdrFallback) { s->psHdrFallback->Release(); s->psHdrFallback = nullptr; }
    if (s->psNeutral) { s->psNeutral->Release(); s->psNeutral = nullptr; }
    if (s->psCopy) { s->psCopy->Release(); s->psCopy = nullptr; }
    if (s->vs) { s->vs->Release(); s->vs = nullptr; }
    s->w = s->h = 0;
    s->realFmt = DXGI_FORMAT_UNKNOWN;
    s->ready = false;
    s->failed = false;
}

static void ReleaseShadowBuffer(ScState* s) {
    if (!s) return;
    if (s->shadowSrv) { s->shadowSrv->Release(); s->shadowSrv = nullptr; }
    if (s->shadowTex) { s->shadowTex->Release(); s->shadowTex = nullptr; }
    s->shadowW = s->shadowH = 0;
    s->shadowFmt = DXGI_FORMAT_UNKNOWN;
    s->loggedShadow = false;
}

static void ReleaseState(ScState* s) {
    if (!s) return;
    ReleaseProcessingResources(s);
    ReleaseShadowBuffer(s);
    if (s->ctx) { s->ctx->Release(); s->ctx = nullptr; }
    if (s->dev) { s->dev->Release(); s->dev = nullptr; }
    delete s;
}

static ScState* GetStateLocked(IDXGISwapChain* sc) {
    for (auto* s : g_states)
        if (s->sc == sc) return s;

    auto* s = new ScState();
    s->sc = sc;
    if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&s->dev)) || !s->dev) {
        HdrLog("GetDevice failed for sc=%p", (void*)sc);
        s->failed = true;
        g_states.push_back(s);
        return s;
    }
    s->dev->GetImmediateContext(&s->ctx);
    g_states.push_back(s);
    return s;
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

static void ApplyColorSpace(IDXGISwapChain* sc, const char* where) {
    if (!sc) return;
    if (FlagExists(L"dxgi-proxy-nocolorspace")) {
        HdrLog("%s: colorspace skipped (flag)", where);
        return;
    }
    IDXGISwapChain3* sc3 = nullptr;
    if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3)) && sc3) {
        DXGI_COLOR_SPACE_TYPE cs = g_hdr10
            ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
            : DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
        HRESULT hr = sc3->SetColorSpace1(cs);
        HdrLog("%s: SetColorSpace1(%s) hr=0x%08lX", where, g_hdr10 ? "HDR10" : "scRGB", (unsigned long)hr);
        sc3->Release();
    }
}

static bool EnsureShadowBuffer(ScState* s, DXGI_FORMAT origFmt) {
    if (!s || !s->dev || !s->sc) return false;

    ID3D11Texture2D* realBack = nullptr;
    HRESULT hr = s->sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&realBack);
    if (FAILED(hr) || !realBack) {
        HdrLog("EnsureShadowBuffer: real->GetBuffer(0) failed hr=0x%08lX", (unsigned long)hr);
        return false;
    }
    D3D11_TEXTURE2D_DESC rbd{};
    realBack->GetDesc(&rbd);
    realBack->Release();

    DXGI_FORMAT wantFmt = (origFmt != DXGI_FORMAT_UNKNOWN) ? origFmt : DXGI_FORMAT_R8G8B8A8_UNORM;
    if (s->shadowTex && s->shadowW == rbd.Width && s->shadowH == rbd.Height && s->shadowFmt == wantFmt) {
        return true;
    }

    ReleaseShadowBuffer(s);

    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = rbd.Width;
    sd.Height = rbd.Height;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.Format = wantFmt;
    sd.SampleDesc = rbd.SampleDesc;
    sd.Usage = D3D11_USAGE_DEFAULT;
    sd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    sd.CPUAccessFlags = 0;
    sd.MiscFlags = 0;
    if ((rbd.MiscFlags & D3D11_RESOURCE_MISC_GDI_COMPATIBLE) &&
        (wantFmt == DXGI_FORMAT_B8G8R8A8_UNORM || wantFmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)) {
        sd.MiscFlags |= D3D11_RESOURCE_MISC_GDI_COMPATIBLE;
    }

    hr = s->dev->CreateTexture2D(&sd, nullptr, &s->shadowTex);
    if (FAILED(hr) || !s->shadowTex) {
        HdrLog("EnsureShadowBuffer: CreateTexture2D(%ux%u fmt=%d) failed hr=0x%08lX",
               sd.Width, sd.Height, (int)sd.Format, (unsigned long)hr);
        return false;
    }

    hr = s->dev->CreateShaderResourceView(s->shadowTex, nullptr, &s->shadowSrv);
    if (FAILED(hr) || !s->shadowSrv) {
        HdrLog("EnsureShadowBuffer: CreateSRV failed hr=0x%08lX", (unsigned long)hr);
        ReleaseShadowBuffer(s);
        return false;
    }

    s->shadowW = sd.Width;
    s->shadowH = sd.Height;
    s->shadowFmt = sd.Format;
    if (!s->loggedShadow) {
        HdrLog("shadow backbuffer ready %ux%u fmt=%d (real fmt=%d)",
               s->shadowW, s->shadowH, (int)s->shadowFmt, (int)rbd.Format);
        s->loggedShadow = true;
    }
    return true;
}

static bool EnsureProcessingResources(ScState* s, UINT w, UINT h, DXGI_FORMAT realFmt) {
    if (s->ready && s->w == w && s->h == h && s->realFmt == realFmt) return true;
    if (s->failed) return false;
    if (s->ready) ReleaseProcessingResources(s);

    if (realFmt != DXGI_FORMAT_R16G16B16A16_FLOAT && realFmt != DXGI_FORMAT_R10G10B10A2_UNORM) {
        HdrLog("skip non-HDR real swapchain fmt=%d %ux%u", (int)realFmt, w, h);
        s->failed = true;
        return false;
    }

    s->w = w;
    s->h = h;
    s->realFmt = realFmt;

    const std::string shaderSrc = ShaderSource();
    auto compile = [&](const char* entry, const char* target, ID3DBlob** blob) -> bool {
        ID3DBlob* err = nullptr;
        HRESULT hr = D3DCompile(shaderSrc.data(), shaderSrc.size(), "rtxhdr", nullptr, nullptr, entry, target, 0, 0, blob, &err);
        if (FAILED(hr) || !*blob) {
            HdrLog("shader %s compile failed: %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
            if (err) err->Release();
            return false;
        }
        if (err) err->Release();
        return true;
    };

    ID3DBlob* b = nullptr;
    if (!compile("VSMain", "vs_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->vs);
    b->Release();

    if (!compile("PSCopy", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psCopy);
    b->Release();

    if (!compile("PSNeutral", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psNeutral);
    b->Release();

    if (!compile("PSHdrFallback", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psHdrFallback);
    b->Release();

    if (!compile("PSPostProcess", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psPost);
    b->Release();

    if (!compile("PSBloomExtract", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psBloomExtract);
    b->Release();

    if (!compile("PSBloomBlurH", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psBloomBlurH);
    b->Release();

    if (!compile("PSBloomBlurV", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psBloomBlurV);
    b->Release();

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = 16;
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    s->dev->CreateBuffer(&cbd, nullptr, &s->cb);

    D3D11_BUFFER_DESC pcbd = cbd;
    pcbd.ByteWidth = sizeof(PostCB); // PostP: 4 float4 = 64 bytes
    s->dev->CreateBuffer(&pcbd, nullptr, &s->postCb);

    D3D11_BUFFER_DESC rcbd = cbd;
    rcbd.ByteWidth = sizeof(RegionCB); // RegionP: 91 float4 = 1456 bytes (16-byte aligned)
    if (FAILED(s->dev->CreateBuffer(&rcbd, nullptr, &s->regionCb))) s->regionCb = nullptr;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s->dev->CreateSamplerState(&sd, &s->smp);

    D3D11_RASTERIZER_DESC rsd{};
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    rsd.FrontCounterClockwise = FALSE;
    rsd.DepthClipEnable = FALSE;
    rsd.ScissorEnable = FALSE;
    s->dev->CreateRasterizerState(&rsd, &s->rsNoCull);

    // NGX TrueHDR input (R8G8B8A8_UNORM) & output (R16G16B16A16_FLOAT with UAV)
    D3D11_TEXTURE2D_DESC id{};
    id.Width = w;
    id.Height = h;
    id.MipLevels = 1;
    id.ArraySize = 1;
    id.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    id.SampleDesc = {1, 0};
    id.Usage = D3D11_USAGE_DEFAULT;
    id.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS;
    s->dev->CreateTexture2D(&id, nullptr, &s->inTex);
    if (s->inTex) s->dev->CreateRenderTargetView(s->inTex, nullptr, &s->rtvIn);

    D3D11_TEXTURE2D_DESC od = id;
    od.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    s->dev->CreateTexture2D(&od, nullptr, &s->outTex);
    if (s->outTex) s->dev->CreateShaderResourceView(s->outTex, nullptr, &s->outSrv);

    if (s->inTex && s->outTex && s->rtvIn) {
        s->ngx = NgxHdrCreate(s->dev, w, h);
    }
    HdrLog("resources ready %ux%u realFmt=%d ngx=%p", w, h, (int)realFmt, (void*)s->ngx);

    s->ready = s->vs && s->psCopy && s->psNeutral && s->psHdrFallback && s->psPost &&
               s->psBloomExtract && s->psBloomBlurH && s->psBloomBlurV &&
               s->cb && s->postCb && s->regionCb && s->smp;
    return s->ready;
}

static float HalfToFloat(unsigned short h) {
    unsigned int sign = (h & 0x8000u) ? 0x80000000u : 0u;
    unsigned int exp = (h >> 10) & 0x1Fu;
    unsigned int mant = h & 0x03FFu;
    unsigned int bits = 0;
    if (exp == 0) {
        if (mant == 0) bits = sign;
        else {
            float f = (float)mant / 1024.0f * (1.0f / 16384.0f);
            return sign ? -f : f;
        }
    } else if (exp == 0x1Fu) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp - 15u + 127u) << 23) | (mant << 13);
    }
    float out = 0.0f;
    memcpy(&out, &bits, sizeof(out));
    return out;
}

static void SampleTextureStats(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex,
                               double* avgOut, double* maxOut) {
    *avgOut = -1.0; *maxOut = -1.0;
    if (!dev || !ctx || !tex) return;
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    if (td.Width < 16 || td.Height < 16) return;

    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = 1; sd.Height = 1; sd.MipLevels = 1; sd.ArraySize = 1;
    sd.Format = td.Format; sd.SampleDesc = {1, 0};
    sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* stg = nullptr;
    if (FAILED(dev->CreateTexture2D(&sd, nullptr, &stg)) || !stg) return;

    double sum = 0.0, mx = 0.0;
    int count = 0;
    for (int gy = 1; gy <= 8; gy++) {
        UINT y = (td.Height * (UINT)gy) / 9;
        for (int gx = 1; gx <= 8; gx++) {
            UINT x = (td.Width * (UINT)gx) / 9;
            D3D11_BOX box{x, y, 0, x + 1, y + 1, 1};
            ctx->CopySubresourceRegion(stg, 0, 0, 0, 0, tex, 0, &box);
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m))) {
                double r = 0, g = 0, b = 0;
                if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                    const unsigned short* p = (const unsigned short*)m.pData;
                    r = HalfToFloat(p[0]); g = HalfToFloat(p[1]); b = HalfToFloat(p[2]);
                } else {
                    const unsigned char* p = (const unsigned char*)m.pData;
                    r = p[0] / 255.0; g = p[1] / 255.0; b = p[2] / 255.0;
                }
                ctx->Unmap(stg, 0);
                double lum = (r + g + b) / 3.0;
                sum += lum;
                double pmx = r > g ? (r > b ? r : b) : (g > b ? g : b);
                if (pmx > mx) mx = pmx;
                count++;
            }
        }
    }
    stg->Release();
    if (count > 0) {
        *avgOut = sum / count;
        *maxOut = mx;
    }
}

static std::wstring Utf8ToWideLocal(const std::string& u8) {
    if (u8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), &w[0], n);
    return w;
}

static void EnsureLut3D(ScState* s, const std::string& utf8Path) {
    if (!s || !s->dev) return;
    if (utf8Path == s->loadedLutPath) return;

    ReleaseLut3D(s);
    s->loadedLutPath = utf8Path;
    if (utf8Path.empty()) return;

    std::wstring wpath = Utf8ToWideLocal(utf8Path);
    HANDLE h = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        HdrLog("LUT open failed: %s", utf8Path.c_str());
        return;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (32 << 20)) {
        CloseHandle(h);
        HdrLog("LUT invalid size: %s", utf8Path.c_str());
        return;
    }
    std::string content((size_t)sz.QuadPart, '\0');
    DWORD rd = 0;
    ReadFile(h, &content[0], (DWORD)content.size(), &rd, nullptr);
    CloseHandle(h);
    content.resize(rd);

    UINT lutN = 0;
    std::vector<float> rgba;
    const char* p = content.c_str();
    const char* end = p + content.size();
    while (p < end) {
        const char* nl = (const char*)memchr(p, '\n', (size_t)(end - p));
        size_t len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) len--;
        const char* s0 = p;
        while (len > 0 && (*s0 == ' ' || *s0 == '\t')) { s0++; len--; }
        p = nl ? (nl + 1) : end;

        if (len == 0 || s0[0] == '#') continue;
        if (len > 11 && _strnicmp(s0, "LUT_3D_SIZE", 11) == 0) {
            int n = atoi(s0 + 11);
            if (n >= 2 && n <= 65) {
                lutN = (UINT)n;
                rgba.reserve((size_t)lutN * lutN * lutN * 4);
            }
            continue;
        }
        if (isalpha((unsigned char)s0[0])) continue; // TITLE, DOMAIN_MIN, DOMAIN_MAX, etc.

        char lineBuf[256];
        size_t copyLen = len < sizeof(lineBuf) - 1 ? len : sizeof(lineBuf) - 1;
        memcpy(lineBuf, s0, copyLen);
        lineBuf[copyLen] = '\0';
        float r = 0, g = 0, b = 0;
        if (sscanf_s(lineBuf, "%f %f %f", &r, &g, &b) == 3) {
            rgba.push_back(r);
            rgba.push_back(g);
            rgba.push_back(b);
            rgba.push_back(1.0f);
        }
    }

    size_t expected = (size_t)lutN * lutN * lutN * 4;
    if (lutN < 2 || rgba.size() < expected) {
        HdrLog("LUT parse failed (size=%u floats=%zu expected=%zu): %s",
               lutN, rgba.size(), expected, utf8Path.c_str());
        return;
    }

    D3D11_TEXTURE3D_DESC td{};
    td.Width = lutN;
    td.Height = lutN;
    td.Depth = lutN;
    td.MipLevels = 1;
    td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = rgba.data();
    init.SysMemPitch = lutN * 4 * sizeof(float);
    init.SysMemSlicePitch = lutN * lutN * 4 * sizeof(float);

    HRESULT hr = s->dev->CreateTexture3D(&td, &init, &s->lutTex);
    if (FAILED(hr) || !s->lutTex) {
        HdrLog("LUT CreateTexture3D(%u) failed hr=0x%08lX", lutN, (unsigned long)hr);
        return;
    }
    hr = s->dev->CreateShaderResourceView(s->lutTex, nullptr, &s->lutSrv);
    if (FAILED(hr) || !s->lutSrv) {
        s->lutTex->Release(); s->lutTex = nullptr;
        HdrLog("LUT CreateSRV failed hr=0x%08lX", (unsigned long)hr);
        return;
    }
    s->lutSize = lutN;
    HdrLog("LUT loaded %ux%ux%u: %s", lutN, lutN, lutN, utf8Path.c_str());
}

// Bake + upload the 256-entry 1D curve LUT only when the five control points
// changed. The texture is IMMUTABLE, so a change recreates the tiny (1 KB)
// resource; the previous SRV/Tex is released first.
static void EnsureCurveLut(ScState* s) {
    if (!s || !s->dev) return;
    const float* pts = s->params.curvePoints;
    if (!s->params.curveEnabled || CurveIsIdentity(pts)) return;
    if (s->curveKeyValid && s->curveSrv && memcmp(s->curveKey, pts, sizeof(s->curveKey)) == 0) return;

    float lut[256];
    BakeCurveLut(pts, lut);
    ReleaseCurveLut(s);
    D3D11_TEXTURE1D_DESC td{};
    td.Width = 256;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R32_FLOAT;
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = lut;
    init.SysMemPitch = sizeof(lut);
    HRESULT hr = s->dev->CreateTexture1D(&td, &init, &s->curveTex);
    if (FAILED(hr) || !s->curveTex) {
        HdrLog("curve CreateTexture1D failed hr=0x%08lX", (unsigned long)hr);
        if (s->curveTex) { s->curveTex->Release(); s->curveTex = nullptr; }
        return;
    }
    hr = s->dev->CreateShaderResourceView(s->curveTex, nullptr, &s->curveSrv);
    if (FAILED(hr) || !s->curveSrv) {
        HdrLog("curve CreateSRV failed hr=0x%08lX", (unsigned long)hr);
        if (s->curveSrv) { s->curveSrv->Release(); s->curveSrv = nullptr; }
        s->curveTex->Release(); s->curveTex = nullptr;
        return;
    }
    memcpy(s->curveKey, pts, sizeof(s->curveKey));
    s->curveKeyValid = true;
}

// ---------------------------------------------------------------- Brush mask (.rhm)
// Layout: 16-byte header { char magic[4] = "RHM1"; uint32_t width=512, height=288, channels=2; }
// followed by 512*288*2 = 294,912 bytes of RG8 pixels, (y*512+x)*2: [0]=R, [1]=G.
struct RhmHeader {
    char magic[4];
    uint32_t width;
    uint32_t height;
    uint32_t channels;
};
static_assert(sizeof(RhmHeader) == 16, "RHM1 header must be 16 bytes");

static const UINT kBrushMaskW = 512;
static const UINT kBrushMaskH = 288;
static const UINT kBrushMaskChannels = 2;
static const size_t kBrushMaskDataBytes = (size_t)kBrushMaskW * kBrushMaskH * 2;
static const size_t kBrushMaskFileBytes = 16 + kBrushMaskDataBytes;
static_assert(kBrushMaskFileBytes == 294928, "RHM1 file must be 16 + 294,912 bytes");

// Only a single safe ASCII basename is accepted: no separators, no ':' (ADS),
// no wildcards/control chars, no leading/trailing dot or space, no DOS reserved
// device names (CON, PRN, AUX, NUL, COM1..9, LPT1..9). This makes any path join
// with DataDir()\masks\ a direct child lookup and rejects traversal attempts.
static bool IsSafeMaskFileName(const std::string& name) {
    // Keep this in sync with the panel's safe basename limit (150 chars). Longer
    // names would be accepted and written by the panel but silently ignored here.
    if (name.empty() || name.size() > 150) return false;
    if (name.front() == '.' || name.front() == ' ' || name.back() == ' ' || name.back() == '.') return false;
    for (unsigned char c : name) {
        if (c < 0x20 || c >= 0x7F) return false;
        switch (c) {
        case '<': case '>': case ':': case '"': case '/': case '\\': case '|': case '?': case '*':
            return false;
        default:
            break;
        }
    }
    std::string base = name.substr(0, name.find('.'));
    for (char& c : base) c = (char)tolower((unsigned char)c);
    while (!base.empty() && base.back() == ' ') base.pop_back();
    static const char* kReserved[] = {
        "con", "prn", "aux", "nul",
        "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"
    };
    for (const char* r : kReserved) {
        if (base == r) return false;
    }
    return true;
}

// Load / reload the RG8 brush mask on the Present thread when regionMaskFile or
// regionMaskRev changes (called every frame; the key comparison is cheap).
// Any failure leaves brushSrv == nullptr (hasBrushTex = 0) and is only retried
// on the next key change. The caller releases old resources via ReleaseBrushMask.
static void EnsureBrushMask(ScState* s) {
    if (!s || !s->dev) return;
    const std::string& file = s->params.regionMaskFile;
    const int rev = s->params.regionMaskRev;
    if (s->maskKeyValid && s->maskKeyFile == file && s->maskKeyRev == rev) return;

    s->maskKeyValid = true;
    s->maskKeyFile = file;
    s->maskKeyRev = rev;
    ReleaseBrushMask(s);
    if (file.empty()) return;
    if (!IsSafeMaskFileName(file)) {
        HdrLog("brush mask rejected unsafe file name (%zu chars)", file.size());
        return;
    }
    const std::wstring dir = DataDir() + L"\\masks";
    CreateDirectoryW(dir.c_str(), nullptr); // already exists is fine
    const std::wstring wname = Utf8ToWideLocal(file);
    if (wname.empty()) { HdrLog("brush mask file name conversion failed"); return; }
    const std::wstring path = dir + L"\\" + wname;
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
        HdrLog("brush mask open failed (attr=0x%08lX): %s", (unsigned long)attr, file.c_str());
        return;
    }
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        HdrLog("brush mask CreateFile failed err=%lu: %s", (unsigned long)GetLastError(), file.c_str());
        return;
    }
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart != (LONGLONG)kBrushMaskFileBytes) {
        HdrLog("brush mask invalid size (%lld, need %zu): %s", sz.QuadPart, kBrushMaskFileBytes, file.c_str());
        CloseHandle(h);
        return;
    }
    std::vector<unsigned char> raw(kBrushMaskFileBytes);
    DWORD rd = 0;
    const BOOL readOk = ReadFile(h, raw.data(), (DWORD)kBrushMaskFileBytes, &rd, nullptr);
    CloseHandle(h);
    if (!readOk || rd != (DWORD)kBrushMaskFileBytes) {
        HdrLog("brush mask read failed (%lu bytes): %s", (unsigned long)rd, file.c_str());
        return;
    }
    RhmHeader hdr{};
    memcpy(&hdr, raw.data(), sizeof(hdr));
    if (memcmp(hdr.magic, "RHM1", 4) != 0 || hdr.width != kBrushMaskW ||
        hdr.height != kBrushMaskH || hdr.channels != kBrushMaskChannels) {
        HdrLog("brush mask bad header (magic=%02X%02X%02X%02X %ux%u ch=%u): %s",
               (unsigned char)hdr.magic[0], (unsigned char)hdr.magic[1], (unsigned char)hdr.magic[2],
               (unsigned char)hdr.magic[3], hdr.width, hdr.height, hdr.channels, file.c_str());
        return;
    }

    D3D11_TEXTURE2D_DESC td{};
    td.Width = kBrushMaskW;
    td.Height = kBrushMaskH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8_UNORM;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = raw.data() + sizeof(RhmHeader);
    init.SysMemPitch = kBrushMaskW * 2;
    ID3D11Texture2D* tex = nullptr;
    HRESULT hr = s->dev->CreateTexture2D(&td, &init, &tex);
    if (FAILED(hr) || !tex) {
        HdrLog("brush mask CreateTexture2D failed hr=0x%08lX", (unsigned long)hr);
        if (tex) tex->Release();
        return;
    }
    ID3D11ShaderResourceView* srv = nullptr;
    hr = s->dev->CreateShaderResourceView(tex, nullptr, &srv);
    if (FAILED(hr) || !srv) {
        HdrLog("brush mask CreateSRV failed hr=0x%08lX", (unsigned long)hr);
        if (srv) srv->Release();
        tex->Release();
        return;
    }
    s->brushTex = tex;
    s->brushSrv = srv;
    HdrLog("brush mask loaded rev=%d: %s", rev, file.c_str());
}

static bool WriteDynamicBuffer(ID3D11DeviceContext* ctx, ID3D11Buffer* buf, const void* src, size_t bytes) {
    if (!ctx || !buf || !src) return false;
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(ctx->Map(buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)) || !map.pData) return false;
    memcpy(map.pData, src, bytes);
    ctx->Unmap(buf, 0);
    return true;
}

static void FillPostCb(ScState* s) {
    if (!s || !s->postCb || !s->ctx) return;
    const Params& p = s->params;
    auto cl = [](double v, double lo, double hi) { return (float)(std::max)(lo, (std::min)(hi, v)); };
    const bool curveOn = p.curveEnabled != 0 && !CurveIsIdentity(p.curvePoints) && s->curveSrv != nullptr;
    PostCB cb{};
    cb.pp0[0] = (float)(s->winSdrWhiteNits / 80.0);
    cb.pp0[1] = (float)(p.peak / 80.0);
    cb.pp0[2] = (float)(p.highlightRolloff / 100.0);
    cb.pp0[3] = (float)(p.shadowLift / 100.0);
    cb.pp1[0] = (float)(p.vibrance / 100.0);
    cb.pp1[1] = p.skinProtect ? 1.0f : 0.0f;
    cb.pp1[2] = (float)(p.lutStrength / 100.0);
    cb.pp1[3] = (s->lutSrv && s->lutSize > 1) ? (float)s->lutSize : 0.0f;
    cb.pp2[0] = cl(p.whiteBalanceTemp / 50.0, -1.0, 1.0);
    cb.pp2[1] = cl(p.whiteBalanceTint / 50.0, -1.0, 1.0);
    cb.pp2[2] = curveOn ? 1.0f : 0.0f;
    cb.pp2[3] = cl(p.bloomStrength / 100.0, 0.0, 1.0);
    cb.pp3[0] = cl(p.bloomThreshold / 100.0, 1.0, 3.0);
    cb.pp3[1] = cl(p.bloomRadius / 100.0, 0.1, 1.0);
    cb.pp3[2] = (s->bloomUsed && s->bloomSrvA) ? 1.0f : 0.0f;
    cb.pp3[3] = 0.0f;
    WriteDynamicBuffer(s->ctx, s->postCb, &cb, sizeof(cb));
}

// b0 values for the post pass (PSPostProcess only declares P for interface
// compatibility; it always binds all three constant buffers).
static void FillBaseCb(ScState* s) {
    if (!s || !s->cb || !s->ctx) return;
    const Params& p = s->params;
    float data[4] = {
        (float)(s->winSdrWhiteNits / 80.0),
        (float)(p.peak / 80.0),
        (float)p.contrast,
        (float)p.saturation
    };
    WriteDynamicBuffer(s->ctx, s->cb, data, sizeof(data));
}

// Pack RegionP (1456 bytes = 91 float4), slots exactly as declared in HLSL:
//   0 g_regMeta, 1 g_regScreen, 2 g_regBrush, 3..10 g_regRects[8],
//   11..18 g_regStyle[8], 19..26 g_regEffect[8], 27..34 g_regHue[8],
//   35..82 g_regPolyPts[48], 83..90 g_regColor[8].
static void FillRegionCb(ScState* s, bool postActive) {
    if (!s || !s->regionCb || !s->ctx) return;
    const Params& p = s->params;
    RegionCB cb{}; // zero-initializes every slot (unused layers / vertices stay zero)
    std::vector<HdrRegion> regs = p.regions;
    if (regs.empty()) regs.push_back(HdrRegion{}); // v1 fallback: default left half of the screen
    if (regs.size() > 8) regs.resize(8);

    double topFeather = p.regionFeather;
    if (!std::isfinite(topFeather)) topFeather = 3.0;
    topFeather = (std::max)(0.0, (std::min)(20.0, topFeather));
    const bool regionOn = (p.regionEnabled != 0) && s->w > 0 && s->h > 0;
    const float aspect = (s->h > 0) ? (float)s->w / (float)s->h : 1.0f;
    const float kPi = 3.14159265358979323846f;

    cb.meta[0] = regionOn ? 1.0f : 0.0f;                    // regionEnabled
    cb.meta[1] = (float)regs.size();                        // count (0..8)
    cb.meta[2] = p.regionBaseHdr ? 1.0f : 0.0f;             // baseHdr
    cb.meta[3] = p.regionShowBorder ? 1.0f : 0.0f;          // showBorder

    cb.screen[0] = aspect;
    cb.screen[1] = (s->h > 0) ? 1.0f / (float)s->h : 0.0f;  // invHeight (pixel height units)
    cb.screen[2] = postActive ? 1.0f : 0.0f;                // postActive
    cb.screen[3] = p.regionBrushEnabled ? 1.0f : 0.0f;      // brushEnabled

    double bs = std::isfinite(p.regionBrushStrength) ? p.regionBrushStrength : 100.0;
    bs = (std::max)(0.0, (std::min)(1.5, bs / 100.0));
    double bl = std::isfinite(p.regionBrushLumaMin) ? p.regionBrushLumaMin : 0.0;
    bl = (std::max)(0.0, (std::min)(0.95, bl / 100.0));
    double be = std::isfinite(p.regionBrushExcludeStrength) ? p.regionBrushExcludeStrength : 100.0;
    be = (std::max)(0.0, (std::min)(1.0, be / 100.0));
    cb.brush[0] = (float)bs;                                // brushStrength (0..1.5)
    cb.brush[1] = (float)bl;                                // brushLumaMin (0..0.95)
    cb.brush[2] = (s->brushSrv != nullptr) ? 1.0f : 0.0f;   // hasBrushTex
    cb.brush[3] = (float)be;                                // exclude brush strength (0..1)

    for (size_t i = 0; i < regs.size(); i++) {
        HdrRegion r = SanitizeHdrRegion(regs[i]);
        if (r.featherInherit) r.feather = (float)topFeather; // missing layer feather => legacy top-level
        cb.rects[i][0] = r.x; cb.rects[i][1] = r.y; cb.rects[i][2] = r.w; cb.rects[i][3] = r.h;
        cb.style[i][0] = (float)r.mode;
        cb.style[i][1] = (float)r.shape;
        cb.style[i][2] = r.angle * kPi / 180.0f;            // degrees -> radians
        cb.style[i][3] = r.radius / 100.0f;                 // percent -> 0..1
        cb.effect[i][0] = r.feather / 100.0f;               // 0..0.20
        cb.effect[i][1] = r.strength / 100.0f;              // mode-dependent 0..1.5/1.0/0.8
        cb.effect[i][2] = r.lumaMin / 100.0f;               // 0..0.95
        cb.effect[i][3] = r.hueEnabled ? 1.0f : 0.0f;
        int polyCount = 0;
        const int vertexOffset = (int)i * 12;               // vertex slot offset (0,12,...,84)
        if (r.shape == 3) {
            polyCount = (std::min)(12, (int)r.pts.size() / 2);
            for (int j = 0; j < polyCount; j++) {
                const int slot = vertexOffset + j;
                cb.polyPts[slot >> 1][(slot & 1) ? 2 : 0] = r.pts[(size_t)j * 2 + 0];
                cb.polyPts[slot >> 1][(slot & 1) ? 3 : 1] = r.pts[(size_t)j * 2 + 1];
            }
        }
        cb.hue[i][0] = r.hueCenter;
        cb.hue[i][1] = r.hueRange;
        cb.hue[i][2] = (float)vertexOffset;                 // polyOffset in vertex slots
        cb.hue[i][3] = (float)polyCount;
        cb.color[i][0] = r.temp / 50.0f;                    // local temp [-1..1]
        cb.color[i][1] = r.contrast / 50.0f;                // local contrast [-1..1]
        cb.color[i][2] = r.saturation / 50.0f;              // local saturation [-1..1]
        cb.color[i][3] = 0.0f;                              // reserved
    }
    if (!WriteDynamicBuffer(s->ctx, s->regionCb, &cb, sizeof(cb))) {
        static int warned = 0;
        if (warned++ < 5) HdrLog("regionCb Map(WRITE_DISCARD) failed");
    }
}

// Lazily allocate the quarter-resolution bloom ping-pong pair
// (R16G16B16A16_FLOAT). Only called when postEnabled && bloomStrength > 0.5.
static bool EnsureBloom(ScState* s) {
    if (!s || !s->dev || !s->ctx) return false;
    const UINT wantW = (std::max)(s->w / 4u, 16u);
    const UINT wantH = (std::max)(s->h / 4u, 16u);
    if (s->bloomTexA && s->bloomTexB && s->bloomSrvA && s->bloomSrvB && s->bloomRtvA && s->bloomRtvB &&
        s->bloomW == wantW && s->bloomH == wantH) return true;
    ReleaseBloom(s);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = wantW;
    td.Height = wantH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    HRESULT hr = s->dev->CreateTexture2D(&td, nullptr, &s->bloomTexA);
    if (SUCCEEDED(hr) && s->bloomTexA) hr = s->dev->CreateTexture2D(&td, nullptr, &s->bloomTexB);
    if (SUCCEEDED(hr) && s->bloomTexB) hr = s->dev->CreateShaderResourceView(s->bloomTexA, nullptr, &s->bloomSrvA);
    if (SUCCEEDED(hr) && s->bloomSrvA) hr = s->dev->CreateShaderResourceView(s->bloomTexB, nullptr, &s->bloomSrvB);
    if (SUCCEEDED(hr) && s->bloomSrvB) hr = s->dev->CreateRenderTargetView(s->bloomTexA, nullptr, &s->bloomRtvA);
    if (SUCCEEDED(hr) && s->bloomRtvA) hr = s->dev->CreateRenderTargetView(s->bloomTexB, nullptr, &s->bloomRtvB);
    if (FAILED(hr) || !s->bloomRtvB) {
        HdrLog("bloom resources failed hr=0x%08lX (%ux%u)", (unsigned long)hr, wantW, wantH);
        ReleaseBloom(s);
        return false;
    }
    s->bloomW = wantW;
    s->bloomH = wantH;
    return true;
}

// Three lightweight fullscreen pixel-shader passes:
//   outTex -> bloomTexA (PSBloomExtract, soft-knee bright pass)
//   bloomTexA -> bloomTexB (PSBloomBlurH, 9-tap horizontal Gaussian)
//   bloomTexB -> bloomTexA (PSBloomBlurV, 9-tap vertical Gaussian)
static bool RunBloomPasses(ScState* s, D3D11StateGuard& guard, bool postActive) {
    if (!s || !s->ctx || !s->outSrv || !s->smp || !s->vs || !s->cb || !s->postCb || !s->regionCb) return false;
    if (!s->psBloomExtract || !s->psBloomBlurH || !s->psBloomBlurV) return false;
    if (!EnsureBloom(s)) return false;

    FillBaseCb(s);
    FillPostCb(s);
    FillRegionCb(s, postActive);

    guard.SetCleanFullscreenState(s->w, s->h);
    if (s->rsNoCull) s->ctx->RSSetState(s->rsNoCull);
    D3D11_VIEWPORT vp{ 0.f, 0.f, (float)s->bloomW, (float)s->bloomH, 0.f, 1.f };
    s->ctx->RSSetViewports(1, &vp);
    s->ctx->VSSetShader(s->vs, nullptr, 0);
    s->ctx->PSSetSamplers(0, 1, &s->smp);
    ID3D11Buffer* cbs[3] = { s->cb, s->postCb, s->regionCb };
    s->ctx->PSSetConstantBuffers(0, 3, cbs);

    auto pass = [&](ID3D11PixelShader* ps, ID3D11RenderTargetView* rtv, ID3D11ShaderResourceView* in) -> bool {
        if (!ps || !rtv || !in) return false;
        s->ctx->OMSetRenderTargets(1, &rtv, nullptr);
        s->ctx->PSSetShader(ps, nullptr, 0);
        s->ctx->PSSetShaderResources(0, 1, &in);
        s->ctx->Draw(3, 0);
        ID3D11ShaderResourceView* nullSrv = nullptr;
        ID3D11RenderTargetView* nullRtv = nullptr;
        s->ctx->PSSetShaderResources(0, 1, &nullSrv);
        s->ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
        return true;
    };
    const bool ok = pass(s->psBloomExtract, s->bloomRtvA, s->outSrv) &&
                    pass(s->psBloomBlurH, s->bloomRtvB, s->bloomSrvA) &&
                    pass(s->psBloomBlurV, s->bloomRtvA, s->bloomSrvB);
    ID3D11ShaderResourceView* nullSrvs[6] = {};
    s->ctx->PSSetShaderResources(0, 6, nullSrvs);
    ID3D11Buffer* nullCbs[3] = {};
    s->ctx->PSSetConstantBuffers(0, 3, nullCbs);
    s->ctx->OMSetRenderTargets(0, nullptr, nullptr);
    return ok;
}

static bool RunPostProcessToRealBack(ScState* s, ID3D11Texture2D* realBack, D3D11StateGuard& guard, bool postActive) {
    if (!s->outSrv || !s->psPost || !s->cb || !s->postCb || !s->regionCb || !s->shadowSrv || !s->smp || !realBack) return false;
    ID3D11RenderTargetView* rtv = nullptr;
    if (FAILED(s->dev->CreateRenderTargetView(realBack, nullptr, &rtv)) || !rtv) {
        HdrLog("CreateRTV(realBack post) failed");
        return false;
    }

    FillBaseCb(s);
    FillPostCb(s);
    FillRegionCb(s, postActive);

    guard.SetCleanFullscreenState(s->w, s->h);
    if (s->rsNoCull) s->ctx->RSSetState(s->rsNoCull);
    s->ctx->OMSetRenderTargets(1, &rtv, nullptr);
    s->ctx->VSSetShader(s->vs, nullptr, 0);
    s->ctx->PSSetShader(s->psPost, nullptr, 0);
    // t0 = TrueHDR FP16 output, t1 = optional 3D LUT, t2 = original SDR shadow
    // buffer, t3 = optional RG8 brush mask, t4 = optional 1D curve LUT,
    // t5 = optional blurred bloom texture.
    ID3D11ShaderResourceView* srvs[6] = { s->outSrv, s->lutSrv, s->shadowSrv, s->brushSrv,
                                          s->curveSrv, s->bloomUsed ? s->bloomSrvA : nullptr };
    s->ctx->PSSetShaderResources(0, 6, srvs);
    s->ctx->PSSetSamplers(0, 1, &s->smp);
    // b0 = P, b1 = PostP (64 bytes), b2 = RegionP (1456 bytes)
    ID3D11Buffer* psCbs[3] = { s->cb, s->postCb, s->regionCb };
    s->ctx->PSSetConstantBuffers(0, 3, psCbs);
    s->ctx->Draw(3, 0);

    // Unbind t0..t5 and b0..b2 immediately after Draw to avoid D3D11 hazard warnings.
    ID3D11ShaderResourceView* nullSrvs[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
    s->ctx->PSSetShaderResources(0, 6, nullSrvs);
    ID3D11Buffer* nullCbs[3] = { nullptr, nullptr, nullptr };
    s->ctx->PSSetConstantBuffers(0, 3, nullCbs);
    s->ctx->OMSetRenderTargets(0, nullptr, nullptr);
    rtv->Release();
    return true;
}

static void RunShaderToRealBack(ScState* s, ID3D11Texture2D* realBack, ID3D11PixelShader* ps,
                                float white, float peak, float contrast, float saturation,
                                D3D11StateGuard& guard) {
    if (!s->shadowSrv || !s->psPost || !s->cb || !s->postCb || !s->regionCb || !s->smp || !realBack || !ps) return;
    ID3D11RenderTargetView* rtv = nullptr;
    if (FAILED(s->dev->CreateRenderTargetView(realBack, nullptr, &rtv)) || !rtv) {
        HdrLog("CreateRTV(realBack) failed");
        return;
    }

    float data[4] = {white, peak, contrast, saturation};
    WriteDynamicBuffer(s->ctx, s->cb, data, sizeof(data));
    // PSHdrFallback reads PostP (b1: g_ppSdrWhite / g_ppPeak for native-SDR
    // passthrough, strength boost and border scaling) and RegionP (b2).
    // Always bind valid buffers, even when regions are disabled (g_regMeta.x = 0),
    // so the shader can never observe stale application data left in b1/b2.
    FillPostCb(s);
    FillRegionCb(s, false);

    guard.SetCleanFullscreenState(s->w, s->h);
    if (s->rsNoCull) s->ctx->RSSetState(s->rsNoCull);
    s->ctx->OMSetRenderTargets(1, &rtv, nullptr);
    s->ctx->VSSetShader(s->vs, nullptr, 0);
    s->ctx->PSSetShader(ps, nullptr, 0);
    // Fallback/neutral/copy only semantically need t0/t2/t3, but all six slots
    // are bound: in the fallback pass t0 and t2 are both the SDR shadow buffer.
    ID3D11ShaderResourceView* srvs[6] = { s->shadowSrv, nullptr, s->shadowSrv, s->brushSrv, nullptr, nullptr };
    s->ctx->PSSetShaderResources(0, 6, srvs);
    s->ctx->PSSetSamplers(0, 1, &s->smp);
    ID3D11Buffer* cbs[3] = { s->cb, s->postCb, s->regionCb };
    s->ctx->PSSetConstantBuffers(0, 3, cbs);
    s->ctx->Draw(3, 0);

    // Unbind t0..t5 and b0..b2 immediately after Draw.
    ID3D11ShaderResourceView* nullSrvs[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
    s->ctx->PSSetShaderResources(0, 6, nullSrvs);
    ID3D11Buffer* nullCbs[3] = { nullptr, nullptr, nullptr };
    s->ctx->PSSetConstantBuffers(0, 3, nullCbs);
    s->ctx->OMSetRenderTargets(0, nullptr, nullptr);
    rtv->Release();
}

// ---------------------------------------------------------------- Exports for ScWrapper
DXGI_FORMAT WrapperHdrFormat() {
    return g_hdr10 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT;
}

HRESULT WrapperGetBuffer(IDXGISwapChain* real, DXGI_FORMAT origFmt, UINT idx, REFIID riid, void** surf) {
    if (!surf) return E_POINTER;
    *surf = nullptr;
    std::lock_guard<std::mutex> lk(g_statesMtx);
    ScState* s = GetStateLocked(real);
    if (!s || s->failed) {
        return real->GetBuffer(idx, riid, surf);
    }
    if (!EnsureShadowBuffer(s, origFmt)) {
        return real->GetBuffer(idx, riid, surf);
    }
    // Always expose shadowTex in WE's original requested SDR format
    return s->shadowTex->QueryInterface(riid, surf);
}

void WrapperBeforeResize(IDXGISwapChain* real) {
    std::lock_guard<std::mutex> lk(g_statesMtx);
    for (auto* s : g_states) {
        if (s->sc == real) {
            ReleaseProcessingResources(s);
            ReleaseShadowBuffer(s);
            HdrLog("before ResizeBuffers: released shadow & processing resources");
            return;
        }
    }
}

void WrapperAfterResize(IDXGISwapChain* real, DXGI_FORMAT origFmt, bool hdrUpgraded) {
    (void)origFmt;
    if (hdrUpgraded) {
        ApplyColorSpace(real, "ResizeBuffers");
    }
}

void WrapperReleaseChain(IDXGISwapChain* real) {
    std::lock_guard<std::mutex> lk(g_statesMtx);
    for (size_t i = 0; i < g_states.size(); i++) {
        if (g_states[i] && g_states[i]->sc == real) {
            ReleaseState(g_states[i]);
            g_states.erase(g_states.begin() + i);
            HdrLog("released chain state (remaining %zu)", g_states.size());
            return;
        }
    }
}

void WrapperProcessFrame(IDXGISwapChain* real, DXGI_FORMAT origFmt, const char* where, HWND hwnd) {
    (void)where;
    if (!g_enabled || FlagExists(L"dxgi-proxy-noexpand")) return;

    std::lock_guard<std::mutex> lk(g_statesMtx);
    ScState* s = GetStateLocked(real);
    if (!s) return;
    if (hwnd) s->hwnd = hwnd;
    if (s->failed || !s->ctx) return;

    // If Wallpaper Engine has not called GetBuffer yet, nothing has been drawn into shadowTex
    if (!s->shadowTex) return;

    ID3D11Texture2D* realBack = nullptr;
    if (FAILED(real->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&realBack)) || !realBack) {
        return;
    }

    D3D11_TEXTURE2D_DESC rbd{};
    realBack->GetDesc(&rbd);

    if (rbd.Width != s->shadowW || rbd.Height != s->shadowH) {
        EnsureShadowBuffer(s, origFmt);
    }
    if (!EnsureProcessingResources(s, rbd.Width, rbd.Height, rbd.Format)) {
        realBack->Release();
        return;
    }

    ReloadParamsForState(s);
    if (s->params.postEnabled) EnsureCurveLut(s);
    s->bloomUsed = false;
    // Present-thread mask reload: when regionMaskFile or regionMaskRev changes,
    // EnsureBrushMask drops the old RG8 texture/SRV and loads the new .rhm.
    EnsureBrushMask(s);

    // Per-swapchain monitor state: Wallpaper Engine can drive a separate wallpaper per
    // monitor, so Windows HDR/SDR state must come from the monitor that hosts THIS
    // swapchain's window rather than always from the primary monitor.
    DWORD nowTick = GetTickCount();
    if (!s->dispValid || nowTick - s->dispTick >= 1000) {
        s->dispValid = true;
        s->dispTick = nowTick;
        bool hdrOn = s->winHdrEnabled;
        double sdrWhite = s->winSdrWhiteNits;
        QueryWindowsDisplayState(s->hwnd, hdrOn, sdrWhite, true);
        s->winHdrEnabled = hdrOn;
        s->winSdrWhiteNits = sdrWhite;
    }
    // Save & restore full D3D11 immediate context state around all proxy & NGX work
    D3D11StateGuard guard(s->ctx);

    const Params& P = s->params;
    const bool hdrActive = s->winHdrEnabled && (P.hdrEnabled != 0) && (P.wpHdrEnabled != 0);

    if (hdrActive && s->ngx && rbd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        // Copy or convert shadowTex -> inTex (R8G8B8A8_UNORM)
        if (s->shadowFmt == DXGI_FORMAT_R8G8B8A8_UNORM && s->shadowW == s->w && s->shadowH == s->h) {
            s->ctx->CopyResource(s->inTex, s->shadowTex);
        } else {
            guard.SetCleanFullscreenState(s->w, s->h);
            if (s->rsNoCull) s->ctx->RSSetState(s->rsNoCull);
            s->ctx->OMSetRenderTargets(1, &s->rtvIn, nullptr);
            s->ctx->VSSetShader(s->vs, nullptr, 0);
            s->ctx->PSSetShader(s->psCopy, nullptr, 0);
            s->ctx->PSSetShaderResources(0, 1, &s->shadowSrv);
            s->ctx->PSSetSamplers(0, 1, &s->smp);
            s->ctx->Draw(3, 0);
            ID3D11ShaderResourceView* nullSrv = nullptr;
            s->ctx->PSSetShaderResources(0, 1, &nullSrv);
            s->ctx->OMSetRenderTargets(0, nullptr, nullptr);
        }

        // Unbind RTVs/SRVs before NGX compute dispatch
        ID3D11RenderTargetView* nullRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
        ID3D11ShaderResourceView* nullSrvs[8] = {};
        s->ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, nullRtvs, nullptr);
        s->ctx->PSSetShaderResources(0, 8, nullSrvs);

        UINT c = (UINT)(P.contrast * 200.0 + 0.5);
        UINT sat = (UINT)(P.saturation * 200.0 + 0.5);
        UINT mg = (UINT)(P.middleGray + 0.5);
        UINT ml = (UINT)(P.peak + 0.5);
        if (c > 200) c = 200;
        if (sat > 200) sat = 200;
        if (mg < 10) mg = 10; if (mg > 100) mg = 100;
        if (ml < 400) ml = 400; if (ml > 2000) ml = 2000;

        bool ok = NgxHdrEvaluate(s->ngx, s->ctx, s->inTex, s->outTex, c, sat, mg, ml);
        if (ok) {
            bool postActive = false;
            if (P.postEnabled) {
                EnsureLut3D(s, P.lutPath);
                bool hasLut = (s->lutSrv != nullptr && s->lutSize > 1 && P.lutStrength > 0.5);
                postActive = (P.highlightRolloff > 0.5) ||
                             (fabs(P.shadowLift) > 0.5) ||
                             (fabs(P.vibrance) > 0.5) ||
                             hasLut ||
                             P.whiteBalanceTemp != 0 ||
                             P.whiteBalanceTint != 0 ||
                             (P.curveEnabled != 0 && !CurveIsIdentity(P.curvePoints)) ||
                             P.bloomStrength > 0;
            }
            const bool useRegion = (P.regionEnabled != 0);
            // Selective bloom: three quarter-res passes before the final
            // composite. Skipped entirely when strength is zero / post is off.
            if (postActive && P.bloomStrength > 0.5) {
                if (RunBloomPasses(s, guard, postActive)) s->bloomUsed = true;
                else HdrLog("bloom passes failed; continuing without bloom");
            }
            if (!postActive && !useRegion) {
                // Zero-overhead path: straight GPU copy of TrueHDR output.
                s->ctx->CopyResource(realBack, s->outTex);
            } else if (!RunPostProcessToRealBack(s, realBack, guard, postActive)) {
                // Degraded but still valid HDR output if the composite pass cannot be created.
                HdrLog("post/region composite failed (post=%d region=%d), using direct copy", postActive ? 1 : 0, useRegion ? 1 : 0);
                s->ctx->CopyResource(realBack, s->outTex);
            }
        } else {
            const float white = (float)(s->winSdrWhiteNits / 80.0);
            const float peak = (float)(P.peak / 80.0);
            RunShaderToRealBack(s, realBack, s->psNeutral, white, peak, 0.5f, 0.5f, guard);
        }

        s->frames++;
        if (s->frames == 60) {
            double sAvg = 0, sMax = 0, oAvg = 0, oMax = 0;
            SampleTextureStats(s->dev, s->ctx, s->shadowTex, &sAvg, &sMax);
            SampleTextureStats(s->dev, s->ctx, s->outTex, &oAvg, &oMax);
            HdrLog("verify frame=60 shadow(avg=%.4f max=%.4f) -> hdrOut(avg=%.4f max=%.4f ~%.0f nits)",
                   sAvg, sMax, oAvg, oMax, oMax * 80.0);
        }
        if (s->frames == 1 || s->frames == 60 || s->frames % 600 == 0) {
            HdrLog("model frames=%lld ok=%d c=%u s=%u mg=%u ml=%u (shadow=%ux%u fmt=%d)",
                   s->frames, ok ? 1 : 0, c, sat, mg, ml, s->shadowW, s->shadowH, (int)s->shadowFmt);
            if (s->frames == 1) {
                HdrLog("region cfg v2 enabled=%d baseHdr=%d border=%d layers=%zu featherDefault=%.2f brush=%d/%d lumaMin=%.1f exclude=%.0f mask=[%s] rev=%d hasTex=%d monitor=%s",
                       P.regionEnabled, P.regionBaseHdr, P.regionShowBorder,
                       P.regions.size(), P.regionFeather, P.regionBrushEnabled,
                       P.regionMaskFile.empty() ? 0 : 1, P.regionBrushLumaMin, P.regionBrushExcludeStrength,
                       P.regionMaskFile.c_str(), P.regionMaskRev, s->brushSrv ? 1 : 0,
                       s->monitorKey.c_str());
            }
        }
    } else if (!hdrActive) {
        // Master switch OFF: true neutral sRGB -> linear scRGB scaled by Windows SDR white level
        const float white = (float)(s->winSdrWhiteNits / 80.0);
        RunShaderToRealBack(s, realBack, s->psNeutral, white, 100.0f, 0.5f, 0.5f, guard);
        s->frames++;
        if (s->frames == 60) {
            double sAvg = 0, sMax = 0, bAvg = 0, bMax = 0;
            SampleTextureStats(s->dev, s->ctx, s->shadowTex, &sAvg, &sMax);
            SampleTextureStats(s->dev, s->ctx, realBack, &bAvg, &bMax);
            HdrLog("verify neutral frame=60 shadow(avg=%.4f max=%.4f) -> realBack(avg=%.4f max=%.4f ~%.0f nits)",
                   sAvg, sMax, bAvg, bMax, bMax * 80.0);
        }
        if (s->frames == 1 || s->frames % 600 == 0) {
            HdrLog("neutral SDR frames=%lld (sdrWhite=%.1f nits monitor=%s)", s->frames, s->winSdrWhiteNits, s->monitorKey.c_str());
        }
    } else {
        // HDR enabled but NGX unavailable: analytical HLSL fallback
        const float white = (float)((P.middleGray / 0.18) / 80.0);
        const float peak = (float)(P.peak / 80.0);
        RunShaderToRealBack(s, realBack, s->psHdrFallback, white, peak,
                            (float)P.contrast, (float)P.saturation, guard);
        s->frames++;
        if (s->frames == 1 || s->frames % 600 == 0) {
            HdrLog("fallback HDR frames=%lld (white=%.2f peak=%.2f)", s->frames, white, peak);
        }
    }

    realBack->Release();
}

// ---------------------------------------------------------------- Factory hooks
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
            ScWrapper* w = new ScWrapper(real, before, true, hwnd);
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
        ScWrapper* w = new ScWrapper(real, before, true, d.OutputWindow);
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

        g_enabled = !FlagExists(L"dxgi-proxy.off");
        g_hdr10 = FlagExists(L"dxgi-proxy-hdr10");
        QueryWindowsDisplayState(nullptr, g_windowsHdrEnabled, g_windowsSdrWhiteNits, false);
        HdrLog("proxy loaded (shadow-bb v2): real=%p enabled=%d hdr10=%d winHdr=%d sdrWhite=%.1f",
               (void*)g_realDxgi, g_enabled ? 1 : 0, g_hdr10 ? 1 : 0, g_windowsHdrEnabled ? 1 : 0, g_windowsSdrWhiteNits);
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
