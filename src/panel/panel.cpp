// RTX HDR for Wallpaper Engine — Modern Windows 11 Fluent Dark Control Panel
// Pure Win32 + GDI+ + DWM, Per-Monitor DPI v2 aware, zero external dependencies.

#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <dxgi1_6.h>
#include <shellapi.h>
#include <string>
#include <vector>
#include <map>
#include <cstdio>
#include <cmath>
#include <algorithm>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_CAPTION_COLOR
#define DWMWA_CAPTION_COLOR 35
#endif
#ifndef DWMWA_TEXT_COLOR
#define DWMWA_TEXT_COLOR 36
#endif

using namespace Gdiplus;

// ---------------- Data model ----------------
struct Config {
    bool hdrEnabled = true;
    bool vsrEnabled = false;
    int preset = 1;            // 0 柔和 / 1 自然 / 2 鲜明 / -1 自定义
    int middleGrayAuto = 1;
    int middleGrayNits = 45;
    int peakAuto = 1;
    int peakNits = 1260;
    double contrast = 0.50;    // 0..1 -> NGX 0..200
    double saturation = 0.50;  // 0..1 -> NGX 0..200

    // Post-processing parameters
    bool postEnabled = false;
    int highlightRolloff = 0;  // 0..100
    int shadowLift = 0;        // -50..+50
    int vibrance = 0;          // -100..+100
    bool skinProtect = true;
    std::string lutPath;       // UTF-8 path to .cube file
    int lutStrength = 100;     // 0..100
};

static Config g_cfg;
static double g_sdrWhite = 200.0;
static double g_maxLum = 1000.0;
static std::string g_wpId;
static std::wstring g_wpTitle;
static bool g_wpHdrOn = true;
static bool g_wpHasProfile = false;
static bool g_installOk = false;
static std::wstring g_weDir;

static int g_activeTab = 0; // 0 = HDR 基础, 1 = 画面后处理
static std::wstring g_toastText;
static DWORD g_toastExpire = 0;

static UINT g_dpi = 96;
static const int LOGICAL_W = 480;
static const int LOGICAL_H = 708;

static float S(float v) { return v * (g_dpi / 96.0f); }
static int SI(float v) { return (int)std::round(S(v)); }
static float U(int px) { return px * (96.0f / g_dpi); }

// ---------------- File & UTF-8 / JSON helpers ----------------
static std::wstring DataDir() {
    wchar_t b[MAX_PATH] = {0};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH);
    std::wstring d = std::wstring(n ? b : L".") + L"\\RtxHdrWallpaper";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

static std::wstring ConfigPath() { return DataDir() + L"\\config.json"; }
static std::wstring CachePath() { return DataDir() + L"\\wallpapers.json"; }
static std::wstring ProfilesPath() { return DataDir() + L"\\wallpaper-profiles.json"; }

static bool FileExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::string ReadAll(const std::wstring& p) {
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return "";
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::string s(sz > 0 ? (size_t)sz : 0, '\0');
    if (sz > 0) fread(&s[0], 1, (size_t)sz, f);
    fclose(f);
    return s;
}

static void WriteAll(const std::wstring& p, const std::string& s) {
    FILE* f = _wfopen(p.c_str(), L"wb");
    if (!f) return;
    fwrite(s.data(), 1, s.size(), f);
    fclose(f);
}

static std::wstring Utf8ToWide(const std::string& u8) {
    if (u8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), &w[0], n);
    return w;
}

static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string u8(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &u8[0], n, nullptr, nullptr);
    return u8;
}

static std::string JsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else out.push_back(c);
    }
    return out;
}

static bool JsonBool(const std::string& j, const char* key, bool* out) {
    std::string k = std::string("\"") + key + "\"";
    size_t i = j.find(k);
    if (i == std::string::npos) return false;
    i = j.find(':', i + k.size());
    if (i == std::string::npos) return false;
    i++;
    while (i < j.size() && (j[i] == ' ' || j[i] == '\t' || j[i] == '\r' || j[i] == '\n')) i++;
    if (i < j.size()) {
        if (j[i] == 't' || j[i] == 'T' || j[i] == '1') { *out = true; return true; }
        if (j[i] == 'f' || j[i] == 'F' || j[i] == '0') { *out = false; return true; }
    }
    return false;
}

static bool JsonNum(const std::string& j, const char* key, double* out) {
    std::string k = std::string("\"") + key + "\"";
    size_t i = j.find(k);
    if (i == std::string::npos) return false;
    i = j.find(':', i + k.size());
    if (i == std::string::npos) return false;
    *out = atof(j.c_str() + i + 1);
    return true;
}

static bool JsonStrOpt(const std::string& j, const char* key, std::string* out) {
    std::string k = std::string("\"") + key + "\"";
    size_t i = j.find(k);
    if (i == std::string::npos) return false;
    i = j.find(':', i + k.size());
    if (i == std::string::npos) return false;
    size_t q1 = j.find('"', i + 1);
    if (q1 == std::string::npos) return false;
    std::string res;
    for (size_t p = q1 + 1; p < j.size(); p++) {
        if (j[p] == '\\' && p + 1 < j.size()) {
            char nxt = j[++p];
            if (nxt == 'n') res += ' ';
            else if (nxt == 't') res += ' ';
            else res += nxt;
        } else if (j[p] == '"') {
            *out = res;
            return true;
        } else {
            res += j[p];
        }
    }
    return false;
}

