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
#include <string>
#include <vector>
#include <mutex>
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

static void QueryWindowsSdrWhite() {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) return;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS) return;
    double bestWhite = 0.0;
    for (UINT32 i = 0; i < pathCount; i++) {
        DISPLAYCONFIG_SDR_WHITE_LEVEL w{};
        w.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        w.header.size = sizeof(w);
        w.header.adapterId = paths[i].targetInfo.adapterId;
        w.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&w.header) == ERROR_SUCCESS && w.SDRWhiteLevel) {
            double nits = w.SDRWhiteLevel * 80.0 / 1000.0;
            if (nits > bestWhite) bestWhite = nits;
        }
    }
    if (bestWhite > 0.0) g_windowsSdrWhiteNits = bestWhite;
}

// ---------------------------------------------------------------- Config hot-reload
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
};

static Params g_params;
static ULONGLONG g_paramsStamp = 0;
static ULONGLONG g_wpStamp = 0;
static ULONGLONG g_weCfgStamp = 0;
static ULONGLONG g_profStamp = 0;

static std::string CurrentWallpaperId(const wchar_t* weDir);
static int LookupWallpaper(const std::string& id);
static std::string ExtractBraceBlock(const std::string& s, size_t openBrace);

static bool ReadJsonBool(const std::string& s, const char* key, int& out) {
    std::string k = std::string("\"") + key + "\"";
    size_t i = s.find(k);
    if (i == std::string::npos) return false;
    i = s.find(':', i + k.size());
    if (i == std::string::npos) return false;
    i++;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
    if (i < s.size()) {
        if (s[i] == 't' || s[i] == 'T' || s[i] == '1') { out = 1; return true; }
        if (s[i] == 'f' || s[i] == 'F' || s[i] == '0') { out = 0; return true; }
    }
    return false;
}

static bool ReadJsonNumber(const std::string& s, const char* key, double& out) {
    std::string k = std::string("\"") + key + "\"";
    size_t p = s.find(k);
    if (p == std::string::npos) return false;
    p = s.find(':', p + k.size());
    if (p == std::string::npos) return false;
    out = atof(s.c_str() + p + 1);
    return true;
}

static bool ReadJsonString(const std::string& s, const char* key, std::string& out) {
    std::string k = std::string("\"") + key + "\"";
    size_t i = s.find(k);
    if (i == std::string::npos) return false;
    i = s.find(':', i + k.size());
    if (i == std::string::npos) return false;
    size_t q1 = s.find('"', i + 1);
    if (q1 == std::string::npos) return false;
    std::string res;
    for (size_t p = q1 + 1; p < s.size(); p++) {
        if (s[p] == '\\' && p + 1 < s.size()) {
            char nxt = s[++p];
            if (nxt == 'n') res.push_back('\n');
            else if (nxt == 'r') res.push_back('\r');
            else if (nxt == 't') res.push_back('\t');
            else res.push_back(nxt);
        } else if (s[p] == '"') {
            out = res;
            return true;
        } else {
            res.push_back(s[p]);
        }
    }
    return false;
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
}