static std::string JsonStr(const std::string& j, const char* key) {
    std::string out;
    JsonStrOpt(j, key, &out);
    return out;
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

static int DetectPreset(double c, double s) {
    int ci = (int)std::round(c * 200.0);
    int si = (int)std::round(s * 200.0);
    if (ci == 84 && si == 90) return 0;
    if (ci == 100 && si == 100) return 1;
    if (ci == 124 && si == 116) return 2;
    return -1;
}

static void ApplyPreset(Config& c, int p) {
    c.preset = p;
    switch (p) {
    case 0: c.contrast = 0.42; c.saturation = 0.45; break;
    case 1: c.contrast = 0.50; c.saturation = 0.50; break;
    case 2: c.contrast = 0.62; c.saturation = 0.58; break;
    default: break;
    }
}

static int ClampI(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static int MiddleGrayFromWhite(double whiteNits) { return ClampI((int)(whiteNits * 0.18 + 0.5), 10, 100); }

static void ParseConfigFields(const std::string& j, Config& c, bool includeMaster) {
    bool b = false;
    double v = 0;
    std::string str;
    if (includeMaster && JsonBool(j, "hdrEnabled", &b)) c.hdrEnabled = b;
    if (includeMaster && JsonBool(j, "vsrEnabled", &b)) c.vsrEnabled = b;
    if (JsonNum(j, "preset", &v)) c.preset = (int)v;
    if (JsonBool(j, "middleGrayAuto", &b)) c.middleGrayAuto = b ? 1 : 0;
    if (JsonNum(j, "middleGrayNits", &v)) c.middleGrayNits = ClampI((int)std::round(v), 10, 100);
    if (JsonBool(j, "peakAuto", &b)) c.peakAuto = b ? 1 : 0;
    if (JsonNum(j, "peakNits", &v)) c.peakNits = ClampI((int)std::round(v), 400, 2000);
    if (JsonNum(j, "contrast", &v)) c.contrast = (std::max)(0.0, (std::min)(1.0, v));
    if (JsonNum(j, "saturation", &v)) c.saturation = (std::max)(0.0, (std::min)(1.0, v));
    c.preset = DetectPreset(c.contrast, c.saturation);

    if (JsonBool(j, "postEnabled", &b)) c.postEnabled = b;
    if (JsonNum(j, "highlightRolloff", &v)) c.highlightRolloff = ClampI((int)std::round(v), 0, 100);
    if (JsonNum(j, "shadowLift", &v)) c.shadowLift = ClampI((int)std::round(v), -50, 50);
    if (JsonNum(j, "vibrance", &v)) c.vibrance = ClampI((int)std::round(v), -100, 100);
    if (JsonBool(j, "skinProtect", &b)) c.skinProtect = b;
    if (JsonStrOpt(j, "lutPath", &str)) c.lutPath = str;
    if (JsonNum(j, "lutStrength", &v)) c.lutStrength = ClampI((int)std::round(v), 0, 100);
}

static std::string SerializeConfigBody(const Config& c, bool includeMaster, const char* indent) {
    char buf[2048];
    std::string escLut = JsonEscape(c.lutPath);
    if (includeMaster) {
        snprintf(buf, sizeof(buf),
            "{\n"
            "%s\"hdrEnabled\": %s,\n"
            "%s\"vsrEnabled\": %s,\n"
            "%s\"preset\": %d,\n"
            "%s\"contrast\": %.3f,\n"
            "%s\"saturation\": %.3f,\n"
            "%s\"middleGrayAuto\": %s,\n"
            "%s\"middleGrayNits\": %d,\n"
            "%s\"peakAuto\": %s,\n"
            "%s\"peakNits\": %d,\n"
            "%s\"postEnabled\": %s,\n"
            "%s\"highlightRolloff\": %d,\n"
            "%s\"shadowLift\": %d,\n"
            "%s\"vibrance\": %d,\n"
            "%s\"skinProtect\": %s,\n"
            "%s\"lutPath\": \"%s\",\n"
            "%s\"lutStrength\": %d\n"
            "}\n",
            indent, c.hdrEnabled ? "true" : "false",
            indent, c.vsrEnabled ? "true" : "false",
            indent, c.preset < 0 ? 1 : c.preset,
            indent, c.contrast,
            indent, c.saturation,
            indent, c.middleGrayAuto ? "true" : "false",
            indent, c.middleGrayNits,
            indent, c.peakAuto ? "true" : "false",
            indent, c.peakNits,
            indent, c.postEnabled ? "true" : "false",
            indent, c.highlightRolloff,
            indent, c.shadowLift,
            indent, c.vibrance,
            indent, c.skinProtect ? "true" : "false",
            indent, escLut.c_str(),
            indent, c.lutStrength);
    } else {
        snprintf(buf, sizeof(buf),
            "{\n"
            "%s\"preset\": %d,\n"
            "%s\"contrast\": %.3f,\n"
            "%s\"saturation\": %.3f,\n"
            "%s\"middleGrayAuto\": %s,\n"
            "%s\"middleGrayNits\": %d,\n"
            "%s\"peakAuto\": %s,\n"
            "%s\"peakNits\": %d,\n"
            "%s\"postEnabled\": %s,\n"
            "%s\"highlightRolloff\": %d,\n"
            "%s\"shadowLift\": %d,\n"
            "%s\"vibrance\": %d,\n"
            "%s\"skinProtect\": %s,\n"
            "%s\"lutPath\": \"%s\",\n"
            "%s\"lutStrength\": %d\n"
            "  }",
            indent, c.preset < 0 ? 1 : c.preset,
            indent, c.contrast,
            indent, c.saturation,
            indent, c.middleGrayAuto ? "true" : "false",
            indent, c.middleGrayNits,
            indent, c.peakAuto ? "true" : "false",
            indent, c.peakNits,
            indent, c.postEnabled ? "true" : "false",
            indent, c.highlightRolloff,
            indent, c.shadowLift,
            indent, c.vibrance,
            indent, c.skinProtect ? "true" : "false",
            indent, escLut.c_str(),
            indent, c.lutStrength);
    }
    return buf;
}

static std::map<std::string, std::string> ReadProfilesMap() {
    std::map<std::string, std::string> res;
    std::string j = ReadAll(ProfilesPath());
    if (j.empty()) return res;
    size_t pos = 0;
    while (pos < j.size()) {
        size_t q1 = j.find('"', pos);
        if (q1 == std::string::npos) break;
        size_t q2 = j.find('"', q1 + 1);
        if (q2 == std::string::npos) break;
        std::string key = j.substr(q1 + 1, q2 - q1 - 1);
        size_t colon = j.find(':', q2 + 1);
        if (colon == std::string::npos) break;
        size_t nextNonWs = j.find_first_not_of(" \t\r\n", colon + 1);
        if (nextNonWs != std::string::npos && j[nextNonWs] == '{') {
            std::string block = ExtractBraceBlock(j, nextNonWs);
            if (!block.empty()) {
                res[key] = block;
                pos = nextNonWs + block.size();
                continue;
            }
        }
        pos = q2 + 1;
    }
    return res;
}

static void WriteProfilesMap(const std::map<std::string, std::string>& m) {
    std::string out = "{\n";
    size_t idx = 0;
    for (const auto& kv : m) {
        out += "  \"" + kv.first + "\": " + kv.second;
        if (++idx < m.size()) out += ",";
        out += "\n";
    }
    out += "}\n";
    WriteAll(ProfilesPath(), out);
}

static void LoadConfigForCurrentWallpaper() {
    Config c;
    std::string j = ReadAll(ConfigPath());
    if (!j.empty()) ParseConfigFields(j, c, true);

    g_wpHasProfile = false;
    if (!g_wpId.empty()) {
        auto profs = ReadProfilesMap();
        auto it = profs.find(g_wpId);
        if (it != profs.end()) {
            ParseConfigFields(it->second, c, false);
            g_wpHasProfile = true;
        }
    }

    if (c.middleGrayAuto) c.middleGrayNits = MiddleGrayFromWhite(g_sdrWhite);
    if (c.peakAuto) c.peakNits = ClampI((int)(g_maxLum + 0.5), 400, 2000);
    g_cfg = c;
}

static void SaveGlobalConfig(const Config& c) {
    WriteAll(ConfigPath(), SerializeConfigBody(c, true, "  "));
}

static void SaveCurrentSettings() {
    // Always keep global hdrEnabled master switch updated in config.json
    Config globalCfg;
    std::string gj = ReadAll(ConfigPath());
    if (!gj.empty()) ParseConfigFields(gj, globalCfg, true);
    globalCfg.hdrEnabled = g_cfg.hdrEnabled;

    if (g_wpHasProfile && !g_wpId.empty()) {
        SaveGlobalConfig(globalCfg);
        auto profs = ReadProfilesMap();
        profs[g_wpId] = SerializeConfigBody(g_cfg, false, "    ");
        WriteProfilesMap(profs);
    } else {
        SaveGlobalConfig(g_cfg);
    }
}

static void SaveAsWallpaperProfile() {
    if (g_wpId.empty()) return;
    auto profs = ReadProfilesMap();
    profs[g_wpId] = SerializeConfigBody(g_cfg, false, "    ");
    WriteProfilesMap(profs);
    g_wpHasProfile = true;
}

static void ClearWallpaperProfile() {
    if (g_wpId.empty()) return;
    auto profs = ReadProfilesMap();
    profs.erase(g_wpId);
    WriteProfilesMap(profs);
    g_wpHasProfile = false;
    LoadConfigForCurrentWallpaper();
}

// ---------------- Display & Wallpaper Engine detection ----------------
static void QueryDisplay() {
    IDXGIFactory1* f = nullptr;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f)) && f) {
        IDXGIAdapter1* a = nullptr;
        double best = 0;
        for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
            IDXGIOutput* o = nullptr;
            for (UINT j = 0; a->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; j++) {
                IDXGIOutput6* o6 = nullptr;
                if (SUCCEEDED(o->QueryInterface(__uuidof(IDXGIOutput6), (void**)&o6)) && o6) {
                    DXGI_OUTPUT_DESC1 d{};
                    if (SUCCEEDED(o6->GetDesc1(&d)) && d.MaxLuminance > best) best = d.MaxLuminance;
                    o6->Release();
                }
                o->Release();
            }
            a->Release();
        }
        f->Release();
        if (best > 0) g_maxLum = best;
    }

    UINT32 pathCount = 0, modeCount = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) == ERROR_SUCCESS) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) == ERROR_SUCCESS) {
            double bestWhite = 0;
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
            if (bestWhite > 0) g_sdrWhite = bestWhite;
        }
    }

    if (g_cfg.middleGrayAuto) g_cfg.middleGrayNits = MiddleGrayFromWhite(g_sdrWhite);
    if (g_cfg.peakAuto) g_cfg.peakNits = ClampI((int)(g_maxLum + 0.5), 400, 2000);
}

static std::wstring FindWeDir() {
    std::vector<std::wstring> libs;
    wchar_t buf[MAX_PATH] = {0};
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        DWORD sz = sizeof(buf);
        if (RegQueryValueExW(k, L"SteamPath", nullptr, nullptr, (LPBYTE)buf, &sz) == ERROR_SUCCESS) {
            std::wstring s(buf);
            if (!s.empty()) libs.push_back(s);
        }
        RegCloseKey(k);
    }
    const wchar_t* fallback[] = {
        L"C:\\Program Files (x86)\\Steam", L"C:\\Program Files\\Steam", L"D:\\Steam", L"E:\\Steam"
    };
    for (auto f : fallback) if (FileExistsW(std::wstring(f) + L"\\steamapps\\libraryfolders.vdf")) libs.push_back(f);

    std::vector<std::wstring> all = libs;
    for (auto& l : libs) {
        std::string vdf = ReadAll(l + L"\\steamapps\\libraryfolders.vdf");
        size_t pos = 0;
        while ((pos = vdf.find("\"path\"", pos)) != std::string::npos) {
            size_t q0 = vdf.find('"', pos + 6);
            if (q0 == std::string::npos) break;
            size_t q2 = vdf.find('"', q0 + 1);
            if (q2 == std::string::npos) break;
            std::string path = vdf.substr(q0 + 1, q2 - q0 - 1);
            std::string clean;
            for (size_t i = 0; i < path.size(); i++) {
                if (path[i] == '\\' && i + 1 < path.size() && path[i + 1] == '\\') { clean += '\\'; i++; }
                else clean += path[i];
            }
            all.push_back(Utf8ToWide(clean));
            pos = q2;
        }
    }
    for (auto& l : all) {
        std::wstring cand = l + L"\\steamapps\\common\\wallpaper_engine";
        if (FileExistsW(cand + L"\\wallpaper64.exe")) return cand;
    }
    return L"";
}

static int LookupWallpaper(const std::string& id) {
    if (id.empty()) return -1;
    std::string j = ReadAll(CachePath());
    std::string key = "\"" + id + "\"";
    size_t k = j.find(key);
    if (k == std::string::npos) return -1;
    size_t c = j.find(':', k + key.size());
    if (c == std::string::npos) return -1;
    return atoi(j.c_str() + c + 1) != 0 ? 1 : 0;
}

static void SetWallpaperHdr(const std::string& id, int on) {
    if (id.empty()) return;
    std::string j = ReadAll(CachePath());
    std::string key = "\"" + id + "\"";
    std::string entry = key + ": " + (on ? "1" : "0");
    size_t k = j.find(key);
    if (k != std::string::npos) {
        size_t e = j.find_first_of(",}", k);
        j = j.substr(0, k) + entry + j.substr(e);
    } else {
        size_t close = j.rfind('}');
        if (close == std::string::npos) {
            j = "{\n  " + entry + "\n}\n";
        } else {
            std::string body = j.substr(0, close);
            size_t lastNonWs = body.find_last_not_of(" \t\r\n");
            if (lastNonWs != std::string::npos && body[lastNonWs] != '{') {
                body = body.substr(0, lastNonWs + 1) + ",\n  ";
            } else {
                body = "{\n  ";
            }
            j = body + entry + "\n}\n";
        }
    }
    WriteAll(CachePath(), j);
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

static std::string ResolveActiveWallpaperFile(const std::string& cfgJson) {
    std::string monitorKey;
    std::string monPath = GetActivePrimaryMonitorPath();
    if (!monPath.empty()) {
        size_t mm = cfgJson.find("\"monitormap\"");
        if (mm != std::string::npos) {
            size_t mmOpen = cfgJson.find('{', mm);
            std::string mmBlock = ExtractBraceBlock(cfgJson, mmOpen);
            std::string keyToken = "\"" + monPath + "\"";
            size_t hit = FindCaseInsensitive(mmBlock, keyToken);
            if (hit != std::string::npos) {
                size_t colon = mmBlock.find(':', hit + keyToken.size());
                size_t objOpen = (colon != std::string::npos) ? mmBlock.find('{', colon) : std::string::npos;
                std::string obj = ExtractBraceBlock(mmBlock, objOpen);
                double loc = -1;
                if (JsonNum(obj, "location", &loc) && loc >= 0) {
                    monitorKey = "Monitor" + std::to_string((int)std::round(loc));
                }
            }
        }
    }

    size_t wc = cfgJson.find("\"wallpaperconfig\"");
    size_t sel = cfgJson.find("\"selectedwallpapers\"", wc != std::string::npos ? wc : 0);
    if (sel == std::string::npos) return "";
    size_t selOpen = cfgJson.find('{', sel);
    std::string selBlock = ExtractBraceBlock(cfgJson, selOpen);
    if (selBlock.empty()) return "";

    if (!monitorKey.empty()) {
        size_t mk = selBlock.find("\"" + monitorKey + "\"");
        if (mk != std::string::npos) {
            size_t mOpen = selBlock.find('{', mk);
            std::string mBlock = ExtractBraceBlock(selBlock, mOpen);
            std::string f = JsonStr(mBlock, "file");
            if (!f.empty()) return f;
        }
    }
    return JsonStr(selBlock, "file");
}

static void RefreshWallpaperAndInstall(bool reloadProfileIfChanged) {
    std::string prevId = g_wpId;
    g_weDir = FindWeDir();
    g_installOk = !g_weDir.empty() &&
                  FileExistsW(g_weDir + L"\\dxgi.dll") &&
                  FileExistsW(g_weDir + L"\\nvngx_truehdr.dll");

    g_wpId.clear();
    g_wpTitle.clear();
    if (!g_weDir.empty()) {
        std::string j = ReadAll(g_weDir + L"\\config.json");
        std::string val = ResolveActiveWallpaperFile(j);
        if (!val.empty()) {
            size_t w = val.find("431960/");
            if (w == std::string::npos) w = val.find("431960\\");
            if (w != std::string::npos) {
                size_t a = w + 7, b = a;
                while (b < val.size() && isdigit((unsigned char)val[b])) b++;
                if (b > a) g_wpId = val.substr(a, b - a);
            }
            std::wstring fileW = Utf8ToWide(val);
            for (auto& ch : fileW) if (ch == L'/') ch = L'\\';
            size_t sl = fileW.find_last_of(L'\\');
            if (sl != std::wstring::npos) {
                std::wstring projJson = fileW.substr(0, sl) + L"\\project.json";
                std::string pj = ReadAll(projJson);
                std::string title = JsonStr(pj, "title");
                if (!title.empty()) g_wpTitle = Utf8ToWide(title);
            }
        }
    }
    int known = LookupWallpaper(g_wpId);
    g_wpHdrOn = (known != 0);

    if (reloadProfileIfChanged && prevId != g_wpId) {
        LoadConfigForCurrentWallpaper();
    }
}

static void ShowToast(HWND hwnd, const std::wstring& msg) {
    g_toastText = msg;
    g_toastExpire = GetTickCount() + 3500;
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void PickLutFile(HWND hwnd) {
    wchar_t buf[MAX_PATH] = {0};
    if (!g_cfg.lutPath.empty()) {
        std::wstring cur = Utf8ToWide(g_cfg.lutPath);
        wcsncpy_s(buf, cur.c_str(), MAX_PATH - 1);
    }
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"3D LUT 文件 (*.cube)\0*.cube\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrTitle = L"选择 3D LUT (.cube) 调色文件";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&ofn)) {
        g_cfg.lutPath = WideToUtf8(buf);
        g_cfg.postEnabled = true;
        SaveCurrentSettings();
        ShowToast(hwnd, L"✓ 已加载 3D LUT 并应用");
    }
}

static void RunRepair(HWND hwnd) {
    wchar_t self[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring dir = self;
    size_t sl = dir.find_last_of(L'\\');
    if (sl != std::wstring::npos) dir = dir.substr(0, sl);
    std::wstring script = dir + L"\\repair.ps1";
    if (!FileExistsW(script)) {
        ShowToast(hwnd, L"未找到 repair.ps1，请使用安装包修复");
        return;
    }
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    std::wstring params = L"-NoProfile -ExecutionPolicy Bypass -File \"" + script + L"\"";
    sei.lpVerb = L"runas";
    sei.lpFile = L"powershell.exe";
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOW;
    if (!ShellExecuteExW(&sei)) {
        ShowToast(hwnd, L"已取消管理员权限修复");
        return;
    }
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 60000);
        CloseHandle(sei.hProcess);
    }
    RefreshWallpaperAndInstall(false);
    ShowToast(hwnd, g_installOk ? L"✓ 修复完成，组件正常" : L"修复已执行，请检查 WE 路径");
}

// ---------------- UI Layout & Hit Testing ----------------
enum ControlId {
    CTL_NONE = 0,
    CTL_TAB_HDR,
    CTL_TAB_POST,

    // Tab 0: HDR Basic
    CTL_TOGGLE_HDR,
    CTL_PRESET_0,
    CTL_PRESET_1,
    CTL_PRESET_2,
    CTL_SLIDER_CONTRAST,
    CTL_SLIDER_SAT,
    CTL_AUTO_MG,
    CTL_SLIDER_MG,
    CTL_AUTO_PEAK,
    CTL_SLIDER_PEAK,
    CTL_BTN_REFRESH_WP,
    CTL_TOGGLE_WP_HDR,
    CTL_BTN_SAVE_PROFILE,
    CTL_BTN_CLEAR_PROFILE,

    // Tab 1: Post-Processing
    CTL_TOGGLE_POST,
    CTL_BTN_RESET_POST,
    CTL_SLIDER_ROLLOFF,
    CTL_SLIDER_SHADOW,
    CTL_SLIDER_VIBRANCE,
    CTL_TOGGLE_SKIN,
    CTL_BTN_PICK_LUT,
    CTL_BTN_CLEAR_LUT,
    CTL_SLIDER_LUT_STR,

    // Footer
    CTL_BTN_REPAIR,
    CTL_BTN_SAVE,
    CTL_BTN_CLOSE
};

struct RectL {
    float x, y, w, h;
    bool Contains(float px, float py) const {
        return px >= x && px <= x + w && py >= y && py <= y + h;
    }
    RectF Scaled() const { return RectF(S(x), S(y), S(w), S(h)); }
};

struct Layout {
    // Top Tab Bar
    RectL tabBar         = {20, 72, 440, 34};
    RectL tabHdr         = {23, 75, 216, 28};
    RectL tabPost        = {241, 75, 216, 28};