static ULONGLONG GetFileStamp(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    return ((ULONGLONG)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
}

static void ReloadParams() {
    static DWORD last = 0;
    DWORD now = GetTickCount();
    if (last && now - last < 500) return;
    last = now;

    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring weDir = exe;
    size_t slash = weDir.find_last_of(L'\\');
    if (slash != std::wstring::npos) weDir = weDir.substr(0, slash);

    std::wstring cfgPath = DataDir() + L"\\config.json";
    std::wstring wpPath = DataDir() + L"\\wallpapers.json";
    std::wstring profPath = DataDir() + L"\\wallpaper-profiles.json";
    std::wstring weCfgPath = weDir + L"\\config.json";

    ULONGLONG cfgStamp = GetFileStamp(cfgPath);
    ULONGLONG wpStamp = GetFileStamp(wpPath);
    ULONGLONG profStamp = GetFileStamp(profPath);
    ULONGLONG weStamp = GetFileStamp(weCfgPath);

    if (cfgStamp == g_paramsStamp && wpStamp == g_wpStamp &&
        profStamp == g_profStamp && weStamp == g_weCfgStamp) {
        return;
    }

    g_paramsStamp = cfgStamp;
    g_wpStamp = wpStamp;
    g_profStamp = profStamp;
    g_weCfgStamp = weStamp;

    Params next;
    std::string cfgJson = ReadFileA(cfgPath);
    if (!cfgJson.empty()) ApplyParamsFromJson(cfgJson, next, true);

    std::string wpId = CurrentWallpaperId(weDir.c_str());
    int known = LookupWallpaper(wpId);
    next.wpHdrEnabled = (known == 0) ? 0 : 1;

    // Overlay per-wallpaper profile if present
    if (!wpId.empty()) {
        std::string profJson = ReadFileA(profPath);
        if (!profJson.empty()) {
            std::string key = "\"" + wpId + "\"";
            size_t k = profJson.find(key);
            if (k != std::string::npos) {
                size_t colon = profJson.find(':', k + key.size());
                size_t open = (colon != std::string::npos) ? profJson.find('{', colon) : std::string::npos;
                std::string block = ExtractBraceBlock(profJson, open);
                if (!block.empty()) {
                    ApplyParamsFromJson(block, next, false);
                }
            }
        }
    }

    g_params = next;
}

static std::string GetActivePrimaryMonitorPath() {
    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS || pathCount == 0)
        return "";
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
        return "";

    UINT32 chosen = 0;
    for (UINT32 i = 0; i < pathCount; i++) {
        UINT32 smIdx = paths[i].sourceInfo.modeInfoIdx;
        if (smIdx < modeCount && modes[smIdx].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE) {
            const POINTL& pos = modes[smIdx].sourceMode.position;
            if (pos.x == 0 && pos.y == 0) { chosen = i; break; }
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

static std::string CurrentWallpaperId(const wchar_t* weDir) {
    if (!weDir) return "";
    std::string j = ReadFileA(std::wstring(weDir) + L"\\config.json");
    if (j.empty()) return "";

    // Resolve active primary monitor's "MonitorN" key via monitormap
    std::string monitorKey;
    std::string monPath = GetActivePrimaryMonitorPath();
    if (!monPath.empty()) {
        size_t mm = j.find("\"monitormap\"");
        if (mm != std::string::npos) {
            size_t mmOpen = j.find('{', mm);
            std::string mmBlock = ExtractBraceBlock(j, mmOpen);
            std::string keyToken = "\"" + monPath + "\"";
            size_t hit = FindCaseInsensitive(mmBlock, keyToken);
            if (hit != std::string::npos) {
                size_t colon = mmBlock.find(':', hit + keyToken.size());
                size_t objOpen = (colon != std::string::npos) ? mmBlock.find('{', colon) : std::string::npos;
                std::string obj = ExtractBraceBlock(mmBlock, objOpen);
                double loc = -1;
                if (ReadJsonNumber(obj, "location", loc) && loc >= 0) {
                    monitorKey = "Monitor" + std::to_string((int)(loc + 0.5));
                }
            }
        }
    }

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
    std::string val = targetBlock.substr(q1 + 1, q2 - q1 - 1);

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
static const char* kShadersHlsl = R"(
Texture2D src : register(t0);
Texture3D lutTex : register(t1);
SamplerState smp : register(s0);
cbuffer P : register(b0) {
    float g_white;
    float g_peak;
    float g_contrast;
    float g_saturation;
};
cbuffer PostP : register(b1) {
    float g_ppSdrWhite;
    float g_ppPeak;
    float g_ppRolloff;
    float g_ppShadowLift;
    float g_ppVibrance;
    float g_ppSkinProtect;
    float g_ppLutStrength;
    float g_ppLutSize;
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
    return float4(max(hdr, 0.0), 1.0);
}

// Linear scRGB Post-Processing (applied after NGX TrueHDR)
float4 PSPostProcess(VSOut i) : SV_Target {
    float3 hdr = max(src.Sample(smp, i.uv).rgb, 0.0);
    float sdrW = max(g_ppSdrWhite, 0.5);
    float peakW = max(g_ppPeak, sdrW * 1.2);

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

    return float4(max(hdr, 0.0), 1.0);
}
)";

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
    ID3D11Buffer* cb = nullptr;
    ID3D11Buffer* postCb = nullptr;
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

    UINT w = 0, h = 0;
    DXGI_FORMAT realFmt = DXGI_FORMAT_UNKNOWN;
    bool ready = false;
    bool failed = false;
    bool loggedShadow = false;
    long long frames = 0;
};

static std::mutex g_statesMtx;
static std::vector<ScState*> g_states;

static void ReleaseLut3D(ScState* s) {
    if (!s) return;
    if (s->lutSrv) { s->lutSrv->Release(); s->lutSrv = nullptr; }
    if (s->lutTex) { s->lutTex->Release(); s->lutTex = nullptr; }
    s->lutSize = 0;
    s->loadedLutPath.clear();
}

static void ReleaseProcessingResources(ScState* s) {
    if (!s) return;
    NgxHdrDestroy(s->ngx); s->ngx = nullptr;
    ReleaseLut3D(s);
    if (s->outSrv) { s->outSrv->Release(); s->outSrv = nullptr; }
    if (s->rtvIn) { s->rtvIn->Release(); s->rtvIn = nullptr; }
    if (s->inTex) { s->inTex->Release(); s->inTex = nullptr; }
    if (s->outTex) { s->outTex->Release(); s->outTex = nullptr; }
    if (s->postCb) { s->postCb->Release(); s->postCb = nullptr; }
    if (s->cb) { s->cb->Release(); s->cb = nullptr; }
    if (s->rsNoCull) { s->rsNoCull->Release(); s->rsNoCull = nullptr; }
    if (s->smp) { s->smp->Release(); s->smp = nullptr; }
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

    auto compile = [&](const char* entry, const char* target, ID3DBlob** blob) -> bool {
        ID3DBlob* err = nullptr;
        HRESULT hr = D3DCompile(kShadersHlsl, strlen(kShadersHlsl), "rtxhdr", nullptr, nullptr, entry, target, 0, 0, blob, &err);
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

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = 16;
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    s->dev->CreateBuffer(&cbd, nullptr, &s->cb);

    D3D11_BUFFER_DESC pcbd = cbd;
    pcbd.ByteWidth = 32; // 8 floats
    s->dev->CreateBuffer(&pcbd, nullptr, &s->postCb);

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

    s->ready = s->vs && s->psCopy && s->psNeutral && s->psHdrFallback && s->psPost && s->cb && s->postCb && s->smp;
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
        if (sscanf(lineBuf, "%f %f %f", &r, &g, &b) == 3) {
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

static bool RunPostProcessToRealBack(ScState* s, ID3D11Texture2D* realBack, D3D11StateGuard& guard) {
    if (!s->outSrv || !s->psPost || !s->postCb || !realBack) return false;
    ID3D11RenderTargetView* rtv = nullptr;
    if (FAILED(s->dev->CreateRenderTargetView(realBack, nullptr, &rtv)) || !rtv) {
        HdrLog("CreateRTV(realBack post) failed");
        return false;
    }

    float data[8] = {
        (float)(g_windowsSdrWhiteNits / 80.0),
        (float)(g_params.peak / 80.0),
        (float)(g_params.highlightRolloff / 100.0),
        (float)(g_params.shadowLift / 100.0),
        (float)(g_params.vibrance / 100.0),
        g_params.skinProtect ? 1.0f : 0.0f,
        (float)(g_params.lutStrength / 100.0),
        (s->lutSrv && s->lutSize > 1) ? (float)s->lutSize : 0.0f
    };
    D3D11_MAPPED_SUBRESOURCE map{};
    if (SUCCEEDED(s->ctx->Map(s->postCb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
        memcpy(map.pData, data, sizeof(data));
        s->ctx->Unmap(s->postCb, 0);
    }

    guard.SetCleanFullscreenState(s->w, s->h);
    if (s->rsNoCull) s->ctx->RSSetState(s->rsNoCull);
    s->ctx->OMSetRenderTargets(1, &rtv, nullptr);
    s->ctx->VSSetShader(s->vs, nullptr, 0);
    s->ctx->PSSetShader(s->psPost, nullptr, 0);
    ID3D11ShaderResourceView* srvs[2] = { s->outSrv, s->lutSrv };
    s->ctx->PSSetShaderResources(0, 2, srvs);
    s->ctx->PSSetSamplers(0, 1, &s->smp);
    s->ctx->PSSetConstantBuffers(1, 1, &s->postCb);
    s->ctx->Draw(3, 0);

    ID3D11ShaderResourceView* nullSrvs[2] = { nullptr, nullptr };
    s->ctx->PSSetShaderResources(0, 2, nullSrvs);
    s->ctx->OMSetRenderTargets(0, nullptr, nullptr);
    rtv->Release();
    return true;
}

static void RunShaderToRealBack(ScState* s, ID3D11Texture2D* realBack, ID3D11PixelShader* ps,
                                float white, float peak, float contrast, float saturation,
                                D3D11StateGuard& guard) {
    if (!s->shadowSrv || !realBack || !ps) return;
    ID3D11RenderTargetView* rtv = nullptr;
    if (FAILED(s->dev->CreateRenderTargetView(realBack, nullptr, &rtv)) || !rtv) {
        HdrLog("CreateRTV(realBack) failed");
        return;
    }

    float data[4] = {white, peak, contrast, saturation};
    D3D11_MAPPED_SUBRESOURCE map{};
    if (SUCCEEDED(s->ctx->Map(s->cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &map))) {
        memcpy(map.pData, data, sizeof(data));
        s->ctx->Unmap(s->cb, 0);
    }

    guard.SetCleanFullscreenState(s->w, s->h);
    if (s->rsNoCull) s->ctx->RSSetState(s->rsNoCull);
    s->ctx->OMSetRenderTargets(1, &rtv, nullptr);
    s->ctx->VSSetShader(s->vs, nullptr, 0);
    s->ctx->PSSetShader(ps, nullptr, 0);
    s->ctx->PSSetShaderResources(0, 1, &s->shadowSrv);
    s->ctx->PSSetSamplers(0, 1, &s->smp);
    s->ctx->PSSetConstantBuffers(0, 1, &s->cb);
    s->ctx->Draw(3, 0);

    ID3D11ShaderResourceView* nullSrv = nullptr;
    s->ctx->PSSetShaderResources(0, 1, &nullSrv);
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

void WrapperProcessFrame(IDXGISwapChain* real, DXGI_FORMAT origFmt, const char* where) {
    (void)where;
    if (!g_enabled || FlagExists(L"dxgi-proxy-noexpand")) return;

    std::lock_guard<std::mutex> lk(g_statesMtx);
    ScState* s = GetStateLocked(real);
    if (!s || s->failed || !s->ctx) return;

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

    ReloadParams();

    // Save & restore full D3D11 immediate context state around all proxy & NGX work
    D3D11StateGuard guard(s->ctx);

    const bool hdrActive = (g_params.hdrEnabled != 0) && (g_params.wpHdrEnabled != 0);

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

        UINT c = (UINT)(g_params.contrast * 200.0 + 0.5);
        UINT sat = (UINT)(g_params.saturation * 200.0 + 0.5);
        UINT mg = (UINT)(g_params.middleGray + 0.5);
        UINT ml = (UINT)(g_params.peak + 0.5);
        if (c > 200) c = 200;
        if (sat > 200) sat = 200;
        if (mg < 10) mg = 10; if (mg > 100) mg = 100;
        if (ml < 400) ml = 400; if (ml > 2000) ml = 2000;

        bool ok = NgxHdrEvaluate(s->ngx, s->ctx, s->inTex, s->outTex, c, sat, mg, ml);
        if (ok) {
            bool usePost = false;
            if (g_params.postEnabled) {
                EnsureLut3D(s, g_params.lutPath);
                bool hasLut = (s->lutSrv != nullptr && s->lutSize > 1 && g_params.lutStrength > 0.5);
                usePost = (g_params.highlightRolloff > 0.5) ||
                          (fabs(g_params.shadowLift) > 0.5) ||
                          (fabs(g_params.vibrance) > 0.5) ||
                          hasLut;
            }
            if (!usePost || !RunPostProcessToRealBack(s, realBack, guard)) {
                s->ctx->CopyResource(realBack, s->outTex);
            }
        } else {
            const float white = (float)(g_windowsSdrWhiteNits / 80.0);
            const float peak = (float)(g_params.peak / 80.0);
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
        }
    } else if (!hdrActive) {
        // Master switch OFF: true neutral sRGB -> linear scRGB scaled by Windows SDR white level
        const float white = (float)(g_windowsSdrWhiteNits / 80.0);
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
            HdrLog("neutral SDR frames=%lld (sdrWhite=%.1f nits)", s->frames, g_windowsSdrWhiteNits);
        }
    } else {
        // HDR enabled but NGX unavailable: analytical HLSL fallback
        const float white = (float)((g_params.middleGray / 0.18) / 80.0);
        const float peak = (float)(g_params.peak / 80.0);
        RunShaderToRealBack(s, realBack, s->psHdrFallback, white, peak,
                            (float)g_params.contrast, (float)g_params.saturation, guard);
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

    std::string wpId = CurrentWallpaperId(dir.c_str());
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
            ScWrapper* w = new ScWrapper(real, before, true);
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
        ScWrapper* w = new ScWrapper(real, before, true);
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
        QueryWindowsSdrWhite();
        ReloadParams();
        HdrLog("proxy loaded (shadow-bb v2): real=%p enabled=%d hdr10=%d sdrWhite=%.1f",
               (void*)g_realDxgi, g_enabled ? 1 : 0, g_hdr10 ? 1 : 0, g_windowsSdrWhiteNits);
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