    // Tab 0: HDR Basic
    RectL cardEnhance    = {20, 118, 440, 228};
    RectL cardLum        = {20, 358, 440, 148};
    RectL cardWp         = {20, 518, 440, 126};

    RectL toggleHdr      = {400, 166, 44, 24};
    RectL presetSeg      = {210, 212, 234, 30};
    RectL preset0        = {212, 214, 76, 26};
    RectL preset1        = {289, 214, 76, 26};
    RectL preset2        = {366, 214, 76, 26};
    RectL sliderContrast = {36, 270, 408, 22};
    RectL sliderSat      = {36, 314, 408, 22};

    RectL autoMg         = {310, 396, 52, 22};
    RectL sliderMg       = {36, 422, 408, 22};
    RectL autoPeak       = {310, 450, 52, 22};
    RectL sliderPeak     = {36, 476, 408, 22};

    RectL btnRefreshWp   = {394, 530, 50, 22};
    RectL toggleWpHdr    = {400, 566, 44, 24};
    RectL btnSaveProf    = {36, 606, 154, 26};
    RectL btnClearProf   = {198, 606, 110, 26};

    // Tab 1: Post-Processing
    RectL cardPostMaster = {20, 118, 440, 96};
    RectL cardPostGrade  = {20, 226, 440, 246};
    RectL cardPostLut    = {20, 484, 440, 160};

    RectL btnResetPost   = {372, 130, 72, 22};
    RectL togglePost     = {400, 170, 44, 24};

    RectL sliderRolloff  = {36, 294, 408, 22};
    RectL sliderShadow   = {36, 362, 408, 22};
    RectL toggleSkin     = {298, 404, 78, 22};
    RectL sliderVibrance = {36, 432, 408, 22};

    RectL lutBox         = {36, 526, 408, 36};
    RectL btnPickLut     = {298, 531, 82, 26};
    RectL btnClearLut    = {386, 531, 52, 26};
    RectL sliderLutStr   = {36, 604, 408, 22};

    // Shared Footer
    RectL btnRepair      = {20, 658, 86, 34};
    RectL btnSave        = {286, 658, 102, 34};
    RectL btnClose       = {396, 658, 64, 34};
};

static Layout g_L;
static ControlId g_hover = CTL_NONE;
static ControlId g_drag = CTL_NONE;
static bool g_trackingMouse = false;
static DWORD g_lastDragSave = 0;

static ControlId HitTest(float lx, float ly) {
    if (g_L.tabHdr.Contains(lx, ly)) return CTL_TAB_HDR;
    if (g_L.tabPost.Contains(lx, ly)) return CTL_TAB_POST;

    if (g_activeTab == 0) {
        if (g_L.toggleHdr.Contains(lx, ly)) return CTL_TOGGLE_HDR;
        if (g_L.preset0.Contains(lx, ly)) return CTL_PRESET_0;
        if (g_L.preset1.Contains(lx, ly)) return CTL_PRESET_1;
        if (g_L.preset2.Contains(lx, ly)) return CTL_PRESET_2;
        if (g_L.sliderContrast.Contains(lx, ly)) return CTL_SLIDER_CONTRAST;
        if (g_L.sliderSat.Contains(lx, ly)) return CTL_SLIDER_SAT;
        if (g_L.autoMg.Contains(lx, ly)) return CTL_AUTO_MG;
        if (!g_cfg.middleGrayAuto && g_L.sliderMg.Contains(lx, ly)) return CTL_SLIDER_MG;
        if (g_L.autoPeak.Contains(lx, ly)) return CTL_AUTO_PEAK;
        if (!g_cfg.peakAuto && g_L.sliderPeak.Contains(lx, ly)) return CTL_SLIDER_PEAK;
        if (g_L.btnRefreshWp.Contains(lx, ly)) return CTL_BTN_REFRESH_WP;
        if (!g_wpId.empty() && g_L.toggleWpHdr.Contains(lx, ly)) return CTL_TOGGLE_WP_HDR;
        if (!g_wpId.empty() && g_L.btnSaveProf.Contains(lx, ly)) return CTL_BTN_SAVE_PROFILE;
        if (g_wpHasProfile && g_L.btnClearProf.Contains(lx, ly)) return CTL_BTN_CLEAR_PROFILE;
    } else {
        if (g_L.btnResetPost.Contains(lx, ly)) return CTL_BTN_RESET_POST;
        if (g_L.togglePost.Contains(lx, ly)) return CTL_TOGGLE_POST;
        if (g_L.sliderRolloff.Contains(lx, ly)) return CTL_SLIDER_ROLLOFF;
        if (g_L.sliderShadow.Contains(lx, ly)) return CTL_SLIDER_SHADOW;
        if (g_L.toggleSkin.Contains(lx, ly)) return CTL_TOGGLE_SKIN;
        if (g_L.sliderVibrance.Contains(lx, ly)) return CTL_SLIDER_VIBRANCE;
        if (g_L.btnPickLut.Contains(lx, ly)) return CTL_BTN_PICK_LUT;
        if (!g_cfg.lutPath.empty() && g_L.btnClearLut.Contains(lx, ly)) return CTL_BTN_CLEAR_LUT;
        if (!g_cfg.lutPath.empty() && g_L.sliderLutStr.Contains(lx, ly)) return CTL_SLIDER_LUT_STR;
    }

    if (g_L.btnRepair.Contains(lx, ly)) return CTL_BTN_REPAIR;
    if (g_L.btnSave.Contains(lx, ly)) return CTL_BTN_SAVE;
    if (g_L.btnClose.Contains(lx, ly)) return CTL_BTN_CLOSE;
    return CTL_NONE;
}

static void UpdateSliderFromX(ControlId ctl, float lx, bool liveSave) {
    auto frac = [&](const RectL& r) {
        float pad = 8.0f;
        float t = (lx - (r.x + pad)) / (r.w - pad * 2.0f);
        return (std::max)(0.0f, (std::min)(1.0f, t));
    };
    if (ctl == CTL_SLIDER_CONTRAST) {
        int v = (int)std::round(frac(g_L.sliderContrast) * 200.0f);
        g_cfg.contrast = v / 200.0;
        g_cfg.preset = DetectPreset(g_cfg.contrast, g_cfg.saturation);
    } else if (ctl == CTL_SLIDER_SAT) {
        int v = (int)std::round(frac(g_L.sliderSat) * 200.0f);
        g_cfg.saturation = v / 200.0;
        g_cfg.preset = DetectPreset(g_cfg.contrast, g_cfg.saturation);
    } else if (ctl == CTL_SLIDER_MG) {
        g_cfg.middleGrayNits = ClampI((int)std::round(10.0f + frac(g_L.sliderMg) * 90.0f), 10, 100);
    } else if (ctl == CTL_SLIDER_PEAK) {
        int raw = (int)std::round(400.0f + frac(g_L.sliderPeak) * 1600.0f);
        raw = ((raw + 5) / 10) * 10;
        g_cfg.peakNits = ClampI(raw, 400, 2000);
    } else if (ctl == CTL_SLIDER_ROLLOFF) {
        g_cfg.highlightRolloff = ClampI((int)std::round(frac(g_L.sliderRolloff) * 100.0f), 0, 100);
        if (g_cfg.highlightRolloff > 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_SHADOW) {
        int v = ClampI((int)std::round(-50.0f + frac(g_L.sliderShadow) * 100.0f), -50, 50);
        if (std::abs(v) <= 2) v = 0; // Gentle snap to 0
        g_cfg.shadowLift = v;
        if (v != 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_VIBRANCE) {
        int v = ClampI((int)std::round(-100.0f + frac(g_L.sliderVibrance) * 200.0f), -100, 100);
        if (std::abs(v) <= 3) v = 0; // Gentle snap to 0
        g_cfg.vibrance = v;
        if (v != 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_LUT_STR) {
        g_cfg.lutStrength = ClampI((int)std::round(frac(g_L.sliderLutStr) * 100.0f), 0, 100);
    }

    DWORD now = GetTickCount();
    if (liveSave && (now - g_lastDragSave > 200)) {
        g_lastDragSave = now;
        SaveCurrentSettings();
    }
}

// ---------------- GDI+ Drawing primitives ----------------
static void AddRoundedRect(GraphicsPath& path, const RectF& r, float radius) {
    float d = radius * 2.0f;
    if (d > r.Width) d = r.Width;
    if (d > r.Height) d = r.Height;
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

static void FillRoundRect(Graphics& g, const RectF& r, float radius, const Color& fill) {
    GraphicsPath path;
    AddRoundedRect(path, r, radius);
    SolidBrush br(fill);
    g.FillPath(&br, &path);
}

static void StrokeRoundRect(Graphics& g, const RectF& r, float radius, const Color& stroke, float width = 1.0f) {
    GraphicsPath path;
    AddRoundedRect(path, r, radius);
    Pen pen(stroke, width);
    g.DrawPath(&pen, &path);
}

static void DrawTextLeft(Graphics& g, const std::wstring& txt, const Font& font, const Color& col,
                         float lx, float ly, float lw, float lh, bool ellipsis = false) {
    SolidBrush br(col);
    StringFormat sf;
    sf.SetAlignment(StringAlignmentNear);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    if (ellipsis) sf.SetTrimming(StringTrimmingEllipsisCharacter);
    RectF r(S(lx), S(ly), S(lw), S(lh));
    g.DrawString(txt.c_str(), -1, &font, r, &sf, &br);
}

static void DrawTextCenter(Graphics& g, const std::wstring& txt, const Font& font, const Color& col, const RectL& r) {
    SolidBrush br(col);
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    RectF rf = r.Scaled();
    g.DrawString(txt.c_str(), -1, &font, rf, &sf, &br);
}

static void DrawToggleSwitch(Graphics& g, const RectL& r, bool on, bool hovered, bool disabled = false) {
    RectF rf = r.Scaled();
    float rad = rf.Height * 0.5f;
    Color track = disabled ? Color(255, 36, 42, 54)
                : on ? (hovered ? Color(255, 134, 206, 12) : Color(255, 118, 185, 0))
                     : (hovered ? Color(255, 62, 72, 94) : Color(255, 48, 56, 74));
    FillRoundRect(g, rf, rad, track);
    if (!on) StrokeRoundRect(g, rf, rad, Color(255, 72, 82, 106), S(1.0f));

    float knobD = rf.Height - S(6.0f);
    float knobX = on ? (rf.X + rf.Width - knobD - S(3.0f)) : (rf.X + S(3.0f));
    float knobY = rf.Y + S(3.0f);
    SolidBrush knobBr(disabled ? Color(255, 110, 120, 138) : Color(255, 248, 250, 252));
    g.FillEllipse(&knobBr, knobX, knobY, knobD, knobD);
}

static void DrawToggleChip(Graphics& g, const RectL& r, const std::wstring& label, const Font& font, bool active, bool hovered) {
    RectF rf = r.Scaled();
    float rad = S(6.0f);
    Color bg = active ? (hovered ? Color(64, 118, 185, 0) : Color(46, 118, 185, 0))
                      : (hovered ? Color(255, 46, 54, 72) : Color(255, 34, 40, 54));
    Color bd = active ? Color(180, 132, 206, 16) : Color(255, 58, 68, 90);
    Color fg = active ? Color(255, 166, 232, 58) : Color(255, 152, 164, 186);
    FillRoundRect(g, rf, rad, bg);
    StrokeRoundRect(g, rf, rad, bd, S(1.0f));
    DrawTextCenter(g, label, font, fg, r);
}

static void DrawSlider(Graphics& g, const RectL& r, float frac, bool disabled, bool hovered, bool dragging, bool centerZero = false) {
    float pad = S(8.0f);
    float tx = S(r.x) + pad;
    float tw = S(r.w) - pad * 2.0f;
    float cy = S(r.y + r.h * 0.5f);
    float th = S(5.0f);

    RectF trackBg(tx, cy - th * 0.5f, tw, th);
    FillRoundRect(g, trackBg, th * 0.5f, disabled ? Color(255, 34, 40, 52) : Color(255, 44, 52, 68));

    Color accent = disabled ? Color(255, 76, 92, 64)
                 : (dragging || hovered) ? Color(255, 142, 214, 18) : Color(255, 118, 185, 0);

    if (centerZero) {
        // Subtle center tick mark
        float midX = tx + tw * 0.5f;
        Pen tickPen(Color(255, 86, 96, 118), S(1.2f));
        g.DrawLine(&tickPen, midX, cy - S(5.5f), midX, cy + S(5.5f));
        float kx = tx + tw * frac;
        float x0 = (std::min)(midX, kx);
        float w0 = std::fabs(kx - midX);
        if (w0 > 1.0f) {
            RectF trackFg(x0, cy - th * 0.5f, w0, th);
            FillRoundRect(g, trackFg, th * 0.5f, accent);
        }
    } else {
        float fillW = (std::max)(th, tw * frac);
        RectF trackFg(tx, cy - th * 0.5f, fillW, th);
        FillRoundRect(g, trackFg, th * 0.5f, accent);
    }

    float kx = tx + tw * frac;
    float kr = (dragging ? S(7.5f) : (hovered && !disabled ? S(7.0f) : S(6.2f)));
    if ((hovered || dragging) && !disabled) {
        SolidBrush glow(Color(55, 118, 185, 0));
        g.FillEllipse(&glow, kx - kr - S(4.0f), cy - kr - S(4.0f), (kr + S(4.0f)) * 2.0f, (kr + S(4.0f)) * 2.0f);
    }
    SolidBrush thumbBr(disabled ? Color(255, 118, 128, 146) : Color(255, 248, 250, 252));
    g.FillEllipse(&thumbBr, kx - kr, cy - kr, kr * 2.0f, kr * 2.0f);
    Pen thumbBorder(disabled ? Color(255, 62, 70, 86) : Color(255, 118, 185, 0), S(1.6f));
    g.DrawEllipse(&thumbBorder, kx - kr, cy - kr, kr * 2.0f, kr * 2.0f);
}

static void DrawButton(Graphics& g, const RectL& r, const std::wstring& txt, const Font& font,
                       bool primary, bool hovered, bool disabled = false) {
    RectF rf = r.Scaled();
    float rad = S(7.5f);
    if (disabled) {
        FillRoundRect(g, rf, rad, Color(255, 26, 30, 40));
        StrokeRoundRect(g, rf, rad, Color(255, 40, 46, 60), S(1.0f));
        DrawTextCenter(g, txt, font, Color(255, 96, 106, 126), r);
    } else if (primary) {
        Color bg = hovered ? Color(255, 134, 206, 12) : Color(255, 118, 185, 0);
        FillRoundRect(g, rf, rad, bg);
        DrawTextCenter(g, txt, font, Color(255, 14, 18, 10), r);
    } else {
        Color bg = hovered ? Color(255, 48, 56, 74) : Color(255, 34, 40, 54);
        Color bd = hovered ? Color(255, 74, 86, 114) : Color(255, 52, 62, 82);
        FillRoundRect(g, rf, rad, bg);
        StrokeRoundRect(g, rf, rad, bd, S(1.0f));
        DrawTextCenter(g, txt, font, Color(255, 224, 232, 245), r);
    }
}

static std::wstring BasenameW(const std::string& utf8Path) {
    std::wstring w = Utf8ToWide(utf8Path);
    size_t pos = w.find_last_of(L"\\/");
    return (pos != std::wstring::npos) ? w.substr(pos + 1) : w;
}

static void PaintWindow(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);

    RECT rc{};
    GetClientRect(hwnd, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) { EndPaint(hwnd, &ps); return; }

    HDC memDc = CreateCompatibleDC(hdc);
    HBITMAP memBmp = CreateCompatibleBitmap(hdc, cw, ch);
    HGDIOBJ oldBmp = SelectObject(memDc, memBmp);

    {
        Graphics g(memDc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

        SolidBrush bgBr(Color(255, 18, 20, 26));
        g.FillRectangle(&bgBr, 0, 0, cw, ch);

        FontFamily ff(L"Microsoft YaHei UI");
        Font fHeader(&ff, S(17.5f), FontStyleBold, UnitPixel);
        Font fSection(&ff, S(13.0f), FontStyleBold, UnitPixel);
        Font fLabel(&ff, S(12.5f), FontStyleRegular, UnitPixel);
        Font fLabelBold(&ff, S(12.5f), FontStyleBold, UnitPixel);
        Font fSub(&ff, S(11.0f), FontStyleRegular, UnitPixel);
        Font fBadge(&ff, S(10.5f), FontStyleBold, UnitPixel);
        Font fValue(&ff, S(11.5f), FontStyleBold, UnitPixel);

        // ---------------- Header ----------------
        DrawTextLeft(g, L"RTX HDR", fHeader, Color(255, 244, 247, 252), 22, 12, 108, 28);

        RectL badgeR = {112, 16, 66, 20};
        FillRoundRect(g, badgeR.Scaled(), S(10.0f), Color(42, 118, 185, 0));
        StrokeRoundRect(g, badgeR.Scaled(), S(10.0f), Color(120, 118, 185, 0), S(1.0f));
        DrawTextCenter(g, L"TrueHDR", fBadge, Color(255, 158, 226, 44), badgeR);

        RectL statusR = {346, 14, 114, 24};
        FillRoundRect(g, statusR.Scaled(), S(12.0f),
                      g_installOk ? Color(34, 64, 200, 110) : Color(40, 235, 160, 40));
        StrokeRoundRect(g, statusR.Scaled(), S(12.0f),
                        g_installOk ? Color(100, 64, 200, 110) : Color(120, 235, 160, 40), S(1.0f));
        SolidBrush dotBr(g_installOk ? Color(255, 76, 217, 120) : Color(255, 245, 178, 52));
        g.FillEllipse(&dotBr, S(358), S(22.5f), S(7), S(7));
        DrawTextLeft(g, g_installOk ? L"组件运行正常" : L"缺少代理组件", fSub,
                     g_installOk ? Color(255, 162, 236, 188) : Color(255, 250, 206, 120),
                     370, 14, 86, 24);

        wchar_t hwSub[128];
        swprintf_s(hwSub, L"SDR 白点 %.0f nits  ·  显示器峰值 %.0f nits", g_sdrWhite, g_maxLum);
        DrawTextLeft(g, hwSub, fSub, Color(255, 134, 146, 168), 22, 44, 438, 20);

        // ---------------- Segmented Tab Bar ----------------
        FillRoundRect(g, g_L.tabBar.Scaled(), S(9.0f), Color(255, 24, 28, 38));
        StrokeRoundRect(g, g_L.tabBar.Scaled(), S(9.0f), Color(255, 42, 48, 64), S(1.0f));

        // Tab 0
        if (g_activeTab == 0) {
            FillRoundRect(g, g_L.tabHdr.Scaled(), S(7.0f), Color(255, 42, 49, 66));
            StrokeRoundRect(g, g_L.tabHdr.Scaled(), S(7.0f), Color(255, 62, 72, 96), S(1.0f));
            DrawTextCenter(g, L"HDR 基础", fLabelBold, Color(255, 244, 247, 252), g_L.tabHdr);
        } else {
            if (g_hover == CTL_TAB_HDR) FillRoundRect(g, g_L.tabHdr.Scaled(), S(7.0f), Color(255, 32, 37, 50));
            DrawTextCenter(g, L"HDR 基础", fLabel, Color(255, 152, 164, 186), g_L.tabHdr);
        }

        // Tab 1
        if (g_activeTab == 1) {
            FillRoundRect(g, g_L.tabPost.Scaled(), S(7.0f), Color(255, 42, 49, 66));
            StrokeRoundRect(g, g_L.tabPost.Scaled(), S(7.0f), Color(255, 62, 72, 96), S(1.0f));
            DrawTextCenter(g, L"画面后处理", fLabelBold, Color(255, 244, 247, 252), g_L.tabPost);
        } else {
            if (g_hover == CTL_TAB_POST) FillRoundRect(g, g_L.tabPost.Scaled(), S(7.0f), Color(255, 32, 37, 50));
            DrawTextCenter(g, L"画面后处理", fLabel, Color(255, 152, 164, 186), g_L.tabPost);
        }
        if (g_cfg.postEnabled) {
            SolidBrush actDot(Color(255, 134, 212, 24));
            g.FillEllipse(&actDot, S(391), S(86.0f), S(6.5f), S(6.5f));
        }

        auto drawCard = [&](const RectL& r, const std::wstring& title) {
            FillRoundRect(g, r.Scaled(), S(12.0f), Color(255, 27, 31, 42));
            StrokeRoundRect(g, r.Scaled(), S(12.0f), Color(255, 42, 48, 64), S(1.0f));
            DrawTextLeft(g, title, fSection, Color(255, 232, 238, 248), r.x + 16, r.y + 12, 220, 22);
        };

        wchar_t valBuf[64];

        if (g_activeTab == 0) {
            // ---------------- TAB 0: HDR 基础 ----------------
            drawCard(g_L.cardEnhance, L"显示增强");

            DrawTextLeft(g, L"RTX HDR 实时增强", fLabelBold, Color(255, 242, 246, 252), 36, 156, 260, 22);
            DrawTextLeft(g, L"自动将动态壁纸扩展至真 HDR（500ms 内热生效）", fSub, Color(255, 132, 144, 166), 36, 177, 340, 18);
            DrawToggleSwitch(g, g_L.toggleHdr, g_cfg.hdrEnabled, g_hover == CTL_TOGGLE_HDR);

            Pen divPen(Color(255, 39, 45, 60), S(1.0f));
            g.DrawLine(&divPen, S(36), S(202), S(444), S(202));

            DrawTextLeft(g, L"画质风格", fLabel, Color(255, 206, 215, 232), 36, 214, 74, 26);
            if (g_cfg.preset < 0) {
                RectL custBadge = {104, 218, 48, 18};
                FillRoundRect(g, custBadge.Scaled(), S(9.0f), Color(255, 40, 48, 66));
                DrawTextCenter(g, L"自定义", fSub, Color(255, 166, 180, 204), custBadge);
            }

            FillRoundRect(g, g_L.presetSeg.Scaled(), S(8.0f), Color(255, 19, 22, 30));
            StrokeRoundRect(g, g_L.presetSeg.Scaled(), S(8.0f), Color(255, 42, 49, 66), S(1.0f));
            const wchar_t* presetNames[3] = {L"柔和", L"自然", L"鲜明"};
            RectL presetRects[3] = {g_L.preset0, g_L.preset1, g_L.preset2};
            ControlId presetIds[3] = {CTL_PRESET_0, CTL_PRESET_1, CTL_PRESET_2};
            for (int i = 0; i < 3; i++) {
                bool sel = (g_cfg.preset == i);
                bool hov = (g_hover == presetIds[i]);
                if (sel) {
                    FillRoundRect(g, presetRects[i].Scaled(), S(6.5f), Color(255, 118, 185, 0));
                    DrawTextCenter(g, presetNames[i], fValue, Color(255, 14, 18, 10), presetRects[i]);
                } else {
                    if (hov) FillRoundRect(g, presetRects[i].Scaled(), S(6.5f), Color(255, 36, 42, 58));
                    DrawTextCenter(g, presetNames[i], fLabel, Color(255, 178, 188, 208), presetRects[i]);
                }
            }

            int cVal = (int)std::round(g_cfg.contrast * 200.0);
            swprintf_s(valBuf, L"%d", cVal);
            DrawTextLeft(g, L"对比度", fLabel, Color(255, 196, 206, 224), 36, 249, 120, 20);
            RectL cPill = {396, 249, 48, 20};
            FillRoundRect(g, cPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
            DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), cPill);
            DrawSlider(g, g_L.sliderContrast, (float)g_cfg.contrast, false,
                       g_hover == CTL_SLIDER_CONTRAST, g_drag == CTL_SLIDER_CONTRAST);

            int sVal = (int)std::round(g_cfg.saturation * 200.0);
            swprintf_s(valBuf, L"%d", sVal);
            DrawTextLeft(g, L"饱和度", fLabel, Color(255, 196, 206, 224), 36, 293, 120, 20);
            RectL sPill = {396, 293, 48, 20};
            FillRoundRect(g, sPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
            DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), sPill);
            DrawSlider(g, g_L.sliderSat, (float)g_cfg.saturation, false,
                       g_hover == CTL_SLIDER_SAT, g_drag == CTL_SLIDER_SAT);

            // Card 2: 亮度与显示器
            drawCard(g_L.cardLum, L"亮度与显示器");

            DrawTextLeft(g, L"中间灰亮度", fLabel, Color(255, 196, 206, 224), 36, 397, 140, 20);
            DrawToggleChip(g, g_L.autoMg, L"自动", fSub, g_cfg.middleGrayAuto != 0, g_hover == CTL_AUTO_MG);
            swprintf_s(valBuf, L"%d nits", g_cfg.middleGrayNits);
            RectL mgPill = {370, 396, 74, 22};
            FillRoundRect(g, mgPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
            DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), mgPill);
            DrawSlider(g, g_L.sliderMg, (g_cfg.middleGrayNits - 10.0f) / 90.0f,
                       g_cfg.middleGrayAuto != 0, g_hover == CTL_SLIDER_MG, g_drag == CTL_SLIDER_MG);

            DrawTextLeft(g, L"峰值亮度", fLabel, Color(255, 196, 206, 224), 36, 451, 140, 20);
            DrawToggleChip(g, g_L.autoPeak, L"自动", fSub, g_cfg.peakAuto != 0, g_hover == CTL_AUTO_PEAK);
            swprintf_s(valBuf, L"%d nits", g_cfg.peakNits);
            RectL pkPill = {370, 450, 74, 22};
            FillRoundRect(g, pkPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
            DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), pkPill);
            DrawSlider(g, g_L.sliderPeak, (g_cfg.peakNits - 400.0f) / 1600.0f,
                       g_cfg.peakAuto != 0, g_hover == CTL_SLIDER_PEAK, g_drag == CTL_SLIDER_PEAK);

            // Card 3: 当前壁纸 + 独立配置
            drawCard(g_L.cardWp, L"当前壁纸");

            if (g_wpHasProfile) {
                RectL profBadge = {104, 531, 62, 20};
                FillRoundRect(g, profBadge.Scaled(), S(10.0f), Color(46, 118, 185, 0));
                StrokeRoundRect(g, profBadge.Scaled(), S(10.0f), Color(130, 118, 185, 0), S(1.0f));
                DrawTextCenter(g, L"独立配置", fBadge, Color(255, 166, 232, 58), profBadge);
            }

            DrawButton(g, g_L.btnRefreshWp, L"刷新", fSub, false, g_hover == CTL_BTN_REFRESH_WP);

            if (g_wpId.empty()) {
                DrawTextLeft(g, L"未检测到正在运行的 Wallpaper Engine 壁纸", fLabel, Color(255, 140, 150, 170), 36, 566, 340, 24);
                DrawToggleSwitch(g, g_L.toggleWpHdr, false, false, true);
            } else {
                std::wstring title = g_wpTitle.empty() ? (L"壁纸 #" + Utf8ToWide(g_wpId)) : g_wpTitle;
                DrawTextLeft(g, title, fLabelBold, Color(255, 242, 246, 252), 36, 558, 346, 22, true);
                std::wstring wpSub = L"ID: " + Utf8ToWide(g_wpId) + (g_wpHdrOn ? L"  ·  已启用 HDR" : L"  ·  已切换至原生 SDR");
                DrawTextLeft(g, wpSub, fSub,
                             g_wpHdrOn ? Color(255, 152, 218, 62) : Color(255, 146, 158, 178),
                             36, 580, 346, 18, true);
                DrawToggleSwitch(g, g_L.toggleWpHdr, g_wpHdrOn, g_hover == CTL_TOGGLE_WP_HDR);
            }

            DrawButton(g, g_L.btnSaveProf,
                       g_wpHasProfile ? L"更新此壁纸独立配置" : L"存为当前壁纸独立配置",
                       fSub, false, g_hover == CTL_BTN_SAVE_PROFILE, g_wpId.empty());
            DrawButton(g, g_L.btnClearProf, L"恢复全局默认",
                       fSub, false, g_hover == CTL_BTN_CLEAR_PROFILE, !g_wpHasProfile);
        } else {
            // ---------------- TAB 1: 画面后处理 ----------------
            drawCard(g_L.cardPostMaster, L"后处理管线");
            DrawButton(g, g_L.btnResetPost, L"重置默认", fSub, false, g_hover == CTL_BTN_RESET_POST);

            DrawTextLeft(g, L"启用后处理着色器", fLabelBold, Color(255, 242, 246, 252), 36, 162, 260, 22);
            DrawTextLeft(g, L"在 TrueHDR 输出后实时叠加调色（关闭时零额外开销）", fSub, Color(255, 132, 144, 166), 36, 183, 352, 18);
            DrawToggleSwitch(g, g_L.togglePost, g_cfg.postEnabled, g_hover == CTL_TOGGLE_POST);

            // Card 2: 光影与色彩微调
            drawCard(g_L.cardPostGrade, L"光影与色彩微调");
            DrawTextLeft(g, g_wpHasProfile ? L"当前作用于：壁纸独立配置" : L"当前作用于：全局默认",
                         fSub, Color(255, 134, 146, 168), 278, 238, 166, 22);

            bool dimPost = !g_cfg.postEnabled;

            // Highlight Roll-off
            DrawTextLeft(g, L"高光柔和压缩", fLabel, Color(255, 210, 218, 234), 36, 268, 96, 20);
            DrawTextLeft(g, L"压低刺眼纯白背景，保留高光层次", fSub, Color(255, 126, 138, 160), 126, 268, 252, 20);
            swprintf_s(valBuf, L"%d%%", g_cfg.highlightRolloff);
            RectL roPill = {386, 267, 58, 22};
            FillRoundRect(g, roPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
            DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), roPill);
            DrawSlider(g, g_L.sliderRolloff, g_cfg.highlightRolloff / 100.0f, dimPost,
                       g_hover == CTL_SLIDER_ROLLOFF, g_drag == CTL_SLIDER_ROLLOFF);

            // Shadow Lift / Black Level
            DrawTextLeft(g, L"阴影提亮 / 黑位", fLabel, Color(255, 210, 218, 234), 36, 336, 108, 20);
            DrawTextLeft(g, L"右移提亮暗部，左移加深黑位", fSub, Color(255, 126, 138, 160), 140, 336, 238, 20);
            if (g_cfg.shadowLift > 0) swprintf_s(valBuf, L"+%d", g_cfg.shadowLift);
            else swprintf_s(valBuf, L"%d", g_cfg.shadowLift);
            RectL shPill = {386, 335, 58, 22};
            FillRoundRect(g, shPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
            DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), shPill);
            DrawSlider(g, g_L.sliderShadow, (g_cfg.shadowLift + 50.0f) / 100.0f, dimPost,
                       g_hover == CTL_SLIDER_SHADOW, g_drag == CTL_SLIDER_SHADOW, true);

            // Vibrance + Skin Protection
            DrawTextLeft(g, L"自然饱和度", fLabel, Color(255, 210, 218, 234), 36, 405, 84, 20);
            DrawToggleChip(g, g_L.toggleSkin, L"肤色保护", fSub, g_cfg.skinProtect, g_hover == CTL_TOGGLE_SKIN);
            if (g_cfg.vibrance > 0) swprintf_s(valBuf, L"+%d", g_cfg.vibrance);
            else swprintf_s(valBuf, L"%d", g_cfg.vibrance);
            RectL vbPill = {386, 404, 58, 22};
            FillRoundRect(g, vbPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
            DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), vbPill);
            DrawSlider(g, g_L.sliderVibrance, (g_cfg.vibrance + 100.0f) / 200.0f, dimPost,
                       g_hover == CTL_SLIDER_VIBRANCE, g_drag == CTL_SLIDER_VIBRANCE, true);

            // Card 3: 3D LUT (.cube)
            drawCard(g_L.cardPostLut, L"3D LUT 调色（.cube）");
            DrawTextLeft(g, L"HDR 高光安全映射", fSub, Color(255, 134, 146, 168), 336, 496, 110, 22);

            FillRoundRect(g, g_L.lutBox.Scaled(), S(8.0f), Color(255, 19, 22, 30));
            StrokeRoundRect(g, g_L.lutBox.Scaled(), S(8.0f), Color(255, 42, 49, 66), S(1.0f));
            bool hasLut = !g_cfg.lutPath.empty();
            std::wstring lutLabel = hasLut ? BasenameW(g_cfg.lutPath) : L"未加载 .cube 调色文件";
            DrawTextLeft(g, lutLabel, fLabel,
                         hasLut ? Color(255, 230, 238, 248) : Color(255, 120, 130, 152),
                         48, 526, 240, 36, true);
            DrawButton(g, g_L.btnPickLut, L"选择 .cube", fSub, false, g_hover == CTL_BTN_PICK_LUT);
            DrawButton(g, g_L.btnClearLut, L"清除", fSub, false, g_hover == CTL_BTN_CLEAR_LUT, !hasLut);

            DrawTextLeft(g, L"LUT 混合强度", fLabel, Color(255, 210, 218, 234), 36, 578, 120, 20);
            swprintf_s(valBuf, L"%d%%", g_cfg.lutStrength);
            RectL lsPill = {386, 577, 58, 22};
            FillRoundRect(g, lsPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
            DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), lsPill);
            DrawSlider(g, g_L.sliderLutStr, g_cfg.lutStrength / 100.0f, dimPost || !hasLut,
                       g_hover == CTL_SLIDER_LUT_STR, g_drag == CTL_SLIDER_LUT_STR);
        }

        // ---------------- Footer ----------------
        DrawButton(g, g_L.btnRepair, L"修复安装", fLabel, false, g_hover == CTL_BTN_REPAIR);

        if (!g_toastText.empty() && GetTickCount() < g_toastExpire) {
            DrawTextLeft(g, g_toastText, fSub, Color(255, 158, 226, 56), 116, 664, 166, 22, true);
        }

        DrawButton(g, g_L.btnSave, L"保存并应用", fLabelBold, true, g_hover == CTL_BTN_SAVE);
        DrawButton(g, g_L.btnClose, L"关闭", fLabel, false, g_hover == CTL_BTN_CLOSE);
    }

    BitBlt(hdc, 0, 0, cw, ch, memDc, 0, 0, SRCCOPY);
    SelectObject(memDc, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDc);
    EndPaint(hwnd, &ps);
}

static HICON g_appIcon = nullptr;

static HICON CreateAppIcon() {
    Bitmap bmp(32, 32, PixelFormat32bppARGB);
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.Clear(Color(0, 0, 0, 0));
    FillRoundRect(g, RectF(1, 1, 30, 30), 7.5f, Color(255, 118, 185, 0));
    FontFamily ff(L"Segoe UI");
    Font f(&ff, 11.5f, FontStyleBold, UnitPixel);
    SolidBrush tb(Color(255, 14, 18, 10));
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    g.DrawString(L"HDR", -1, &f, RectF(0, 1, 32, 30), &sf, &tb);
    HICON hIcon = nullptr;
    bmp.GetHICON(&hIcon);
    return hIcon;
}

static void ApplyWindowStyle(HWND hwnd) {
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    COLORREF caption = RGB(18, 20, 26);
    DwmSetWindowAttribute(hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    COLORREF textCol = RGB(238, 242, 248);
    DwmSetWindowAttribute(hwnd, DWMWA_TEXT_COLOR, &textCol, sizeof(textCol));
    DWORD corner = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    if (!g_appIcon) g_appIcon = CreateAppIcon();
    if (g_appIcon) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_appIcon);
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_appIcon);
    }
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        ApplyWindowStyle(hwnd);
        SetTimer(hwnd, 1, 2500, nullptr);
        return 0;

    case WM_TIMER:
        if (wp == 1) {
            std::string prevId = g_wpId;
            bool prevOn = g_wpHdrOn;
            bool prevOk = g_installOk;
            bool prevProf = g_wpHasProfile;
            RefreshWallpaperAndInstall(true);
            bool toastExpired = (!g_toastText.empty() && GetTickCount() >= g_toastExpire);
            if (toastExpired) g_toastText.clear();
            if (prevId != g_wpId || prevOn != g_wpHdrOn || prevOk != g_installOk || prevProf != g_wpHasProfile || toastExpired) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;

    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        RECT* prc = (RECT*)lp;
        SetWindowPos(hwnd, nullptr, prc->left, prc->top, prc->right - prc->left, prc->bottom - prc->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_PAINT:
        PaintWindow(hwnd);
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, (g_hover != CTL_NONE || g_drag != CTL_NONE) ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;

    case WM_MOUSEMOVE: {
        if (!g_trackingMouse) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            g_trackingMouse = true;
        }
        float lx = U((short)LOWORD(lp));
        float ly = U((short)HIWORD(lp));
        if (g_drag != CTL_NONE) {
            UpdateSliderFromX(g_drag, lx, true);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        ControlId h = HitTest(lx, ly);
        if (h != g_hover) {
            g_hover = h;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        g_trackingMouse = false;
        if (g_hover != CTL_NONE) {
            g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        float lx = U((short)LOWORD(lp));
        float ly = U((short)HIWORD(lp));
        ControlId hit = HitTest(lx, ly);
        switch (hit) {
        case CTL_TAB_HDR:
            if (g_activeTab != 0) { g_activeTab = 0; g_hover = CTL_NONE; InvalidateRect(hwnd, nullptr, FALSE); }
            break;
        case CTL_TAB_POST:
            if (g_activeTab != 1) { g_activeTab = 1; g_hover = CTL_NONE; InvalidateRect(hwnd, nullptr, FALSE); }
            break;

        // Tab 0
        case CTL_TOGGLE_HDR:
            g_cfg.hdrEnabled = !g_cfg.hdrEnabled;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.hdrEnabled ? L"✓ 已开启 RTX HDR" : L"已暂停 HDR（切回 SDR）");
            break;
        case CTL_PRESET_0:
            ApplyPreset(g_cfg, 0); SaveCurrentSettings(); ShowToast(hwnd, L"✓ 已切换：柔和风格");
            break;
        case CTL_PRESET_1:
            ApplyPreset(g_cfg, 1); SaveCurrentSettings(); ShowToast(hwnd, L"✓ 已切换：自然风格");
            break;
        case CTL_PRESET_2:
            ApplyPreset(g_cfg, 2); SaveCurrentSettings(); ShowToast(hwnd, L"✓ 已切换：鲜明风格");
            break;
        case CTL_SLIDER_CONTRAST:
        case CTL_SLIDER_SAT:
        case CTL_SLIDER_MG:
        case CTL_SLIDER_PEAK:
        case CTL_SLIDER_ROLLOFF:
        case CTL_SLIDER_SHADOW:
        case CTL_SLIDER_VIBRANCE:
        case CTL_SLIDER_LUT_STR:
            g_drag = hit;
            SetCapture(hwnd);
            UpdateSliderFromX(hit, lx, true);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_AUTO_MG:
            g_cfg.middleGrayAuto = g_cfg.middleGrayAuto ? 0 : 1;
            if (g_cfg.middleGrayAuto) g_cfg.middleGrayNits = MiddleGrayFromWhite(g_sdrWhite);
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.middleGrayAuto ? L"✓ 中间灰已匹配 SDR 白点" : L"已切换手动中间灰");
            break;
        case CTL_AUTO_PEAK:
            g_cfg.peakAuto = g_cfg.peakAuto ? 0 : 1;
            if (g_cfg.peakAuto) g_cfg.peakNits = ClampI((int)(g_maxLum + 0.5), 400, 2000);
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.peakAuto ? L"✓ 峰值已匹配显示器" : L"已切换手动峰值");
            break;
        case CTL_BTN_REFRESH_WP:
            QueryDisplay();
            RefreshWallpaperAndInstall(true);
            ShowToast(hwnd, L"✓ 已刷新壁纸与显示器信息");
            break;
        case CTL_TOGGLE_WP_HDR:
            if (!g_wpId.empty()) {
                g_wpHdrOn = !g_wpHdrOn;
                SetWallpaperHdr(g_wpId, g_wpHdrOn ? 1 : 0);
                ShowToast(hwnd, g_wpHdrOn ? L"✓ 已为此壁纸启用 HDR" : L"已为此壁纸切换至 SDR");
            }
            break;
        case CTL_BTN_SAVE_PROFILE:
            if (!g_wpId.empty()) {
                SaveAsWallpaperProfile();
                ShowToast(hwnd, L"✓ 已保存此壁纸独立配置");
            }
            break;
        case CTL_BTN_CLEAR_PROFILE:
            if (g_wpHasProfile) {
                ClearWallpaperProfile();
                ShowToast(hwnd, L"✓ 已恢复使用全局默认配置");
            }
            break;

        // Tab 1: Post-Processing
        case CTL_TOGGLE_POST:
            g_cfg.postEnabled = !g_cfg.postEnabled;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.postEnabled ? L"✓ 已启用画面后处理" : L"已关闭后处理（直通 TrueHDR）");
            break;
        case CTL_BTN_RESET_POST:
            g_cfg.highlightRolloff = 0;
            g_cfg.shadowLift = 0;
            g_cfg.vibrance = 0;
            g_cfg.skinProtect = true;
            g_cfg.lutPath.clear();
            g_cfg.lutStrength = 100;
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已重置后处理参数");
            break;
        case CTL_TOGGLE_SKIN:
            g_cfg.skinProtect = !g_cfg.skinProtect;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.skinProtect ? L"✓ 已开启肤色保护" : L"已关闭肤色保护");
            break;
        case CTL_BTN_PICK_LUT:
            PickLutFile(hwnd);
            break;
        case CTL_BTN_CLEAR_LUT:
            g_cfg.lutPath.clear();
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已清除 3D LUT");
            break;

        // Footer
        case CTL_BTN_REPAIR:
            RunRepair(hwnd);
            break;
        case CTL_BTN_SAVE:
            SaveCurrentSettings();
            ShowToast(hwnd, g_wpHasProfile ? L"✓ 已保存（当前壁纸独立配置）" : L"✓ 已保存并即时生效");
            break;
        case CTL_BTN_CLOSE:
            DestroyWindow(hwnd);
            break;
        default:
            break;
        }
        return 0;
    }

    case WM_LBUTTONUP:
        if (g_drag != CTL_NONE) {
            ReleaseCapture();
            SaveCurrentSettings();
            g_drag = CTL_NONE;
            ShowToast(hwnd, g_wpHasProfile ? L"✓ 独立配置已实时应用" : L"✓ 参数已实时应用");
        }
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    typedef BOOL(WINAPI* PFN_SetDpiCtx)(DPI_AWARENESS_CONTEXT);
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        if (auto fn = (PFN_SetDpiCtx)GetProcAddress(u32, "SetProcessDpiAwarenessContext")) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        } else {
            SetProcessDPIAware();
        }
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    GdiplusStartupInput gsi;
    ULONG_PTR gdipToken = 0;
    GdiplusStartup(&gdipToken, &gsi, nullptr);

    QueryDisplay();
    RefreshWallpaperAndInstall(false);
    LoadConfigForCurrentWallpaper();

    HDC sdc = GetDC(nullptr);
    if (sdc) { g_dpi = (UINT)GetDeviceCaps(sdc, LOGPIXELSX); ReleaseDC(nullptr, sdc); }
    if (g_dpi < 96) g_dpi = 96;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"RtxHdrModernPanel";
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT wr = {0, 0, SI(LOGICAL_W), SI(LOGICAL_H)};
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    int winW = wr.right - wr.left;
    int winH = wr.bottom - wr.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - winW) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - winH) / 2;

    HWND win = CreateWindowExW(0, L"RtxHdrModernPanel", L"RTX HDR · 壁纸增强",
                               style, x, y, winW, winH, nullptr, nullptr, inst, nullptr);
    ShowWindow(win, SW_SHOW);
    UpdateWindow(win);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(gdipToken);
    CoUninitialize();
    return 0;
}
