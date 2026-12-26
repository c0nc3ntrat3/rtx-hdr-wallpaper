// RTX HDR for Wallpaper Engine — Modern Windows 11 Fluent Dark Control Panel
// Pure Win32 + GDI+ + DWM, Per-Monitor DPI v2 aware, zero external dependencies.

#define _CRT_SECURE_NO_WARNINGS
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
#include <cstdarg>
#include <cmath>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cwchar>
#include <cctype>
#include <cerrno>
#include <cstring>
#include <utility>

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
static const int kMaxRegions = 8;
static const int kMaxPolyPts = 12;
static const double kMinRegionSize = 0.02;
static const double kDefaultFeather = 3.0;
static const int kMaskW = 512;
static const int kMaskH = 288;
static const int kMaskCh = 2;
static const int kMaskHeaderBytes = 16;
static const size_t kMaskPixels = (size_t)kMaskW * (size_t)kMaskH * (size_t)kMaskCh;
static const size_t kMaskFileBytes = (size_t)kMaskHeaderBytes + kMaskPixels;

struct PtNorm {
    double x, y;
    PtNorm(double x_ = 0.0, double y_ = 0.0) : x(x_), y(y_) {}
};

// One independently composited HDR layer. Array order = bottom -> top.
struct HdrRegion {
    int mode = 0;      // 0 = HDR enhance, 1 = SDR exclude, 2 = eye-care dim
    int shape = 0;     // 0 = rounded/rotated rect, 1 = rotated ellipse, 2 = linear gradient, 3 = polygon
    double x = 0.0, y = 0.0, w = 0.5, h = 1.0;
    double angle = 0.0;                 // [-180,180] degrees, clockwise on screen
    double radius = 0.0;                // [0,100] % of the short half-side (100% = capsule)
    double feather = kDefaultFeather;   // per-layer feather, [0,20] % of screen height
    double strength = 100.0;            // mode 0 [0,150], mode 1 [0,100], mode 2 [0,80]
    double lumaMin = 0.0;               // [0,95] %, 0 = off
    bool hueEnabled = false;
    double hueCenter = 180.0;           // [0,360] degrees
    double hueRange = 35.0;             // [5,90] degrees
    std::vector<PtNorm> pts;            // polygon vertices 3..12
    // v1.2.1 per-layer local colour grade, all [-50, +50], 0 = neutral
    int temp = 0;                       // local colour temperature
    int contrast = 0;                   // local contrast
    int saturation = 0;                 // local saturation
};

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

    // Region HDR v2 (shared schema with dxgi_proxy.cpp and wallpaper-profiles.json)
    bool regionEnabled = false;
    bool regionBaseHdr = false;       // false = native SDR base, true = full-screen HDR base
    bool regionShowBorder = false;    // mode-coloured outline preview on the wallpaper
    bool regionBrushEnabled = false;  // free-hand brush mask layer
    int regionBrushStrength = 100;    // 0..150 %
    int regionBrushLumaMin = 0;       // 0..95 %, 0 = off
    int regionBrushExcludeStrength = 100; // 0..100 %, exclude brush blend strength
    std::string regionMaskFile;       // safe basename relative to ...\masks\ (global.rhm / wp_<id>.rhm)
    int regionMaskRev = 0;            // bumped after every atomic mask save (proxy hot reload key)
    int regionFeather = 3;            // legacy top-level feather: only inherited by old layers lacking "feather"
    std::vector<HdrRegion> regions = std::vector<HdrRegion>(1);

    // v1.2.1 professional grade / selective bloom
    int whiteBalanceTemp = 0;         // -50..+50 (negative = cool blue, positive = warm gold)
    int whiteBalanceTint = 0;         // -50..+50 (negative = green, positive = magenta)
    bool curveEnabled = false;        // 5-point HDR luminance curve enabled
    double curvePoints[5] = { 0.0, 0.25, 0.50, 0.75, 1.0 }; // black/shadow/mid/highlight/peak
    int bloomStrength = 0;            // 0..100 %, 0 = completely off
    int bloomThreshold = 150;         // 100..300 % of SDR white
    int bloomRadius = 50;             // 10..100 %
};

static Config g_cfg;
static std::string g_activeMonKey;   // "MonitorN" of the monitor currently being edited ("" if unmapped)
static bool g_multiMon = false;      // true when >= 2 active displays are attached
static int g_postSubTab = 0;         // Tab 1: 0 = 基础调色, 1 = 专业光影
static int g_inspSubTab = 0;         // Tab 2 layer inspector: 0 = 常规, 1 = 局部调色
static int g_curveDragPoint = -1;    // control point being dragged in the 5-point curve editor
static double g_sdrWhite = 200.0;
static double g_maxLum = 1000.0;
static std::string g_wpId;
static std::wstring g_wpTitle;
static std::wstring g_wpPreviewPath;
static bool g_wpHdrOn = true;
static bool g_wpHasProfile = false;
static bool g_installOk = false;
static std::wstring g_weDir;

static int g_activeTab = 0; // 0 = HDR 基础, 1 = 画面后处理, 2 = 区域 HDR
static std::wstring g_toastText;
static DWORD g_toastExpire = 0;

static UINT g_dpi = 96;
static const int LOGICAL_W = 500;
static const int LOGICAL_W_WIDE = 860;
static const int LOGICAL_H = 748;

// Smooth Ease-Out Cubic window resize animation (500 <-> 860)
static const UINT_PTR kTimerResizeAnim = 3;
static const DWORD kResizeAnimMs = 210;
static bool g_animActive = false;
static float g_animStartW = 500.0f;
static float g_animTargetW = 500.0f;
static float g_animCurW = 500.0f;
static DWORD g_animStartTick = 0;
static int g_animAnchorCenterX = 0;
static int g_animTop = 0;
static RECT g_animWork = {};

static int CurrentLogicalW() {
    if (g_animActive) return (int)std::lround(g_animCurW);
    return (g_activeTab == 2) ? LOGICAL_W_WIDE : LOGICAL_W;
}
static int LogicalH() { return LOGICAL_H + (g_multiMon ? 38 : 0); } // +38 for the multi-monitor strip

static float S(float v) { return v * (g_dpi / 96.0f); }
static int SI(float v) { return (int)std::round(S(v)); }
static float U(int px) { return px * (96.0f / g_dpi); }

// Region editor state (Tab 2)
enum RegionTool {
    TOOL_SELECT = 0,
    TOOL_RECT = 1,
    TOOL_ELLIPSE = 2,
    TOOL_GRADIENT = 3,
    TOOL_POLYGON = 4,
    TOOL_WAND = 5,
    TOOL_BRUSH_HDR = 6,
    TOOL_BRUSH_SDR = 7,
    TOOL_BRUSH_ERASE = 8
};

static int g_activeRegion = 0;       // 0..RegionCount()-1
static int g_regionTool = TOOL_SELECT;
static int g_inspTab = 0;            // kept in sync: 3 when brush tool active, 0 otherwise
static int g_brushMode = 0;          // 0 HDR 点亮 / 1 SDR 排除 / 2 橡皮擦
static int g_brushRadius = 24;       // mask pixels (4..120), session-only brush setting
static int g_brushFeather = 55;      // 0..100 % soft edge, session-only brush setting
static bool g_showCanvasBg = true;   // show real wallpaper preview / desktop capture inside canvas
static Bitmap* g_wpBgBmp = nullptr;  // cached 640x360 wallpaper backdrop for canvas
static std::wstring g_wpBgLoadedPath;
static bool g_wpBgIsDesktopCapture = false;
static float g_canvasMouseLx = 0.0f, g_canvasMouseLy = 0.0f;
static bool g_canvasMouseIn = false;

// v1.2.1 Stage B: Smart Eyedropper & Magic Wand state
static bool g_eyedropperActive = false;
static int g_wandTarget = 0;         // 0 = 点亮 HDR (R), 1 = 排除 SDR (G)
static int g_wandTolerance = 22;     // 5..60
static bool g_wandContiguous = true; // true = 仅相邻连通, false = 全图同色
static int g_wandFeather = 2;        // 0..4 px soft blur passes
static std::vector<std::vector<uint8_t>> g_canvasMaskUndo; // up to 16 undo snapshots for canvas wand/brush

static bool IsWandTool() { return g_regionTool == TOOL_WAND; }
static bool IsBrushTool() { return g_regionTool >= TOOL_BRUSH_HDR; }

// Free-hand brush mask (512x288 RG8, interleaved R/G, 294,912 bytes).
static std::vector<uint8_t> g_brushMask(kMaskPixels, 0);
static std::wstring g_brushLoadedFile;   // basename currently loaded (empty = none)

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
static std::wstring MaskDir() {
    std::wstring d = DataDir() + L"\\masks";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

static bool FileExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static std::string ReadAll(const std::wstring& p) {
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return "";
    _fseeki64(f, 0, SEEK_END);
    long long sz = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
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
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), &w[0], n);
    return w;
}

static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string u8((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &u8[0], n, nullptr, nullptr);
    return u8;
}

static std::string JsonEscape(const std::string& s) {
    static const char* hex = "0123456789abcdef";
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c == '\b') out += "\\b";
        else if (c == '\f') out += "\\f";
        else if (c < 0x20) {
            out += "\\u00";
            out.push_back(hex[(c >> 4) & 0xF]);
            out.push_back(hex[c & 0xF]);
        } else {
            out.push_back((char)c);
        }
    }
    return out;
}

// Lightweight helpers still used for Wallpaper Engine's own config.json (read-only, tolerant).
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

// ---------------- Small strict JSON reader for our own config files ----------------
// Handles arbitrarily long strings (LUT paths), all standard escapes and \uXXXX
// surrogate pairs, so a serialized config can always be read back losslessly.
struct JVal {
    enum Kind { K_NULL, K_BOOL, K_NUM, K_STR, K_ARR, K_OBJ };
    Kind kind = K_NULL;
    bool boolean = false;
    double number = 0.0;
    std::string str;
    std::vector<JVal> arr;
    std::vector<std::pair<std::string, JVal>> obj;

    const JVal* Get(const char* key) const {
        if (kind != K_OBJ) return nullptr;
        for (const auto& kv : obj) if (kv.first == key) return &kv.second;
        return nullptr;
    }
    bool GetBool(const char* key, bool* out) const {
        const JVal* v = Get(key);
        if (!v || v->kind != K_BOOL) return false;
        *out = v->boolean;
        return true;
    }
    bool GetNum(const char* key, double* out) const {
        const JVal* v = Get(key);
        if (!v || v->kind != K_NUM || !std::isfinite(v->number)) return false;
        *out = v->number;
        return true;
    }
    bool GetStr(const char* key, std::string* out) const {
        const JVal* v = Get(key);
        if (!v || v->kind != K_STR) return false;
        *out = v->str;
        return true;
    }
};

class JReader {
public:
    explicit JReader(const std::string& s) : s_(s) {}
    bool Parse(JVal& out) {
        Ws();
        if (!Value(out)) return false;
        Ws();
        return p_ == s_.size();
    }
private:
    const std::string& s_;
    size_t p_ = 0;
    int depth_ = 0;

    void Ws() {
        while (p_ < s_.size()) {
            char c = s_[p_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++p_;
            else break;
        }
    }
    static void AppendUtf8(std::string& out, unsigned int cp) {
        if (cp <= 0x7F) {
            out.push_back((char)cp);
        } else if (cp <= 0x7FF) {
            out.push_back((char)(0xC0 | (cp >> 6)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else if (cp <= 0xFFFF) {
            out.push_back((char)(0xE0 | (cp >> 12)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        } else {
            out.push_back((char)(0xF0 | (cp >> 18)));
            out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (cp & 0x3F)));
        }
    }
    bool Hex4(unsigned int& v) {
        if (p_ + 4 > s_.size()) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = s_[p_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= (unsigned int)(c - '0');
            else if (c >= 'a' && c <= 'f') v |= (unsigned int)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') v |= (unsigned int)(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool String(std::string& out) {
        if (p_ >= s_.size() || s_[p_] != '"') return false;
        ++p_;
        out.clear();
        while (p_ < s_.size()) {
            unsigned char c = (unsigned char)s_[p_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (p_ >= s_.size()) return false;
                char e = s_[p_++];
                switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    unsigned int cp = 0;
                    if (!Hex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        if (p_ + 2 <= s_.size() && s_[p_] == '\\' && s_[p_ + 1] == 'u') {
                            p_ += 2;
                            unsigned int lo = 0;
                            if (!Hex4(lo)) return false;
                            if (lo >= 0xDC00 && lo <= 0xDFFF)
                                cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                            else
                                cp = 0xFFFDu;
                        } else {
                            cp = 0xFFFDu;
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        cp = 0xFFFDu;
                    }
                    AppendUtf8(out, cp);
                    break;
                }
                default: return false;
                }
            } else if (c < 0x20) {
                return false;
            } else {
                out.push_back((char)c);
            }
        }
        return false;
    }
    bool Number(JVal& v) {
        const char* start = s_.c_str() + p_;
        char first = *start;
        if (!(first == '-' || (first >= '0' && first <= '9'))) return false;
        char* end = nullptr;
        errno = 0;
        double d = std::strtod(start, &end);
        if (end == start) return false;
        p_ += (size_t)(end - start);
        v.kind = JVal::K_NUM;
        v.number = d;
        return true;
    }
    bool Value(JVal& v) {
        Ws();
        if (p_ >= s_.size()) return false;
        char c = s_[p_];
        if (c == '{') {
            if (++depth_ > 64) return false;
            ++p_;
            v.kind = JVal::K_OBJ;
            v.obj.clear();
            Ws();
            if (p_ < s_.size() && s_[p_] == '}') { ++p_; --depth_; return true; }
            for (;;) {
                Ws();
                std::string key;
                if (!String(key)) return false;
                Ws();
                if (p_ >= s_.size() || s_[p_] != ':') return false;
                ++p_;
                JVal child;
                if (!Value(child)) return false;
                v.obj.emplace_back(std::move(key), std::move(child));
                Ws();
                if (p_ < s_.size() && s_[p_] == ',') { ++p_; continue; }
                if (p_ < s_.size() && s_[p_] == '}') { ++p_; --depth_; return true; }
                return false;
            }
        }
        if (c == '[') {
            if (++depth_ > 64) return false;
            ++p_;
            v.kind = JVal::K_ARR;
            v.arr.clear();
            Ws();
            if (p_ < s_.size() && s_[p_] == ']') { ++p_; --depth_; return true; }
            for (;;) {
                JVal child;
                if (!Value(child)) return false;
                v.arr.push_back(std::move(child));
                Ws();
                if (p_ < s_.size() && s_[p_] == ',') { ++p_; continue; }
                if (p_ < s_.size() && s_[p_] == ']') { ++p_; --depth_; return true; }
                return false;
            }
        }
        if (c == '"') {
            v.kind = JVal::K_STR;
            return String(v.str);
        }
        if (s_.compare(p_, 4, "true") == 0) { p_ += 4; v.kind = JVal::K_BOOL; v.boolean = true; return true; }
        if (s_.compare(p_, 5, "false") == 0) { p_ += 5; v.kind = JVal::K_BOOL; v.boolean = false; return true; }
        if (s_.compare(p_, 4, "null") == 0) { p_ += 4; v.kind = JVal::K_NULL; return true; }
        if (c == '-' || (c >= '0' && c <= '9')) return Number(v);
        return false;
    }
};

static bool ParseJson(const std::string& text, JVal& out) {
    JReader r(text);
    return r.Parse(out);
}

// ---------------- Region sanitising / JSON model ----------------
static int ClampI(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
static double ClampD(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }
static int RoundClampI(double v, int lo, int hi) {
    if (!std::isfinite(v)) return lo;
    if (v <= (double)lo) return lo;
    if (v >= (double)hi) return hi;
    return ClampI((int)std::llround(v), lo, hi);
}
static double Round6(double v) { return std::round(v * 1e6) / 1e6; }
static double Round2(double v) { return std::round(v * 100.0) / 100.0; }
static double MaxRegionStrength(int mode) { return mode == 0 ? 150.0 : (mode == 1 ? 100.0 : 80.0); }

// ---------------- v1.2.1 5-point HDR curve helpers ----------------
// Evenly spaced control points (black / shadow / midtone / highlight / peak);
// only the output y values are stored in config["curvePoints"].
static const double kCurvePreset[4][5] = {
    { 0.00, 0.25, 0.50, 0.75, 1.00 }, // 线性
    { 0.00, 0.20, 0.50, 0.81, 1.00 }, // 电影S
    { 0.06, 0.27, 0.50, 0.73, 0.95 }, // 柔和
    { 0.00, 0.16, 0.44, 0.80, 1.00 }, // 夜景爆发
};
static const wchar_t* const kCurvePresetName[4] = { L"线性", L"电影S", L"柔和", L"夜景爆发" };

static bool CurvePointsAreIdentity(const double pts[5]) {
    for (int i = 0; i < 5; ++i) {
        if (std::fabs(pts[i] - (double)i * 0.25) > 0.0005) return false;
    }
    return true;
}
static bool CurveIsNonDefault(const Config& c) { return c.curveEnabled && !CurvePointsAreIdentity(c.curvePoints); }
static void NormalizeCurvePoints(double pts[5]) {
    for (int i = 0; i < 5; ++i) {
        pts[i] = ClampD(std::isfinite(pts[i]) ? pts[i] : (double)i * 0.25, 0.0, 1.0);
    }
    for (int i = 1; i < 5; ++i) {
        if (pts[i] < pts[i - 1]) pts[i] = pts[i - 1]; // Fritsch-Carlson needs monotone data
    }
}
// Fritsch-Carlson monotone cubic Hermite evaluation at t in [0,1]. Mirrors the
// proxy's BakeCurveLut so the editor preview matches the GPU result.
static double EvalCurve(const double in[5], double t) {
    double y[5];
    for (int i = 0; i < 5; ++i) y[i] = in[i];
    NormalizeCurvePoints(y);
    t = ClampD(t, 0.0, 1.0);
    const double h = 0.25;
    double d[4];
    for (int i = 0; i < 4; ++i) d[i] = (y[i + 1] - y[i]) / h;
    double m[5];
    m[0] = d[0];
    m[4] = d[3];
    for (int i = 1; i < 4; ++i) m[i] = (d[i - 1] * d[i] <= 0.0) ? 0.0 : (d[i - 1] + d[i]) * 0.5;
    for (int i = 0; i < 4; ++i) {
        if (std::fabs(d[i]) < 1e-7) {
            m[i] = 0.0;
            m[i + 1] = 0.0;
            continue;
        }
        const double a = m[i] / d[i], b = m[i + 1] / d[i];
        const double s = a * a + b * b;
        if (s > 9.0) {
            const double tau = 3.0 / std::sqrt(s);
            m[i] = tau * a * d[i];
            m[i + 1] = tau * b * d[i];
        }
    }
    int seg = (int)(t / h);
    if (seg > 3) seg = 3;
    const double u = (t - seg * h) / h;
    const double u2 = u * u, u3 = u2 * u;
    const double v = (2 * u3 - 3 * u2 + 1) * y[seg] + (u3 - 2 * u2 + u) * h * m[seg] +
                     (-2 * u3 + 3 * u2) * y[seg + 1] + (u3 - u2) * h * m[seg + 1];
    return ClampD(v, 0.0, 1.0);
}
static bool ProLookNonDefault(const Config& c) {
    return c.whiteBalanceTemp != 0 || c.whiteBalanceTint != 0 || CurveIsNonDefault(c) || c.bloomStrength > 0;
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

static int MiddleGrayFromWhite(double whiteNits) { return ClampI((int)(whiteNits * 0.18 + 0.5), 10, 100); }

static void EnsurePolygonFallback(HdrRegion& r) {
    if (r.pts.size() >= 3) return;
    double bx = std::isfinite(r.x) ? ClampD(r.x, 0.0, 1.0) : 0.25;
    double by = std::isfinite(r.y) ? ClampD(r.y, 0.0, 1.0) : 0.25;
    double bw = std::isfinite(r.w) ? ClampD(r.w, kMinRegionSize, 1.0) : 0.5;
    double bh = std::isfinite(r.h) ? ClampD(r.h, kMinRegionSize, 1.0) : 0.5;
    bx = ClampD(bx, 0.0, 1.0 - bw);
    by = ClampD(by, 0.0, 1.0 - bh);
    r.pts.clear();
    r.pts.push_back(PtNorm(bx + bw * 0.5, by));
    r.pts.push_back(PtNorm(bx + bw, by + bh * 0.5));
    r.pts.push_back(PtNorm(bx + bw * 0.5, by + bh));
    r.pts.push_back(PtNorm(bx, by + bh * 0.5));
}

// Clamp/sanitise a region. Shapes 0/1: x,y in [0,1], w,h >= 0.02, x+w<=1, y+h<=1.
// Shape 2: x,y = p0 and w,h = p1, each clamped to [0,1] (reversed directions allowed, no x+w limit).
// Shape 3: pts drive the geometry and x,y,w,h are kept as their bounding box.
static HdrRegion SanitizeRegion(const HdrRegion& in) {
    HdrRegion r = in;
    auto fin = [](double v, double fb) { return std::isfinite(v) ? v : fb; };
    r.mode = ClampI(r.mode, 0, 2);
    r.shape = ClampI(r.shape, 0, 3);
    if (r.shape == 2) {
        r.x = Round6(ClampD(fin(r.x, 0.0), 0.0, 1.0));
        r.y = Round6(ClampD(fin(r.y, 0.0), 0.0, 1.0));
        r.w = Round6(ClampD(fin(r.w, 1.0), 0.0, 1.0));
        r.h = Round6(ClampD(fin(r.h, 1.0), 0.0, 1.0));
    } else {
        r.x = Round6(ClampD(fin(r.x, 0.0), 0.0, 1.0));
        r.y = Round6(ClampD(fin(r.y, 0.0), 0.0, 1.0));
        r.w = Round6(ClampD(fin(r.w, 0.5), kMinRegionSize, 1.0));
        r.h = Round6(ClampD(fin(r.h, 1.0), kMinRegionSize, 1.0));
        r.x = Round6(ClampD(r.x, 0.0, 1.0 - r.w));
        r.y = Round6(ClampD(r.y, 0.0, 1.0 - r.h));
        if (r.shape == 3) {
            if (r.pts.size() < 3) EnsurePolygonFallback(r);
            if (r.pts.size() > kMaxPolyPts) r.pts.resize(kMaxPolyPts);
            double minx = 1.0, miny = 1.0, maxx = 0.0, maxy = 0.0;
            for (auto& p : r.pts) {
                p.x = Round6(ClampD(fin(p.x, 0.5), 0.0, 1.0));
                p.y = Round6(ClampD(fin(p.y, 0.5), 0.0, 1.0));
                minx = (std::min)(minx, p.x);
                miny = (std::min)(miny, p.y);
                maxx = (std::max)(maxx, p.x);
                maxy = (std::max)(maxy, p.y);
            }
            r.x = Round6(minx);
            r.y = Round6(miny);
            r.w = Round6(maxx - minx);
            r.h = Round6(maxy - miny);
        }
    }
    r.angle = Round2(ClampD(fin(r.angle, 0.0), -180.0, 180.0));
    r.radius = Round2(ClampD(fin(r.radius, 0.0), 0.0, 100.0));
    r.feather = Round2(ClampD(fin(r.feather, kDefaultFeather), 0.0, 20.0));
    r.strength = Round2(ClampD(fin(r.strength, 100.0), 0.0, MaxRegionStrength(r.mode)));
    r.lumaMin = Round2(ClampD(fin(r.lumaMin, 0.0), 0.0, 95.0));
    r.hueCenter = Round2(ClampD(fin(r.hueCenter, 180.0), 0.0, 360.0));
    r.hueRange = Round2(ClampD(fin(r.hueRange, 35.0), 5.0, 90.0));
    r.temp = ClampI(r.temp, -50, 50);
    r.contrast = ClampI(r.contrast, -50, 50);
    r.saturation = ClampI(r.saturation, -50, 50);
    if (r.shape != 3 && !r.pts.empty()) {
        if (r.pts.size() < 3) {
            r.pts.clear();
        } else {
            if (r.pts.size() > kMaxPolyPts) r.pts.resize(kMaxPolyPts);
            for (auto& p : r.pts) {
                p.x = Round6(ClampD(fin(p.x, 0.5), 0.0, 1.0));
                p.y = Round6(ClampD(fin(p.y, 0.5), 0.0, 1.0));
            }
        }
    }
    return r;
}

static void NormalizeRegions(std::vector<HdrRegion>& regs) {
    if (regs.empty()) regs.push_back(HdrRegion());
    if (regs.size() > (size_t)kMaxRegions) regs.resize((size_t)kMaxRegions);
    for (auto& r : regs) r = SanitizeRegion(r);
}

static bool ParseRegionsValue(const JVal& root, double fallbackFeather, std::vector<HdrRegion>& out) {
    out.clear();
    const JVal* arr = root.Get("regions");
    if (!arr) return false;
    if (arr->kind != JVal::K_ARR) return true; // malformed -> treated as empty -> default single region
    for (const JVal& el : arr->arr) {
        if (out.size() >= (size_t)kMaxRegions) break;
        if (el.kind != JVal::K_OBJ) continue;
        HdrRegion r;
        r.feather = ClampD(fallbackFeather, 0.0, 20.0);
        double v = 0.0;
        bool b = false;
        bool any = false;
        if (el.GetNum("mode", &v)) { r.mode = RoundClampI(v, 0, 2); any = true; }
        if (el.GetNum("shape", &v)) { r.shape = RoundClampI(v, 0, 3); any = true; }
        if (el.GetNum("x", &v)) { r.x = v; any = true; }
        if (el.GetNum("y", &v)) { r.y = v; any = true; }
        if (el.GetNum("w", &v)) { r.w = v; any = true; }
        if (el.GetNum("h", &v)) { r.h = v; any = true; }
        if (el.GetNum("angle", &v)) r.angle = v;
        if (el.GetNum("radius", &v)) r.radius = v;
        if (el.GetNum("feather", &v)) { r.feather = v; any = true; }
        if (el.GetNum("strength", &v)) r.strength = v;
        if (el.GetNum("lumaMin", &v)) r.lumaMin = v;
        if (el.GetBool("hueEnabled", &b)) r.hueEnabled = b;
        if (el.GetNum("hueCenter", &v)) r.hueCenter = v;
        if (el.GetNum("hueRange", &v)) r.hueRange = v;
        if (el.GetNum("temp", &v)) r.temp = RoundClampI(v, -50, 50);
        if (el.GetNum("contrast", &v)) r.contrast = RoundClampI(v, -50, 50);
        if (el.GetNum("saturation", &v)) r.saturation = RoundClampI(v, -50, 50);
        const JVal* pts = el.Get("pts");
        if (pts && pts->kind == JVal::K_ARR) {
            any = true;
            for (const JVal& pv : pts->arr) {
                if (r.pts.size() >= 64) break;
                if (pv.kind == JVal::K_ARR && pv.arr.size() >= 2 &&
                    pv.arr[0].kind == JVal::K_NUM && pv.arr[1].kind == JVal::K_NUM &&
                    std::isfinite(pv.arr[0].number) && std::isfinite(pv.arr[1].number)) {
                    r.pts.push_back(PtNorm(pv.arr[0].number, pv.arr[1].number));
                }
            }
        }
        if (!any) continue;
        out.push_back(SanitizeRegion(r));
    }
    return true;
}

static std::string SanitizeMaskFileName(const std::string& raw);

static void ParseConfigFields(const JVal& root, Config& c, bool includeMaster) {
    bool b = false;
    double v = 0.0;
    std::string str;

    if (includeMaster && root.GetBool("hdrEnabled", &b)) c.hdrEnabled = b;
    if (includeMaster && root.GetBool("vsrEnabled", &b)) c.vsrEnabled = b;
    if (root.GetNum("preset", &v)) c.preset = RoundClampI(v, -1, 2);
    if (root.GetBool("middleGrayAuto", &b)) c.middleGrayAuto = b ? 1 : 0;
    if (root.GetNum("middleGrayNits", &v)) c.middleGrayNits = RoundClampI(v, 10, 100);
    if (root.GetBool("peakAuto", &b)) c.peakAuto = b ? 1 : 0;
    if (root.GetNum("peakNits", &v)) c.peakNits = RoundClampI(v, 400, 2000);
    if (root.GetNum("contrast", &v)) c.contrast = ClampD(v, 0.0, 1.0);
    if (root.GetNum("saturation", &v)) c.saturation = ClampD(v, 0.0, 1.0);
    c.preset = DetectPreset(c.contrast, c.saturation);

    if (root.GetBool("postEnabled", &b)) c.postEnabled = b;
    if (root.GetNum("highlightRolloff", &v)) c.highlightRolloff = RoundClampI(v, 0, 100);
    if (root.GetNum("shadowLift", &v)) c.shadowLift = RoundClampI(v, -50, 50);
    if (root.GetNum("vibrance", &v)) c.vibrance = RoundClampI(v, -100, 100);
    if (root.GetBool("skinProtect", &b)) c.skinProtect = b;
    if (root.GetStr("lutPath", &str)) c.lutPath = str;
    if (root.GetNum("lutStrength", &v)) c.lutStrength = RoundClampI(v, 0, 100);

    // v1.2.1 professional grade / selective bloom
    if (root.GetNum("whiteBalanceTemp", &v)) c.whiteBalanceTemp = RoundClampI(v, -50, 50);
    if (root.GetNum("whiteBalanceTint", &v)) c.whiteBalanceTint = RoundClampI(v, -50, 50);
    if (root.GetBool("curveEnabled", &b)) c.curveEnabled = b;
    const JVal* cp = root.Get("curvePoints");
    if (cp && cp->kind == JVal::K_ARR) {
        for (int i = 0; i < 5 && (size_t)i < cp->arr.size(); ++i) {
            if (cp->arr[(size_t)i].kind == JVal::K_NUM && std::isfinite(cp->arr[(size_t)i].number)) {
                c.curvePoints[i] = cp->arr[(size_t)i].number;
            }
        }
        NormalizeCurvePoints(c.curvePoints);
    }
    if (root.GetNum("bloomStrength", &v)) c.bloomStrength = RoundClampI(v, 0, 100);
    if (root.GetNum("bloomThreshold", &v)) c.bloomThreshold = RoundClampI(v, 100, 300);
    if (root.GetNum("bloomRadius", &v)) c.bloomRadius = RoundClampI(v, 10, 100);

    if (root.GetBool("regionEnabled", &b)) c.regionEnabled = b;
    if (root.GetBool("regionShowBorder", &b)) c.regionShowBorder = b;
    if (root.GetBool("regionBrushEnabled", &b)) c.regionBrushEnabled = b;
    if (root.GetNum("regionBrushStrength", &v)) c.regionBrushStrength = RoundClampI(v, 0, 150);
    if (root.GetNum("regionBrushLumaMin", &v)) c.regionBrushLumaMin = RoundClampI(v, 0, 95);
    if (root.GetNum("regionBrushExcludeStrength", &v)) c.regionBrushExcludeStrength = RoundClampI(v, 0, 100);
    if (root.GetStr("regionMaskFile", &str)) c.regionMaskFile = SanitizeMaskFileName(str);
    if (root.GetNum("regionMaskRev", &v)) c.regionMaskRev = RoundClampI(v, 0, 2000000000);

    // v1 migration: baseHdr did not exist; regionInvert=true meant "exclude regions from HDR".
    bool hasBase = (root.Get("regionBaseHdr") != nullptr);
    bool hasInvert = false, invert = false;
    { bool ib = false; if (root.GetBool("regionInvert", &ib)) { hasInvert = true; invert = ib; } }
    int legacyMode = -1;
    if (hasBase) {
        bool base = false;
        root.GetBool("regionBaseHdr", &base);
        c.regionBaseHdr = base;
    } else if (hasInvert) {
        c.regionBaseHdr = invert;
        legacyMode = invert ? 1 : 0;
    }
    if (root.GetNum("regionFeather", &v)) c.regionFeather = RoundClampI(v, 0, 20);

    std::vector<HdrRegion> regs;
    if (ParseRegionsValue(root, (double)c.regionFeather, regs)) {
        if (regs.empty()) {
            HdrRegion d;
            d.feather = ClampD((double)c.regionFeather, 0.0, 20.0);
            regs.assign(1, SanitizeRegion(d));
        }
        c.regions = regs;
    }
    if (legacyMode >= 0) {
        for (auto& r : c.regions) {
            r.mode = legacyMode;
            r.strength = ClampD(r.strength, 0.0, MaxRegionStrength(legacyMode));
        }
    }
    NormalizeRegions(c.regions);
}

static void ParseConfigFields(const std::string& j, Config& c, bool includeMaster) {
    JVal root;
    if (!ParseJson(j, root) || root.kind != JVal::K_OBJ) return;
    ParseConfigFields(root, c, includeMaster);
}

static void AppendF(std::string& out, const char* fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t old = out.size();
        out.resize(old + (size_t)n + 1);
        vsnprintf(&out[old], (size_t)n + 1, fmt, ap2);
        out.resize(old + (size_t)n);
    }
    va_end(ap2);
}

// ---------------- Safe mask file names / .rhm IO ----------------
static bool SafeMaskFileNameW(const std::wstring& n) {
    if (n.empty() || n.size() > 150) return false;
    if (n == L"." || n == L"..") return false;
    if (n.front() == L' ' || n.back() == L' ' || n.back() == L'.') return false;
    if (n.find(L"..") != std::wstring::npos) return false;
    for (wchar_t c : n) {
        if (c < 32 || c > 126 || c == L'<' || c == L'>' || c == L':' || c == L'"' ||
            c == L'/' || c == L'\\' || c == L'|' || c == L'?' || c == L'*') return false;
    }
    if (n.size() < 5) return false;
    wchar_t ext[5] = {0};
    for (int i = 0; i < 4; ++i) {
        wchar_t c = n[n.size() - 4 + (size_t)i];
        ext[i] = (c >= L'A' && c <= L'Z') ? (wchar_t)(c + 32) : c;
    }
    if (std::wcscmp(ext, L".rhm") != 0) return false;
    size_t dot = n.find(L'.');
    std::wstring base = (dot == std::wstring::npos) ? n : n.substr(0, dot);
    for (auto& ch : base) if (ch >= L'a' && ch <= L'z') ch = (wchar_t)(ch - 32);
    static const wchar_t* kReserved[] = {
        L"CON", L"PRN", L"AUX", L"NUL",
        L"COM1", L"COM2", L"COM3", L"COM4", L"COM5", L"COM6", L"COM7", L"COM8", L"COM9",
        L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5", L"LPT6", L"LPT7", L"LPT8", L"LPT9"
    };
    for (const wchar_t* res : kReserved) if (base == res) return false;
    return true;
}

// Turn an arbitrary configured string into a safe basename inside ...\masks\.
// Path components are stripped, traversal/".." and illegal characters are rejected;
// returns "" when nothing safe can be salvaged.
static std::string SanitizeMaskFileName(const std::string& raw) {
    std::wstring w = Utf8ToWide(raw);
    size_t a = w.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return "";
    size_t b = w.find_last_not_of(L" \t\r\n");
    w = w.substr(a, b - a + 1);
    size_t sl = w.find_last_of(L"/\\");
    if (sl != std::wstring::npos) w = w.substr(sl + 1);
    if (w.empty()) return "";
    if (w.size() < 4 || _wcsicmp(w.c_str() + w.size() - 4, L".rhm") != 0) {
        if (w.back() != L'.') w += L".rhm";
    }
    if (w.size() > 150) {
        std::wstring stem = w.substr(0, w.size() - 4);
        if (stem.size() > 145) stem.resize(145);
        w = stem + L".rhm";
    }
    if (!SafeMaskFileNameW(w)) return "";
    return WideToUtf8(w);
}

static std::string DefaultMaskFileName() {
    std::string base = "global";
    if (!g_wpId.empty() && g_wpId.size() <= 48) {
        bool ok = true;
        for (char c : g_wpId) {
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-')) {
                ok = false;
                break;
            }
        }
        if (ok) base = "wp_" + g_wpId;
    }
    return base + ".rhm";
}

static void EnsureBrushVector() {
    if (g_brushMask.size() != kMaskPixels) g_brushMask.assign(kMaskPixels, 0);
}

static bool MaskHasInk(const std::vector<uint8_t>& b) {
    for (size_t i = 0; i < b.size(); ++i) if (b[i]) return true;
    return false;
}

static bool ReadMaskFile(const std::wstring& path, std::vector<uint8_t>& out) {
    out.clear();
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    _fseeki64(f, 0, SEEK_END);
    long long sz = _ftelli64(f);
    _fseeki64(f, 0, SEEK_SET);
    if (sz != (long long)kMaskFileBytes) { fclose(f); return false; }
    unsigned char hdr[kMaskHeaderBytes];
    if (fread(hdr, 1, kMaskHeaderBytes, f) != kMaskHeaderBytes) { fclose(f); return false; }
    if (hdr[0] != 'R' || hdr[1] != 'H' || hdr[2] != 'M' || hdr[3] != '1') { fclose(f); return false; }
    uint32_t w = 0, h = 0, c = 0;
    memcpy(&w, hdr + 4, 4);
    memcpy(&h, hdr + 8, 4);
    memcpy(&c, hdr + 12, 4);
    if (w != (uint32_t)kMaskW || h != (uint32_t)kMaskH || c != (uint32_t)kMaskCh) { fclose(f); return false; }
    out.resize(kMaskPixels);
    size_t got = fread(out.data(), 1, kMaskPixels, f);
    fclose(f);
    if (got != kMaskPixels) { out.clear(); return false; }
    return true;
}

// Write "<name>.rhm.tmp" then atomically replace "<name>.rhm". The temporary file
// is never named by the config, so the proxy (which only opens regionMaskFile) never sees it.
static bool WriteMaskFileAtomic(const std::wstring& finalPath, const std::vector<uint8_t>& buf) {
    if (buf.size() != kMaskPixels) return false;
    std::wstring tmp = finalPath + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    unsigned char hdr[kMaskHeaderBytes] = { 'R', 'H', 'M', '1', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint32_t w = (uint32_t)kMaskW, ht = (uint32_t)kMaskH, ch = (uint32_t)kMaskCh;
    memcpy(hdr + 4, &w, 4);
    memcpy(hdr + 8, &ht, 4);
    memcpy(hdr + 12, &ch, 4);
    DWORD written = 0;
    bool ok = WriteFile(h, hdr, (DWORD)kMaskHeaderBytes, &written, nullptr) && written == (DWORD)kMaskHeaderBytes;
    if (ok) ok = WriteFile(h, buf.data(), (DWORD)buf.size(), &written, nullptr) && written == (DWORD)buf.size();
    if (ok) ok = FlushFileBuffers(h) != FALSE;
    CloseHandle(h);
    if (ok) ok = MoveFileExW(tmp.c_str(), finalPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

static std::wstring EnsureMaskFileNameW() {
    std::string safe = SanitizeMaskFileName(g_cfg.regionMaskFile);
    // Keep every wallpaper's brush/wand mask isolated in its own wp_<id>.rhm file
    // so editing one wallpaper never overwrites another wallpaper's mask.
    if (!g_wpId.empty() && (g_wpHasProfile || g_activeTab == 2)) {
        std::string expected = DefaultMaskFileName();
        if (safe.empty() || safe != expected) safe = expected;
    } else if (safe.empty()) {
        safe = DefaultMaskFileName();
    }
    g_cfg.regionMaskFile = safe;
    return Utf8ToWide(safe);
}

static void EnsureBrushLoaded(bool force = false) {
    EnsureBrushVector();
    std::wstring name = Utf8ToWide(SanitizeMaskFileName(g_cfg.regionMaskFile));
    std::string nameU8 = WideToUtf8(name);
    if (g_cfg.regionMaskFile != nameU8) g_cfg.regionMaskFile = nameU8;
    if (name.empty()) {
        g_brushMask.assign(kMaskPixels, 0);
        g_brushLoadedFile.clear();
        return;
    }
    if (!force && name == g_brushLoadedFile) return;
    std::vector<uint8_t> tmp;
    if (ReadMaskFile(MaskDir() + L"\\" + name, tmp)) g_brushMask.swap(tmp);
    else g_brushMask.assign(kMaskPixels, 0);
    g_brushLoadedFile = name;
}

static void BumpMaskRev() {
    if (g_cfg.regionMaskRev < 0) g_cfg.regionMaskRev = 0;
    if (g_cfg.regionMaskRev >= 2000000000) g_cfg.regionMaskRev = 1;
    else g_cfg.regionMaskRev++;
}

// ---------------- Brush stamping (pure logic, shared by panel canvas and overlay) ----------------
static void StampMaskCircle(std::vector<uint8_t>& buf, float cx, float cy, int mode, float radius, float featherFrac) {
    if (buf.size() != kMaskPixels || radius < 0.5f) return;
    if (featherFrac < 0.0f) featherFrac = 0.0f;
    if (featherFrac > 1.0f) featherFrac = 1.0f;
    float r2 = radius * radius;
    float inner = radius * (1.0f - featherFrac);
    float inner2 = inner * inner;
    int x0 = (std::max)(0, (int)std::floor(cx - radius - 1.0f));
    int x1 = (std::min)(kMaskW - 1, (int)std::ceil(cx + radius + 1.0f));
    int y0 = (std::max)(0, (int)std::floor(cy - radius - 1.0f));
    int y1 = (std::min)(kMaskH - 1, (int)std::ceil(cy + radius + 1.0f));
    for (int y = y0; y <= y1; ++y) {
        float dy = (float)y + 0.5f - cy;
        for (int x = x0; x <= x1; ++x) {
            float dx = (float)x + 0.5f - cx;
            float d2 = dx * dx + dy * dy;
            if (d2 > r2) continue;
            float a = 1.0f;
            if (d2 > inner2 && featherFrac > 0.001f) {
                float t = (radius - std::sqrt(d2)) / (radius - inner);
                if (t < 0.0f) t = 0.0f;
                if (t > 1.0f) t = 1.0f;
                a = t * t * (3.0f - 2.0f * t);
            }
            size_t idx = ((size_t)y * (size_t)kMaskW + (size_t)x) * 2;
            if (mode == 0) {
                buf[idx] = (uint8_t)std::lround((float)buf[idx] + (255.0f - (float)buf[idx]) * a);
            } else if (mode == 1) {
                buf[idx + 1] = (uint8_t)std::lround((float)buf[idx + 1] + (255.0f - (float)buf[idx + 1]) * a);
            } else {
                buf[idx] = (uint8_t)std::lround((float)buf[idx] * (1.0f - a));
                buf[idx + 1] = (uint8_t)std::lround((float)buf[idx + 1] * (1.0f - a));
            }
        }
    }
}

static void StampMaskSegment(std::vector<uint8_t>& buf, float x0, float y0, float x1, float y1,
                             int mode, float radius, float featherFrac) {
    float dx = x1 - x0, dy = y1 - y0;
    float dist = std::sqrt(dx * dx + dy * dy);
    float step = (std::max)(0.75f, radius * 0.22f);
    int n = (std::max)(1, (int)std::ceil(dist / step));
    for (int i = 0; i <= n; ++i) {
        float t = (float)i / (float)n;
        StampMaskCircle(buf, x0 + dx * t, y0 + dy * t, mode, radius, featherFrac);
    }
}

// ---------------- config/profiles serialisation ----------------
static std::string SerializeConfigBody(const Config& c, bool includeMaster, const char* indent) {
    // std::string based: never truncates long LUT paths or 8 full layers.
    std::string out;
    out.reserve(2048 + c.lutPath.size() + c.regions.size() * 512);
    std::string escLut = JsonEscape(c.lutPath);
    std::string escMask = JsonEscape(SanitizeMaskFileName(c.regionMaskFile));
    out += "{\n";
    if (includeMaster) {
        AppendF(out, "%s\"hdrEnabled\": %s,\n", indent, c.hdrEnabled ? "true" : "false");
        AppendF(out, "%s\"vsrEnabled\": %s,\n", indent, c.vsrEnabled ? "true" : "false");
    }
    AppendF(out, "%s\"preset\": %d,\n", indent, c.preset < 0 ? 1 : c.preset);
    AppendF(out, "%s\"contrast\": %.3f,\n", indent, c.contrast);
    AppendF(out, "%s\"saturation\": %.3f,\n", indent, c.saturation);
    AppendF(out, "%s\"middleGrayAuto\": %s,\n", indent, c.middleGrayAuto ? "true" : "false");
    AppendF(out, "%s\"middleGrayNits\": %d,\n", indent, c.middleGrayNits);
    AppendF(out, "%s\"peakAuto\": %s,\n", indent, c.peakAuto ? "true" : "false");
    AppendF(out, "%s\"peakNits\": %d,\n", indent, c.peakNits);
    AppendF(out, "%s\"postEnabled\": %s,\n", indent, c.postEnabled ? "true" : "false");
    AppendF(out, "%s\"highlightRolloff\": %d,\n", indent, c.highlightRolloff);
    AppendF(out, "%s\"shadowLift\": %d,\n", indent, c.shadowLift);
    AppendF(out, "%s\"vibrance\": %d,\n", indent, c.vibrance);
    AppendF(out, "%s\"skinProtect\": %s,\n", indent, c.skinProtect ? "true" : "false");
    AppendF(out, "%s\"lutPath\": \"%s\",\n", indent, escLut.c_str());
    AppendF(out, "%s\"lutStrength\": %d,\n", indent, c.lutStrength);
    double cp[5];
    for (int i = 0; i < 5; ++i) cp[i] = c.curvePoints[i];
    NormalizeCurvePoints(cp);
    AppendF(out, "%s\"whiteBalanceTemp\": %d,\n", indent, ClampI(c.whiteBalanceTemp, -50, 50));
    AppendF(out, "%s\"whiteBalanceTint\": %d,\n", indent, ClampI(c.whiteBalanceTint, -50, 50));
    AppendF(out, "%s\"curveEnabled\": %s,\n", indent, c.curveEnabled ? "true" : "false");
    AppendF(out, "%s\"curvePoints\": [%.6f, %.6f, %.6f, %.6f, %.6f],\n", indent, cp[0], cp[1], cp[2], cp[3], cp[4]);
    AppendF(out, "%s\"bloomStrength\": %d,\n", indent, ClampI(c.bloomStrength, 0, 100));
    AppendF(out, "%s\"bloomThreshold\": %d,\n", indent, ClampI(c.bloomThreshold, 100, 300));
    AppendF(out, "%s\"bloomRadius\": %d,\n", indent, ClampI(c.bloomRadius, 10, 100));

    AppendF(out, "%s\"regionEnabled\": %s,\n", indent, c.regionEnabled ? "true" : "false");
    AppendF(out, "%s\"regionBaseHdr\": %s,\n", indent, c.regionBaseHdr ? "true" : "false");
    AppendF(out, "%s\"regionShowBorder\": %s,\n", indent, c.regionShowBorder ? "true" : "false");
    AppendF(out, "%s\"regionBrushEnabled\": %s,\n", indent, c.regionBrushEnabled ? "true" : "false");
    AppendF(out, "%s\"regionBrushStrength\": %d,\n", indent, ClampI(c.regionBrushStrength, 0, 150));
    AppendF(out, "%s\"regionBrushLumaMin\": %d,\n", indent, ClampI(c.regionBrushLumaMin, 0, 95));
    AppendF(out, "%s\"regionBrushExcludeStrength\": %d,\n", indent, ClampI(c.regionBrushExcludeStrength, 0, 100));
    AppendF(out, "%s\"regionMaskFile\": \"%s\",\n", indent, escMask.c_str());
    AppendF(out, "%s\"regionMaskRev\": %d,\n", indent, c.regionMaskRev < 0 ? 0 : c.regionMaskRev);
    AppendF(out, "%s\"regionFeather\": %d,\n", indent, ClampI(c.regionFeather, 0, 20));
    AppendF(out, "%s\"regions\": [\n", indent);

    std::vector<HdrRegion> regs = c.regions;
    NormalizeRegions(regs);
    for (size_t i = 0; i < regs.size(); ++i) {
        const HdrRegion& r = regs[i];
        AppendF(out, "%s  {\"mode\": %d, \"shape\": %d, \"x\": %.6f, \"y\": %.6f, \"w\": %.6f, \"h\": %.6f, "
                     "\"angle\": %.2f, \"radius\": %.2f, \"feather\": %.2f, \"strength\": %.2f, "
                     "\"lumaMin\": %.2f, \"hueEnabled\": %s, \"hueCenter\": %.2f, \"hueRange\": %.2f, "
                     "\"temp\": %d, \"contrast\": %d, \"saturation\": %d, \"pts\": [",
                indent, r.mode, r.shape, r.x, r.y, r.w, r.h, r.angle, r.radius, r.feather,
                r.strength, r.lumaMin, r.hueEnabled ? "true" : "false", r.hueCenter, r.hueRange,
                ClampI(r.temp, -50, 50), ClampI(r.contrast, -50, 50), ClampI(r.saturation, -50, 50));
        for (size_t k = 0; k < r.pts.size(); ++k) {
            AppendF(out, "%s[%.6f, %.6f]", (k == 0) ? "" : ", ", r.pts[k].x, r.pts[k].y);
        }
        AppendF(out, "]}%s\n", (i + 1 < regs.size()) ? "," : "");
    }
    AppendF(out, "%s]", indent);
    out += includeMaster ? "\n}\n" : "\n  }";
    return out;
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
    if (!j.empty()) {
        ParseConfigFields(j, c, true);
        // v1.2.1: config.json["monitors"][monitorKey] overrides the top-level defaults
        if (!g_activeMonKey.empty()) {
            JVal root;
            if (ParseJson(j, root) && root.kind == JVal::K_OBJ) {
                const JVal* mons = root.Get("monitors");
                const JVal* ov = (mons && mons->kind == JVal::K_OBJ) ? mons->Get(g_activeMonKey.c_str()) : nullptr;
                if (ov && ov->kind == JVal::K_OBJ) ParseConfigFields(*ov, c, true);
            }
        }
    }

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
    NormalizeRegions(c.regions);
    g_cfg = c;
    g_activeRegion = 0;
    g_brushLoadedFile.clear(); // next access reloads the mask matching the new profile
    g_canvasMaskUndo.clear();  // never undo into a previous wallpaper's mask
}

// Read config.json["monitors"] as raw JSON object blocks keyed by monitor key.
// The raw text is preserved so a partial override (e.g. only "contrast") keeps
// inheriting every other field from the top-level config when another monitor
// is saved: parsing it into a full Config and re-serializing would turn all
// defaults into explicit overrides and break the merge priority.
static std::map<std::string, std::string> ReadMonitorBlockMap(const std::string& cfgJson) {
    std::map<std::string, std::string> out;
    if (cfgJson.empty()) return out;
    JVal root;
    if (!ParseJson(cfgJson, root) || root.kind != JVal::K_OBJ) return out;
    const JVal* mons = root.Get("monitors");
    if (!mons || mons->kind != JVal::K_OBJ) return out;
    const size_t keyPos = cfgJson.find("\"monitors\"");
    if (keyPos == std::string::npos) return out;
    const size_t open = cfgJson.find('{', keyPos);
    if (open == std::string::npos) return out;
    const std::string block = ExtractBraceBlock(cfgJson, open);
    if (block.empty()) return out;
    size_t pos = 1;
    for (const auto& kv : mons->obj) {
        if (kv.second.kind != JVal::K_OBJ) continue;
        const std::string token = "\"" + kv.first + "\"";
        const size_t k = block.find(token, pos);
        if (k == std::string::npos) continue;
        const size_t colon = block.find(':', k + token.size());
        const size_t objOpen = (colon != std::string::npos) ? block.find('{', colon) : std::string::npos;
        if (objOpen == std::string::npos) continue;
        const std::string obj = ExtractBraceBlock(block, objOpen);
        if (obj.empty()) continue;
        out[kv.first] = obj;
        pos = objOpen + obj.size();
    }
    return out;
}

static std::string SerializeMonitorBlock(const Config& c) {
    std::string body = SerializeConfigBody(c, true, "      ");
    while (!body.empty() && (body.back() == '\n' || body.back() == '\r' || body.back() == ' ' || body.back() == '\t')) body.pop_back();
    return body;
}

// Serialize the top-level config plus raw "monitors" object blocks.
static void SaveConfigWithMonitors(const Config& top, const std::map<std::string, std::string>& monitors) {
    std::string out = SerializeConfigBody(top, true, "  "); // ends with "\n}\n"
    if (!monitors.empty()) {
        const size_t close = out.rfind('}');
        size_t last = (close == std::string::npos) ? std::string::npos : out.find_last_not_of(" \t\r\n", close - 1);
        if (last != std::string::npos) {
            out = out.substr(0, last + 1) + ",\n  \"monitors\": {\n";
            size_t idx = 0;
            for (const auto& kv : monitors) {
                out += "    \"" + JsonEscape(kv.first) + "\": " + kv.second;
                if (++idx < monitors.size()) out += ",";
                out += "\n";
            }
            out += "  }\n}\n";
        }
    }
    WriteAll(ConfigPath(), out);
}

static void SaveCurrentSettings() {
    // Region HDR / brush / magic-wand edits on an active wallpaper belong to that
    // wallpaper: auto-promote to its independent profile so global defaults stay clean.
    if (g_activeTab == 2 && !g_wpHasProfile && !g_wpId.empty()) {
        g_wpHasProfile = true;
    }

    // Re-read config.json so the other monitors' blocks and the top-level
    // defaults survive every save.
    Config globalCfg;
    std::map<std::string, std::string> monMap;
    std::string gj = ReadAll(ConfigPath());
    if (!gj.empty()) {
        ParseConfigFields(gj, globalCfg, true);
        monMap = ReadMonitorBlockMap(gj);
    }
    const std::string key = g_activeMonKey;
    const bool multi = g_multiMon && !key.empty();

    if (g_wpHasProfile && !g_wpId.empty()) {
        // Per-wallpaper profile edits must NEVER overwrite global defaults or
        // config.json["monitors"][key] with wallpaper-specific regions/settings.
        // Only sync the master hdrEnabled switch if it changed.
        bool globalDirty = false;
        if (!multi) {
            if (globalCfg.hdrEnabled != g_cfg.hdrEnabled) {
                globalCfg.hdrEnabled = g_cfg.hdrEnabled;
                globalDirty = true;
            }
            if (!key.empty()) {
                auto mit = monMap.find(key);
                if (mit != monMap.end()) {
                    Config monCfg = globalCfg;
                    ParseConfigFields(mit->second, monCfg, true);
                    if (monCfg.hdrEnabled != g_cfg.hdrEnabled) {
                        monCfg.hdrEnabled = g_cfg.hdrEnabled;
                        monMap[key] = SerializeMonitorBlock(monCfg);
                        globalDirty = true;
                    }
                }
            }
        } else {
            auto mit = monMap.find(key);
            Config monCfg = globalCfg;
            if (mit != monMap.end()) ParseConfigFields(mit->second, monCfg, true);
            if (monCfg.hdrEnabled != g_cfg.hdrEnabled) {
                monCfg.hdrEnabled = g_cfg.hdrEnabled;
                monMap[key] = SerializeMonitorBlock(monCfg);
                globalDirty = true;
            }
        }
        if (globalDirty) SaveConfigWithMonitors(globalCfg, monMap);
        auto profs = ReadProfilesMap();
        profs[g_wpId] = SerializeConfigBody(g_cfg, false, "    ");
        WriteProfilesMap(profs);
    } else if (multi) {
        // Multi-monitor: only this monitor's block changes; the top-level
        // config stays as the shared default for every other monitor.
        monMap[key] = SerializeMonitorBlock(g_cfg);
        SaveConfigWithMonitors(globalCfg, monMap);
    } else {
        // Single monitor (or no monitor mapping): v1.2.0 top-level layout, plus
        // a synced monitors[key] block if this display has a MonitorN key so
        // the proxy's top-level -> monitors[key] merge stays consistent.
        if (!key.empty()) monMap[key] = SerializeMonitorBlock(g_cfg);
        SaveConfigWithMonitors(g_cfg, monMap);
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

// Atomically store a mask buffer, bump regionMaskRev, optionally enable brush/region and
// save the configuration (global or current wallpaper profile).
static bool WriteMaskAndCommit(const std::vector<uint8_t>& buf, bool enableBrush) {
    if (buf.size() != kMaskPixels) return false;
    std::wstring name = EnsureMaskFileNameW();
    if (!WriteMaskFileAtomic(MaskDir() + L"\\" + name, buf)) return false;
    g_brushMask = buf;
    g_brushLoadedFile = name;
    BumpMaskRev();
    if (enableBrush) {
        g_cfg.regionBrushEnabled = true;
        g_cfg.regionEnabled = true;
    }
    SaveCurrentSettings();
    return true;
}

// Canvas stroke / overlay commit entry point.
static bool CommitBrushMask() {
    EnsureBrushVector();
    return WriteMaskAndCommit(g_brushMask, true);
}

// Clear only the selected RG8 brush channels: bit 0 = R (HDR 点亮笔迹),
// bit 1 = G (SDR 排除笔迹). Keeps the other channel's pixels untouched.
static bool ClearBrushMaskChannels(int channels) {
    EnsureBrushVector();
    std::vector<uint8_t> next = g_brushMask;
    if (next.size() != kMaskPixels) next.assign(kMaskPixels, 0);
    for (size_t i = 0; i + 1 < next.size(); i += 2) {
        if (channels & 1) next[i] = 0;
        if (channels & 2) next[i + 1] = 0;
    }
    return WriteMaskAndCommit(next, false);
}

static bool ClearBrushMask() {
    return ClearBrushMaskChannels(3);
}

// ---------------- Display & Wallpaper Engine detection ----------------
static void RefreshMonitors();

// Re-enumerate displays and refresh the selected monitor's HDR/SDR readouts.
static void QueryDisplay() {
    RefreshMonitors();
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

// ---------------- v1.2.1 multi-monitor enumeration ----------------
struct MonitorEntry {
    std::string key;          // "MonitorN" from WE monitormap ("" = no match)
    std::wstring device;      // \\.\DISPLAY1 (GDI device name)
    std::string devicePath;   // normalized CCD monitorDevicePath
    int x = 0, y = 0, w = 0, h = 0;
    bool primary = false;
    bool hdrOn = false;
    double sdrWhite = 80.0;
    double maxLum = 0.0;
    std::string wpId;
    std::wstring wpTitle;
    std::wstring previewPath;
};

static std::vector<MonitorEntry> g_monitors;

static std::string NormalizeMonitorDevicePath(const wchar_t* path) {
    std::string out;
    for (const wchar_t* p = path; p && *p; ++p) out.push_back(*p == L'\\' ? '/' : (char)(*p & 0x7F));
    return out;
}

// Resolve a "MonitorN" key from Wallpaper Engine's config.json monitormap for
// one normalized CCD monitor device path.
static std::string MonitorKeyForPath(const std::string& cfgJson, const std::string& monPath) {
    if (cfgJson.empty() || monPath.empty()) return "";
    size_t mm = cfgJson.find("\"monitormap\"");
    if (mm == std::string::npos) return "";
    size_t mmOpen = cfgJson.find('{', mm);
    std::string mmBlock = ExtractBraceBlock(cfgJson, mmOpen);
    if (mmBlock.empty()) return "";
    std::string keyToken = "\"" + monPath + "\"";
    size_t hit = FindCaseInsensitive(mmBlock, keyToken);
    if (hit == std::string::npos) return "";
    size_t colon = mmBlock.find(':', hit + keyToken.size());
    size_t objOpen = (colon != std::string::npos) ? mmBlock.find('{', colon) : std::string::npos;
    std::string obj = ExtractBraceBlock(mmBlock, objOpen);
    double loc = -1;
    if (JsonNum(obj, "location", &loc) && loc >= 0 && loc < 64) {
        return "Monitor" + std::to_string((int)std::round(loc));
    }
    return "";
}

static std::string WallpaperFileForMonitorKey(const std::string& cfgJson, const std::string& monitorKey) {
    if (cfgJson.empty()) return "";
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

// Decode a Wallpaper Engine "file" value into wallpaper id / title / preview path.
static void ParseWallpaperFileInfo(const std::string& val, std::string& wpIdOut,
                                   std::wstring& titleOut, std::wstring& previewOut) {
    wpIdOut.clear();
    titleOut.clear();
    previewOut.clear();
    if (val.empty()) return;
    size_t w = val.find("431960/");
    if (w == std::string::npos) w = val.find("431960\\");
    if (w != std::string::npos) {
        size_t a = w + 7, b = a;
        while (b < val.size() && isdigit((unsigned char)val[b])) b++;
        if (b > a) wpIdOut = val.substr(a, b - a);
    }
    std::wstring fileW = Utf8ToWide(val);
    for (auto& ch : fileW) if (ch == L'/') ch = L'\\';
    size_t sl = fileW.find_last_of(L'\\');
    if (sl == std::wstring::npos) return;
    std::wstring wpFolder = fileW.substr(0, sl);
    std::wstring projJson = wpFolder + L"\\project.json";
    std::string pj = ReadAll(projJson);
    std::string title = JsonStr(pj, "title");
    if (!title.empty()) titleOut = Utf8ToWide(title);
    std::string prev = JsonStr(pj, "preview");
    if (!prev.empty()) {
        std::wstring cand = wpFolder + L"\\" + Utf8ToWide(prev);
        if (FileExistsW(cand)) previewOut = cand;
    }
    if (previewOut.empty()) {
        const wchar_t* fallbacks[] = { L"\\preview.jpg", L"\\preview.png", L"\\preview.gif" };
        for (auto fb : fallbacks) {
            std::wstring cand = wpFolder + fb;
            if (FileExistsW(cand)) { previewOut = cand; break; }
        }
    }
}

// Ask CCD for the active path belonging to `hmon`: its normalized target device
// path, Windows HDR enabled flag and the SDR white level (nits).
static bool QueryMonitorCcdState(HMONITOR hmon, std::string& monPath, bool& hdrOn, double& sdrWhite) {
    UINT32 pathCount = 0, modeCount = 0;
    if (!hmon || GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS || pathCount == 0)
        return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
        return false;
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hmon, &mi)) return false;
    UINT32 chosen = 0;
    bool matched = false;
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
    if (!matched) return false;

    hdrOn = false;
    sdrWhite = 80.0;
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO adv{};
    adv.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
    adv.header.size = sizeof(adv);
    adv.header.adapterId = paths[chosen].targetInfo.adapterId;
    adv.header.id = paths[chosen].targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&adv.header) == ERROR_SUCCESS) hdrOn = adv.advancedColorEnabled != 0;
    if (hdrOn) {
        DISPLAYCONFIG_SDR_WHITE_LEVEL w{};
        w.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        w.header.size = sizeof(w);
        w.header.adapterId = paths[chosen].targetInfo.adapterId;
        w.header.id = paths[chosen].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&w.header) == ERROR_SUCCESS && w.SDRWhiteLevel) {
            sdrWhite = w.SDRWhiteLevel * 80.0 / 1000.0;
        }
        if (sdrWhite < 80.0) sdrWhite = 80.0;
    }
    DISPLAYCONFIG_TARGET_DEVICE_NAME tn{};
    tn.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
    tn.header.size = sizeof(tn);
    tn.header.adapterId = paths[chosen].targetInfo.adapterId;
    tn.header.id = paths[chosen].targetInfo.id;
    if (DisplayConfigGetDeviceInfo(&tn.header) == ERROR_SUCCESS) {
        monPath = NormalizeMonitorDevicePath(tn.monitorDevicePath);
    }
    return true;
}

// DXGI_OUTPUT_DESC1.MaxLuminance for one GDI device name (0 when unavailable).
static double QueryMaxLuminanceForDevice(const std::wstring& device) {
    IDXGIFactory1* f = nullptr;
    double best = 0.0;
    if (SUCCEEDED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void**)&f)) && f) {
        IDXGIAdapter1* a = nullptr;
        for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; i++) {
            if (!a) continue;
            IDXGIOutput* o = nullptr;
            for (UINT j = 0; a->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; j++) {
                if (!o) continue;
                DXGI_OUTPUT_DESC od{};
                if (SUCCEEDED(o->GetDesc(&od)) && _wcsicmp(od.DeviceName, device.c_str()) == 0) {
                    IDXGIOutput6* o6 = nullptr;
                    if (SUCCEEDED(o->QueryInterface(__uuidof(IDXGIOutput6), (void**)&o6)) && o6) {
                        DXGI_OUTPUT_DESC1 d1{};
                        if (SUCCEEDED(o6->GetDesc1(&d1)) && d1.MaxLuminance > best) best = d1.MaxLuminance;
                        o6->Release();
                    }
                }
                o->Release();
            }
            a->Release();
        }
        f->Release();
    }
    return best;
}

static const MonitorEntry* ActiveMonitorEntry() {
    for (const auto& m : g_monitors) {
        if (!g_activeMonKey.empty() && m.key == g_activeMonKey) return &m;
    }
    for (const auto& m : g_monitors) if (m.primary) return &m;
    if (!g_monitors.empty()) return &g_monitors[0];
    return nullptr;
}

static void ApplyActiveMonitorDisplay() {
    const MonitorEntry* am = ActiveMonitorEntry();
    const double white = (am && am->sdrWhite > 0.0) ? am->sdrWhite : 80.0;
    const double peak = (am && am->maxLum > 0.0) ? am->maxLum : (g_maxLum > 0.0 ? g_maxLum : 1000.0);
    g_sdrWhite = white;
    g_maxLum = peak;
    if (g_cfg.middleGrayAuto) g_cfg.middleGrayNits = MiddleGrayFromWhite(g_sdrWhite);
    if (g_cfg.peakAuto) g_cfg.peakNits = ClampI((int)(g_maxLum + 0.5), 400, 2000);
}

// Enumerate every active display: GDI geometry + primary flag, CCD target path
// + HDR/SDR state, WE monitormap MonitorN key and the wallpaper playing on it.
static void RefreshMonitors() {
    std::vector<MONITORINFOEXW> infos;
    struct EnumCtx { std::vector<MONITORINFOEXW>* out; };
    EnumCtx ctx{ &infos };
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hm, HDC, LPRECT, LPARAM lp) -> BOOL {
        EnumCtx* c = reinterpret_cast<EnumCtx*>(lp);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(hm, &mi)) c->out->push_back(mi);
        return TRUE;
    }, (LPARAM)&ctx);

    std::string weCfg;
    if (g_weDir.empty()) g_weDir = FindWeDir();
    if (!g_weDir.empty()) weCfg = ReadAll(g_weDir + L"\\config.json");

    std::vector<MonitorEntry> next;
    next.reserve(infos.size());
    for (const auto& mi : infos) {
        MonitorEntry e;
        e.device = mi.szDevice;
        e.x = mi.rcMonitor.left;
        e.y = mi.rcMonitor.top;
        e.w = mi.rcMonitor.right - mi.rcMonitor.left;
        e.h = mi.rcMonitor.bottom - mi.rcMonitor.top;
        e.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
        for (const auto& old : g_monitors) {
            if (old.device == e.device) { e.maxLum = old.maxLum; break; }
        }
        if (e.maxLum <= 0.0) e.maxLum = QueryMaxLuminanceForDevice(e.device);
        HMONITOR hm = MonitorFromPoint(POINT{ e.x + e.w / 2, e.y + e.h / 2 }, MONITOR_DEFAULTTONEAREST);
        bool hdr = false;
        double white = 80.0;
        if (hm && QueryMonitorCcdState(hm, e.devicePath, hdr, white)) {
            e.hdrOn = hdr;
            e.sdrWhite = white;
        }
        e.key = MonitorKeyForPath(weCfg, e.devicePath);
        if (!e.key.empty()) {
            ParseWallpaperFileInfo(WallpaperFileForMonitorKey(weCfg, e.key), e.wpId, e.wpTitle, e.previewPath);
        }
        next.push_back(e);
    }
    std::stable_sort(next.begin(), next.end(), [](const MonitorEntry& a, const MonitorEntry& b) {
        if (a.primary != b.primary) return a.primary;
        if (a.key != b.key) return a.key < b.key;
        return a.x < b.x;
    });
    g_monitors.swap(next);
    g_multiMon = g_monitors.size() >= 2;

    bool keep = false;
    for (const auto& m : g_monitors) {
        if (!g_activeMonKey.empty() && m.key == g_activeMonKey) { keep = true; break; }
    }
    if (!keep) {
        g_activeMonKey.clear();
        for (const auto& m : g_monitors) if (m.primary && !m.key.empty()) { g_activeMonKey = m.key; keep = true; break; }
        if (!keep) for (const auto& m : g_monitors) if (!m.key.empty()) { g_activeMonKey = m.key; break; }
    }
    ApplyActiveMonitorDisplay();
}

// Copy the current monitor's settings into every other active monitor's block.
static void CopySettingsToOtherMonitors() {
    std::string gj = ReadAll(ConfigPath());
    Config top;
    if (!gj.empty()) ParseConfigFields(gj, top, true);
    std::map<std::string, std::string> monMap = ReadMonitorBlockMap(gj);
    const std::string block = SerializeMonitorBlock(g_cfg);
    if (!g_activeMonKey.empty()) monMap[g_activeMonKey] = block;
    int copied = 0;
    for (const auto& m : g_monitors) {
        if (m.key.empty() || m.key == g_activeMonKey) continue;
        monMap[m.key] = block;
        copied++;
    }
    SaveConfigWithMonitors(top, monMap);
    (void)copied;
}

static std::string ResolveActiveWallpaperFile(const std::string& cfgJson) {
    // Legacy primary-monitor lookup, only used as a fallback when display
    // enumeration / monitormap matching produced no active monitor entry.
    return WallpaperFileForMonitorKey(cfgJson, MonitorKeyForPath(cfgJson, GetActivePrimaryMonitorPath()));
}

static void ReleaseWallpaperBackdrop();

static void RefreshWallpaperAndInstall(bool reloadProfileIfChanged) {
    std::string prevId = g_wpId;
    g_weDir = FindWeDir();
    g_installOk = !g_weDir.empty() &&
                  FileExistsW(g_weDir + L"\\dxgi.dll") &&
                  FileExistsW(g_weDir + L"\\nvngx_truehdr.dll");

    // Re-enumerate active displays: geometry, primary flag, HDR/SDR readouts,
    // MonitorN mapping and the wallpaper selected on each monitor.
    RefreshMonitors();

    g_wpId.clear();
    g_wpTitle.clear();
    g_wpPreviewPath.clear();
    const MonitorEntry* am = ActiveMonitorEntry();
    if (am) {
        g_wpId = am->wpId;
        g_wpTitle = am->wpTitle;
        g_wpPreviewPath = am->previewPath;
    } else if (!g_weDir.empty()) {
        // Enumeration unavailable: legacy primary-monitor string lookup.
        std::string j = ReadAll(g_weDir + L"\\config.json");
        std::string val = ResolveActiveWallpaperFile(j);
        ParseWallpaperFileInfo(val, g_wpId, g_wpTitle, g_wpPreviewPath);
    }
    int known = LookupWallpaper(g_wpId);
    g_wpHdrOn = (known != 0);

    if (prevId != g_wpId) {
        // A desktop capture belongs to the old wallpaper; drop it even when the new
        // wallpaper has no preview image (otherwise the stale capture would stick).
        if (g_wpBgIsDesktopCapture) ReleaseWallpaperBackdrop();
        g_wpBgIsDesktopCapture = false;
        if (reloadProfileIfChanged) LoadConfigForCurrentWallpaper();
    }
}

static void ReleaseWallpaperBackdrop() {
    if (g_wpBgBmp) { delete g_wpBgBmp; g_wpBgBmp = nullptr; }
    g_wpBgLoadedPath.clear();
}

static void EnsureWallpaperBackdrop() {
    if (!g_showCanvasBg || g_wpBgIsDesktopCapture) return;
    if (g_wpPreviewPath == g_wpBgLoadedPath && (g_wpBgBmp != nullptr || g_wpPreviewPath.empty())) return;
    ReleaseWallpaperBackdrop();
    g_wpBgLoadedPath = g_wpPreviewPath;
    if (g_wpPreviewPath.empty() || !FileExistsW(g_wpPreviewPath)) return;

    Image img(g_wpPreviewPath.c_str());
    if (img.GetLastStatus() != Ok) return;
    UINT iw = img.GetWidth(), ih = img.GetHeight();
    if (iw == 0 || ih == 0) return;

    const int dstW = 640, dstH = 360;
    Bitmap* bmp = new Bitmap(dstW, dstH, PixelFormat32bppPARGB);
    if (bmp->GetLastStatus() != Ok) { delete bmp; return; }
    Graphics bg(bmp);
    bg.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    // Cover-crop so square preview thumbnails fill the 16:9 canvas cleanly without stretching.
    double srcAsp = (double)iw / (double)ih;
    double dstAsp = (double)dstW / (double)dstH;
    double sx = 0, sy = 0, sw = (double)iw, sh = (double)ih;
    if (srcAsp > dstAsp) {
        sw = (double)ih * dstAsp;
        sx = ((double)iw - sw) * 0.5;
    } else if (srcAsp < dstAsp) {
        sh = (double)iw / dstAsp;
        sy = ((double)ih - sh) * 0.5;
    }
    bg.DrawImage(&img, RectF(0, 0, (REAL)dstW, (REAL)dstH),
                 (REAL)sx, (REAL)sy, (REAL)sw, (REAL)sh, UnitPixel);
    g_wpBgBmp = bmp;
}

// ---------------- Smart Eyedropper & Magic Wand algorithms (v1.2.1 Stage B) ----------------
static double RgbToHueDeg(uint8_t r8, uint8_t g8, uint8_t b8, double* satOut = nullptr) {
    double r = r8 / 255.0, g = g8 / 255.0, b = b8 / 255.0;
    double mx = (std::max)(r, (std::max)(g, b));
    double mn = (std::min)(r, (std::min)(g, b));
    double d = mx - mn;
    if (satOut) *satOut = (mx > 1e-6) ? (d / mx) : 0.0;
    if (d < 1e-6) return 0.0;
    double h = 0.0;
    if (mx == r) h = 60.0 * std::fmod((g - b) / d + 6.0, 6.0);
    else if (mx == g) h = 60.0 * ((b - r) / d + 2.0);
    else h = 60.0 * ((r - g) / d + 4.0);
    if (h < 0.0) h += 360.0;
    if (h >= 360.0) h -= 360.0;
    return h;
}

static bool SampleBitmapAvgRgb(Bitmap* bmp, double nx, double ny, uint8_t& rOut, uint8_t& gOut, uint8_t& bOut) {
    if (!bmp) return false;
    int bw = (int)bmp->GetWidth();
    int bh = (int)bmp->GetHeight();
    if (bw <= 0 || bh <= 0) return false;
    int cx = ClampI((int)std::lround(nx * (double)(bw - 1)), 0, bw - 1);
    int cy = ClampI((int)std::lround(ny * (double)(bh - 1)), 0, bh - 1);
    int sr = 0, sg = 0, sb = 0, cnt = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        int y = ClampI(cy + dy, 0, bh - 1);
        for (int dx = -1; dx <= 1; ++dx) {
            int x = ClampI(cx + dx, 0, bw - 1);
            Color px;
            if (bmp->GetPixel(x, y, &px) == Ok) {
                sr += px.GetR();
                sg += px.GetG();
                sb += px.GetB();
                cnt++;
            }
        }
    }
    if (cnt <= 0) return false;
    rOut = (uint8_t)(sr / cnt);
    gOut = (uint8_t)(sg / cnt);
    bOut = (uint8_t)(sb / cnt);
    return true;
}

static void PushCanvasMaskUndo() {
    if (g_brushMask.size() != kMaskPixels) return;
    if (g_canvasMaskUndo.size() >= 16) g_canvasMaskUndo.erase(g_canvasMaskUndo.begin());
    g_canvasMaskUndo.push_back(g_brushMask);
}

// Perceptual weighted RGB distance (0..~255) + BFS / global selection + separable feather blur.
// Writes smoothly into R (target==0, 点亮 HDR) or G (target==1, 排除 SDR) channel of `mask`.
static int ApplyMagicWandOnBitmap(Bitmap* srcBmp, std::vector<uint8_t>& mask,
                                  double nx, double ny, int target, int tolerance,
                                  bool contiguous, int featherPasses) {
    if (!srcBmp || mask.size() != kMaskPixels) return 0;
    UINT sw = srcBmp->GetWidth(), sh = srcBmp->GetHeight();
    if (sw == 0 || sh == 0) return 0;

    // Resample source bitmap to exact mask resolution (512x288) for instant pixel access.
    Bitmap scaled(kMaskW, kMaskH, PixelFormat32bppARGB);
    if (scaled.GetLastStatus() != Ok) return 0;
    {
        Graphics sg(&scaled);
        sg.SetInterpolationMode(InterpolationModeBilinear);
        sg.DrawImage(srcBmp, RectF(0, 0, (REAL)kMaskW, (REAL)kMaskH),
                     0, 0, (REAL)sw, (REAL)sh, UnitPixel);
    }

    Rect rc(0, 0, kMaskW, kMaskH);
    BitmapData bd;
    if (scaled.LockBits(&rc, ImageLockModeRead, PixelFormat32bppARGB, &bd) != Ok) return 0;

    const size_t total = (size_t)kMaskW * (size_t)kMaskH;
    std::vector<uint8_t> rgb(total * 3, 0);
    for (int y = 0; y < kMaskH; ++y) {
        const uint8_t* row = (const uint8_t*)bd.Scan0 + (size_t)y * (size_t)bd.Stride;
        for (int x = 0; x < kMaskW; ++x) {
            size_t idx = ((size_t)y * (size_t)kMaskW + (size_t)x) * 3;
            rgb[idx + 0] = row[x * 4 + 2]; // R
            rgb[idx + 1] = row[x * 4 + 1]; // G
            rgb[idx + 2] = row[x * 4 + 0]; // B
        }
    }
    scaled.UnlockBits(&bd);

    const int sx = ClampI((int)std::lround(nx * (double)(kMaskW - 1)), 0, kMaskW - 1);
    const int sy = ClampI((int)std::lround(ny * (double)(kMaskH - 1)), 0, kMaskH - 1);

    // 3x3 average reference colour at click point for noise robustness
    int rSum = 0, gSum = 0, bSum = 0, rCnt = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        int yy = ClampI(sy + dy, 0, kMaskH - 1);
        for (int dx = -1; dx <= 1; ++dx) {
            int xx = ClampI(sx + dx, 0, kMaskW - 1);
            size_t idx = ((size_t)yy * (size_t)kMaskW + (size_t)xx) * 3;
            rSum += rgb[idx + 0]; gSum += rgb[idx + 1]; bSum += rgb[idx + 2]; rCnt++;
        }
    }
    const double refR = (double)rSum / (double)rCnt;
    const double refG = (double)gSum / (double)rCnt;
    const double refB = (double)bSum / (double)rCnt;

    const double maxDist = ClampI(tolerance, 5, 60) * 2.55;
    const double innerDist = maxDist * 0.72;
    auto evalAlpha = [&](size_t pixIdx) -> uint8_t {
        double dr = (double)rgb[pixIdx * 3 + 0] - refR;
        double dg = (double)rgb[pixIdx * 3 + 1] - refG;
        double db = (double)rgb[pixIdx * 3 + 2] - refB;
        double dist = std::sqrt((2.0 * dr * dr + 4.0 * dg * dg + 3.0 * db * db) / 9.0);
        if (dist > maxDist) return 0;
        if (dist <= innerDist) return 255;
        double t = 1.0 - (dist - innerDist) / (std::max)(1e-6, maxDist - innerDist);
        return (uint8_t)ClampI((int)std::lround(t * 255.0), 0, 255);
    };

    std::vector<uint8_t> sel(total, 0);
    if (contiguous) {
        std::vector<uint8_t> visited(total, 0);
        std::vector<int> q;
        q.reserve(total / 4);
        int startIdx = sy * kMaskW + sx;
        visited[(size_t)startIdx] = 1;
        sel[(size_t)startIdx] = 255;
        q.push_back(startIdx);
        size_t head = 0;
        const int dx4[4] = { -1, 1, 0, 0 };
        const int dy4[4] = { 0, 0, -1, 1 };
        while (head < q.size()) {
            int cur = q[head++];
            int cx = cur % kMaskW;
            int cy = cur / kMaskW;
            for (int d = 0; d < 4; ++d) {
                int nx2 = cx + dx4[d], ny2 = cy + dy4[d];
                if (nx2 < 0 || nx2 >= kMaskW || ny2 < 0 || ny2 >= kMaskH) continue;
                int ni = ny2 * kMaskW + nx2;
                if (visited[(size_t)ni]) continue;
                visited[(size_t)ni] = 1;
                uint8_t a = evalAlpha((size_t)ni);
                if (a > 0) {
                    sel[(size_t)ni] = a;
                    q.push_back(ni);
                }
            }
        }
    } else {
        for (size_t i = 0; i < total; ++i) sel[i] = evalAlpha(i);
    }

    // Separable [1,2,1]/4 feather blur passes for clean anti-aliased edges
    int passes = ClampI(featherPasses, 0, 4);
    if (passes > 0) {
        std::vector<uint8_t> tmp(total, 0);
        for (int p = 0; p < passes; ++p) {
            for (int y = 0; y < kMaskH; ++y) {
                size_t row = (size_t)y * (size_t)kMaskW;
                for (int x = 0; x < kMaskW; ++x) {
                    int xm = (x > 0) ? x - 1 : 0;
                    int xp = (x + 1 < kMaskW) ? x + 1 : kMaskW - 1;
                    tmp[row + (size_t)x] = (uint8_t)((sel[row + (size_t)xm] + 2 * sel[row + (size_t)x] + sel[row + (size_t)xp] + 2) >> 2);
                }
            }
            for (int y = 0; y < kMaskH; ++y) {
                int ym = (y > 0) ? y - 1 : 0;
                int yp = (y + 1 < kMaskH) ? y + 1 : kMaskH - 1;
                size_t r0 = (size_t)ym * (size_t)kMaskW;
                size_t r1 = (size_t)y * (size_t)kMaskW;
                size_t r2 = (size_t)yp * (size_t)kMaskW;
                for (int x = 0; x < kMaskW; ++x) {
                    sel[r1 + (size_t)x] = (uint8_t)((tmp[r0 + (size_t)x] + 2 * tmp[r1 + (size_t)x] + tmp[r2 + (size_t)x] + 2) >> 2);
                }
            }
        }
    }

    int affected = 0;
    for (size_t i = 0; i < total; ++i) {
        uint8_t a = sel[i];
        if (a == 0) continue;
        affected++;
        size_t o = i * 2;
        if (target == 0) {
            if (a > mask[o + 0]) mask[o + 0] = a;
            uint8_t keep = (uint8_t)(255 - a);
            if (mask[o + 1] > keep) mask[o + 1] = keep;
        } else {
            if (a > mask[o + 1]) mask[o + 1] = a;
            uint8_t keep = (uint8_t)(255 - a);
            if (mask[o + 0] > keep) mask[o + 0] = keep;
        }
    }
    return affected;
}

static Bitmap* CapturePrimaryDesktopToBitmap(int dstW, int dstH) {
    HMONITOR hmon = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!hmon || !GetMonitorInfoW(hmon, &mi)) return nullptr;
    int mw = mi.rcMonitor.right - mi.rcMonitor.left;
    int mh = mi.rcMonitor.bottom - mi.rcMonitor.top;
    if (mw <= 0 || mh <= 0) return nullptr;

    HDC sdc = GetDC(nullptr);
    HDC mdc = sdc ? CreateCompatibleDC(sdc) : nullptr;
    HBITMAP hbm = (sdc && mdc) ? CreateCompatibleBitmap(sdc, mw, mh) : nullptr;
    Bitmap* result = nullptr;
    if (sdc && mdc && hbm) {
        HGDIOBJ old = SelectObject(mdc, hbm);
        const BOOL bltOk = BitBlt(mdc, 0, 0, mw, mh, sdc, mi.rcMonitor.left, mi.rcMonitor.top, SRCCOPY);
        SelectObject(mdc, old);
        if (bltOk) {
            Bitmap src(hbm, nullptr);
            if (src.GetLastStatus() == Ok) {
                Bitmap* dst = new Bitmap(dstW, dstH, PixelFormat32bppPARGB);
                if (dst->GetLastStatus() == Ok) {
                    Graphics g(dst);
                    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
                    g.DrawImage(&src, RectF(0, 0, (REAL)dstW, (REAL)dstH),
                                0, 0, (REAL)mw, (REAL)mh, UnitPixel);
                    result = dst;
                } else {
                    delete dst;
                }
            }
        }
    }
    if (hbm) DeleteObject(hbm);
    if (mdc) DeleteDC(mdc);
    if (sdc) ReleaseDC(nullptr, sdc);
    return result;
}

static bool CaptureDesktopBackdrop(HWND hwnd) {
    if (hwnd) {
        ShowWindow(hwnd, SW_HIDE);
        Sleep(130);
    }
    Bitmap* dst = CapturePrimaryDesktopToBitmap(640, 360);
    bool ok = false;
    if (dst) {
        ReleaseWallpaperBackdrop();
        g_wpBgBmp = dst;
        g_wpBgIsDesktopCapture = true;
        g_showCanvasBg = true;
        ok = true;
    }
    if (hwnd) {
        ShowWindow(hwnd, SW_SHOW);
        SetForegroundWindow(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    return ok;
}

// AdjustWindowRectEx is not DPI aware. A per-monitor-v2 window moved to a monitor
// with a different scale factor (WM_DPICHANGED) would otherwise size its client
// area with the wrong non-client metrics, clipping the layout by the caption-height
// difference. Resolve the DPI-aware API (Windows 10 1607+) dynamically.
typedef BOOL(WINAPI* PFN_AdjustWindowRectExForDpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
static BOOL AdjustWindowRectForDpi(LPRECT prc, DWORD style, BOOL menu, DWORD exStyle, UINT dpi) {
    static PFN_AdjustWindowRectExForDpi fn = nullptr;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        if (HMODULE u32 = GetModuleHandleW(L"user32.dll"))
            fn = (PFN_AdjustWindowRectExForDpi)GetProcAddress(u32, "AdjustWindowRectExForDpi");
    }
    if (fn && dpi >= 96) return fn(prc, style, menu, exStyle, dpi);
    return AdjustWindowRectEx(prc, style, menu, exStyle);
}

static void ApplyWindowLogicalWidth(HWND hwnd, float logicalW, int anchorCenterX, int topY, const RECT& work) {
    DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
    RECT wr = { 0, 0, SI(logicalW), SI((float)LogicalH()) };
    AdjustWindowRectForDpi(&wr, style, FALSE, 0, g_dpi);
    int newW = wr.right - wr.left;
    int newH = wr.bottom - wr.top;
    int nx = anchorCenterX - newW / 2;
    int ny = topY;
    if (work.right > work.left && work.bottom > work.top) {
        if (nx + newW > work.right) nx = work.right - newW;
        if (nx < work.left) nx = work.left;
        if (ny + newH > work.bottom) ny = work.bottom - newH;
        if (ny < work.top) ny = work.top;
    }
    SetWindowPos(hwnd, nullptr, nx, ny, newW, newH, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void StopResizeAnimation(HWND hwnd) {
    if (g_animActive) {
        g_animActive = false;
        if (hwnd && IsWindow(hwnd)) KillTimer(hwnd, kTimerResizeAnim);
    }
}

static void StepResizeAnimation(HWND hwnd) {
    if (!g_animActive || !hwnd || !IsWindow(hwnd)) return;
    DWORD elapsed = GetTickCount() - g_animStartTick;
    float t = (elapsed >= kResizeAnimMs) ? 1.0f : ((float)elapsed / (float)kResizeAnimMs);
    float inv = 1.0f - t;
    float ease = 1.0f - inv * inv * inv; // Ease-Out Cubic
    g_animCurW = g_animStartW + (g_animTargetW - g_animStartW) * ease;
    if (t >= 1.0f) {
        g_animCurW = g_animTargetW;
        g_animActive = false;
        KillTimer(hwnd, kTimerResizeAnim);
    }
    ApplyWindowLogicalWidth(hwnd, g_animCurW, g_animAnchorCenterX, g_animTop, g_animWork);
    RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
}

static void ResizePanelForTab(HWND hwnd, bool animate = true) {
    if (!hwnd || !IsWindow(hwnd)) return;
    RECT curWr{};
    GetWindowRect(hwnd, &curWr);
    RECT curCr{};
    GetClientRect(hwnd, &curCr);
    int curCenterX = (curWr.left + curWr.right) / 2;
    int curTop = curWr.top;

    RECT work = { 0, 0, 0, 0 };
    HMONITOR hm = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (hm && GetMonitorInfoW(hm, &mi)) work = mi.rcWork;

    const float targetW = (g_activeTab == 2) ? (float)LOGICAL_W_WIDE : (float)LOGICAL_W;
    const float curW = g_animActive ? g_animCurW : U(curCr.right - curCr.left);

    if (!animate || std::fabs(curW - targetW) < 2.0f) {
        StopResizeAnimation(hwnd);
        g_animCurW = targetW;
        ApplyWindowLogicalWidth(hwnd, targetW, curCenterX, curTop, work);
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    g_animActive = true;
    g_animStartW = curW;
    g_animTargetW = targetW;
    g_animCurW = curW;
    g_animStartTick = GetTickCount();
    g_animAnchorCenterX = curCenterX;
    g_animTop = curTop;
    g_animWork = work;
    SetTimer(hwnd, kTimerResizeAnim, 15, nullptr);
    StepResizeAnimation(hwnd);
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
static const float kTabShift = 10.0f; // old 480-wide layout is drawn shifted 10px inside the 500-wide window

enum ControlId {
    CTL_NONE = 0,
    CTL_TAB_HDR,
    CTL_TAB_POST,
    CTL_TAB_REGION,
    CTL_MONITOR_0,
    CTL_MONITOR_1,
    CTL_MONITOR_2,
    CTL_MONITOR_3,
    CTL_MONITOR_4,
    CTL_MONITOR_5,
    CTL_MONITOR_6,
    CTL_MONITOR_7,
    CTL_MON_COPY,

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
    CTL_POST_SUB_BASIC,
    CTL_POST_SUB_PRO,
    CTL_CURVE_TOGGLE,
    CTL_CURVE_PRESET_0,
    CTL_CURVE_PRESET_1,
    CTL_CURVE_PRESET_2,
    CTL_CURVE_PRESET_3,
    CTL_CURVE_GRAPH,
    CTL_SLIDER_WB_TEMP,
    CTL_SLIDER_WB_TINT,
    CTL_SLIDER_BLOOM_STRENGTH,
    CTL_SLIDER_BLOOM_THRESHOLD,
    CTL_SLIDER_BLOOM_RADIUS,

    // Tab 2: Region HDR Studio (Wide Dual-Pane)
    CTL_REG_BASE_SDR,
    CTL_REG_BASE_HDR,
    CTL_REG_BORDER,
    CTL_TOGGLE_REGION,
    CTL_BTN_SCREEN_DRAW,
    CTL_BTN_GRAB_DESKTOP,
    CTL_CHIP_SHOW_BG,
    CTL_BTN_RESET_REGION,
    CTL_TOOL_0, // 选择
    CTL_TOOL_1, // 矩形
    CTL_TOOL_2, // 椭圆
    CTL_TOOL_3, // 渐变
    CTL_TOOL_4, // 多边形
    CTL_TOOL_5, // 魔棒
    CTL_TOOL_6, // 点亮笔
    CTL_TOOL_7, // 排除笔
    CTL_TOOL_8, // 橡皮
    CTL_LAYER_0,
    CTL_LAYER_1,
    CTL_LAYER_2,
    CTL_LAYER_3,
    CTL_LAYER_4,
    CTL_LAYER_5,
    CTL_LAYER_6,
    CTL_LAYER_7,
    CTL_LAYER_DEL_0,
    CTL_LAYER_DEL_1,
    CTL_LAYER_DEL_2,
    CTL_LAYER_DEL_3,
    CTL_LAYER_DEL_4,
    CTL_LAYER_DEL_5,
    CTL_LAYER_DEL_6,
    CTL_LAYER_DEL_7,
    CTL_BTN_ADD_LAYER,
    CTL_BTN_DUP_LAYER,
    CTL_BTN_DEL_LAYER,
    CTL_BTN_LAYER_UP,
    CTL_BTN_LAYER_DOWN,
    CTL_CANVAS,
    CTL_TPL_SPLIT,
    CTL_TPL_GLOW,
    CTL_TPL_SKY,
    CTL_TPL_EYE,
    CTL_MODE_0,
    CTL_MODE_1,
    CTL_MODE_2,
    CTL_SLIDER_STRENGTH,
    CTL_SLIDER_FEATHER,
    CTL_SLIDER_RADIUS,
    CTL_SLIDER_ANGLE,
    CTL_GRAD_UP,
    CTL_GRAD_DOWN,
    CTL_GRAD_RIGHT,
    CTL_GRAD_DIAG,
    CTL_GRAD_INVERT,
    CTL_POLY_TRI,
    CTL_POLY_DIAMOND,
    CTL_POLY_HEX,
    CTL_BTN_POLY_PICK,
    CTL_SLIDER_LUMA,
    CTL_TOGGLE_HUE,
    CTL_SLIDER_HUE_CENTER,
    CTL_SLIDER_HUE_RANGE,
    CTL_TOGGLE_BRUSH_ENABLED,
    CTL_BTN_FULLSCREEN_BRUSH,
    CTL_BTN_CLEAR_BRUSH,
    CTL_BRUSH_MODE_0,
    CTL_BRUSH_MODE_1,
    CTL_BRUSH_MODE_2,
    CTL_SLIDER_BRUSH_SIZE,
    CTL_SLIDER_BRUSH_FEATHER,
    CTL_SLIDER_BRUSH_STRENGTH,
    CTL_SLIDER_BRUSH_LUMA,
    CTL_BTN_CLEAR_BRUSH_ALL,
    CTL_BTN_CLEAR_BRUSH_CHANNEL,
    CTL_SLIDER_BRUSH_EXCLUDE,
    CTL_INSP_SUB_BASIC,
    CTL_INSP_SUB_COLOR,
    CTL_SLIDER_REG_TEMP,
    CTL_SLIDER_REG_CONTRAST,
    CTL_SLIDER_REG_SATURATION,
    CTL_BTN_RESET_REG_COLOR,
    CTL_BTN_EYEDROPPER,
    CTL_WAND_TARGET_HDR,
    CTL_WAND_TARGET_SDR,
    CTL_WAND_CONTIGUOUS,
    CTL_WAND_GLOBAL,
    CTL_SLIDER_WAND_TOL,
    CTL_SLIDER_WAND_FEATHER,
    CTL_BTN_WAND_UNDO,
    CTL_BTN_WAND_FULLSCREEN,

    // Footer
    CTL_BTN_REPAIR,
    CTL_BTN_SAVE,
    CTL_BTN_CLOSE
};

static bool IsV2Control(ControlId c) {
    return (int)c >= (int)CTL_REG_BASE_SDR && (int)c <= (int)CTL_BTN_WAND_FULLSCREEN;
}

static float SliderInputX(ControlId c, float lx) {
    return IsV2Control(c) ? lx : (lx - kTabShift);
}

struct RectL {
    float x, y, w, h;
    bool Contains(float px, float py) const {
        return px >= x && px <= x + w && py >= y && py <= y + h;
    }
    RectF Scaled() const { return RectF(S(x), S(y), S(w), S(h)); }
};

struct Layout {
    // Top Tab Bar (drawn inside the +10 logical shift, like Tab 0 / Tab 1)
    RectL tabBar         = {20, 72, 440, 34};
    RectL tabHdr         = {23, 75, 144, 28};
    RectL tabPost        = {168, 75, 144, 28};
    RectL tabRegion      = {313, 75, 144, 28};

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

    // Tab 1: 基础调色 | 专业光影 (v1.2.1)
    RectL postSubSeg     = {148, 130, 176, 24};
    RectL postSubBasic   = {150, 131, 84, 22};
    RectL postSubPro     = {236, 131, 86, 22};
    RectL cardPostCurve  = {20, 226, 440, 206};
    RectL curveToggle    = {380, 235, 44, 22};
    RectL curveChip[4]   = { {36, 260, 96, 22}, {138, 260, 96, 22}, {240, 260, 96, 22}, {342, 260, 96, 22} };
    RectL curveGraph     = {46, 288, 388, 112};
    RectL cardPostWb     = {20, 440, 440, 110};
    RectL sliderWbTemp   = {36, 489, 408, 16};
    RectL sliderWbTint   = {36, 527, 408, 16};
    RectL cardPostBloom  = {20, 558, 440, 128};
    RectL sliderBloomStrength  = {36, 610, 408, 14};
    RectL sliderBloomThreshold = {36, 640, 408, 14};
    RectL sliderBloomRadius    = {36, 670, 408, 14};

    // Shared Footer (inside the +10 logical shift)
    RectL btnRepair      = {20, 698, 86, 34};
    RectL btnSave        = {286, 698, 102, 34};
    RectL btnClose       = {396, 698, 64, 34};
};

// Tab 2 lives in the wide 860x748 dual-pane Studio space (Left x=20..532, Right x=544..840).
struct LayoutV2 {
    // Left Column: Tool Bar (y 116..156) — 9 tools: 选择 矩形 椭圆 渐变 多边形 魔棒 点亮笔 排除笔 橡皮
    RectL cardTools      = {20, 116, 512, 40};
    RectL ToolBtn(int i) const { return RectL{ 25.0f + (float)i * 56.0f, 122.0f, 53.0f, 28.0f }; }

    // Left Column: Giant 16:9 Live Canvas Card (y 164..486)
    RectL cardCanvas     = {20, 164, 512, 322};
    RectL regionCanvas   = {32, 174, 488, 268};
    RectL btnScreenDraw  = {32, 450, 126, 28};
    RectL btnGrabDesktop = {164, 450, 96, 28};
    RectL chipShowBg     = {266, 450, 72, 28};
    RectL chipBorder     = {344, 450, 76, 28};
    RectL btnResetRegion = {426, 450, 94, 28};

    // Left Column: Readable Layer List & Templates Card (y 494..686)
    RectL cardLayers     = {20, 494, 512, 192};
    RectL btnAddLayer    = {224, 502, 74, 24};
    RectL btnDupLayer    = {303, 502, 44, 24};
    RectL btnDelLayer    = {352, 502, 48, 24};
    RectL btnLayerUp     = {405, 502, 55, 24};
    RectL btnLayerDown   = {465, 502, 55, 24};
    RectL LayerRow(int i) const {
        int col = i % 2, row = i / 2;
        return RectL{ 32.0f + (float)col * 248.0f, 534.0f + (float)row * 28.0f, 240.0f, 24.0f };
    }
    RectL LayerDelBtn(int i) const {
        RectL r = LayerRow(i);
        return RectL{ r.x + r.w - 22.0f, r.y + 3.0f, 18.0f, 18.0f };
    }
    RectL tpl[4] = {
        {94, 652, 98, 24},
        {198, 652, 100, 24},
        {304, 652, 106, 24},
        {416, 652, 104, 24}
    };

    // Right Column Card 1: Master & Default Background (x 544..840, y 116..230)
    RectL cardMaster     = {544, 116, 296, 114};
    RectL toggleRegion   = {780, 127, 44, 24};
    RectL baseSeg        = {560, 188, 264, 30};
    RectL baseSdr        = {562, 190, 129, 26};
    RectL baseHdr        = {693, 190, 129, 26};

    // Right Column Card 2: Context Inspector (x 544..840, y 238..686)
    RectL cardInspector  = {544, 238, 296, 448};

    // Layer Inspector controls (no sub-tabs!)
    RectL modeSeg        = {560, 276, 264, 28};
    RectL modeOpt[3]     = { {561, 277, 86, 26}, {649, 277, 86, 26}, {737, 277, 86, 26} };
    RectL strengthLabel  = {560, 311, 200, 18};
    RectL strengthPill   = {772, 310, 52, 20};
    RectL sliderStrength = {560, 330, 264, 20};
    RectL featherLabel   = {560, 355, 200, 18};
    RectL featherPill    = {772, 354, 52, 20};
    RectL sliderFeather  = {560, 374, 264, 20};

    // Shape controls (y 404..504)
    RectL radiusLabel    = {560, 424, 200, 18};
    RectL radiusPill     = {772, 423, 52, 20};
    RectL sliderRadius   = {560, 442, 264, 18};
    RectL rotateLabel    = {560, 464, 200, 18};
    RectL rotatePill     = {764, 463, 60, 20};
    RectL sliderAngle    = {560, 482, 264, 18};
    RectL ellipseRotateLabel = {560, 430, 200, 18};
    RectL ellipseRotatePill  = {764, 429, 60, 20};
    RectL sliderEllipseAngle = {560, 450, 264, 20};
    RectL gradDir[4]     = { {560, 430, 63, 26}, {627, 430, 63, 26}, {694, 430, 63, 26}, {761, 430, 63, 26} };
    RectL gradInvert     = {560, 464, 264, 26};
    RectL polyQuick[3]   = { {560, 430, 84, 26}, {650, 430, 84, 26}, {740, 430, 84, 26} };
    RectL btnPolyPick    = {560, 464, 152, 26};
    RectL polyInfo       = {718, 464, 106, 26};

    // Smart Gate controls (y 512..676)
    RectL lumaLabel      = {560, 534, 200, 18};
    RectL lumaPill       = {768, 533, 56, 20};
    RectL sliderLuma     = {560, 554, 264, 18};
    RectL hueSwitch      = {560, 580, 38, 20};
    RectL hueToggleHit   = {560, 576, 146, 28};
    RectL hueLabel       = {604, 577, 102, 26};
    RectL btnEyedropper  = {712, 579, 54, 22};
    RectL huePill        = {772, 579, 52, 22};
    RectL rainbowBar     = {560, 606, 264, 18};
    RectL hueRangeLabel  = {560, 631, 200, 18};
    RectL hueRangePill   = {768, 630, 56, 20};
    RectL sliderHueRange = {560, 650, 264, 18};

    // Brush Inspector controls (shown when tool is 点亮笔 / 排除笔 / 橡皮)
    RectL btnClearBrush     = {754, 248, 70, 24};
    RectL brushSwitch       = {780, 284, 44, 24};
    RectL brushToggleHit    = {560, 280, 264, 30};
    RectL brushModeSeg      = {560, 318, 264, 28};
    RectL brushModeOpt[3]   = { {561, 319, 86, 26}, {649, 319, 86, 26}, {737, 319, 86, 26} };
    RectL brushSizeLabel    = {560, 326, 190, 18};
    RectL brushSizePill     = {768, 325, 56, 20};
    RectL sliderBrushSize   = {560, 346, 264, 20};
    RectL brushFeatherLabel = {560, 376, 190, 18};
    RectL brushFeatherPill  = {768, 375, 56, 20};
    RectL sliderBrushFeather = {560, 396, 264, 20};
    RectL brushStrengthLabel = {560, 426, 190, 18};
    RectL brushStrengthPill  = {768, 425, 56, 20};
    RectL sliderBrushStrength = {560, 446, 264, 20};
    RectL brushLumaLabel     = {560, 476, 190, 18};
    RectL brushLumaPill      = {768, 475, 56, 20};
    RectL sliderBrushLuma    = {560, 496, 264, 20};
    RectL btnBrushFullscreen = {560, 540, 264, 36};

    // v1.2.1 layer inspector sub-tabs + local colour panel
    RectL inspSubSeg         = {666, 249, 158, 24};
    RectL inspSubBasic       = {668, 251, 72, 20};
    RectL inspSubColor       = {742, 251, 80, 20};
    RectL sliderLcTemp       = {560, 342, 264, 20};
    RectL sliderLcContrast   = {560, 402, 264, 20};
    RectL sliderLcSaturation = {560, 462, 264, 20};
    RectL btnResetLc         = {560, 508, 264, 36};

    // v1.2.1 contextual brush clear buttons
    RectL btnClearChannel    = {648, 250, 92, 22};
    RectL btnClearAll        = {746, 250, 78, 22};

    // v1.2.1 Stage B: Magic Wand inspector controls
    RectL btnWandUndo        = {684, 250, 56, 22};
    RectL wandTargetSeg      = {560, 326, 264, 28};
    RectL wandTargetHdr      = {561, 327, 130, 26};
    RectL wandTargetSdr      = {693, 327, 130, 26};
    RectL wandScopeSeg       = {560, 376, 264, 28};
    RectL wandScopeContig    = {561, 377, 130, 26};
    RectL wandScopeGlobal    = {693, 377, 130, 26};
    RectL sliderWandTol      = {560, 434, 264, 20};
    RectL sliderWandFeather  = {560, 484, 264, 20};
    RectL btnWandFullscreen  = {560, 524, 264, 36};
};

// Dynamic header/tab/footer rects adapting cleanly to narrow (500px) and wide (860px) modes.
static RectL DynTabBarRect() {
    float w = (float)CurrentLogicalW() - 40.0f;
    return RectL{ 20.0f, 72.0f, w, 34.0f };
}
static RectL DynTabItemRect(int i) {
    RectL bar = DynTabBarRect();
    float innerW = bar.w - 6.0f;
    float itemW = (innerW - 4.0f) / 3.0f;
    return RectL{ bar.x + 3.0f + (float)i * (itemW + 2.0f), bar.y + 3.0f, itemW, 28.0f };
}
static RectL DynFooterRepairRect() { return RectL{ 20.0f, 698.0f, 86.0f, 34.0f }; }
static RectL DynFooterSaveRect()   { return RectL{ (float)CurrentLogicalW() - 194.0f, 698.0f, 102.0f, 34.0f }; }
static RectL DynFooterCloseRect()  { return RectL{ (float)CurrentLogicalW() - 84.0f, 698.0f, 64.0f, 34.0f }; }

// v1.2.1 multi-monitor strip: shown only when >= 2 active displays. When shown,
// the whole tab bar / content / footer is translated down by kMonShift so the
// existing layouts are never overlapped.
static const float kMonShift = 38.0f;
static float g_monShift = 0.0f;
static RectL g_monPills[8];
static int g_monPillCount = 0;
static RectL g_monCopyRect = {};

static void ComputeMonitorStrip() {
    g_monPillCount = 0;
    g_monCopyRect = RectL{ 0, 0, 0, 0 };
    g_monShift = 0.0f;
    if (!g_multiMon || g_monitors.empty()) return;
    g_monShift = kMonShift;
    const float winW = (float)CurrentLogicalW();
    const float left = 20.0f, right = winW - 20.0f, y = 72.0f, hgt = 34.0f, gap = 6.0f;
    const int n = (std::min)((int)g_monitors.size(), 8);
    const float copyW = 100.0f;
    const float copyX = right - copyW;
    g_monCopyRect = RectL{ copyX, y, copyW, hgt };
    const float pillsW = (copyX - gap) - left;
    float pillW = (pillsW - gap * (float)(n - 1)) / (float)n;
    if (pillW < 8.0f) pillW = 8.0f;
    for (int i = 0; i < n; ++i) g_monPills[i] = RectL{ left + (float)i * (pillW + gap), y, pillW, hgt };
    g_monPillCount = n;
}

static Layout g_L;
static LayoutV2 g_R;
static ControlId g_hover = CTL_NONE;
static ControlId g_drag = CTL_NONE;
static bool g_trackingMouse = false;
static DWORD g_lastDragSave = 0;

static int RegionCount() {
    int n = (int)g_cfg.regions.size();
    if (n < 1) n = 1;
    if (n > kMaxRegions) n = kMaxRegions;
    return n;
}

static void ClampActiveRegion() {
    int n = RegionCount();
    if (g_activeRegion < 0) g_activeRegion = 0;
    if (g_activeRegion >= n) g_activeRegion = n - 1;
}

static void EnsureRegions() {
    NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
}

static ControlId HitTest(float lx, float ly) {
    ComputeMonitorStrip();
    for (int i = 0; i < g_monPillCount; i++) {
        if (g_monPills[i].Contains(lx, ly)) return (ControlId)(CTL_MONITOR_0 + i);
    }
    if (g_monPillCount > 0 && g_monCopyRect.Contains(lx, ly)) return CTL_MON_COPY;
    ly -= g_monShift; // everything below is drawn inside the monitor-strip translation

    if (DynTabItemRect(0).Contains(lx, ly)) return CTL_TAB_HDR;
    if (DynTabItemRect(1).Contains(lx, ly)) return CTL_TAB_POST;
    if (DynTabItemRect(2).Contains(lx, ly)) return CTL_TAB_REGION;

    const float ox = lx - ((float)CurrentLogicalW() - 480.0f) * 0.5f;
    if (g_activeTab == 0) {
        if (g_L.toggleHdr.Contains(ox, ly)) return CTL_TOGGLE_HDR;
        if (g_L.preset0.Contains(ox, ly)) return CTL_PRESET_0;
        if (g_L.preset1.Contains(ox, ly)) return CTL_PRESET_1;
        if (g_L.preset2.Contains(ox, ly)) return CTL_PRESET_2;
        if (g_L.sliderContrast.Contains(ox, ly)) return CTL_SLIDER_CONTRAST;
        if (g_L.sliderSat.Contains(ox, ly)) return CTL_SLIDER_SAT;
        if (g_L.autoMg.Contains(ox, ly)) return CTL_AUTO_MG;
        if (!g_cfg.middleGrayAuto && g_L.sliderMg.Contains(ox, ly)) return CTL_SLIDER_MG;
        if (g_L.autoPeak.Contains(ox, ly)) return CTL_AUTO_PEAK;
        if (!g_cfg.peakAuto && g_L.sliderPeak.Contains(ox, ly)) return CTL_SLIDER_PEAK;
        if (g_L.btnRefreshWp.Contains(ox, ly)) return CTL_BTN_REFRESH_WP;
        if (!g_wpId.empty() && g_L.toggleWpHdr.Contains(ox, ly)) return CTL_TOGGLE_WP_HDR;
        if (!g_wpId.empty() && g_L.btnSaveProf.Contains(ox, ly)) return CTL_BTN_SAVE_PROFILE;
        if (g_wpHasProfile && g_L.btnClearProf.Contains(ox, ly)) return CTL_BTN_CLEAR_PROFILE;
    } else if (g_activeTab == 1) {
        if (g_L.btnResetPost.Contains(ox, ly)) return CTL_BTN_RESET_POST;
        if (g_L.togglePost.Contains(ox, ly)) return CTL_TOGGLE_POST;
        if (g_L.postSubBasic.Contains(ox, ly)) return CTL_POST_SUB_BASIC;
        if (g_L.postSubPro.Contains(ox, ly)) return CTL_POST_SUB_PRO;
        if (g_postSubTab == 0) {
            if (g_L.sliderRolloff.Contains(ox, ly)) return CTL_SLIDER_ROLLOFF;
            if (g_L.sliderShadow.Contains(ox, ly)) return CTL_SLIDER_SHADOW;
            if (g_L.toggleSkin.Contains(ox, ly)) return CTL_TOGGLE_SKIN;
            if (g_L.sliderVibrance.Contains(ox, ly)) return CTL_SLIDER_VIBRANCE;
            if (g_L.btnPickLut.Contains(ox, ly)) return CTL_BTN_PICK_LUT;
            if (!g_cfg.lutPath.empty() && g_L.btnClearLut.Contains(ox, ly)) return CTL_BTN_CLEAR_LUT;
            if (!g_cfg.lutPath.empty() && g_L.sliderLutStr.Contains(ox, ly)) return CTL_SLIDER_LUT_STR;
        } else {
            if (g_L.curveToggle.Contains(ox, ly)) return CTL_CURVE_TOGGLE;
            for (int i = 0; i < 4; i++) {
                if (g_L.curveChip[i].Contains(ox, ly)) return (ControlId)(CTL_CURVE_PRESET_0 + i);
            }
            if (g_L.curveGraph.Contains(ox, ly)) return CTL_CURVE_GRAPH;
            if (g_L.sliderWbTemp.Contains(ox, ly)) return CTL_SLIDER_WB_TEMP;
            if (g_L.sliderWbTint.Contains(ox, ly)) return CTL_SLIDER_WB_TINT;
            if (g_L.sliderBloomStrength.Contains(ox, ly)) return CTL_SLIDER_BLOOM_STRENGTH;
            if (g_L.sliderBloomThreshold.Contains(ox, ly)) return CTL_SLIDER_BLOOM_THRESHOLD;
            if (g_L.sliderBloomRadius.Contains(ox, ly)) return CTL_SLIDER_BLOOM_RADIUS;
        }
    } else {
        if (g_cfg.regions.empty()) return CTL_NONE;
        // Left: Tool Bar (9 tools)
        for (int i = 0; i < 9; i++) {
            if (g_R.ToolBtn(i).Contains(lx, ly)) return (ControlId)(CTL_TOOL_0 + i);
        }
        // Left: Canvas & Action Bar
        if (g_R.regionCanvas.Contains(lx, ly)) return CTL_CANVAS;
        if (g_R.btnScreenDraw.Contains(lx, ly)) return CTL_BTN_SCREEN_DRAW;
        if (g_R.btnGrabDesktop.Contains(lx, ly)) return CTL_BTN_GRAB_DESKTOP;
        if (g_R.chipShowBg.Contains(lx, ly)) return CTL_CHIP_SHOW_BG;
        if (g_R.chipBorder.Contains(lx, ly)) return CTL_REG_BORDER;
        if (g_R.btnResetRegion.Contains(lx, ly)) return CTL_BTN_RESET_REGION;

        // Left: Layers & Scene Templates
        const int n = (std::min)(RegionCount(), (int)g_cfg.regions.size());
        if (n < kMaxRegions && g_R.btnAddLayer.Contains(lx, ly)) return CTL_BTN_ADD_LAYER;
        if (n < kMaxRegions && g_R.btnDupLayer.Contains(lx, ly)) return CTL_BTN_DUP_LAYER;
        if (n > 1 && g_R.btnDelLayer.Contains(lx, ly)) return CTL_BTN_DEL_LAYER;
        if (g_activeRegion < n - 1 && g_R.btnLayerUp.Contains(lx, ly)) return CTL_BTN_LAYER_UP;
        if (g_activeRegion > 0 && g_R.btnLayerDown.Contains(lx, ly)) return CTL_BTN_LAYER_DOWN;
        for (int i = 0; i < n; i++) {
            if (n > 1 && g_R.LayerDelBtn(i).Contains(lx, ly)) return (ControlId)(CTL_LAYER_DEL_0 + i);
            if (g_R.LayerRow(i).Contains(lx, ly)) return (ControlId)(CTL_LAYER_0 + i);
        }
        for (int i = 0; i < 4; i++) {
            if (g_R.tpl[i].Contains(lx, ly)) return (ControlId)(CTL_TPL_SPLIT + i);
        }

        // Right: Master & Default Background
        if (g_R.toggleRegion.Contains(lx, ly)) return CTL_TOGGLE_REGION;
        if (g_R.baseSdr.Contains(lx, ly)) return CTL_REG_BASE_SDR;
        if (g_R.baseHdr.Contains(lx, ly)) return CTL_REG_BASE_HDR;

        // Right: Context Inspector (Wand vs Brush vs Layer)
        if (IsWandTool()) {
            if (!g_canvasMaskUndo.empty() && g_R.btnWandUndo.Contains(lx, ly)) return CTL_BTN_WAND_UNDO;
            if (g_R.btnClearAll.Contains(lx, ly)) return CTL_BTN_CLEAR_BRUSH_ALL;
            if (g_R.brushToggleHit.Contains(lx, ly)) return CTL_TOGGLE_BRUSH_ENABLED;
            if (g_R.wandTargetHdr.Contains(lx, ly)) return CTL_WAND_TARGET_HDR;
            if (g_R.wandTargetSdr.Contains(lx, ly)) return CTL_WAND_TARGET_SDR;
            if (g_R.wandScopeContig.Contains(lx, ly)) return CTL_WAND_CONTIGUOUS;
            if (g_R.wandScopeGlobal.Contains(lx, ly)) return CTL_WAND_GLOBAL;
            if (g_R.sliderWandTol.Contains(lx, ly)) return CTL_SLIDER_WAND_TOL;
            if (g_R.sliderWandFeather.Contains(lx, ly)) return CTL_SLIDER_WAND_FEATHER;
            if (g_R.btnWandFullscreen.Contains(lx, ly)) return CTL_BTN_WAND_FULLSCREEN;
        } else if (IsBrushTool()) {
            // Strictly contextual: each brush tool only exposes its own controls.
            if (g_R.btnClearAll.Contains(lx, ly)) return CTL_BTN_CLEAR_BRUSH_ALL;
            if (g_regionTool != TOOL_BRUSH_ERASE) {
                if (g_R.btnClearChannel.Contains(lx, ly)) return CTL_BTN_CLEAR_BRUSH_CHANNEL;
                if (g_R.brushToggleHit.Contains(lx, ly)) return CTL_TOGGLE_BRUSH_ENABLED;
                if (g_R.sliderBrushSize.Contains(lx, ly)) return CTL_SLIDER_BRUSH_SIZE;
                if (g_R.sliderBrushFeather.Contains(lx, ly)) return CTL_SLIDER_BRUSH_FEATHER;
                if (g_R.btnBrushFullscreen.Contains(lx, ly)) return CTL_BTN_FULLSCREEN_BRUSH;
                if (g_regionTool == TOOL_BRUSH_HDR) {
                    if (g_R.sliderBrushStrength.Contains(lx, ly)) return CTL_SLIDER_BRUSH_STRENGTH;
                    if (g_R.sliderBrushLuma.Contains(lx, ly)) return CTL_SLIDER_BRUSH_LUMA;
                } else if (g_regionTool == TOOL_BRUSH_SDR) {
                    if (g_R.sliderBrushStrength.Contains(lx, ly)) return CTL_SLIDER_BRUSH_EXCLUDE;
                }
            } else {
                if (g_R.sliderBrushSize.Contains(lx, ly)) return CTL_SLIDER_BRUSH_SIZE;
                if (g_R.sliderBrushFeather.Contains(lx, ly)) return CTL_SLIDER_BRUSH_FEATHER;
                if (g_R.btnBrushFullscreen.Contains(lx, ly)) return CTL_BTN_FULLSCREEN_BRUSH;
            }
        } else {
            ClampActiveRegion();
            const HdrRegion& a = g_cfg.regions[g_activeRegion];
            if (g_R.inspSubBasic.Contains(lx, ly)) return CTL_INSP_SUB_BASIC;
            if (g_R.inspSubColor.Contains(lx, ly)) return CTL_INSP_SUB_COLOR;
            if (g_inspSubTab == 1) {
                if (g_R.sliderLcTemp.Contains(lx, ly)) return CTL_SLIDER_REG_TEMP;
                if (g_R.sliderLcContrast.Contains(lx, ly)) return CTL_SLIDER_REG_CONTRAST;
                if (g_R.sliderLcSaturation.Contains(lx, ly)) return CTL_SLIDER_REG_SATURATION;
                if (g_R.btnResetLc.Contains(lx, ly)) return CTL_BTN_RESET_REG_COLOR;
                if (DynFooterRepairRect().Contains(lx, ly)) return CTL_BTN_REPAIR;
                if (DynFooterSaveRect().Contains(lx, ly)) return CTL_BTN_SAVE;
                if (DynFooterCloseRect().Contains(lx, ly)) return CTL_BTN_CLOSE;
                return CTL_NONE;
            }
            for (int i = 0; i < 3; i++) {
                if (g_R.modeOpt[i].Contains(lx, ly)) return (ControlId)(CTL_MODE_0 + i);
            }
            if (g_R.sliderStrength.Contains(lx, ly)) return CTL_SLIDER_STRENGTH;
            if (g_R.sliderFeather.Contains(lx, ly)) return CTL_SLIDER_FEATHER;

            if (a.shape == 0) {
                if (g_R.sliderRadius.Contains(lx, ly)) return CTL_SLIDER_RADIUS;
                if (g_R.sliderAngle.Contains(lx, ly)) return CTL_SLIDER_ANGLE;
            } else if (a.shape == 1) {
                if (g_R.sliderEllipseAngle.Contains(lx, ly)) return CTL_SLIDER_ANGLE;
            } else if (a.shape == 2) {
                for (int i = 0; i < 4; i++) {
                    if (g_R.gradDir[i].Contains(lx, ly)) return (ControlId)(CTL_GRAD_UP + i);
                }
                if (g_R.gradInvert.Contains(lx, ly)) return CTL_GRAD_INVERT;
            } else if (a.shape == 3) {
                for (int i = 0; i < 3; i++) {
                    if (g_R.polyQuick[i].Contains(lx, ly)) return (ControlId)(CTL_POLY_TRI + i);
                }
                if (g_R.btnPolyPick.Contains(lx, ly)) return CTL_BTN_POLY_PICK;
            }

            if (g_R.sliderLuma.Contains(lx, ly)) return CTL_SLIDER_LUMA;
            if (g_R.btnEyedropper.Contains(lx, ly)) return CTL_BTN_EYEDROPPER;
            if (g_R.hueToggleHit.Contains(lx, ly)) return CTL_TOGGLE_HUE;
            if (g_R.rainbowBar.Contains(lx, ly)) return CTL_SLIDER_HUE_CENTER;
            if (g_R.sliderHueRange.Contains(lx, ly)) return CTL_SLIDER_HUE_RANGE;
        }
    }

    if (DynFooterRepairRect().Contains(lx, ly)) return CTL_BTN_REPAIR;
    if (DynFooterSaveRect().Contains(lx, ly)) return CTL_BTN_SAVE;
    if (DynFooterCloseRect().Contains(lx, ly)) return CTL_BTN_CLOSE;
    return CTL_NONE;
}

// `lx` must be in the coordinate space of the slider's own Layout rect
// (callers use SliderInputX() for that).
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
        if (std::abs(v) <= 2) v = 0;
        g_cfg.shadowLift = v;
        if (v != 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_VIBRANCE) {
        int v = ClampI((int)std::round(-100.0f + frac(g_L.sliderVibrance) * 200.0f), -100, 100);
        if (std::abs(v) <= 3) v = 0;
        g_cfg.vibrance = v;
        if (v != 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_LUT_STR) {
        g_cfg.lutStrength = ClampI((int)std::round(frac(g_L.sliderLutStr) * 100.0f), 0, 100);
    } else if (ctl == CTL_SLIDER_WB_TEMP) {
        int v = ClampI((int)std::round(-50.0f + frac(g_L.sliderWbTemp) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        g_cfg.whiteBalanceTemp = v;
        if (v != 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_WB_TINT) {
        int v = ClampI((int)std::round(-50.0f + frac(g_L.sliderWbTint) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        g_cfg.whiteBalanceTint = v;
        if (v != 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_BLOOM_STRENGTH) {
        g_cfg.bloomStrength = ClampI((int)std::round(frac(g_L.sliderBloomStrength) * 100.0f), 0, 100);
        if (g_cfg.bloomStrength > 0) g_cfg.postEnabled = true;
    } else if (ctl == CTL_SLIDER_BLOOM_THRESHOLD) {
        g_cfg.bloomThreshold = ClampI((int)std::round(100.0f + frac(g_L.sliderBloomThreshold) * 200.0f), 100, 300);
    } else if (ctl == CTL_SLIDER_BLOOM_RADIUS) {
        g_cfg.bloomRadius = ClampI((int)std::round(10.0f + frac(g_L.sliderBloomRadius) * 90.0f), 10, 100);
    } else if (ctl == CTL_SLIDER_STRENGTH) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        HdrRegion& a = g_cfg.regions[g_activeRegion];
        int mx = (int)MaxRegionStrength(a.mode);
        a.strength = (double)ClampI((int)std::round(frac(g_R.sliderStrength) * (float)mx), 0, mx);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_FEATHER) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        g_cfg.regions[g_activeRegion].feather = (double)ClampI((int)std::round(frac(g_R.sliderFeather) * 20.0f), 0, 20);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_RADIUS) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        g_cfg.regions[g_activeRegion].radius = (double)ClampI((int)std::round(frac(g_R.sliderRadius) * 100.0f), 0, 100);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_ANGLE) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        HdrRegion& a = g_cfg.regions[g_activeRegion];
        const RectL& sr = (a.shape == 1) ? g_R.sliderEllipseAngle : g_R.sliderAngle;
        int ang = ClampI((int)std::round(-180.0f + frac(sr) * 360.0f), -180, 180);
        if (std::abs(ang) <= 3) ang = 0; // Gentle snap to 0°
        a.angle = (double)ang;
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_LUMA) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        g_cfg.regions[g_activeRegion].lumaMin = (double)ClampI((int)std::round(frac(g_R.sliderLuma) * 95.0f), 0, 95);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_HUE_CENTER) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        g_cfg.regions[g_activeRegion].hueCenter = (double)ClampI((int)std::round(frac(g_R.rainbowBar) * 360.0f), 0, 360);
        g_cfg.regions[g_activeRegion].hueEnabled = true; // dragging rainbow bar auto-enables hue lock
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_HUE_RANGE) {
        if (g_cfg.regions.empty()) return;
        ClampActiveRegion();
        g_cfg.regions[g_activeRegion].hueRange = (double)ClampI((int)std::round(5.0f + frac(g_R.sliderHueRange) * 85.0f), 5, 90);
        g_cfg.regions[g_activeRegion].hueEnabled = true;
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_BRUSH_SIZE) {
        g_brushRadius = ClampI((int)std::round(4.0f + frac(g_R.sliderBrushSize) * 116.0f), 4, 120);
    } else if (ctl == CTL_SLIDER_BRUSH_FEATHER) {
        g_brushFeather = ClampI((int)std::round(frac(g_R.sliderBrushFeather) * 100.0f), 0, 100);
    } else if (ctl == CTL_SLIDER_BRUSH_STRENGTH) {
        g_cfg.regionBrushStrength = ClampI((int)std::round(frac(g_R.sliderBrushStrength) * 150.0f), 0, 150);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_BRUSH_LUMA) {
        g_cfg.regionBrushLumaMin = ClampI((int)std::round(frac(g_R.sliderBrushLuma) * 95.0f), 0, 95);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_WAND_TOL) {
        g_wandTolerance = ClampI((int)std::round(5.0f + frac(g_R.sliderWandTol) * 55.0f), 5, 60);
    } else if (ctl == CTL_SLIDER_WAND_FEATHER) {
        g_wandFeather = ClampI((int)std::round(frac(g_R.sliderWandFeather) * 4.0f), 0, 4);
    } else if (ctl == CTL_SLIDER_BRUSH_EXCLUDE) {
        g_cfg.regionBrushExcludeStrength = ClampI((int)std::round(frac(g_R.sliderBrushStrength) * 100.0f), 0, 100);
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_REG_TEMP) {
        if (g_cfg.regions.empty()) NormalizeRegions(g_cfg.regions);
        ClampActiveRegion();
        int v = ClampI((int)std::round(-50.0f + frac(g_R.sliderLcTemp) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        g_cfg.regions[g_activeRegion].temp = v;
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_REG_CONTRAST) {
        if (g_cfg.regions.empty()) NormalizeRegions(g_cfg.regions);
        ClampActiveRegion();
        int v = ClampI((int)std::round(-50.0f + frac(g_R.sliderLcContrast) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        g_cfg.regions[g_activeRegion].contrast = v;
        g_cfg.regionEnabled = true;
    } else if (ctl == CTL_SLIDER_REG_SATURATION) {
        if (g_cfg.regions.empty()) NormalizeRegions(g_cfg.regions);
        ClampActiveRegion();
        int v = ClampI((int)std::round(-50.0f + frac(g_R.sliderLcSaturation) * 100.0f), -50, 50);
        if (std::abs(v) <= 1) v = 0;
        g_cfg.regions[g_activeRegion].saturation = v;
        g_cfg.regionEnabled = true;
    }

    DWORD now = GetTickCount();
    if (liveSave && (now - g_lastDragSave > 200)) {
        g_lastDragSave = now;
        SaveCurrentSettings();
    }
}

// 5-point curve editor hit testing / dragging (coordinates are in the Tab 1
// layout space, i.e. already shifted by kTabShift and the monitor strip).
static int CurvePointHitTest(float ox, float cy) {
    const RectL& r = g_L.curveGraph;
    for (int i = 0; i < 5; ++i) {
        const float px = r.x + r.w * (float)i / 4.0f;
        const float py = r.y + r.h * (1.0f - (float)g_cfg.curvePoints[i]);
        const float dx = ox - px, dy = cy - py;
        if (dx * dx + dy * dy <= 13.0f * 13.0f) return i;
    }
    return -1;
}

static void CurveDragMove(float ox, float cy) {
    (void)ox; // only vertical dragging is allowed; x positions are fixed
    if (g_curveDragPoint < 0 || g_curveDragPoint > 4) return;
    const RectL& r = g_L.curveGraph;
    double y = 1.0 - ((double)cy - (double)r.y) / (double)r.h;
    y = ClampD(y, 0.0, 1.0);
    const double lo = (g_curveDragPoint > 0) ? g_cfg.curvePoints[g_curveDragPoint - 1] : 0.0;
    const double hi = (g_curveDragPoint < 4) ? g_cfg.curvePoints[g_curveDragPoint + 1] : 1.0;
    g_cfg.curvePoints[g_curveDragPoint] = ClampD(y, lo, hi);
    g_cfg.curveEnabled = true;
    g_cfg.postEnabled = true;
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

static void DrawTextRight(Graphics& g, const std::wstring& txt, const Font& font, const Color& col,
                          float lx, float ly, float lw, float lh) {
    SolidBrush br(col);
    StringFormat sf;
    sf.SetAlignment(StringAlignmentFar);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    RectF r(S(lx), S(ly), S(lw), S(lh));
    g.DrawString(txt.c_str(), -1, &font, r, &sf, &br);
}

// ---------------- HdrRegion canvas helpers & direct manipulation ----------------
static Color ModeColor(int mode) {
    if (mode == 1) return Color(255, 245, 158, 11); // amber  #F59E0B  SDR exclude
    if (mode == 2) return Color(255, 96, 165, 250); // sky    #60A5FA  eye-care dim
    return Color(255, 118, 185, 0);                 // nvidia #76B900  HDR enhance
}

static const wchar_t* ModeNameLong(int mode) {
    return mode == 1 ? L"SDR 排除" : (mode == 2 ? L"护眼压暗" : L"HDR 增强");
}
static const wchar_t* ShapeName(int shape) {
    switch (shape) {
    case 1: return L"椭圆";
    case 2: return L"渐变";
    case 3: return L"多边形";
    default: return L"矩形";
    }
}
static double DegToRad(double d) { return d * 3.14159265358979323846 / 180.0; }

// Positive angle = clockwise on screen (y grows downwards).
static void RotateVec(float& x, float& y, double angleDeg) {
    float c = (float)std::cos(DegToRad(angleDeg));
    float s = (float)std::sin(DegToRad(angleDeg));
    float nx = x * c - y * s;
    float ny = x * s + y * c;
    x = nx; y = ny;
}
static void RotateVecInv(float& x, float& y, double angleDeg) {
    float c = (float)std::cos(DegToRad(angleDeg));
    float s = (float)std::sin(DegToRad(angleDeg));
    float nx = x * c + y * s;
    float ny = -x * s + y * c;
    x = nx; y = ny;
}

static void CanvasNormToLog(double nx, double ny, float& lx, float& ly) {
    const RectL& cv = g_R.regionCanvas;
    lx = cv.x + (float)(nx * cv.w);
    ly = cv.y + (float)(ny * cv.h);
}
static PointF CanvasNormToDev(double nx, double ny) {
    const RectL& cv = g_R.regionCanvas;
    return PointF(S(cv.x + (float)(nx * cv.w)), S(cv.y + (float)(ny * cv.h)));
}
static void RegionCenterNorm(const HdrRegion& r, double& cx, double& cy) {
    if (r.shape == 2) {
        cx = (r.x + r.w) * 0.5;
        cy = (r.y + r.h) * 0.5;
    } else if (r.shape == 3 && !r.pts.empty()) {
        double minx = 1.0, miny = 1.0, maxx = 0.0, maxy = 0.0;
        for (const auto& p : r.pts) {
            minx = (std::min)(minx, p.x);
            miny = (std::min)(miny, p.y);
            maxx = (std::max)(maxx, p.x);
            maxy = (std::max)(maxy, p.y);
        }
        cx = (minx + maxx) * 0.5;
        cy = (miny + maxy) * 0.5;
    } else {
        cx = r.x + r.w * 0.5;
        cy = r.y + r.h * 0.5;
    }
}

// Handle indices: 0 TL, 1 TR, 2 BR, 3 BL, 4 top-mid, 5 right-mid, 6 bottom-mid, 7 left-mid.
// 8 = rotation knob. Bitmask per handle: 1 = left edge, 2 = right edge, 4 = top edge, 8 = bottom edge.
static const int kHandleMasks[8] = { 1 | 4, 2 | 4, 2 | 8, 1 | 8, 4, 2, 8, 1 };

static void HandlePointLog(const HdrRegion& r, int idx, float& lx, float& ly) {
    const RectL& cv = g_R.regionCanvas;
    double cnx, cny;
    RegionCenterNorm(r, cnx, cny);
    float cx = cv.x + (float)(cnx * cv.w);
    float cy = cv.y + (float)(cny * cv.h);
    float hw = (float)(r.w * cv.w * 0.5);
    float hh = (float)(r.h * cv.h * 0.5);
    float ox = 0.0f, oy = 0.0f;
    switch (idx) {
    case 0: ox = -hw; oy = -hh; break;
    case 1: ox = hw;  oy = -hh; break;
    case 2: ox = hw;  oy = hh;  break;
    case 3: ox = -hw; oy = hh;  break;
    case 4: ox = 0.0f; oy = -hh; break;
    case 5: ox = hw;  oy = 0.0f; break;
    case 6: ox = 0.0f; oy = hh;  break;
    case 7: ox = -hw; oy = 0.0f; break;
    default: ox = 0.0f; oy = -hh - 22.0f; break; // rotation knob
    }
    RotateVec(ox, oy, r.angle);
    lx = cx + ox;
    ly = cy + oy;
    if (idx == 8) {
        // Keep the rotation knob reachable even when the layer touches a canvas edge.
        lx = (std::max)(cv.x + 12.0f, (std::min)(lx, cv.x + cv.w - 12.0f));
        ly = (std::max)(cv.y + 12.0f, (std::min)(ly, cv.y + cv.h - 12.0f));
    }
}

static void GradientPointLog(const HdrRegion& r, bool endPoint, float& lx, float& ly) {
    CanvasNormToLog(endPoint ? r.w : r.x, endPoint ? r.h : r.y, lx, ly);
}
static void PolygonVertexLog(const HdrRegion& r, int idx, float& lx, float& ly) {
    if (idx < 0 || idx >= (int)r.pts.size()) { lx = ly = 0.0f; return; }
    CanvasNormToLog(r.pts[idx].x, r.pts[idx].y, lx, ly);
}

// Control hit codes: 0..7 resize handles, 8 rotation knob, 20/21 gradient p0/p1, 30+i polygon vertex i.
static int HitCanvasControl(const HdrRegion& r, float lx, float ly) {
    if (r.shape == 0 || r.shape == 1) {
        for (int i = 0; i < 8; ++i) {
            float px, py;
            HandlePointLog(r, i, px, py);
            if (std::fabs(lx - px) <= 7.5f && std::fabs(ly - py) <= 7.5f) return i;
        }
        float rx, ry;
        HandlePointLog(r, 8, rx, ry);
        if (std::fabs(lx - rx) <= 8.0f && std::fabs(ly - ry) <= 8.0f) return 8;
        return -1;
    }
    if (r.shape == 2) {
        float ax, ay, bx, by;
        GradientPointLog(r, false, ax, ay);
        GradientPointLog(r, true, bx, by);
        if (std::sqrt((lx - ax) * (lx - ax) + (ly - ay) * (ly - ay)) <= 9.5f) return 20;
        if (std::sqrt((lx - bx) * (lx - bx) + (ly - by) * (ly - by)) <= 9.5f) return 21;
        return -1;
    }
    if (r.shape == 3) {
        for (int i = 0; i < (int)r.pts.size() && i < kMaxPolyPts; ++i) {
            float px, py;
            PolygonVertexLog(r, i, px, py);
            if (std::sqrt((lx - px) * (lx - px) + (ly - py) * (ly - py)) <= 8.0f) return 30 + i;
        }
    }
    return -1;
}

static bool PointInRegionLog(const HdrRegion& r, float lx, float ly) {
    const RectL& cv = g_R.regionCanvas;
    if (r.shape == 0 || r.shape == 1) {
        double cnx, cny;
        RegionCenterNorm(r, cnx, cny);
        double dx = lx - (cv.x + cnx * cv.w);
        double dy = ly - (cv.y + cny * cv.h);
        float fdx = (float)dx, fdy = (float)dy;
        RotateVecInv(fdx, fdy, r.angle);
        float hw = (float)(r.w * cv.w * 0.5);
        float hh = (float)(r.h * cv.h * 0.5);
        if (r.shape == 0) return std::fabs(fdx) <= hw && std::fabs(fdy) <= hh;
        float ex = fdx / (hw > 0.001f ? hw : 0.001f);
        float ey = fdy / (hh > 0.001f ? hh : 0.001f);
        return ex * ex + ey * ey <= 1.0f;
    }
    if (r.shape == 2) {
        double aspect = cv.w / (double)cv.h;
        double px = (lx - cv.x) / (double)cv.w * aspect;
        double py = (ly - cv.y) / (double)cv.h;
        double ax = r.x * aspect, ay = r.y;
        double bx = r.w * aspect, by = r.h;
        double vx = bx - ax, vy = by - ay;
        double len2 = vx * vx + vy * vy;
        double t = len2 > 1e-9 ? ((px - ax) * vx + (py - ay) * vy) / len2 : 0.0;
        t = (std::max)(0.0, (std::min)(1.0, t));
        double qx = ax + vx * t, qy = ay + vy * t;
        double d = std::sqrt((px - qx) * (px - qx) + (py - qy) * (py - qy));
        return d <= 0.075;
    }
    if (r.shape == 3) {
        int n = (std::min)((int)r.pts.size(), kMaxPolyPts);
        if (n < 3) return false;
        double nx = (lx - cv.x) / (double)cv.w;
        double ny = (ly - cv.y) / (double)cv.h;
        bool inside = false;
        for (int i = 0, j = n - 1; i < n; j = i++) {
            double xi = r.pts[i].x, yi = r.pts[i].y;
            double xj = r.pts[j].x, yj = r.pts[j].y;
            if (((yi > ny) != (yj > ny)) && (nx < (xj - xi) * (ny - yi) / (yj - yi) + xi)) inside = !inside;
        }
        return inside;
    }
    return false;
}

static int HitPolygonEdgeLog(const HdrRegion& r, float lx, float ly) {
    int n = (std::min)((int)r.pts.size(), kMaxPolyPts);
    if (n < 3) return -1;
    const RectL& cv = g_R.regionCanvas;
    int best = -1;
    float bestD = 6.5f;
    for (int i = 0; i < n; ++i) {
        int j = (i + 1) % n;
        float ax = cv.x + (float)(r.pts[i].x * cv.w), ay = cv.y + (float)(r.pts[i].y * cv.h);
        float bx = cv.x + (float)(r.pts[j].x * cv.w), by = cv.y + (float)(r.pts[j].y * cv.h);
        float vx = bx - ax, vy = by - ay;
        float len2 = vx * vx + vy * vy;
        float t = len2 > 1e-6f ? ((lx - ax) * vx + (ly - ay) * vy) / len2 : 0.0f;
        t = (std::max)(0.0f, (std::min)(1.0f, t));
        float qx = ax + vx * t, qy = ay + vy * t;
        float d = std::sqrt((lx - qx) * (lx - qx) + (ly - qy) * (ly - qy));
        if (d < bestD) { bestD = d; best = i; }
    }
    return best;
}

static LPCWSTR CanvasCursorId(float lx, float ly) {
    if (g_eyedropperActive || IsWandTool() || IsBrushTool()) return IDC_CROSS;
    if (g_cfg.regions.empty()) return IDC_CROSS;
    ClampActiveRegion();
    int code = HitCanvasControl(g_cfg.regions[g_activeRegion], lx, ly);
    if (code >= 0 && code < 8) {
        switch (code) {
        case 0: case 2: return IDC_SIZENWSE;
        case 1: case 3: return IDC_SIZENESW;
        case 4: case 6: return IDC_SIZENS;
        default: return IDC_SIZEWE;
        }
    }
    if (code == 8) return IDC_HAND;
    if (code >= 20) return IDC_HAND;
    for (int i = (int)g_cfg.regions.size() - 1; i >= 0; --i) {
        if (PointInRegionLog(g_cfg.regions[i], lx, ly)) return IDC_SIZEALL;
    }
    return IDC_CROSS;
}

static int CanvasHoverCode(float lx, float ly) {
    if (g_eyedropperActive || IsWandTool() || IsBrushTool() || g_cfg.regions.empty()) return -1;
    ClampActiveRegion();
    return HitCanvasControl(g_cfg.regions[g_activeRegion], lx, ly);
}

// ---------------- Canvas editor state / mouse interaction ----------------
enum CanvasDragMode {
    CD_NONE = 0, CD_MOVE, CD_RESIZE, CD_ROTATE, CD_GRAD_P0, CD_GRAD_P1,
    CD_VERTEX, CD_DRAW, CD_DRAW_GRAD, CD_BRUSH
};

static int g_canvasMode = CD_NONE;
static int g_canvasHandle = -1;       // handle / vertex / gradient-end index
static int g_canvasHoverCode = -1;    // code returned by HitCanvasControl()
static float g_canvasStartNx = 0.0f, g_canvasStartNy = 0.0f;
static float g_canvasStartLx = 0.0f, g_canvasStartLy = 0.0f;
static HdrRegion g_canvasOrig;
static DWORD g_canvasLastSave = 0;
static bool g_canvasMoved = false;
static DWORD g_canvasLastClickTick = 0;
static float g_canvasLastClickLx = 0.0f, g_canvasLastClickLy = 0.0f;
// Brush-on-canvas stroke (inspector tab 4)
static int g_canvasBrushMode = 0;
static float g_canvasBrushLastX = 0.0f, g_canvasBrushLastY = 0.0f;

static void CanvasMouseDown(HWND hwnd, float lx, float ly, bool right) {
    if (g_cfg.regions.empty()) NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
    const RectL& cv = g_R.regionCanvas;
    const float nx = (std::max)(0.0f, (std::min)(1.0f, (lx - cv.x) / cv.w));
    const float ny = (std::max)(0.0f, (std::min)(1.0f, (ly - cv.y) / cv.h));

    if (g_eyedropperActive) {
        if (right) {
            g_eyedropperActive = false;
            if (hwnd) ShowToast(hwnd, L"已退出吸管取色");
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        EnsureWallpaperBackdrop();
        if (!g_wpBgBmp) {
            if (hwnd) ShowToast(hwnd, L"当前画布无壁纸底图，请先点「抓取桌面底图」或「全屏对着桌面画」");
            return;
        }
        uint8_t r8 = 0, g8 = 0, b8 = 0;
        if (SampleBitmapAvgRgb(g_wpBgBmp, nx, ny, r8, g8, b8)) {
            double sat = 0.0;
            double hue = RgbToHueDeg(r8, g8, b8, &sat);
            HdrRegion& a = g_cfg.regions[g_activeRegion];
            a.hueCenter = std::round(hue);
            a.hueEnabled = true;
            g_cfg.regionEnabled = true;
            g_eyedropperActive = false;
            SaveCurrentSettings();
            wchar_t msg[96];
            if (sat < 0.10) swprintf_s(msg, L"✓ 已吸取色相 %d°（偏低饱和灰白，可适当调大容差）", (int)std::lround(hue));
            else swprintf_s(msg, L"✓ 已吸取色相 %d° 并开启色相锁定", (int)std::lround(hue));
            if (hwnd) ShowToast(hwnd, msg);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return;
    }

    if (IsWandTool()) {
        if (right) return;
        EnsureWallpaperBackdrop();
        if (!g_wpBgBmp) {
            if (hwnd) ShowToast(hwnd, L"请先点「抓取桌面底图」或使用「全屏魔棒点选」");
            return;
        }
        EnsureBrushLoaded();
        EnsureMaskFileNameW();
        PushCanvasMaskUndo();
        int cnt = ApplyMagicWandOnBitmap(g_wpBgBmp, g_brushMask, nx, ny,
                                         g_wandTarget, g_wandTolerance, g_wandContiguous, g_wandFeather);
        if (cnt > 0) {
            g_cfg.regionEnabled = true;
            bool ok = CommitBrushMask();
            int pct = ClampI((int)std::lround(100.0 * (double)cnt / (double)(kMaskW * kMaskH)), 1, 100);
            wchar_t msg[128];
            swprintf_s(msg, L"✓ 魔棒已%s %d%% 画面（Ctrl+Z 可撤销）",
                       g_wandTarget == 0 ? L"点亮" : L"排除", pct);
            if (hwnd) ShowToast(hwnd, ok ? msg : L"写入蒙版失败");
        } else {
            if (!g_canvasMaskUndo.empty()) g_canvasMaskUndo.pop_back();
            if (hwnd) ShowToast(hwnd, L"未匹配到区域，请适当调大容差");
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    if (IsBrushTool()) {
        // Brush tool: left paints with active brush tool mode, right is a quick eraser.
        EnsureBrushLoaded();
        EnsureMaskFileNameW(); // allocate the default basename on first use (file written on mouse-up)
        PushCanvasMaskUndo();
        g_canvasMode = CD_BRUSH;
        g_canvasHandle = -1;
        g_canvasBrushMode = right ? 2 : g_brushMode;
        g_canvasBrushLastX = nx * kMaskW;
        g_canvasBrushLastY = ny * kMaskH;
        StampMaskCircle(g_brushMask, g_canvasBrushLastX, g_canvasBrushLastY, g_canvasBrushMode,
                        (float)g_brushRadius, (float)g_brushFeather / 100.0f);
        g_canvasMoved = true;
        g_canvasLastSave = 0;
        g_canvasOrig = g_cfg.regions[g_activeRegion];
        g_drag = CTL_CANVAS;
        SetCapture(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    DWORD now = GetTickCount();
    bool dbl = (g_canvasLastClickTick != 0 &&
                now - g_canvasLastClickTick <= (DWORD)GetDoubleClickTime() &&
                std::fabs(lx - g_canvasLastClickLx) <= 5.0f && std::fabs(ly - g_canvasLastClickLy) <= 5.0f);
    g_canvasLastClickTick = now;
    g_canvasLastClickLx = lx;
    g_canvasLastClickLy = ly;

    HdrRegion& activeRegion = g_cfg.regions[g_activeRegion];
    if (!right && dbl && activeRegion.shape == 3) {
        int edge = HitPolygonEdgeLog(activeRegion, lx, ly);
        if (edge >= 0 && (int)activeRegion.pts.size() < kMaxPolyPts) {
            int n = (int)activeRegion.pts.size();
            int j = (edge + 1) % n;
            PtNorm mid((activeRegion.pts[edge].x + activeRegion.pts[j].x) * 0.5,
                       (activeRegion.pts[edge].y + activeRegion.pts[j].y) * 0.5);
            activeRegion.pts.insert(activeRegion.pts.begin() + edge + 1, mid);
            activeRegion = SanitizeRegion(activeRegion);
            g_canvasLastClickTick = 0;
            g_canvasHoverCode = -1;
            SaveCurrentSettings();
            if (hwnd) ShowToast(hwnd, L"✓ 已在多边形边上添加顶点");
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
    }

    if (right) {
        if (activeRegion.shape == 3) {
            int code = HitCanvasControl(activeRegion, lx, ly);
            if (code >= 30) {
                int vi = code - 30;
                if (vi >= 0 && vi < (int)activeRegion.pts.size()) {
                    if ((int)activeRegion.pts.size() > 3) {
                        activeRegion.pts.erase(activeRegion.pts.begin() + vi);
                        activeRegion = SanitizeRegion(activeRegion);
                        g_canvasHoverCode = -1;
                        SaveCurrentSettings();
                        if (hwnd) ShowToast(hwnd, L"✓ 已删除多边形顶点");
                    } else if (hwnd) {
                        ShowToast(hwnd, L"多边形至少需要 3 个顶点");
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
        }
        return;
    }

    int code = HitCanvasControl(activeRegion, lx, ly);
    g_canvasOrig = activeRegion;
    g_canvasHoverCode = code;
    if (code >= 0) {
        if (code < 8) { g_canvasMode = CD_RESIZE; g_canvasHandle = code; }
        else if (code == 8) { g_canvasMode = CD_ROTATE; g_canvasHandle = 8; }
        else if (code == 20) { g_canvasMode = CD_GRAD_P0; g_canvasHandle = 0; }
        else if (code == 21) { g_canvasMode = CD_GRAD_P1; g_canvasHandle = 1; }
        else { g_canvasMode = CD_VERTEX; g_canvasHandle = code - 30; }
    } else {
        int hitIdx = -1;
        for (int i = (int)g_cfg.regions.size() - 1; i >= 0; --i) {
            if (PointInRegionLog(g_cfg.regions[i], lx, ly)) { hitIdx = i; break; }
        }
        if (hitIdx >= 0) {
            g_activeRegion = hitIdx;
            g_canvasOrig = g_cfg.regions[hitIdx];
            g_canvasMode = CD_MOVE;
            g_canvasHandle = -1;
        } else if (activeRegion.shape == 0 || activeRegion.shape == 1) {
            g_canvasMode = CD_DRAW;
            g_canvasHandle = -1;
        } else if (activeRegion.shape == 2) {
            g_canvasMode = CD_DRAW_GRAD;
            g_canvasHandle = -1;
        } else {
            g_canvasHandle = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
    }
    g_canvasStartNx = nx;
    g_canvasStartNy = ny;
    g_canvasStartLx = lx;
    g_canvasStartLy = ly;
    g_canvasMoved = false;
    g_canvasLastSave = 0;
    g_drag = CTL_CANVAS;
    SetCapture(hwnd);
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void CanvasMouseMove(float lx, float ly) {
    if (g_canvasMode == CD_NONE) return;
    const RectL& cv = g_R.regionCanvas;
    const float nx = (std::max)(0.0f, (std::min)(1.0f, (lx - cv.x) / cv.w));
    const float ny = (std::max)(0.0f, (std::min)(1.0f, (ly - cv.y) / cv.h));

    if (g_canvasMode == CD_BRUSH) {
        float mx = nx * kMaskW;
        float my = ny * kMaskH;
        StampMaskSegment(g_brushMask, g_canvasBrushLastX, g_canvasBrushLastY, mx, my, g_canvasBrushMode,
                         (float)g_brushRadius, (float)g_brushFeather / 100.0f);
        g_canvasBrushLastX = mx;
        g_canvasBrushLastY = my;
        g_canvasMoved = true;
        return;
    }

    if (g_cfg.regions.empty()) return;
    ClampActiveRegion();
    if (std::fabs(lx - g_canvasStartLx) > 2.0f || std::fabs(ly - g_canvasStartLy) > 2.0f) g_canvasMoved = true;
    if (!g_canvasMoved) return;

    const HdrRegion& o = g_canvasOrig;
    const double dx = (double)nx - (double)g_canvasStartNx;
    const double dy = (double)ny - (double)g_canvasStartNy;
    HdrRegion nr = o;
    switch (g_canvasMode) {
    case CD_MOVE: {
        if (o.shape == 0 || o.shape == 1) {
            double x = (std::max)(0.0, (std::min)(o.x + dx, 1.0 - o.w));
            double y = (std::max)(0.0, (std::min)(o.y + dy, 1.0 - o.h));
            nr.x = x;
            nr.y = y;
        } else if (o.shape == 2) {
            double dxMin = -(std::min)(o.x, o.w), dxMax = 1.0 - (std::max)(o.x, o.w);
            double dyMin = -(std::min)(o.y, o.h), dyMax = 1.0 - (std::max)(o.y, o.h);
            double cdx = ClampD(dx, dxMin, dxMax), cdy = ClampD(dy, dyMin, dyMax);
            nr.x = o.x + cdx;
            nr.w = o.w + cdx;
            nr.y = o.y + cdy;
            nr.h = o.h + cdy;
        } else if (o.shape == 3 && !o.pts.empty()) {
            double minx = 1.0, miny = 1.0, maxx = 0.0, maxy = 0.0;
            for (const auto& p : o.pts) {
                minx = (std::min)(minx, p.x);
                miny = (std::min)(miny, p.y);
                maxx = (std::max)(maxx, p.x);
                maxy = (std::max)(maxy, p.y);
            }
            double cdx = ClampD(dx, -minx, 1.0 - maxx);
            double cdy = ClampD(dy, -miny, 1.0 - maxy);
            for (auto& p : nr.pts) { p.x += cdx; p.y += cdy; }
        }
        break;
    }
    case CD_RESIZE: {
        if (g_canvasHandle < 0 || g_canvasHandle >= 8) break;
        double cnx, cny;
        RegionCenterNorm(o, cnx, cny);
        float cx = cv.x + (float)(cnx * cv.w);
        float cy = cv.y + (float)(cny * cv.h);
        float plx = lx - cx, ply = ly - cy;
        RotateVecInv(plx, ply, o.angle);
        float hw = (float)(o.w * cv.w * 0.5);
        float hh = (float)(o.h * cv.h * 0.5);
        float minW = (float)kMinRegionSize * cv.w;
        float minH = (float)kMinRegionSize * cv.h;
        float L = -hw, R = hw, T = -hh, B = hh;
        int m = kHandleMasks[g_canvasHandle];
        if (m & 1) L = (std::min)(plx, R - minW);
        if (m & 2) R = (std::max)(plx, L + minW);
        if (m & 4) T = (std::min)(ply, B - minH);
        if (m & 8) B = (std::max)(ply, T + minH);
        float lcx = (L + R) * 0.5f, lcy = (T + B) * 0.5f;
        RotateVec(lcx, lcy, o.angle);
        float ncx = cx + lcx, ncy = cy + lcy;
        float nhw = (R - L) * 0.5f, nhh = (B - T) * 0.5f;
        nr.x = (ncx - nhw - cv.x) / cv.w;
        nr.y = (ncy - nhh - cv.y) / cv.h;
        nr.w = 2.0 * nhw / cv.w;
        nr.h = 2.0 * nhh / cv.h;
        nr.angle = o.angle;
        break;
    }
    case CD_ROTATE: {
        double cnx, cny;
        RegionCenterNorm(o, cnx, cny);
        float cx = cv.x + (float)(cnx * cv.w);
        float cy = cv.y + (float)(cny * cv.h);
        double a = std::atan2((double)(ly - cy), (double)(lx - cx)) * 180.0 / 3.14159265358979323846 + 90.0;
        while (a > 180.0) a -= 360.0;
        while (a < -180.0) a += 360.0;
        nr.angle = a;
        break;
    }
    case CD_GRAD_P0:
        nr.x = nx;
        nr.y = ny;
        break;
    case CD_GRAD_P1:
        nr.w = nx;
        nr.h = ny;
        break;
    case CD_VERTEX:
        if (g_canvasHandle >= 0 && g_canvasHandle < (int)nr.pts.size()) {
            nr.pts[g_canvasHandle].x = nx;
            nr.pts[g_canvasHandle].y = ny;
        }
        break;
    case CD_DRAW: {
        double w = (std::max)(kMinRegionSize, (double)std::fabs(dx));
        double h = (std::max)(kMinRegionSize, (double)std::fabs(dy));
        double x = (nx >= g_canvasStartNx) ? (double)g_canvasStartNx : (double)g_canvasStartNx - w;
        double y = (ny >= g_canvasStartNy) ? (double)g_canvasStartNy : (double)g_canvasStartNy - h;
        x = ClampD(x, 0.0, 1.0 - w);
        y = ClampD(y, 0.0, 1.0 - h);
        nr.x = x;
        nr.y = y;
        nr.w = w;
        nr.h = h;
        nr.angle = 0.0;
        break;
    }
    case CD_DRAW_GRAD:
        nr.x = g_canvasStartNx;
        nr.y = g_canvasStartNy;
        nr.w = nx;
        nr.h = ny;
        break;
    default:
        return;
    }

    g_cfg.regions[g_activeRegion] = SanitizeRegion(nr);
    g_cfg.regionEnabled = true;

    // Throttled hot-save while dragging (150 ms); mouse-up always saves immediately.
    DWORD now = GetTickCount();
    if (g_canvasLastSave == 0 || now - g_canvasLastSave >= 150) {
        g_canvasLastSave = now;
        SaveCurrentSettings();
    }
}

static void CanvasMouseUp(HWND hwnd) {
    if (g_drag != CTL_CANVAS) return;
    ReleaseCapture();
    int mode = g_canvasMode;
    bool moved = g_canvasMoved;
    g_canvasMode = CD_NONE;
    g_canvasHandle = -1;
    g_canvasMoved = false;
    g_canvasHoverCode = -1;
    g_drag = CTL_NONE;

    if (mode == CD_BRUSH) {
        g_cfg.regionEnabled = true;
        bool ok = CommitBrushMask();
        if (hwnd) ShowToast(hwnd, ok ? L"✓ 画笔蒙版已保存并生效" : L"写入画笔蒙版失败");
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    if ((mode == CD_DRAW || mode == CD_DRAW_GRAD) && !moved &&
        g_activeRegion >= 0 && g_activeRegion < (int)g_cfg.regions.size()) {
        // Plain click on empty canvas must not destroy the current region.
        g_cfg.regions[g_activeRegion] = g_canvasOrig;
    }
    if (moved) {
        g_cfg.regionEnabled = true;
        SaveCurrentSettings();
        if (hwnd) ShowToast(hwnd, L"✓ 选区已更新并实时生效");
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

// ---------------- Layer operations, scene templates, shape helpers (pure logic) ----------------
static HdrRegion MakeRectLayer(int mode, double x, double y, double w, double h,
                               double strength, double feather, double lumaMin) {
    HdrRegion r;
    r.mode = mode;
    r.shape = 0;
    r.x = x; r.y = y; r.w = w; r.h = h;
    r.strength = strength;
    r.feather = feather;
    r.lumaMin = lumaMin;
    return SanitizeRegion(r);
}

static bool AddRegionLayer() {
    EnsureRegions();
    if ((int)g_cfg.regions.size() >= kMaxRegions) return false;
    // Stagger newly added layers so consecutive additions never hide on top of each other.
    int idx = (int)g_cfg.regions.size();
    double ox = 0.14 + (idx % 4) * 0.08;
    double oy = 0.14 + ((idx / 2) % 3) * 0.08;
    HdrRegion r;
    r.x = ClampD(ox, 0.05, 0.50);
    r.y = ClampD(oy, 0.05, 0.50);
    r.w = 0.42;
    r.h = 0.42;
    r.feather = kDefaultFeather;
    g_cfg.regions.push_back(SanitizeRegion(r));
    g_activeRegion = (int)g_cfg.regions.size() - 1;
    g_cfg.regionEnabled = true;
    return true;
}

static bool DuplicateActiveRegion() {
    EnsureRegions();
    if ((int)g_cfg.regions.size() >= kMaxRegions) return false;
    HdrRegion copy = g_cfg.regions[g_activeRegion];
    if (copy.shape == 0 || copy.shape == 1) {
        copy.x = ClampD(copy.x + 0.04, 0.0, 1.0 - copy.w);
        copy.y = ClampD(copy.y + 0.04, 0.0, 1.0 - copy.h);
    } else if (copy.shape == 2) {
        double dx = (std::min)(0.04, 1.0 - (std::max)(copy.x, copy.w));
        double dy = (std::min)(0.04, 1.0 - (std::max)(copy.y, copy.h));
        copy.x += dx; copy.w += dx; copy.y += dy; copy.h += dy;
    } else if (copy.shape == 3) {
        for (auto& p : copy.pts) {
            p.x = ClampD(p.x + 0.03, 0.0, 1.0);
            p.y = ClampD(p.y + 0.03, 0.0, 1.0);
        }
    }
    g_cfg.regions.push_back(SanitizeRegion(copy));
    g_activeRegion = (int)g_cfg.regions.size() - 1;
    g_cfg.regionEnabled = true;
    return true;
}

static bool DeleteRegionAt(int idx) {
    EnsureRegions();
    if ((int)g_cfg.regions.size() <= 1 || idx < 0 || idx >= (int)g_cfg.regions.size()) return false;
    g_cfg.regions.erase(g_cfg.regions.begin() + idx);
    if (g_activeRegion >= (int)g_cfg.regions.size()) g_activeRegion = (int)g_cfg.regions.size() - 1;
    ClampActiveRegion();
    return true;
}

static bool DeleteActiveRegion() {
    return DeleteRegionAt(g_activeRegion);
}

// dir > 0: move active layer one step towards the top (later in the array, drawn above).
static bool MoveActiveLayer(int dir) {
    EnsureRegions();
    int n = (int)g_cfg.regions.size();
    if (dir > 0) {
        if (g_activeRegion + 1 >= n) return false;
        std::swap(g_cfg.regions[g_activeRegion], g_cfg.regions[g_activeRegion + 1]);
        g_activeRegion++;
        return true;
    }
    if (dir < 0) {
        if (g_activeRegion <= 0) return false;
        std::swap(g_cfg.regions[g_activeRegion], g_cfg.regions[g_activeRegion - 1]);
        g_activeRegion--;
        return true;
    }
    return false;
}

static void ResetRegionLayers() {
    g_cfg.regions.assign(1, HdrRegion());
    g_cfg.regionBaseHdr = false;
    g_activeRegion = 0;
    EnsureRegions();
}

static void SetActiveLayerMode(int mode) {
    EnsureRegions();
    HdrRegion& r = g_cfg.regions[g_activeRegion];
    r.mode = ClampI(mode, 0, 2);
    r.strength = ClampD(r.strength, 0.0, MaxRegionStrength(r.mode));
}

static void PointsBBox(const std::vector<PtNorm>& pts, double& x, double& y, double& w, double& h) {
    if (pts.empty()) { x = 0.25; y = 0.25; w = 0.5; h = 0.5; return; }
    double minx = 1.0, miny = 1.0, maxx = 0.0, maxy = 0.0;
    for (const auto& p : pts) {
        minx = (std::min)(minx, p.x);
        miny = (std::min)(miny, p.y);
        maxx = (std::max)(maxx, p.x);
        maxy = (std::max)(maxy, p.y);
    }
    x = minx; y = miny; w = maxx - minx; h = maxy - miny;
}

static void FitBoxIntoUnit(double& x, double& y, double& w, double& h) {
    w = ClampD(w, kMinRegionSize, 1.0);
    h = ClampD(h, kMinRegionSize, 1.0);
    double cx = x + w * 0.5, cy = y + h * 0.5;
    x = ClampD(cx - w * 0.5, 0.0, 1.0 - w);
    y = ClampD(cy - h * 0.5, 0.0, 1.0 - h);
}

static void SetActiveRegionShape(int newShape) {
    EnsureRegions();
    newShape = ClampI(newShape, 0, 3);
    HdrRegion& r = g_cfg.regions[g_activeRegion];
    int old = r.shape;
    if (old == newShape) return;

    // Gradients hold p0/p1 in x,y,w,h; the other shapes hold a bounding box.
    if (old == 2) {
        double bx = (std::min)(r.x, r.w), by = (std::min)(r.y, r.h);
        double bw = std::fabs(r.w - r.x), bh = std::fabs(r.h - r.y);
        FitBoxIntoUnit(bx, by, bw, bh);
        r.x = bx; r.y = by; r.w = bw; r.h = bh;
    } else if (old == 3) {
        double bx, by, bw, bh;
        PointsBBox(r.pts, bx, by, bw, bh);
        FitBoxIntoUnit(bx, by, bw, bh);
        r.x = bx; r.y = by; r.w = bw; r.h = bh;
    }

    if (newShape == 2) {
        double x0 = r.x, x1 = r.x + r.w, cy = r.y + r.h * 0.5;
        r.x = x0; r.y = cy; r.w = x1; r.h = cy;
        r.shape = 2;
    } else if (newShape == 3) {
        if (old != 3) {
            r.pts.clear();
            r.pts.push_back(PtNorm(r.x, r.y));
            r.pts.push_back(PtNorm(r.x + r.w, r.y));
            r.pts.push_back(PtNorm(r.x + r.w, r.y + r.h));
            r.pts.push_back(PtNorm(r.x, r.y + r.h));
        }
        r.shape = 3;
    } else {
        r.shape = newShape;
    }
    r = SanitizeRegion(r);
    EnsureRegions();
}

static void SetActiveGradientDir(int dir) {
    EnsureRegions();
    HdrRegion& r = g_cfg.regions[g_activeRegion];
    if (r.shape != 2) return;
    switch (dir) {
    case 0: r.x = 0.5; r.y = 0.0; r.w = 0.5; r.h = 1.0; break; // top -> bottom
    case 1: r.x = 0.5; r.y = 1.0; r.w = 0.5; r.h = 0.0; break; // bottom -> top
    case 2: r.x = 0.0; r.y = 0.5; r.w = 1.0; r.h = 0.5; break; // left -> right
    default: r.x = 0.0; r.y = 0.0; r.w = 1.0; r.h = 1.0; break; // diagonal 45 deg
    }
    r = SanitizeRegion(r);
}

static void InvertActiveGradient() {
    EnsureRegions();
    HdrRegion& r = g_cfg.regions[g_activeRegion];
    if (r.shape != 2) return;
    double ox = r.x, oy = r.y, ow = r.w, oh = r.h;
    r.x = ow; r.y = oh; r.w = ox; r.h = oy;
    r = SanitizeRegion(r);
}

// kind: 0 triangle, 1 diamond, 2 hexagon; generated inside the current bounding box.
static void SetActivePolygonPreset(int kind) {
    EnsureRegions();
    HdrRegion& r = g_cfg.regions[g_activeRegion];
    double bx, by, bw, bh;
    if (r.shape == 3 && !r.pts.empty()) {
        PointsBBox(r.pts, bx, by, bw, bh);
    } else if (r.shape == 2) {
        bx = (std::min)(r.x, r.w); by = (std::min)(r.y, r.h);
        bw = std::fabs(r.w - r.x); bh = std::fabs(r.h - r.y);
    } else {
        bx = r.x; by = r.y; bw = r.w; bh = r.h;
    }
    if (bw < 0.05 || bh < 0.05) { bx = 0.15; by = 0.12; bw = 0.70; bh = 0.76; }
    bx = ClampD(bx, 0.0, 1.0);
    by = ClampD(by, 0.0, 1.0);
    bw = ClampD(bw, 0.02, 1.0 - bx);
    bh = ClampD(bh, 0.02, 1.0 - by);
    int n = kind == 0 ? 3 : (kind == 1 ? 4 : 6);
    double cx = bx + bw * 0.5, cy = by + bh * 0.5;
    double rx = bw * 0.5, ry = bh * 0.5;
    r.pts.clear();
    for (int i = 0; i < n; ++i) {
        double ang = -90.0 + 360.0 * i / n;
        double rad = DegToRad(ang);
        r.pts.push_back(PtNorm(ClampD(cx + rx * std::cos(rad), 0.0, 1.0),
                               ClampD(cy + ry * std::sin(rad), 0.0, 1.0)));
    }
    r.shape = 3;
    r = SanitizeRegion(r);
    EnsureRegions();
}

// 0 分屏对比 / 1 高光自发光 / 2 天空渐变 / 3 图标护眼
static void ApplySceneTemplate(int t) {
    g_cfg.regions.clear();
    g_cfg.regionEnabled = true;
    g_cfg.regionBaseHdr = false;
    switch (t) {
    case 0: // split screen: HDR left, SDR-excluded right
        g_cfg.regionBaseHdr = false;
        g_cfg.regions.push_back(MakeRectLayer(0, 0.0, 0.0, 0.5, 1.0, 115.0, 4.0, 0.0));
        g_cfg.regions.push_back(MakeRectLayer(1, 0.5, 0.0, 0.5, 1.0, 100.0, 4.0, 0.0));
        g_activeRegion = 0;
        break;
    case 1: // self-luminous highlights: full-screen, only bright pixels, 130%
        g_cfg.regionBaseHdr = false;
        g_cfg.regions.push_back(MakeRectLayer(0, 0.0, 0.0, 1.0, 1.0, 130.0, 4.0, 65.0));
        g_activeRegion = 0;
        break;
    case 2: { // top sky gradient: clean vertical top -> lower-mid transition, works on any wallpaper
        g_cfg.regionBaseHdr = false;
        HdrRegion sky;
        sky.mode = 0;
        sky.shape = 2;
        sky.x = 0.5; sky.y = 0.0; sky.w = 0.5; sky.h = 0.65;
        sky.strength = 120.0;
        sky.feather = 4.0;
        sky.lumaMin = 0.0;
        sky.hueEnabled = false;
        g_cfg.regions.push_back(SanitizeRegion(sky));
        g_activeRegion = 0;
        break;
    }
    case 3: // icon eye-care: HDR base + gentle dim on left desktop icons + HDR highlight focus
    default:
        g_cfg.regionBaseHdr = true;
        g_cfg.regions.push_back(MakeRectLayer(2, 0.0, 0.0, 0.22, 1.0, 40.0, 6.0, 0.0));
        g_cfg.regions.push_back(MakeRectLayer(0, 0.30, 0.08, 0.64, 0.84, 120.0, 5.0, 35.0));
        g_activeRegion = 0;
        break;
    }
    NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
}

// ---------------- Canvas drawing helpers (GDI+) ----------------
static void BuildShapePathDev(const HdrRegion& r, GraphicsPath& path) {
    const RectL& cv = g_R.regionCanvas;
    double cnx, cny;
    RegionCenterNorm(r, cnx, cny);
    float cx = S(cv.x + (float)(cnx * cv.w));
    float cy = S(cv.y + (float)(cny * cv.h));
    float wpx = S((float)(r.w * cv.w));
    float hpx = S((float)(r.h * cv.h));
    if (r.shape == 1) {
        path.AddEllipse(-wpx * 0.5f, -hpx * 0.5f, wpx, hpx);
    } else {
        float rad = (float)(r.radius / 100.0) * (std::min)(wpx, hpx) * 0.5f;
        float maxR = (std::min)(wpx, hpx) * 0.5f;
        if (rad > maxR) rad = maxR;
        if (rad < 0.01f) {
            path.AddRectangle(RectF(-wpx * 0.5f, -hpx * 0.5f, wpx, hpx));
            path.CloseFigure();
        } else {
            AddRoundedRect(path, RectF(-wpx * 0.5f, -hpx * 0.5f, wpx, hpx), rad);
        }
    }
    Matrix m;
    m.Rotate((REAL)r.angle, MatrixOrderAppend);
    m.Translate(cx, cy, MatrixOrderAppend);
    path.Transform(&m);
}

static void DrawGradientLayer(Graphics& g, const HdrRegion& r, bool selected, int mode) {
    PointF a = CanvasNormToDev(r.x, r.y);
    PointF b = CanvasNormToDev(r.w, r.h);
    float dx = b.X - a.X, dy = b.Y - a.Y;
    float len = std::sqrt(dx * dx + dy * dy);
    Color mc = ModeColor(mode);
    BYTE mr = mc.GetR(), mg = mc.GetG(), mb = mc.GetB();
    if (len > 1.0f) {
        LinearGradientBrush band(a, b, Color((BYTE)(selected ? 108 : 70), mr, mg, mb),
                                 Color(0, mr, mg, mb));
        if (band.GetLastStatus() == Ok) {
            Pen bandPen(&band, S(selected ? 40.0f : 32.0f));
            bandPen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawLine(&bandPen, a, b);
        }
        Pen line(Color((BYTE)(selected ? 235 : 150), mr, mg, mb), S(selected ? 2.0f : 1.4f));
        g.DrawLine(&line, a, b);
        float ux = dx / len, uy = dy / len;
        float ah = S(11.0f), aw = S(5.5f);
        PointF tip(b.X + ux * S(2.0f), b.Y + uy * S(2.0f));
        float baseX = b.X - ux * ah, baseY = b.Y - uy * ah;
        PointF tri[3] = {
            tip,
            PointF(baseX - uy * aw, baseY + ux * aw),
            PointF(baseX + uy * aw, baseY - ux * aw)
        };
        SolidBrush ab(Color(255, mr, mg, mb));
        g.FillPolygon(&ab, tri, 3);
    } else {
        SolidBrush dot(Color(255, mr, mg, mb));
        g.FillEllipse(&dot, a.X - S(4), a.Y - S(4), S(8), S(8));
    }
    // Endpoint markers (the active layer gets larger, draggable handles later).
    float rad = S(4.0f);
    SolidBrush d0(selected ? Color(255, 248, 250, 252) : Color(255, 18, 22, 30));
    SolidBrush d1(Color(255, 18, 22, 30));
    Pen ring(mc, S(1.5f));
    g.FillEllipse(&d0, a.X - rad, a.Y - rad, rad * 2, rad * 2);
    g.DrawEllipse(&ring, a.X - rad, a.Y - rad, rad * 2, rad * 2);
    g.FillEllipse(&d1, b.X - rad, b.Y - rad, rad * 2, rad * 2);
    g.DrawEllipse(&ring, b.X - rad, b.Y - rad, rad * 2, rad * 2);
}

// Turn the 512x288 RG8 mask into a premultiplied ARGB bitmap and alpha-blend it over
// the target rect. R-channel paint = NVIDIA green, G-channel paint = amber, eraser = neither.
static void PaintMaskPreview(Graphics& g, const RectF& dst, const std::vector<uint8_t>& buf, float opacityMul = 1.0f) {
    if (buf.size() != kMaskPixels || !MaskHasInk(buf) || dst.Width <= 0.0f || dst.Height <= 0.0f) return;
    Bitmap bmp(kMaskW, kMaskH, PixelFormat32bppPARGB);
    if (bmp.GetLastStatus() != Ok) return;
    Rect rc(0, 0, kMaskW, kMaskH);
    BitmapData bd;
    if (bmp.LockBits(&rc, ImageLockModeWrite, PixelFormat32bppPARGB, &bd) != Ok) return;
    for (int y = 0; y < kMaskH; ++y) {
        uint32_t* row = (uint32_t*)((uint8_t*)bd.Scan0 + (size_t)y * (size_t)bd.Stride);
        for (int x = 0; x < kMaskW; ++x) {
            size_t i = ((size_t)y * (size_t)kMaskW + (size_t)x) * 2;
            unsigned int rv = buf[i], gv = buf[i + 1];
            if (!rv && !gv) { row[x] = 0; continue; }
            double rn = rv / 255.0, gn = gv / 255.0;
            double tot = rn + gn;
            double cr = (rn * 0x76 + gn * 0xF5) / tot;
            double cg = (rn * 0xB9 + gn * 0x9E) / tot;
            double cb = (rn * 0x00 + gn * 0x0B) / tot;
            double alpha = (std::max)(rn, gn) * 0.62 * (double)opacityMul;
            if (alpha > 1.0) alpha = 1.0;
            if (alpha < 0.0) alpha = 0.0;
            unsigned int a = (unsigned int)std::lround(alpha * 255.0);
            unsigned int r8 = (unsigned int)std::lround(cr * alpha);
            unsigned int g8 = (unsigned int)std::lround(cg * alpha);
            unsigned int b8 = (unsigned int)std::lround(cb * alpha);
            row[x] = (a << 24) | ((std::min)(r8, 255u) << 16) | ((std::min)(g8, 255u) << 8) | (std::min)(b8, 255u);
        }
    }
    bmp.UnlockBits(&bd);
    g.SetInterpolationMode(InterpolationModeHighQualityBilinear);
    g.DrawImage(&bmp, dst, 0.0f, 0.0f, (REAL)kMaskW, (REAL)kMaskH, UnitPixel);
}

static void DrawHueBar(Graphics& g, const RectL& bar, float frac, bool active, bool hot) {
    RectF r = bar.Scaled();
    GraphicsPath path;
    AddRoundedRect(path, r, r.Height * 0.5f);
    Color cols[7] = {
        Color(255, 255, 0, 0), Color(255, 255, 255, 0), Color(255, 0, 255, 0),
        Color(255, 0, 255, 255), Color(255, 0, 0, 255), Color(255, 255, 0, 255),
        Color(255, 255, 0, 0)
    };
    REAL pos[7] = { 0.0f, 1.0f / 6.0f, 2.0f / 6.0f, 3.0f / 6.0f, 4.0f / 6.0f, 5.0f / 6.0f, 1.0f };
    LinearGradientBrush br(PointF(r.X, r.Y), PointF(r.X + r.Width, r.Y), cols[0], cols[6]);
    br.SetInterpolationColors(cols, pos, 7);
    g.FillPath(&br, &path);
    if (!active) {
        SolidBrush dim(Color(128, 18, 20, 26));
        g.FillPath(&dim, &path);
    }
    StrokeRoundRect(g, bar.Scaled(), r.Height * 0.5f, Color(255, 70, 82, 104), S(1.0f));

    frac = (std::max)(0.0f, (std::min)(1.0f, frac));
    float pad = S(8.0f);
    float mx = r.X + pad + (r.Width - pad * 2.0f) * frac;
    float my = r.Y + r.Height * 0.5f;
    float mr = (hot || active) ? S(7.6f) : S(6.6f);
    SolidBrush outer(Color(255, 12, 15, 22));
    g.FillEllipse(&outer, mx - mr - S(2.0f), my - mr - S(2.0f), (mr + S(2.0f)) * 2.0f, (mr + S(2.0f)) * 2.0f);
    SolidBrush inner(Color(255, 250, 252, 255));
    g.FillEllipse(&inner, mx - mr, my - mr, mr * 2.0f, mr * 2.0f);
    Pen ring(Color(255, 118, 185, 0), S(1.5f));
    g.DrawEllipse(&ring, mx - mr, my - mr, mr * 2.0f, mr * 2.0f);
}

static void DrawRegionCanvas(Graphics& g) {
    if (g_cfg.regions.empty()) return;
    EnsureRegions();
    EnsureBrushLoaded();
    EnsureWallpaperBackdrop();
    const RectL& cv = g_R.regionCanvas;
    const RectF cvf = cv.Scaled();
    const float cvRad = S(8.0f);
    FillRoundRect(g, cvf, cvRad, Color(255, 11, 14, 21));

    GraphicsPath clip;
    AddRoundedRect(clip, cvf, cvRad);
    g.SetClip(&clip);

    // 0) Real wallpaper preview or captured desktop backdrop (dimmed gently so overlays pop clearly)
    if (g_showCanvasBg && g_wpBgBmp) {
        g.SetInterpolationMode(InterpolationModeHighQualityBilinear);
        g.DrawImage(g_wpBgBmp, cvf);
        SolidBrush scrim(Color(115, 8, 10, 16));
        g.FillRectangle(&scrim, cvf);
    }

    Pen grid(Color(g_showCanvasBg && g_wpBgBmp ? 48 : 255, 26, 32, 45), S(1.0f));
    for (int i = 1; i < 12; i++) {
        if (i == 4 || i == 8) continue;
        float gx = S(cv.x + cv.w * i / 12.0f);
        g.DrawLine(&grid, gx, S(cv.y), gx, S(cv.y + cv.h));
    }
    for (int i = 1; i < 6; i++) {
        if (i == 2 || i == 4) continue;
        float gy = S(cv.y + cv.h * i / 6.0f);
        g.DrawLine(&grid, S(cv.x), gy, S(cv.x + cv.w), gy);
    }
    // True 1/3 rule-of-thirds guides
    Pen thirds(Color(g_showCanvasBg && g_wpBgBmp ? 90 : 255, 78, 92, 120), S(1.0f));
    thirds.SetDashStyle(DashStyleDash);
    for (int k = 1; k <= 2; k++) {
        float tx = S(cv.x + cv.w * (float)k / 3.0f);
        float ty = S(cv.y + cv.h * (float)k / 3.0f);
        g.DrawLine(&thirds, tx, S(cv.y), tx, S(cv.y + cv.h));
        g.DrawLine(&thirds, S(cv.x), ty, S(cv.x + cv.w), ty);
    }

    if (g_cfg.regionBaseHdr) {
        SolidBrush hb(Color(38, 118, 185, 0));
        g.FillRectangle(&hb, S(cv.x), S(cv.y), S(cv.w), S(cv.h));
    }

    const bool brushTab = IsBrushTool();
    const bool wandTab = IsWandTool();
    const int rn = (std::min)(RegionCount(), (int)g_cfg.regions.size());
    const bool hasBg = (g_showCanvasBg && g_wpBgBmp != nullptr);
    const BYTE fillSel = hasBg ? 46 : 78;
    const BYTE fillUnsel = hasBg ? 26 : 46;

    // 1) translucent fills, bottom -> top
    for (int i = 0; i < rn; i++) {
        const HdrRegion& r = g_cfg.regions[i];
        bool sel = (i == g_activeRegion);
        Color mc = ModeColor(r.mode);
        if (r.shape == 0 || r.shape == 1) {
            GraphicsPath p; BuildShapePathDev(r, p);
            SolidBrush fb(Color(sel ? fillSel : fillUnsel, mc.GetR(), mc.GetG(), mc.GetB()));
            g.FillPath(&fb, &p);
        } else if (r.shape == 3) {
            int n = (std::min)((int)r.pts.size(), kMaxPolyPts);
            if (n >= 3) {
                PointF pts[kMaxPolyPts];
                for (int k = 0; k < n; ++k) pts[k] = CanvasNormToDev(r.pts[k].x, r.pts[k].y);
                GraphicsPath p;
                p.AddPolygon(pts, n);
                SolidBrush fb(Color(sel ? fillSel : fillUnsel, mc.GetR(), mc.GetG(), mc.GetB()));
                g.FillPath(&fb, &p);
            }
        }
    }

    // 2) brush-mask heat preview (green = HDR paint, amber = SDR exclude paint)
    PaintMaskPreview(g, cvf, g_brushMask, (brushTab || wandTab) ? 1.0f : (g_cfg.regionBrushEnabled ? 0.82f : 0.55f));

    // 3) outlines + gradient arrows
    for (int i = 0; i < rn; i++) {
        const HdrRegion& r = g_cfg.regions[i];
        bool sel = (i == g_activeRegion);
        Color mc = ModeColor(r.mode);
        if (r.shape == 0 || r.shape == 1) {
            GraphicsPath p; BuildShapePathDev(r, p);
            Pen pen(Color((BYTE)(sel ? 255 : 170), mc.GetR(), mc.GetG(), mc.GetB()), S(sel ? 2.0f : 1.3f));
            g.DrawPath(&pen, &p);
        } else if (r.shape == 2) {
            DrawGradientLayer(g, r, sel, r.mode);
        } else if (r.shape == 3) {
            int n = (std::min)((int)r.pts.size(), kMaxPolyPts);
            if (n >= 2) {
                PointF pts[kMaxPolyPts];
                for (int k = 0; k < n; ++k) pts[k] = CanvasNormToDev(r.pts[k].x, r.pts[k].y);
                Pen pen(Color((BYTE)(sel ? 255 : 170), mc.GetR(), mc.GetG(), mc.GetB()), S(sel ? 2.0f : 1.3f));
                g.DrawLines(&pen, pts, n);
                g.DrawLine(&pen, pts[n - 1], pts[0]);
            }
        }
    }

    // 4) active-layer handles / rotation knob / gradient ends / polygon vertices
    if (!brushTab && !wandTab && !g_eyedropperActive && g_activeRegion >= 0 && g_activeRegion < rn) {
        const HdrRegion& a = g_cfg.regions[g_activeRegion];
        Color mc = ModeColor(a.mode);
        if (a.shape == 0 || a.shape == 1) {
            for (int h = 0; h < 8; ++h) {
                float hx, hy;
                HandlePointLog(a, h, hx, hy);
                float hs = S(8.0f);
                bool hot = (g_canvasHoverCode == h) || (g_drag == CTL_CANVAS && g_canvasHandle == h && (g_canvasMode == CD_RESIZE || g_canvasMode == CD_DRAW));
                SolidBrush fb(hot ? Color(255, 248, 250, 252) : mc);
                g.FillRectangle(&fb, S(hx) - hs * 0.5f, S(hy) - hs * 0.5f, hs, hs);
                Pen hp(Color(255, 10, 13, 18), S(1.2f));
                g.DrawRectangle(&hp, S(hx) - hs * 0.5f, S(hy) - hs * 0.5f, hs, hs);
            }
            float kx, ky, tx, ty;
            HandlePointLog(a, 8, kx, ky);
            HandlePointLog(a, 4, tx, ty);
            Pen stem(Color(170, 225, 235, 247), S(1.0f));
            g.DrawLine(&stem, S(tx), S(ty), S(kx), S(ky));
            bool hotKnob = (g_canvasHoverCode == 8) || (g_drag == CTL_CANVAS && g_canvasHandle == 8 && g_canvasMode == CD_ROTATE);
            float kr = S(4.5f);
            SolidBrush kb(hotKnob ? Color(255, 248, 250, 252) : Color(255, 26, 32, 44));
            g.FillEllipse(&kb, S(kx) - kr, S(ky) - kr, kr * 2.0f, kr * 2.0f);
            Pen kp(mc, S(1.8f));
            g.DrawEllipse(&kp, S(kx) - kr, S(ky) - kr, kr * 2.0f, kr * 2.0f);
        } else if (a.shape == 2) {
            float ax, ay, bx, by;
            GradientPointLog(a, false, ax, ay);
            GradientPointLog(a, true, bx, by);
            bool hot0 = (g_canvasHoverCode == 20) || (g_drag == CTL_CANVAS && g_canvasMode == CD_GRAD_P0);
            bool hot1 = (g_canvasHoverCode == 21) || (g_drag == CTL_CANVAS && g_canvasMode == CD_GRAD_P1);
            float rad = S(7.0f);
            SolidBrush f0(hot0 ? Color(255, 248, 250, 252) : Color(255, 30, 38, 54));
            Pen p0(mc, S(2.0f));
            g.FillEllipse(&f0, S(ax) - rad, S(ay) - rad, rad * 2.0f, rad * 2.0f);
            g.DrawEllipse(&p0, S(ax) - rad, S(ay) - rad, rad * 2.0f, rad * 2.0f);
            SolidBrush f1(hot1 ? Color(255, 248, 250, 252) : Color(255, 30, 38, 54));
            Pen p1(mc, S(2.0f));
            g.FillEllipse(&f1, S(bx) - rad, S(by) - rad, rad * 2.0f, rad * 2.0f);
            g.DrawEllipse(&p1, S(bx) - rad, S(by) - rad, rad * 2.0f, rad * 2.0f);
        } else if (a.shape == 3) {
            int n = (std::min)((int)a.pts.size(), kMaxPolyPts);
            for (int k = 0; k < n; ++k) {
                float vx, vy;
                PolygonVertexLog(a, k, vx, vy);
                bool hot = (g_canvasHoverCode == 30 + k) || (g_drag == CTL_CANVAS && g_canvasMode == CD_VERTEX && g_canvasHandle == k);
                float rad = S(hot ? 5.4f : 3.8f);
                SolidBrush fb(Color(255, 248, 250, 252));
                Pen vp(Color(255, 10, 13, 18), S(1.2f));
                g.FillEllipse(&fb, S(vx) - rad, S(vy) - rad, rad * 2.0f, rad * 2.0f);
                g.DrawEllipse(&vp, S(vx) - rad, S(vy) - rad, rad * 2.0f, rad * 2.0f);
            }
        }
    }

    // 5) Live circular brush preview ring OR Eyedropper color magnifying swatch on canvas
    if (g_eyedropperActive && g_canvasMouseIn && cv.Contains(g_canvasMouseLx, g_canvasMouseLy) && g_wpBgBmp) {
        double nx = ClampD((g_canvasMouseLx - cv.x) / cv.w, 0.0, 1.0);
        double ny = ClampD((g_canvasMouseLy - cv.y) / cv.h, 0.0, 1.0);
        uint8_t r8 = 0, g8 = 0, b8 = 0;
        if (SampleBitmapAvgRgb(g_wpBgBmp, nx, ny, r8, g8, b8)) {
            double hue = RgbToHueDeg(r8, g8, b8);
            float mx = S(g_canvasMouseLx), my = S(g_canvasMouseLy);
            float ringR = S(10.0f);
            Pen outer(Color(220, 0, 0, 0), S(3.2f));
            g.DrawEllipse(&outer, mx - ringR, my - ringR, ringR * 2.0f, ringR * 2.0f);
            Pen inner(Color(255, r8, g8, b8), S(2.4f));
            g.DrawEllipse(&inner, mx - ringR, my - ringR, ringR * 2.0f, ringR * 2.0f);

            float bx = g_canvasMouseLx + 14.0f, by = g_canvasMouseLy - 24.0f;
            if (bx + 92.0f > cv.x + cv.w - 4.0f) bx = g_canvasMouseLx - 104.0f;
            if (by < cv.y + 4.0f) by = g_canvasMouseLy + 14.0f;
            RectL swR = { bx, by, 92.0f, 22.0f };
            FillRoundRect(g, swR.Scaled(), S(6.0f), Color(225, 14, 18, 26));
            StrokeRoundRect(g, swR.Scaled(), S(6.0f), Color(200, 118, 185, 0), S(1.0f));
            SolidBrush sbr(Color(255, r8, g8, b8));
            g.FillEllipse(&sbr, S(bx + 6.0f), S(by + 5.0f), S(12.0f), S(12.0f));
            FontFamily ff(L"Microsoft YaHei UI");
            Font fSw(&ff, S(10.5f), FontStyleBold, UnitPixel);
            wchar_t hbuf[32];
            swprintf_s(hbuf, L"色相 %d°", (int)std::lround(hue));
            DrawTextLeft(g, hbuf, fSw, Color(255, 238, 244, 252), bx + 22.0f, by, 68.0f, 22.0f);
        }
    } else if (brushTab && g_canvasMouseIn && cv.Contains(g_canvasMouseLx, g_canvasMouseLy)) {
        float rad = S((float)g_brushRadius * cv.h / (float)kMaskH);
        float mx = S(g_canvasMouseLx), my = S(g_canvasMouseLy);
        Color ringCol = (g_brushMode == 2) ? Color(255, 240, 244, 252)
                      : (g_brushMode == 1 ? Color(255, 245, 158, 11) : Color(255, 118, 185, 0));
        Pen outer(Color(200, 0, 0, 0), S(2.4f));
        g.DrawEllipse(&outer, mx - rad, my - rad, rad * 2.0f, rad * 2.0f);
        Pen inner(ringCol, S(1.5f));
        g.DrawEllipse(&inner, mx - rad, my - rad, rad * 2.0f, rad * 2.0f);
    }

    // 6) Subtle contextual corner hint pill inside canvas (auto-sized to text)
    {
        FontFamily ff(L"Microsoft YaHei UI");
        Font fHint(&ff, S(10.0f), FontStyleRegular, UnitPixel);
        const wchar_t* tip = L"左键拖拽移动 / 手柄缩放 · 空白处拖拽重画";
        if (g_eyedropperActive) {
            tip = L"吸管取色：点击壁纸拾取目标色相 · 右键或 ESC 取消";
        } else if (wandTab) {
            tip = L"魔棒：单击壁纸按颜色一键选区 · Ctrl+Z 撤销";
        } else if (brushTab) {
            tip = (g_regionTool == TOOL_BRUSH_ERASE)
                ? L"橡皮擦：左键拖动擦除笔迹 · 滚轮调大小 · Ctrl+Z 撤销"
                : L"左键直接涂抹 · 右键擦除 · 滚轮调大小 · Ctrl+Z 撤销";
        } else if (g_activeRegion >= 0 && g_activeRegion < rn) {
            int sh = g_cfg.regions[g_activeRegion].shape;
            if (sh == 2) tip = L"拖拽起/止圆点调渐变方向（白点=100% · 黑点=0%）";
            else if (sh == 3) tip = L"拖拽顶点调整 · 双击边加点 · 右键删点";
        }
        RectF meas;
        g.MeasureString(tip, -1, &fHint, RectF(0, 0, S(460.0f), S(30.0f)), &meas);
        float pw = (std::min)(cv.w - 16.0f, U((int)std::ceil(meas.Width)) + 16.0f);
        RectL pillR = { cv.x + 8.0f, cv.y + cv.h - 24.0f, pw, 18.0f };
        FillRoundRect(g, pillR.Scaled(), S(9.0f), Color(175, 12, 16, 24));
        DrawTextLeft(g, tip, fHint, Color(215, 206, 218, 236), pillR.x + 8.0f, pillR.y, pillR.w - 12.0f, pillR.h, true);
    }

    g.ResetClip();
    StrokeRoundRect(g, cvf, cvRad, Color(255, 50, 58, 78), S(1.0f));
}

// v1.2.1 interactive 5-point HDR curve editor: grid, dashed identity reference,
// smooth monotone cubic spline and five draggable control points.
static void DrawCurveEditor(Graphics& g, const RectL& r) {
    RectF rf = r.Scaled();
    FillRoundRect(g, rf, S(8.0f), Color(255, 16, 19, 27));
    Pen grid(Color(255, 34, 41, 56), S(1.0f));
    for (int i = 1; i < 4; ++i) {
        const float gx = S(r.x + r.w * (float)i / 4.0f);
        const float gy = S(r.y + r.h * (float)i / 4.0f);
        g.DrawLine(&grid, gx, S(r.y), gx, S(r.y + r.h));
        g.DrawLine(&grid, S(r.x), gy, S(r.x + r.w), gy);
    }
    Pen frame(Color(255, 52, 62, 84), S(1.0f));
    g.DrawRectangle(&frame, rf.X, rf.Y, rf.Width, rf.Height);
    Pen diag(Color(170, 104, 118, 148), S(1.0f));
    diag.SetDashStyle(DashStyleDash);
    g.DrawLine(&diag, S(r.x), S(r.y + r.h), S(r.x + r.w), S(r.y));

    bool ptsOk = true;
    for (int i = 0; i < 5; ++i) if (!std::isfinite(g_cfg.curvePoints[i])) ptsOk = false;
    const double* cp = ptsOk ? g_cfg.curvePoints : kCurvePreset[0];
    const int seg = 96;
    PointF pts[97];
    for (int i = 0; i <= seg; ++i) {
        const double t = (double)i / (double)seg;
        const double y = EvalCurve(cp, t);
        pts[i] = PointF(S(r.x) + S(r.w) * (float)t, S(r.y) + S(r.h) * (1.0f - (float)y));
    }
    const bool active = g_cfg.curveEnabled;
    Pen curve(active ? Color(255, 150, 222, 44) : Color(255, 120, 140, 120), S(2.2f));
    g.DrawLines(&curve, pts, seg + 1);

    int hot = (g_drag == CTL_CURVE_GRAPH) ? g_curveDragPoint : -1;
    if (hot < 0 && (g_hover == CTL_CURVE_GRAPH || g_drag == CTL_CURVE_GRAPH)) {
        const float mx = g_canvasMouseLx - kTabShift;
        const float my = g_canvasMouseLy;
        for (int i = 0; i < 5; ++i) {
            const float px = r.x + r.w * (float)i / 4.0f;
            const float py = r.y + r.h * (1.0f - (float)cp[i]);
            const float dx = mx - px, dy = my - py;
            if (dx * dx + dy * dy <= 10.0f * 10.0f) { hot = i; break; }
        }
    }
    for (int i = 0; i < 5; ++i) {
        const float px = S(r.x + r.w * (float)i / 4.0f);
        const float py = S(r.y + r.h * (1.0f - (float)cp[i]));
        const float rad = (i == hot) ? S(6.5f) : S(5.0f);
        SolidBrush fill(i == hot ? Color(255, 248, 250, 252)
                                 : (active ? Color(255, 134, 212, 24) : Color(255, 200, 210, 226)));
        g.FillEllipse(&fill, px - rad, py - rad, rad * 2.0f, rad * 2.0f);
        Pen border(Color(255, 10, 13, 18), S(1.5f));
        g.DrawEllipse(&border, px - rad, py - rad, rad * 2.0f, rad * 2.0f);
    }
}

// Renders the complete client area into hdc. Kept separate from WM_PAINT so the
// same drawing code can be exercised by the temporary render test.
static void RenderPanelToDC(HDC hdc, int cw, int ch) {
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

        const float winW = (float)CurrentLogicalW();

        // ---------------- Adaptive Header ----------------
        DrawTextLeft(g, L"RTX HDR", fHeader, Color(255, 244, 247, 252), 22, 12, 108, 28);

        RectL badgeR = {112, 16, 66, 20};
        FillRoundRect(g, badgeR.Scaled(), S(10.0f), Color(42, 118, 185, 0));
        StrokeRoundRect(g, badgeR.Scaled(), S(10.0f), Color(120, 118, 185, 0), S(1.0f));
        DrawTextCenter(g, L"TrueHDR", fBadge, Color(255, 158, 226, 44), badgeR);

        RectL statusR = {winW - 134.0f, 14, 114, 24};
        FillRoundRect(g, statusR.Scaled(), S(12.0f),
                      g_installOk ? Color(34, 64, 200, 110) : Color(40, 235, 160, 40));
        StrokeRoundRect(g, statusR.Scaled(), S(12.0f),
                        g_installOk ? Color(100, 64, 200, 110) : Color(120, 235, 160, 40), S(1.0f));
        SolidBrush dotBr(g_installOk ? Color(255, 76, 217, 120) : Color(255, 245, 178, 52));
        g.FillEllipse(&dotBr, S(statusR.x + 12.0f), S(22.5f), S(7), S(7));
        DrawTextLeft(g, g_installOk ? L"组件运行正常" : L"缺少代理组件", fSub,
                     g_installOk ? Color(255, 162, 236, 188) : Color(255, 250, 206, 120),
                     statusR.x + 24.0f, 14, 86, 24);

        wchar_t hwSub[160];
        if (g_activeTab == 2 && !g_wpTitle.empty()) {
            swprintf_s(hwSub, L"SDR 白点 %.0f nits  ·  峰值 %.0f nits  ·  当前壁纸：%s", g_sdrWhite, g_maxLum, g_wpTitle.c_str());
        } else {
            swprintf_s(hwSub, L"SDR 白点 %.0f nits  ·  显示器峰值 %.0f nits", g_sdrWhite, g_maxLum);
        }
        DrawTextLeft(g, hwSub, fSub, Color(255, 134, 146, 168), 22, 44, winW - 44.0f, 20, true);

        // ---------------- v1.2.1 Multi-monitor switching strip ----------------
        // Shown only with >= 2 active displays; single-screen layouts stay untouched.
        ComputeMonitorStrip();
        if (g_monPillCount > 0) {
            for (int i = 0; i < g_monPillCount && i < (int)g_monitors.size(); i++) {
                const MonitorEntry& m = g_monitors[(size_t)i];
                const bool sel = (!g_activeMonKey.empty() && m.key == g_activeMonKey);
                const bool hov = (g_hover == (ControlId)(CTL_MONITOR_0 + i));
                RectL pr = g_monPills[i];
                if (sel) {
                    FillRoundRect(g, pr.Scaled(), S(9.0f), Color(255, 40, 54, 36));
                    StrokeRoundRect(g, pr.Scaled(), S(9.0f), Color(200, 118, 185, 0), S(1.2f));
                } else {
                    FillRoundRect(g, pr.Scaled(), S(9.0f), hov ? Color(255, 38, 44, 60) : Color(255, 25, 29, 40));
                    StrokeRoundRect(g, pr.Scaled(), S(9.0f), Color(255, 48, 56, 76), S(1.0f));
                }
                wchar_t lbl[128];
                if (m.hdrOn) {
                    swprintf_s(lbl, L"%s %d×%d · HDR %.0f", m.primary ? L"主屏" : L"副屏", m.w, m.h, m.sdrWhite);
                } else {
                    swprintf_s(lbl, L"%s %d×%d · SDR %.0f", m.primary ? L"主屏" : L"副屏", m.w, m.h, m.sdrWhite);
                }
                DrawTextLeft(g, lbl, fSub,
                             sel ? Color(255, 226, 244, 196) : Color(255, 176, 188, 210),
                             pr.x + 10.0f, pr.y, pr.w - 18.0f, pr.h, true);
            }
            DrawButton(g, g_monCopyRect, L"复制到其他屏", fSub, false, g_hover == CTL_MON_COPY);
            g.TranslateTransform(0.0f, S(g_monShift));
        }

        // ---------------- Adaptive Segmented Tab Bar ----------------
        RectL tBar = DynTabBarRect();
        FillRoundRect(g, tBar.Scaled(), S(9.0f), Color(255, 24, 28, 38));
        StrokeRoundRect(g, tBar.Scaled(), S(9.0f), Color(255, 42, 48, 64), S(1.0f));

        {
            const wchar_t* tabNames[3] = { L"HDR 基础", L"画面后处理", L"区域 HDR" };
            const ControlId tabIds[3] = { CTL_TAB_HDR, CTL_TAB_POST, CTL_TAB_REGION };
            for (int i = 0; i < 3; i++) {
                RectL tr = DynTabItemRect(i);
                if (g_activeTab == i) {
                    FillRoundRect(g, tr.Scaled(), S(7.0f), Color(255, 42, 49, 66));
                    StrokeRoundRect(g, tr.Scaled(), S(7.0f), Color(255, 62, 72, 96), S(1.0f));
                    DrawTextCenter(g, tabNames[i], fLabelBold, Color(255, 244, 247, 252), tr);
                } else {
                    if (g_hover == tabIds[i]) FillRoundRect(g, tr.Scaled(), S(7.0f), Color(255, 32, 37, 50));
                    DrawTextCenter(g, tabNames[i], fLabel, Color(255, 152, 164, 186), tr);
                }
            }
            SolidBrush actDot(Color(255, 134, 212, 24));
            if (g_cfg.postEnabled) {
                RectL tr1 = DynTabItemRect(1);
                g.FillEllipse(&actDot, S(tr1.x + tr1.w - 16.0f), S(86.0f), S(6.0f), S(6.0f));
            }
            if (g_cfg.regionEnabled) {
                RectL tr2 = DynTabItemRect(2);
                g.FillEllipse(&actDot, S(tr2.x + tr2.w - 16.0f), S(86.0f), S(6.0f), S(6.0f));
            }
        }

        auto drawCard = [&](const RectL& r, const std::wstring& title) {
            FillRoundRect(g, r.Scaled(), S(12.0f), Color(255, 27, 31, 42));
            StrokeRoundRect(g, r.Scaled(), S(12.0f), Color(255, 42, 48, 64), S(1.0f));
            if (!title.empty()) {
                DrawTextLeft(g, title, fSection, Color(255, 232, 238, 248), r.x + 16, r.y + 12, 220, 22);
            }
        };

        wchar_t valBuf[64];

        // Tab 0 / Tab 1 keep their original 480-wide coordinates, smoothly centered during resize animation.
        float tab01Shift = ((float)CurrentLogicalW() - 480.0f) * 0.5f;
        if (g_activeTab != 2) g.TranslateTransform(S(tab01Shift), 0.0f);

        if (g_activeTab == 0) {
            // ---------------- TAB 0: HDR 基础 ----------------
            drawCard(g_L.cardEnhance, L"显示增强");

            DrawTextLeft(g, L"RTX HDR 实时增强", fLabelBold, Color(255, 242, 246, 252), 36, 156, 260, 22);
            DrawTextLeft(g, L"自动将动态壁纸扩展至真 HDR（250ms 内热生效）", fSub, Color(255, 132, 144, 166), 36, 177, 340, 18);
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
        } else if (g_activeTab == 1) {
            // ---------------- TAB 1: 画面后处理 ----------------
            drawCard(g_L.cardPostMaster, L"后处理管线");
            DrawButton(g, g_L.btnResetPost, L"重置默认", fSub, false, g_hover == CTL_BTN_RESET_POST);

            // v1.2.1 基础调色 | 专业光影 轻切换
            FillRoundRect(g, g_L.postSubSeg.Scaled(), S(7.0f), Color(255, 19, 22, 30));
            StrokeRoundRect(g, g_L.postSubSeg.Scaled(), S(7.0f), Color(255, 42, 49, 66), S(1.0f));
            {
                const wchar_t* subNames[2] = { L"基础调色", L"专业光影" };
                const RectL subRects[2] = { g_L.postSubBasic, g_L.postSubPro };
                const ControlId subIds[2] = { CTL_POST_SUB_BASIC, CTL_POST_SUB_PRO };
                for (int i = 0; i < 2; i++) {
                    if (g_postSubTab == i) {
                        FillRoundRect(g, subRects[i].Scaled(), S(5.5f), Color(255, 48, 58, 78));
                        StrokeRoundRect(g, subRects[i].Scaled(), S(5.5f), Color(255, 80, 96, 126), S(1.0f));
                        DrawTextCenter(g, subNames[i], fValue, Color(255, 244, 247, 252), subRects[i]);
                    } else {
                        if (g_hover == subIds[i]) FillRoundRect(g, subRects[i].Scaled(), S(5.5f), Color(255, 32, 38, 52));
                        DrawTextCenter(g, subNames[i], fSub, Color(255, 160, 172, 194), subRects[i]);
                    }
                }
                if (ProLookNonDefault(g_cfg)) {
                    SolidBrush pd(Color(255, 134, 212, 24));
                    g.FillEllipse(&pd, S(g_L.postSubPro.x + g_L.postSubPro.w - 10.0f), S(g_L.postSubPro.y + 2.0f), S(6.0f), S(6.0f));
                }
            }

            DrawTextLeft(g, L"启用后处理着色器", fLabelBold, Color(255, 242, 246, 252), 36, 162, 260, 22);
            DrawTextLeft(g, L"在 TrueHDR 输出后实时叠加调色（关闭时零额外开销）", fSub, Color(255, 132, 144, 166), 36, 183, 352, 18);
            DrawToggleSwitch(g, g_L.togglePost, g_cfg.postEnabled, g_hover == CTL_TOGGLE_POST);

            bool dimPost = !g_cfg.postEnabled;

            if (g_postSubTab == 0) {
                // Card 2: 光影与色彩微调
                drawCard(g_L.cardPostGrade, L"光影与色彩微调");
                DrawTextLeft(g, g_wpHasProfile ? L"当前作用于：壁纸独立配置" : (g_multiMon ? L"当前作用于：当前显示器配置" : L"当前作用于：全局默认"),
                             fSub, Color(255, 134, 146, 168), 278, 238, 166, 22);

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
            } else {
                // ---------------- 专业光影: 5-point curve + white balance + selective bloom ----------------
                // Card A: interactive curve editor
                drawCard(g_L.cardPostCurve, L"5 点 HDR 光影曲线");
                DrawTextLeft(g, L"启用曲线", fSub, Color(255, 190, 202, 222), 304, 236, 66, 20);
                DrawToggleSwitch(g, g_L.curveToggle, g_cfg.curveEnabled, g_hover == CTL_CURVE_TOGGLE);
                for (int i = 0; i < 4; i++) {
                    bool sel = g_cfg.curveEnabled;
                    if (sel) {
                        for (int k = 0; k < 5; k++) {
                            if (std::fabs(g_cfg.curvePoints[k] - kCurvePreset[i][k]) > 0.0005) { sel = false; break; }
                        }
                    }
                    const RectL cr = g_L.curveChip[i];
                    if (sel) {
                        FillRoundRect(g, cr.Scaled(), S(6.5f), Color(255, 118, 185, 0));
                        DrawTextCenter(g, kCurvePresetName[i], fSub, Color(255, 14, 18, 10), cr);
                    } else {
                        if (g_hover == (ControlId)(CTL_CURVE_PRESET_0 + i)) FillRoundRect(g, cr.Scaled(), S(6.5f), Color(255, 36, 42, 58));
                        DrawTextCenter(g, kCurvePresetName[i], fSub, Color(255, 178, 188, 208), cr);
                    }
                }
                DrawCurveEditor(g, g_L.curveGraph);
                {
                    const wchar_t* ptNames[5] = { L"黑位", L"阴影", L"中间调", L"高光", L"峰值" };
                    for (int i = 0; i < 5; i++) {
                        RectL lr = { g_L.curveGraph.x + g_L.curveGraph.w * (float)i / 4.0f - 24.0f,
                                     g_L.curveGraph.y + g_L.curveGraph.h + 3.0f, 48.0f, 16.0f };
                        DrawTextCenter(g, ptNames[i], fBadge, Color(255, 132, 146, 168), lr);
                    }
                }

                // Card B: white balance (centre-zero sliders)
                drawCard(g_L.cardPostWb, L"白平衡");
                DrawTextLeft(g, L"能量守恒 · 保持灰阶亮度", fSub, Color(255, 126, 138, 160), 250, 452, 190, 18);
                if (g_cfg.whiteBalanceTemp > 0) swprintf_s(valBuf, L"+%d", g_cfg.whiteBalanceTemp);
                else swprintf_s(valBuf, L"%d", g_cfg.whiteBalanceTemp);
                DrawTextLeft(g, L"色温", fLabel, Color(255, 210, 218, 234), 36, 472, 52, 18);
                DrawTextLeft(g, L"负=冷蓝 · 正=暖金", fSub, Color(255, 126, 138, 160), 86, 472, 220, 18);
                RectL wbPill = {386, 471, 58, 20};
                FillRoundRect(g, wbPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), wbPill);
                DrawSlider(g, g_L.sliderWbTemp, (g_cfg.whiteBalanceTemp + 50.0f) / 100.0f, dimPost,
                           g_hover == CTL_SLIDER_WB_TEMP, g_drag == CTL_SLIDER_WB_TEMP, true);

                if (g_cfg.whiteBalanceTint > 0) swprintf_s(valBuf, L"+%d", g_cfg.whiteBalanceTint);
                else swprintf_s(valBuf, L"%d", g_cfg.whiteBalanceTint);
                DrawTextLeft(g, L"色调", fLabel, Color(255, 210, 218, 234), 36, 510, 52, 18);
                DrawTextLeft(g, L"负=偏绿 · 正=偏品红", fSub, Color(255, 126, 138, 160), 86, 510, 220, 18);
                RectL wtPill = {386, 509, 58, 20};
                FillRoundRect(g, wtPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), wtPill);
                DrawSlider(g, g_L.sliderWbTint, (g_cfg.whiteBalanceTint + 50.0f) / 100.0f, dimPost,
                           g_hover == CTL_SLIDER_WB_TINT, g_drag == CTL_SLIDER_WB_TINT, true);

                // Card C: selective HDR bloom
                drawCard(g_L.cardPostBloom, L"高光泛光 (Bloom)");
                DrawTextLeft(g, L"仅让超过阈值的高光柔和溢出", fSub, Color(255, 126, 138, 160), 212, 571, 230, 18);
                DrawTextLeft(g, L"泛光强度", fSub, Color(255, 206, 215, 232), 36, 594, 120, 16);
                swprintf_s(valBuf, L"%d%%", g_cfg.bloomStrength);
                RectL bsPill = {384, 592, 60, 18};
                FillRoundRect(g, bsPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), bsPill);
                DrawSlider(g, g_L.sliderBloomStrength, g_cfg.bloomStrength / 100.0f, dimPost,
                           g_hover == CTL_SLIDER_BLOOM_STRENGTH, g_drag == CTL_SLIDER_BLOOM_STRENGTH);

                DrawTextLeft(g, L"起效阈值", fSub, Color(255, 206, 215, 232), 36, 624, 120, 16);
                swprintf_s(valBuf, L"%.2f×", g_cfg.bloomThreshold / 100.0);
                RectL btPill = {384, 622, 60, 18};
                FillRoundRect(g, btPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), btPill);
                DrawSlider(g, g_L.sliderBloomThreshold, (g_cfg.bloomThreshold - 100.0f) / 200.0f, dimPost,
                           g_hover == CTL_SLIDER_BLOOM_THRESHOLD, g_drag == CTL_SLIDER_BLOOM_THRESHOLD);

                DrawTextLeft(g, L"光晕半径", fSub, Color(255, 206, 215, 232), 36, 654, 120, 16);
                swprintf_s(valBuf, L"%d%%", g_cfg.bloomRadius);
                RectL brPill = {384, 652, 60, 18};
                FillRoundRect(g, brPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), brPill);
                DrawSlider(g, g_L.sliderBloomRadius, (g_cfg.bloomRadius - 10.0f) / 90.0f, dimPost,
                           g_hover == CTL_SLIDER_BLOOM_RADIUS, g_drag == CTL_SLIDER_BLOOM_RADIUS);
            }
        }

        g.ResetTransform();
        if (g_monShift > 0.0f) g.TranslateTransform(0.0f, S(g_monShift));

        if (g_activeTab == 2) {
            EnsureRegions();
            EnsureBrushLoaded();
            const int rn = RegionCount();
            const HdrRegion& ar = g_cfg.regions[g_activeRegion];
            wchar_t buf[160];

            // ===== Left Row 1: Direct Tool Bar (9 tools including Magic Wand) =====
            drawCard(g_R.cardTools, L"");
            {
                const wchar_t* toolNames[9] = {
                    L"选择", L"矩形", L"椭圆", L"渐变", L"多边形", L"魔棒", L"点亮笔", L"排除笔", L"橡皮"
                };
                for (int i = 0; i < 9; i++) {
                    RectL tr = g_R.ToolBtn(i);
                    bool sel = (g_regionTool == i);
                    bool hov = (g_hover == (ControlId)(CTL_TOOL_0 + i));
                    if (sel) {
                        Color accent = (i == TOOL_WAND) ? Color(255, 34, 211, 238)
                                     : (i == TOOL_BRUSH_SDR) ? Color(255, 245, 158, 11)
                                     : (i == TOOL_BRUSH_ERASE) ? Color(255, 212, 220, 236)
                                     : Color(255, 118, 185, 0);
                        FillRoundRect(g, tr.Scaled(), S(7.0f), accent);
                        DrawTextCenter(g, toolNames[i], fValue, Color(255, 14, 18, 10), tr);
                    } else {
                        FillRoundRect(g, tr.Scaled(), S(7.0f), hov ? Color(255, 44, 52, 70) : Color(255, 32, 37, 50));
                        StrokeRoundRect(g, tr.Scaled(), S(7.0f), Color(255, 50, 58, 78), S(1.0f));
                        Color tc = (i == TOOL_WAND) ? Color(255, 103, 232, 249)
                                 : (i == TOOL_BRUSH_HDR) ? Color(255, 158, 226, 60)
                                 : (i == TOOL_BRUSH_SDR) ? Color(255, 248, 186, 78)
                                 : Color(255, 212, 220, 236);
                        DrawTextCenter(g, toolNames[i], fSub, tc, tr);
                    }
                }
            }

            // ===== Left Row 2: Giant 16:9 Live Wallpaper Canvas + Quick Actions =====
            drawCard(g_R.cardCanvas, L"");
            DrawRegionCanvas(g);
            const wchar_t* screenBtnLabel = g_eyedropperActive ? L"全屏吸管取色"
                                          : (IsWandTool() ? L"全屏魔棒点选"
                                          : (IsBrushTool() ? L"全屏直接涂抹" : L"全屏对着桌面画"));
            DrawButton(g, g_R.btnScreenDraw, screenBtnLabel,
                       fSub, true, g_hover == CTL_BTN_SCREEN_DRAW);
            DrawButton(g, g_R.btnGrabDesktop, L"抓取桌面底图", fSub, false, g_hover == CTL_BTN_GRAB_DESKTOP);
            DrawToggleChip(g, g_R.chipShowBg, L"显示底图", fSub, g_showCanvasBg, g_hover == CTL_CHIP_SHOW_BG);
            DrawToggleChip(g, g_R.chipBorder, L"壁纸框线", fSub, g_cfg.regionShowBorder, g_hover == CTL_REG_BORDER);
            DrawButton(g, g_R.btnResetRegion, L"重置全部", fSub, false, g_hover == CTL_BTN_RESET_REGION);

            // ===== Left Row 3: Readable Layer List + Scene Templates =====
            swprintf_s(buf, L"共存图层 (%d/%d)", rn, kMaxRegions);
            drawCard(g_R.cardLayers, buf);
            DrawButton(g, g_R.btnAddLayer, L"+ 添加区域", fSub, false, g_hover == CTL_BTN_ADD_LAYER, rn >= kMaxRegions);
            DrawButton(g, g_R.btnDupLayer, L"复制", fSub, false, g_hover == CTL_BTN_DUP_LAYER, rn >= kMaxRegions);
            // Delete active layer button (highlighted subtly red on hover)
            {
                bool delDis = (rn <= 1);
                bool delHov = (!delDis && g_hover == CTL_BTN_DEL_LAYER);
                RectF drf = g_R.btnDelLayer.Scaled();
                if (delDis) {
                    FillRoundRect(g, drf, S(7.5f), Color(255, 26, 30, 40));
                    StrokeRoundRect(g, drf, S(7.5f), Color(255, 40, 46, 60), S(1.0f));
                    DrawTextCenter(g, L"删除", fSub, Color(255, 96, 106, 126), g_R.btnDelLayer);
                } else {
                    FillRoundRect(g, drf, S(7.5f), delHov ? Color(210, 210, 62, 62) : Color(55, 220, 68, 68));
                    StrokeRoundRect(g, drf, S(7.5f), delHov ? Color(255, 240, 96, 96) : Color(140, 220, 78, 78), S(1.0f));
                    DrawTextCenter(g, L"删除", fSub, delHov ? Color(255, 255, 255, 255) : Color(255, 248, 168, 168), g_R.btnDelLayer);
                }
            }
            DrawButton(g, g_R.btnLayerUp, L"上移 ↑", fSub, false, g_hover == CTL_BTN_LAYER_UP, g_activeRegion >= rn - 1);
            DrawButton(g, g_R.btnLayerDown, L"下移 ↓", fSub, false, g_hover == CTL_BTN_LAYER_DOWN, g_activeRegion <= 0);

            for (int i = 0; i < rn; i++) {
                RectL lr = g_R.LayerRow(i);
                const HdrRegion& r = g_cfg.regions[i];
                bool sel = (!IsBrushTool() && !IsWandTool() && i == g_activeRegion);
                bool hov = (g_hover == (ControlId)(CTL_LAYER_0 + i));
                Color mc = ModeColor(r.mode);
                if (sel) {
                    FillRoundRect(g, lr.Scaled(), S(6.5f), Color(255, 34, 44, 56));
                    StrokeRoundRect(g, lr.Scaled(), S(6.5f), Color(235, mc.GetR(), mc.GetG(), mc.GetB()), S(1.4f));
                } else {
                    FillRoundRect(g, lr.Scaled(), S(6.5f), hov ? Color(255, 40, 48, 66) : Color(255, 22, 26, 36));
                    StrokeRoundRect(g, lr.Scaled(), S(6.5f), Color(255, 44, 52, 70), S(1.0f));
                }
                SolidBrush ldot(mc);
                g.FillEllipse(&ldot, S(lr.x + 8.0f), S(lr.y + lr.h * 0.5f - 3.5f), S(7.0f), S(7.0f));

                std::wstring gateTag;
                if (r.lumaMin > 0.5 && r.hueEnabled) gateTag = L" · 高光+色相";
                else if (r.lumaMin > 0.5) gateTag = L" · 高光";
                else if (r.hueEnabled) gateTag = L" · 色相";

                if (r.mode == 0) {
                    swprintf_s(buf, L"%d. %s · HDR %d%%%s", i + 1, ShapeName(r.shape), (int)std::lround(r.strength), gateTag.c_str());
                } else if (r.mode == 1) {
                    swprintf_s(buf, L"%d. %s · 排除 SDR%s", i + 1, ShapeName(r.shape), gateTag.c_str());
                } else {
                    swprintf_s(buf, L"%d. %s · 压暗 %d%%%s", i + 1, ShapeName(r.shape), (int)std::lround(r.strength), gateTag.c_str());
                }
                DrawTextLeft(g, buf, sel ? fValue : fSub,
                             sel ? Color(255, 244, 247, 252) : Color(255, 192, 202, 222),
                             lr.x + 20.0f, lr.y, lr.w - (rn > 1 ? 44.0f : 26.0f), lr.h, true);

                if (rn > 1) {
                    RectL dr = g_R.LayerDelBtn(i);
                    bool dhov = (g_hover == (ControlId)(CTL_LAYER_DEL_0 + i));
                    FillRoundRect(g, dr.Scaled(), S(4.5f), dhov ? Color(215, 220, 68, 68) : Color(255, 38, 44, 58));
                    DrawTextCenter(g, L"×", fValue, dhov ? Color(255, 255, 255, 255) : Color(255, 198, 208, 224), dr);
                }
            }

            DrawTextLeft(g, L"场景模板", fSub, Color(255, 138, 150, 172), 32, 652, 60, 24);
            {
                const wchar_t* tplNames[4] = { L"左右对比", L"仅亮部发光", L"顶部天空渐变", L"护眼避让图标" };
                const ControlId tplIds[4] = { CTL_TPL_SPLIT, CTL_TPL_GLOW, CTL_TPL_SKY, CTL_TPL_EYE };
                for (int i = 0; i < 4; i++) DrawButton(g, g_R.tpl[i], tplNames[i], fSub, false, g_hover == tplIds[i]);
            }

            // ===== Right Card 1: Master Switch & Plain-Language Background Mode =====
            drawCard(g_R.cardMaster, L"");
            DrawTextLeft(g, L"启用自定义区域 HDR", fLabelBold, Color(255, 242, 246, 252), 560, 127, 208, 24);
            DrawToggleSwitch(g, g_R.toggleRegion, g_cfg.regionEnabled, g_hover == CTL_TOGGLE_REGION);

            Pen rDiv(Color(255, 39, 45, 60), S(1.0f));
            g.DrawLine(&rDiv, S(560), S(160), S(824), S(160));

            DrawTextLeft(g, L"未选中区域的默认画面", fSub, Color(255, 148, 160, 182), 560, 166, 260, 18);
            FillRoundRect(g, g_R.baseSeg.Scaled(), S(8.0f), Color(255, 19, 22, 30));
            StrokeRoundRect(g, g_R.baseSeg.Scaled(), S(8.0f), Color(255, 42, 49, 66), S(1.0f));
            {
                bool sdrSel = !g_cfg.regionBaseHdr;
                if (sdrSel) {
                    FillRoundRect(g, g_R.baseSdr.Scaled(), S(6.5f), Color(255, 48, 58, 78));
                    StrokeRoundRect(g, g_R.baseSdr.Scaled(), S(6.5f), Color(255, 80, 96, 126), S(1.0f));
                    DrawTextCenter(g, L"保持原生 SDR", fValue, Color(255, 244, 247, 252), g_R.baseSdr);
                } else {
                    if (g_hover == CTL_REG_BASE_SDR) FillRoundRect(g, g_R.baseSdr.Scaled(), S(6.5f), Color(255, 32, 38, 52));
                    DrawTextCenter(g, L"保持原生 SDR", fSub, Color(255, 152, 164, 186), g_R.baseSdr);
                }
                if (!sdrSel) {
                    FillRoundRect(g, g_R.baseHdr.Scaled(), S(6.5f), Color(255, 118, 185, 0));
                    DrawTextCenter(g, L"全屏开启 HDR", fValue, Color(255, 14, 18, 10), g_R.baseHdr);
                } else {
                    if (g_hover == CTL_REG_BASE_HDR) FillRoundRect(g, g_R.baseHdr.Scaled(), S(6.5f), Color(255, 32, 38, 52));
                    DrawTextCenter(g, L"全屏开启 HDR", fSub, Color(255, 152, 164, 186), g_R.baseHdr);
                }
            }

            // ===== Right Card 2: Context Inspector (Wand OR Brush OR Layer) =====
            if (IsWandTool()) {
                drawCard(g_R.cardInspector, L"魔棒智能选区");
                DrawButton(g, g_R.btnWandUndo, L"撤销", fSub, false, g_hover == CTL_BTN_WAND_UNDO, g_canvasMaskUndo.empty());
                DrawButton(g, g_R.btnClearAll, L"清空全部", fSub, false, g_hover == CTL_BTN_CLEAR_BRUSH_ALL);

                DrawTextLeft(g, L"启用画笔蒙版图层", fLabelBold, Color(255, 232, 238, 248), 560, 284, 200, 24);
                DrawToggleSwitch(g, g_R.brushSwitch, g_cfg.regionBrushEnabled, g_hover == CTL_TOGGLE_BRUSH_ENABLED);

                DrawTextLeft(g, L"填充目标", fSub, Color(255, 156, 168, 190), 560, 307, 160, 17);
                FillRoundRect(g, g_R.wandTargetSeg.Scaled(), S(8.0f), Color(255, 19, 22, 30));
                StrokeRoundRect(g, g_R.wandTargetSeg.Scaled(), S(8.0f), Color(255, 42, 49, 66), S(1.0f));
                if (g_wandTarget == 0) {
                    FillRoundRect(g, g_R.wandTargetHdr.Scaled(), S(6.5f), Color(255, 118, 185, 0));
                    DrawTextCenter(g, L"点亮 HDR", fValue, Color(255, 14, 18, 10), g_R.wandTargetHdr);
                    if (g_hover == CTL_WAND_TARGET_SDR) FillRoundRect(g, g_R.wandTargetSdr.Scaled(), S(6.5f), Color(255, 36, 42, 58));
                    DrawTextCenter(g, L"排除 SDR", fSub, Color(255, 178, 188, 208), g_R.wandTargetSdr);
                } else {
                    if (g_hover == CTL_WAND_TARGET_HDR) FillRoundRect(g, g_R.wandTargetHdr.Scaled(), S(6.5f), Color(255, 36, 42, 58));
                    DrawTextCenter(g, L"点亮 HDR", fSub, Color(255, 178, 188, 208), g_R.wandTargetHdr);
                    FillRoundRect(g, g_R.wandTargetSdr.Scaled(), S(6.5f), Color(255, 245, 158, 11));
                    DrawTextCenter(g, L"排除 SDR", fValue, Color(255, 14, 18, 10), g_R.wandTargetSdr);
                }

                DrawTextLeft(g, L"匹配范围", fSub, Color(255, 156, 168, 190), 560, 357, 160, 17);
                FillRoundRect(g, g_R.wandScopeSeg.Scaled(), S(8.0f), Color(255, 19, 22, 30));
                StrokeRoundRect(g, g_R.wandScopeSeg.Scaled(), S(8.0f), Color(255, 42, 49, 66), S(1.0f));
                if (g_wandContiguous) {
                    FillRoundRect(g, g_R.wandScopeContig.Scaled(), S(6.5f), Color(255, 34, 211, 238));
                    DrawTextCenter(g, L"仅相邻连通", fValue, Color(255, 14, 18, 10), g_R.wandScopeContig);
                    if (g_hover == CTL_WAND_GLOBAL) FillRoundRect(g, g_R.wandScopeGlobal.Scaled(), S(6.5f), Color(255, 36, 42, 58));
                    DrawTextCenter(g, L"全图同色", fSub, Color(255, 178, 188, 208), g_R.wandScopeGlobal);
                } else {
                    if (g_hover == CTL_WAND_CONTIGUOUS) FillRoundRect(g, g_R.wandScopeContig.Scaled(), S(6.5f), Color(255, 36, 42, 58));
                    DrawTextCenter(g, L"仅相邻连通", fSub, Color(255, 178, 188, 208), g_R.wandScopeContig);
                    FillRoundRect(g, g_R.wandScopeGlobal.Scaled(), S(6.5f), Color(255, 34, 211, 238));
                    DrawTextCenter(g, L"全图同色", fValue, Color(255, 14, 18, 10), g_R.wandScopeGlobal);
                }

                DrawTextLeft(g, L"颜色容差 (5–60)", fLabel, Color(255, 204, 214, 230), 560, 412, 190, 18);
                swprintf_s(buf, L"%d", g_wandTolerance);
                RectL tolPill = {772, 411, 52, 20};
                FillRoundRect(g, tolPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), tolPill);
                DrawSlider(g, g_R.sliderWandTol, (g_wandTolerance - 5) / 55.0f, false,
                           g_hover == CTL_SLIDER_WAND_TOL, g_drag == CTL_SLIDER_WAND_TOL);

                DrawTextLeft(g, L"边缘柔化 (0–4 px)", fLabel, Color(255, 204, 214, 230), 560, 462, 190, 18);
                if (g_wandFeather <= 0) swprintf_s(buf, L"关闭");
                else swprintf_s(buf, L"%d px", g_wandFeather);
                RectL wfPill = {772, 461, 52, 20};
                FillRoundRect(g, wfPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), wfPill);
                DrawSlider(g, g_R.sliderWandFeather, g_wandFeather / 4.0f, false,
                           g_hover == CTL_SLIDER_WAND_FEATHER, g_drag == CTL_SLIDER_WAND_FEATHER);

                DrawButton(g, g_R.btnWandFullscreen, L"进入全屏对着桌面魔棒点选",
                           fLabelBold, true, g_hover == CTL_BTN_WAND_FULLSCREEN);

                RectL wTip = {560, 576, 264, 96};
                FillRoundRect(g, wTip.Scaled(), S(8.0f), Color(255, 20, 24, 34));
                DrawTextLeft(g, L"· 单击左侧壁纸底图，一键按颜色选区", fSub, Color(255, 146, 158, 180), 570, 583, 244, 19);
                DrawTextLeft(g, L"· 选区自动写入画笔蒙版，可叠加多次点选", fSub, Color(255, 146, 158, 180), 570, 604, 244, 19);
                DrawTextLeft(g, L"· 按 Ctrl+Z 或点上方「撤销」回退上一步", fSub, Color(255, 146, 158, 180), 570, 625, 244, 19);
                DrawTextLeft(g, L"· 可切回点亮笔 / 排除笔 / 橡皮精修边缘", fSub, Color(255, 146, 158, 180), 570, 646, 244, 19);
            } else if (IsBrushTool()) {
                // Strictly contextual inspector: only the active brush tool's own
                // controls exist (top toolbar already has the 点亮笔/排除笔/橡皮 switch).
                const bool isErase = (g_regionTool == TOOL_BRUSH_ERASE);
                const bool isSdr = (g_regionTool == TOOL_BRUSH_SDR);
                drawCard(g_R.cardInspector, isErase ? L"橡皮擦设置" : (isSdr ? L"排除笔设置" : L"点亮笔设置"));

                if (!isErase) {
                    DrawButton(g, g_R.btnClearChannel, isSdr ? L"清空排除笔迹" : L"清空点亮笔迹", fSub, false,
                               g_hover == CTL_BTN_CLEAR_BRUSH_CHANNEL);
                }
                DrawButton(g, g_R.btnClearAll, isErase ? L"清空全部笔迹" : L"清空全部", fSub, false,
                           g_hover == CTL_BTN_CLEAR_BRUSH_ALL);

                if (!isErase) {
                    DrawTextLeft(g, L"启用画笔蒙版图层", fLabelBold, Color(255, 232, 238, 248), 560, 284, 200, 24);
                    DrawToggleSwitch(g, g_R.brushSwitch, g_cfg.regionBrushEnabled, g_hover == CTL_TOGGLE_BRUSH_ENABLED);
                } else {
                    DrawTextLeft(g, L"橡皮擦会同时擦除点亮笔迹与排除笔迹", fSub, Color(255, 146, 158, 180), 560, 288, 264, 20, true);
                }

                DrawTextLeft(g, isErase ? L"橡皮大小" : L"笔刷大小", fLabel, Color(255, 204, 214, 230), g_R.brushSizeLabel.x, g_R.brushSizeLabel.y, g_R.brushSizeLabel.w, g_R.brushSizeLabel.h);
                swprintf_s(buf, L"%d px", g_brushRadius);
                FillRoundRect(g, g_R.brushSizePill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.brushSizePill);
                DrawSlider(g, g_R.sliderBrushSize, (g_brushRadius - 4) / 116.0f, false,
                           g_hover == CTL_SLIDER_BRUSH_SIZE, g_drag == CTL_SLIDER_BRUSH_SIZE);

                DrawTextLeft(g, isErase ? L"边缘柔和度" : L"笔刷柔和度", fLabel, Color(255, 204, 214, 230), g_R.brushFeatherLabel.x, g_R.brushFeatherLabel.y, g_R.brushFeatherLabel.w, g_R.brushFeatherLabel.h);
                swprintf_s(buf, L"%d%%", g_brushFeather);
                FillRoundRect(g, g_R.brushFeatherPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.brushFeatherPill);
                DrawSlider(g, g_R.sliderBrushFeather, g_brushFeather / 100.0f, false,
                           g_hover == CTL_SLIDER_BRUSH_FEATHER, g_drag == CTL_SLIDER_BRUSH_FEATHER);

                if (g_regionTool == TOOL_BRUSH_HDR) {
                    DrawTextLeft(g, L"点亮笔 HDR 强度 (0–150%)", fLabel, Color(255, 204, 214, 230), g_R.brushStrengthLabel.x, g_R.brushStrengthLabel.y, g_R.brushStrengthLabel.w + 40.0f, g_R.brushStrengthLabel.h);
                    swprintf_s(buf, L"%d%%", g_cfg.regionBrushStrength);
                    FillRoundRect(g, g_R.brushStrengthPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                    DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.brushStrengthPill);
                    DrawSlider(g, g_R.sliderBrushStrength, g_cfg.regionBrushStrength / 150.0f, false,
                               g_hover == CTL_SLIDER_BRUSH_STRENGTH, g_drag == CTL_SLIDER_BRUSH_STRENGTH);

                    DrawTextLeft(g, L"仅亮部生效 (高光门槛 0–95%)", fLabel, Color(255, 204, 214, 230), g_R.brushLumaLabel.x, g_R.brushLumaLabel.y, g_R.brushLumaLabel.w + 40.0f, g_R.brushLumaLabel.h);
                    if (g_cfg.regionBrushLumaMin <= 0) swprintf_s(buf, L"关闭");
                    else swprintf_s(buf, L"%d%%", g_cfg.regionBrushLumaMin);
                    FillRoundRect(g, g_R.brushLumaPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                    DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.brushLumaPill);
                    DrawSlider(g, g_R.sliderBrushLuma, g_cfg.regionBrushLumaMin / 95.0f, false,
                               g_hover == CTL_SLIDER_BRUSH_LUMA, g_drag == CTL_SLIDER_BRUSH_LUMA);
                } else if (isSdr) {
                    // 排除笔 only: its own strength, never the HDR strength / luma gate.
                    DrawTextLeft(g, L"排除笔强度 (0–100%)", fLabel, Color(255, 204, 214, 230), g_R.brushStrengthLabel.x, g_R.brushStrengthLabel.y, g_R.brushStrengthLabel.w + 40.0f, g_R.brushStrengthLabel.h);
                    swprintf_s(buf, L"%d%%", g_cfg.regionBrushExcludeStrength);
                    FillRoundRect(g, g_R.brushStrengthPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                    DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.brushStrengthPill);
                    DrawSlider(g, g_R.sliderBrushStrength, g_cfg.regionBrushExcludeStrength / 100.0f, false,
                               g_hover == CTL_SLIDER_BRUSH_EXCLUDE, g_drag == CTL_SLIDER_BRUSH_EXCLUDE);
                    DrawTextLeft(g, L"· 排除笔会把涂抹处拉回原生 SDR 画面", fSub, Color(255, 146, 158, 180), 560, 478, 264, 18, true);
                    DrawTextLeft(g, L"· 强度越低，保留的 HDR 层次越多", fSub, Color(255, 146, 158, 180), 560, 498, 264, 18, true);
                } else {
                    DrawTextLeft(g, L"· 左键或右键拖动均可快速擦除笔迹", fSub, Color(255, 146, 158, 180), 560, 434, 264, 18, true);
                    DrawTextLeft(g, L"· 橡皮同时擦除点亮笔迹与排除笔迹", fSub, Color(255, 146, 158, 180), 560, 456, 264, 18, true);
                }

                DrawButton(g, g_R.btnBrushFullscreen, isErase ? L"进入全屏擦除" : L"进入全屏直接对着壁纸涂抹",
                           fLabelBold, true, g_hover == CTL_BTN_FULLSCREEN_BRUSH);

                RectL tipBox = {560, 592, 264, 78};
                FillRoundRect(g, tipBox.Scaled(), S(8.0f), Color(255, 20, 24, 34));
                if (isSdr) {
                    DrawTextLeft(g, L"· 左侧画布左键涂抹排除笔迹，右键擦除", fSub, Color(255, 146, 158, 180), 570, 600, 244, 18);
                    DrawTextLeft(g, L"· 拖动「排除笔强度」实时改变 SDR 混合", fSub, Color(255, 146, 158, 180), 570, 621, 244, 18);
                    DrawTextLeft(g, L"· 仅清理 G 通道，不影响点亮笔迹", fSub, Color(255, 146, 158, 180), 570, 642, 244, 18);
                } else if (isErase) {
                    DrawTextLeft(g, L"· 左侧画布左键拖动擦除笔迹", fSub, Color(255, 146, 158, 180), 570, 600, 244, 18);
                    DrawTextLeft(g, L"· 鼠标滚轮可随时调整橡皮大小", fSub, Color(255, 146, 158, 180), 570, 621, 244, 18);
                    DrawTextLeft(g, L"· 擦除后自动保存，Ctrl+Z 可撤销", fSub, Color(255, 146, 158, 180), 570, 642, 244, 18);
                } else {
                    DrawTextLeft(g, L"· 左侧画布左键涂抹，右键快速擦除", fSub, Color(255, 146, 158, 180), 570, 600, 244, 18);
                    DrawTextLeft(g, L"· 鼠标滚轮可随时调整笔刷大小", fSub, Color(255, 146, 158, 180), 570, 621, 244, 18);
                    DrawTextLeft(g, L"· 涂抹后会自动启用并实时生效", fSub, Color(255, 146, 158, 180), 570, 642, 244, 18);
                }
            } else {
                swprintf_s(buf, L"第 %d 层设置", g_activeRegion + 1);
                drawCard(g_R.cardInspector, buf);
                {
                    // v1.2.1 常规 | 局部调色 轻切换
                    FillRoundRect(g, g_R.inspSubSeg.Scaled(), S(7.0f), Color(255, 19, 22, 30));
                    StrokeRoundRect(g, g_R.inspSubSeg.Scaled(), S(7.0f), Color(255, 42, 49, 66), S(1.0f));
                    const wchar_t* subNames[2] = { L"常规", L"局部调色" };
                    const RectL subRects[2] = { g_R.inspSubBasic, g_R.inspSubColor };
                    const ControlId subIds[2] = { CTL_INSP_SUB_BASIC, CTL_INSP_SUB_COLOR };
                    for (int i = 0; i < 2; i++) {
                        if (g_inspSubTab == i) {
                            FillRoundRect(g, subRects[i].Scaled(), S(5.5f), Color(255, 48, 58, 78));
                            StrokeRoundRect(g, subRects[i].Scaled(), S(5.5f), Color(255, 80, 96, 126), S(1.0f));
                            DrawTextCenter(g, subNames[i], i == 0 ? fValue : fBadge, Color(255, 244, 247, 252), subRects[i]);
                        } else {
                            if (g_hover == subIds[i]) FillRoundRect(g, subRects[i].Scaled(), S(5.5f), Color(255, 32, 38, 52));
                            DrawTextCenter(g, subNames[i], i == 0 ? fSub : fBadge, Color(255, 160, 172, 194), subRects[i]);
                        }
                    }
                    if (ar.temp != 0 || ar.contrast != 0 || ar.saturation != 0) {
                        SolidBrush lcd(Color(255, 134, 212, 24));
                        g.FillEllipse(&lcd, S(g_R.inspSubColor.x + g_R.inspSubColor.w - 12.0f), S(g_R.inspSubColor.y + 2.0f), S(6.0f), S(6.0f));
                    }
                }

                if (g_inspSubTab == 0) {
                // Section 1: Effect Mode + Strength + Feather
                FillRoundRect(g, g_R.modeSeg.Scaled(), S(8.0f), Color(255, 19, 22, 30));
                StrokeRoundRect(g, g_R.modeSeg.Scaled(), S(8.0f), Color(255, 42, 49, 66), S(1.0f));
                const wchar_t* modeNames[3] = { L"HDR 增强", L"SDR 排除", L"护眼压暗" };
                for (int i = 0; i < 3; i++) {
                    bool sel = (ar.mode == i);
                    bool hov = (g_hover == (ControlId)(CTL_MODE_0 + i));
                    if (sel) {
                        FillRoundRect(g, g_R.modeOpt[i].Scaled(), S(6.5f), ModeColor(i));
                        DrawTextCenter(g, modeNames[i], fValue, Color(255, 14, 18, 10), g_R.modeOpt[i]);
                    } else {
                        if (hov) FillRoundRect(g, g_R.modeOpt[i].Scaled(), S(6.5f), Color(255, 36, 42, 58));
                        DrawTextCenter(g, modeNames[i], fSub, Color(255, 178, 188, 208), g_R.modeOpt[i]);
                    }
                }
                const wchar_t* sLabel = ar.mode == 0 ? L"HDR 强度" : (ar.mode == 1 ? L"排除强度" : L"压暗幅度");
                DrawTextLeft(g, sLabel, fLabel, Color(255, 206, 215, 232), g_R.strengthLabel.x, g_R.strengthLabel.y, g_R.strengthLabel.w, g_R.strengthLabel.h);
                swprintf_s(buf, L"%d%%", (int)std::lround(ar.strength));
                FillRoundRect(g, g_R.strengthPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.strengthPill);
                DrawSlider(g, g_R.sliderStrength, (float)(ar.strength / MaxRegionStrength(ar.mode)), false,
                           g_hover == CTL_SLIDER_STRENGTH, g_drag == CTL_SLIDER_STRENGTH);

                DrawTextLeft(g, L"边缘柔和羽化", fLabel, Color(255, 206, 215, 232), g_R.featherLabel.x, g_R.featherLabel.y, g_R.featherLabel.w, g_R.featherLabel.h);
                swprintf_s(buf, L"%d%%", (int)std::lround(ar.feather));
                FillRoundRect(g, g_R.featherPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.featherPill);
                DrawSlider(g, g_R.sliderFeather, (float)(ar.feather / 20.0), false,
                           g_hover == CTL_SLIDER_FEATHER, g_drag == CTL_SLIDER_FEATHER);

                // Section 2: Shape Fine-Tuning (only relevant controls for current shape!)
                g.DrawLine(&rDiv, S(560), S(402), S(824), S(402));
                DrawTextLeft(g, L"形状微调", fBadge, Color(255, 134, 146, 168), 560, 405, 120, 16);

                if (ar.shape == 0) {
                    DrawTextLeft(g, L"圆角", fSub, Color(255, 206, 215, 232), g_R.radiusLabel.x, g_R.radiusLabel.y, g_R.radiusLabel.w, g_R.radiusLabel.h);
                    swprintf_s(buf, L"%d%%", (int)std::lround(ar.radius));
                    FillRoundRect(g, g_R.radiusPill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                    DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.radiusPill);
                    DrawSlider(g, g_R.sliderRadius, (float)(ar.radius / 100.0), false,
                               g_hover == CTL_SLIDER_RADIUS, g_drag == CTL_SLIDER_RADIUS);

                    DrawTextLeft(g, L"旋转角度", fSub, Color(255, 206, 215, 232), g_R.rotateLabel.x, g_R.rotateLabel.y, g_R.rotateLabel.w, g_R.rotateLabel.h);
                    swprintf_s(buf, L"%d°", (int)std::lround(ar.angle));
                    FillRoundRect(g, g_R.rotatePill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                    DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.rotatePill);
                    DrawSlider(g, g_R.sliderAngle, (float)((ar.angle + 180.0) / 360.0), false,
                               g_hover == CTL_SLIDER_ANGLE, g_drag == CTL_SLIDER_ANGLE, true);
                } else if (ar.shape == 1) {
                    DrawTextLeft(g, L"旋转角度", fSub, Color(255, 206, 215, 232), g_R.ellipseRotateLabel.x, g_R.ellipseRotateLabel.y, g_R.ellipseRotateLabel.w, g_R.ellipseRotateLabel.h);
                    swprintf_s(buf, L"%d°", (int)std::lround(ar.angle));
                    FillRoundRect(g, g_R.ellipseRotatePill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                    DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.ellipseRotatePill);
                    DrawSlider(g, g_R.sliderEllipseAngle, (float)((ar.angle + 180.0) / 360.0), false,
                               g_hover == CTL_SLIDER_ANGLE, g_drag == CTL_SLIDER_ANGLE, true);
                    DrawTextLeft(g, L"也可直接拖动画布顶部圆点自由旋转", fSub, Color(255, 126, 138, 160), 560, 476, 264, 18, true);
                } else if (ar.shape == 2) {
                    const wchar_t* dirNames[4] = { L"上→下", L"下→上", L"左→右", L"斜45°" };
                    for (int i = 0; i < 4; i++) DrawButton(g, g_R.gradDir[i], dirNames[i], fSub, false, g_hover == (ControlId)(CTL_GRAD_UP + i));
                    DrawButton(g, g_R.gradInvert, L"反转渐变方向（起点 ↔ 终点）", fSub, false, g_hover == CTL_GRAD_INVERT);
                } else {
                    const wchar_t* polyNames[3] = { L"三角形", L"菱形", L"六边形" };
                    for (int i = 0; i < 3; i++) DrawButton(g, g_R.polyQuick[i], polyNames[i], fSub, false, g_hover == (ControlId)(CTL_POLY_TRI + i));
                    DrawButton(g, g_R.btnPolyPick, L"全屏打点绘制多边形", fSub, false, g_hover == CTL_BTN_POLY_PICK);
                    swprintf_s(buf, L"当前 %d/12 顶点", (int)ar.pts.size());
                    DrawTextRight(g, buf, fSub, Color(255, 176, 188, 210), g_R.polyInfo.x, g_R.polyInfo.y, g_R.polyInfo.w, g_R.polyInfo.h);
                }

                // Section 3: Smart Content-Aware Gating (Luma + Hue)
                g.DrawLine(&rDiv, S(560), S(510), S(824), S(510));
                DrawTextLeft(g, L"智能限定（仅亮部 / 指定颜色）", fBadge, Color(255, 134, 146, 168), 560, 514, 260, 16);

                DrawTextLeft(g, L"仅亮部生效 (高光门槛)", fSub, Color(255, 206, 215, 232), g_R.lumaLabel.x, g_R.lumaLabel.y, g_R.lumaLabel.w, g_R.lumaLabel.h);
                if (ar.lumaMin <= 0.005) swprintf_s(buf, L"关闭");
                else swprintf_s(buf, L"%d%%", (int)std::lround(ar.lumaMin));
                FillRoundRect(g, g_R.lumaPill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.lumaPill);
                DrawSlider(g, g_R.sliderLuma, (float)(ar.lumaMin / 95.0), false,
                           g_hover == CTL_SLIDER_LUMA, g_drag == CTL_SLIDER_LUMA);

                DrawToggleSwitch(g, g_R.hueSwitch, ar.hueEnabled, g_hover == CTL_TOGGLE_HUE);
                DrawTextLeft(g, L"仅锁定指定色相", fSub, Color(255, 206, 215, 232), g_R.hueLabel.x, g_R.hueLabel.y, g_R.hueLabel.w, g_R.hueLabel.h);
                DrawToggleChip(g, g_R.btnEyedropper, L"吸管", fSub, g_eyedropperActive, g_hover == CTL_BTN_EYEDROPPER);
                swprintf_s(buf, L"%d°", (int)std::lround(ar.hueCenter));
                FillRoundRect(g, g_R.huePill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.huePill);
                DrawHueBar(g, g_R.rainbowBar, (float)(ar.hueCenter / 360.0), ar.hueEnabled,
                           g_hover == CTL_SLIDER_HUE_CENTER || g_drag == CTL_SLIDER_HUE_CENTER);

                DrawTextLeft(g, L"颜色容差范围", fSub, ar.hueEnabled ? Color(255, 206, 215, 232) : Color(255, 110, 120, 140),
                             g_R.hueRangeLabel.x, g_R.hueRangeLabel.y, g_R.hueRangeLabel.w, g_R.hueRangeLabel.h);
                swprintf_s(buf, L"±%d°", (int)std::lround(ar.hueRange));
                FillRoundRect(g, g_R.hueRangePill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                DrawTextCenter(g, buf, fValue, ar.hueEnabled ? Color(255, 228, 236, 248) : Color(255, 110, 120, 140), g_R.hueRangePill);
                DrawSlider(g, g_R.sliderHueRange, (float)((ar.hueRange - 5.0) / 85.0), !ar.hueEnabled,
                           g_hover == CTL_SLIDER_HUE_RANGE, g_drag == CTL_SLIDER_HUE_RANGE);
                } else {
                    // ---- 局部调色: per-layer local colour grade (temp / contrast / saturation) ----
                    DrawTextLeft(g, L"仅作用于本层目标色，三项全 0 时自动跳过", fSub, Color(255, 126, 138, 160), 560, 288, 264, 18);
                    auto drawSignedRow = [&](const wchar_t* title, const wchar_t* hint, int value, const RectL& sl, ControlId id) {
                        if (value > 0) swprintf_s(buf, L"+%d", value);
                        else swprintf_s(buf, L"%d", value);
                        DrawTextLeft(g, title, fLabel, Color(255, 206, 215, 232), 560, sl.y - 24.0f, 96, 18);
                        DrawTextLeft(g, hint, fSub, Color(255, 126, 138, 160), 650, sl.y - 24.0f, 120, 18);
                        RectL pillR = { 772, sl.y - 26.0f, 52, 20 };
                        FillRoundRect(g, pillR.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                        DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), pillR);
                        DrawSlider(g, sl, (value + 50.0f) / 100.0f, false, g_hover == id, g_drag == id, true);
                    };
                    drawSignedRow(L"局部色温", L"冷蓝 ↔ 暖金", ar.temp, g_R.sliderLcTemp, CTL_SLIDER_REG_TEMP);
                    drawSignedRow(L"局部对比度", L"压缩 ↔ 拉大", ar.contrast, g_R.sliderLcContrast, CTL_SLIDER_REG_CONTRAST);
                    drawSignedRow(L"局部饱和度", L"黑白 ↔ 艳丽", ar.saturation, g_R.sliderLcSaturation, CTL_SLIDER_REG_SATURATION);
                    DrawButton(g, g_R.btnResetLc, L"重置本层调色", fLabelBold, false, g_hover == CTL_BTN_RESET_REG_COLOR);
                    RectL lcTip = {560, 556, 264, 74};
                    FillRoundRect(g, lcTip.Scaled(), S(8.0f), Color(255, 20, 24, 34));
                    DrawTextLeft(g, L"· 色温：负值偏冷蓝，正值偏暖金", fSub, Color(255, 146, 158, 180), 570, 562, 244, 18);
                    DrawTextLeft(g, L"· 对比度：以 SDR 中灰为轴压缩/拉伸", fSub, Color(255, 146, 158, 180), 570, 581, 244, 18);
                    DrawTextLeft(g, L"· 饱和度：-50 为黑白，+50 为双倍艳度", fSub, Color(255, 146, 158, 180), 570, 600, 244, 18);
                }
            }
        }

        // ---------------- Adaptive Shared Footer ----------------
        RectL fRep = DynFooterRepairRect();
        RectL fSav = DynFooterSaveRect();
        RectL fCls = DynFooterCloseRect();
        DrawButton(g, fRep, L"修复安装", fLabel, false, g_hover == CTL_BTN_REPAIR);

        if (!g_toastText.empty() && GetTickCount() < g_toastExpire) {
            float tx = fRep.x + fRep.w + 14.0f;
            float tw = (std::max)(80.0f, fSav.x - tx - 14.0f);
            DrawTextLeft(g, g_toastText, fSub, Color(255, 158, 226, 56), tx, 704, tw, 22, true);
        }

        DrawButton(g, fSav, L"保存并应用", fLabelBold, true, g_hover == CTL_BTN_SAVE);
        DrawButton(g, fCls, L"关闭", fLabel, false, g_hover == CTL_BTN_CLOSE);
    }

    BitBlt(hdc, 0, 0, cw, ch, memDc, 0, 0, SRCCOPY);
    SelectObject(memDc, oldBmp);
    DeleteObject(memBmp);
    DeleteDC(memDc);
}

static void PaintWindow(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc{};
    GetClientRect(hwnd, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;
    if (cw > 0 && ch > 0) RenderPanelToDC(hdc, cw, ch);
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

// ---------------- Fullscreen interactive screen draw / brush overlay (UpdateLayeredWindow) ----------------
// A per-pixel-alpha layered popup covering the primary monitor's physical rcMonitor rect.
// Tool adapts to the active layer: rectangle / ellipse marquee, gradient drag, polygon points, or soft brush.
enum OverlayTool { OT_RECT = 0, OT_ELLIPSE = 1, OT_GRADIENT = 2, OT_POLYGON = 3, OT_BRUSH = 4, OT_WAND = 5, OT_EYEDROPPER = 6 };

static const wchar_t* kOverlayClass = L"RtxHdrRegionOverlay";
static bool g_overlayClassRegistered = false;
static HWND g_overlay = nullptr;
static HWND g_overlayPanel = nullptr;
static RECT g_overlayMon = {};
static int g_overlayW = 0, g_overlayH = 0;
static UINT g_overlayDpi = 96;
static HDC g_overlayMemDc = nullptr;
static HBITMAP g_overlayBmp = nullptr;
static HGDIOBJ g_overlayOldBmp = nullptr;
static void* g_overlayBits = nullptr;
static Bitmap* g_overlayDesktopBmp = nullptr; // captured primary desktop for OT_WAND / OT_EYEDROPPER

static int g_overlayTool = OT_RECT;
static bool g_overlayDrag = false;       // rect / ellipse / gradient marquee
static int g_overlayDragButton = 0;
static bool g_overlayPainting = false;   // brush stroke in progress
static int g_overlayPaintButton = 0;     // 1 = left paint, 2 = right temporary eraser
static POINT g_overlayStart = {};
static POINT g_overlayCur = {};
static POINT g_overlayMouse = {};
static bool g_overlayMouseValid = false;
static std::vector<POINT> g_overlayPts;            // polygon points (client physical px)
static std::vector<uint8_t> g_overlayBrush;        // overlay working copy of the RG8 mask
static std::vector<std::vector<uint8_t>> g_overlayBrushUndo; // up to 16 stroke undo snapshots
static int g_overlayBrushMode = 0;
static float g_overlayBrushRadius = 24.0f;         // in mask pixels
static float g_overlayBrushFeather = 0.55f;        // 0..1
static float g_overlayBrushLastX = 0.0f, g_overlayBrushLastY = 0.0f; // mask coords
static RECT g_overlayDoneRect = {};                // top-right brush "完成" button hit rect
static RECT g_overlayBarBtns[7] = {};              // brush top bar: 0=HDR,1=SDR,2=Erase,3=Undo,4=Clear,5=Done,6=Cancel
static RECT g_overlayPolyBtns[3] = {};             // poly top bar: 0=UndoPt,1=Close,2=Cancel
static RECT g_overlayToolbarBox = {};              // bounding box of top bar (blocks accidental painting)
static bool g_overlayPending = false;
static DWORD g_overlayLastPaint = 0;
static bool g_overlaySuppressCaptureChange = false;
static std::wstring g_overlayError;
static DWORD g_overlayErrorUntil = 0;

static float OverlaySc() { return (float)g_overlayDpi / 96.0f; }

static POINT OverlayPtFromLParam(LPARAM lp) {
    int x = (short)LOWORD(lp);
    int y = (short)HIWORD(lp);
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > g_overlayW - 1) x = g_overlayW - 1;
    if (y > g_overlayH - 1) y = g_overlayH - 1;
    POINT p = { x, y };
    return p;
}

static bool OverlayPtInRect(const RECT& r, POINT p) {
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}

static void ReleaseOverlaySurface() {
    if (g_overlayMemDc && g_overlayOldBmp) SelectObject(g_overlayMemDc, g_overlayOldBmp);
    g_overlayOldBmp = nullptr;
    if (g_overlayBmp) { DeleteObject(g_overlayBmp); g_overlayBmp = nullptr; }
    if (g_overlayMemDc) { DeleteDC(g_overlayMemDc); g_overlayMemDc = nullptr; }
    g_overlayBits = nullptr;
}

static void UnregisterOverlayClass() {
    if (g_overlayClassRegistered) {
        UnregisterClassW(kOverlayClass, GetModuleHandleW(nullptr));
        g_overlayClassRegistered = false;
    }
}

static RECT OverlaySelRect() {
    RECT r;
    r.left = (std::min)(g_overlayStart.x, g_overlayCur.x);
    r.top = (std::min)(g_overlayStart.y, g_overlayCur.y);
    r.right = (std::max)(g_overlayStart.x, g_overlayCur.x);
    r.bottom = (std::max)(g_overlayStart.y, g_overlayCur.y);
    return r;
}

static void OverlayRequestPaint(bool force);
static void PaintOverlayNow();

static void OverlayReleaseCapture() {
    g_overlaySuppressCaptureChange = true;
    if (g_overlay && GetCapture() == g_overlay) ReleaseCapture();
    g_overlaySuppressCaptureChange = false;
}

static void CloseOverlay(bool applied, const std::wstring& msg, bool restorePanel = true) {
    HWND ov = g_overlay;
    HWND panel = g_overlayPanel;
    if (!ov && !g_overlayMemDc && !g_overlayBmp) {
        g_overlay = nullptr;
        g_overlayPanel = nullptr;
        return;
    }
    g_overlay = nullptr;
    g_overlayPanel = nullptr;
    if (ov) {
        g_overlaySuppressCaptureChange = true;
        if (GetCapture() == ov) ReleaseCapture();
        g_overlaySuppressCaptureChange = false;
        KillTimer(ov, 2);
        DestroyWindow(ov);
    }
    g_overlayPending = false;
    g_overlayDrag = false;
    g_overlayDragButton = 0;
    g_overlayPainting = false;
    g_overlayPaintButton = 0;
    g_overlayPts.clear();
    g_overlayBrush.clear();
    g_overlayBrushUndo.clear();
    g_overlayError.clear();
    g_overlayErrorUntil = 0;
    g_overlayDoneRect = RECT{ 0, 0, 0, 0 };
    g_overlayToolbarBox = RECT{ 0, 0, 0, 0 };
    memset(g_overlayBarBtns, 0, sizeof(g_overlayBarBtns));
    memset(g_overlayPolyBtns, 0, sizeof(g_overlayPolyBtns));
    g_overlayLastPaint = 0;
    if (g_overlayDesktopBmp) { delete g_overlayDesktopBmp; g_overlayDesktopBmp = nullptr; }
    ReleaseOverlaySurface();
    UnregisterOverlayClass();
    if (restorePanel && panel && IsWindow(panel)) {
        ShowWindow(panel, SW_SHOW);
        SetForegroundWindow(panel);
        EnsureBrushLoaded();
        InvalidateRect(panel, nullptr, FALSE);
        if (applied) ShowToast(panel, msg.empty() ? L"✓ 已应用屏幕绘制" : msg);
    }
}

static bool ApplyOverlayRectEllipse() {
    RECT sel = OverlaySelRect();
    int sw = sel.right - sel.left;
    int sh = sel.bottom - sel.top;
    int minpx = (std::max)(6, (int)std::lround(6.0f * OverlaySc()));
    if (sw < minpx || sh < minpx || g_overlayW <= 0 || g_overlayH <= 0) return false;
    NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
    HdrRegion nr = g_cfg.regions[g_activeRegion];
    nr.shape = (g_overlayTool == OT_ELLIPSE) ? 1 : 0;
    nr.angle = 0.0; // the marquee preview is axis-aligned, so the applied layer matches it
    nr.x = (double)sel.left / (double)g_overlayW;
    nr.y = (double)sel.top / (double)g_overlayH;
    nr.w = (double)sw / (double)g_overlayW;
    nr.h = (double)sh / (double)g_overlayH;
    g_cfg.regions[g_activeRegion] = SanitizeRegion(nr);
    g_cfg.regionEnabled = true;
    SaveCurrentSettings();
    CloseOverlay(true, g_overlayTool == OT_ELLIPSE ? L"✓ 已应用屏幕椭圆选区" : L"✓ 已应用屏幕矩形选区");
    return true;
}

static bool ApplyOverlayGradient() {
    double dx = (double)g_overlayCur.x - (double)g_overlayStart.x;
    double dy = (double)g_overlayCur.y - (double)g_overlayStart.y;
    if (std::sqrt(dx * dx + dy * dy) < 6.0 * (double)OverlaySc()) return false;
    if (g_overlayW <= 0 || g_overlayH <= 0) return false;
    NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
    HdrRegion nr = g_cfg.regions[g_activeRegion];
    nr.shape = 2; // p0 = drag start (100% effect), p1 = drag end (0% effect); reversed direction allowed
    nr.x = ClampD((double)g_overlayStart.x / (double)g_overlayW, 0.0, 1.0);
    nr.y = ClampD((double)g_overlayStart.y / (double)g_overlayH, 0.0, 1.0);
    nr.w = ClampD((double)g_overlayCur.x / (double)g_overlayW, 0.0, 1.0);
    nr.h = ClampD((double)g_overlayCur.y / (double)g_overlayH, 0.0, 1.0);
    g_cfg.regions[g_activeRegion] = SanitizeRegion(nr);
    g_cfg.regionEnabled = true;
    SaveCurrentSettings();
    CloseOverlay(true, L"✓ 已应用线性渐变图层");
    return true;
}

static bool CloseOverlayPolygon() {
    if (g_overlayPts.size() < 3) {
        g_overlayError = L"多边形至少需要 3 个点（当前 " + std::to_wstring(g_overlayPts.size()) + L" 个）";
        g_overlayErrorUntil = GetTickCount() + 3000;
        OverlayRequestPaint(true);
        return false;
    }
    if (g_overlayW <= 0 || g_overlayH <= 0) return false;
    NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
    HdrRegion nr = g_cfg.regions[g_activeRegion];
    nr.shape = 3;
    nr.angle = 0.0;
    nr.pts.clear();
    for (size_t i = 0; i < g_overlayPts.size() && i < (size_t)kMaxPolyPts; ++i) {
        nr.pts.push_back(PtNorm(ClampD((double)g_overlayPts[i].x / (double)g_overlayW, 0.0, 1.0),
                                ClampD((double)g_overlayPts[i].y / (double)g_overlayH, 0.0, 1.0)));
    }
    g_cfg.regions[g_activeRegion] = SanitizeRegion(nr);
    g_cfg.regionEnabled = true;
    SaveCurrentSettings();
    CloseOverlay(true, L"✓ 已应用多边形图层");
    return true;
}

static bool CommitOverlayBrush() {
    if (g_overlayBrush.size() != kMaskPixels) return false;
    if (!WriteMaskAndCommit(g_overlayBrush, true)) {
        g_overlayError = L"写入画笔蒙版失败，请检查磁盘/权限后重试";
        g_overlayErrorUntil = GetTickCount() + 4000;
        OverlayRequestPaint(true);
        return false;
    }
    CloseOverlay(true, L"✓ 已保存画笔蒙版并生效");
    return true;
}

static void OverlayPolygonAdd(POINT p) {
    float sc = OverlaySc();
    if (g_overlayPts.size() >= (size_t)kMaxPolyPts) {
        g_overlayError = L"已达到 12 个顶点：双击 / Enter / 点击起点闭合";
        g_overlayErrorUntil = GetTickCount() + 2500;
        return;
    }
    if (!g_overlayPts.empty()) {
        POINT last = g_overlayPts.back();
        int dupe = (int)std::lround(3.0f * sc);
        if (std::abs(p.x - last.x) <= dupe && std::abs(p.y - last.y) <= dupe) return;
    }
    g_overlayPts.push_back(p);
}

static bool OverlayPolygonNearFirst(POINT p) {
    if (g_overlayPts.size() < 3) return false;
    float th = (std::max)(8.0f, 12.0f * OverlaySc());
    float dx = (float)(p.x - g_overlayPts[0].x);
    float dy = (float)(p.y - g_overlayPts[0].y);
    return std::sqrt(dx * dx + dy * dy) <= th;
}

static void OverlayBrushStampTo(POINT p, bool fromLast) {
    if (g_overlayW <= 0 || g_overlayH <= 0 || g_overlayBrush.size() != kMaskPixels) return;
    float mx = (float)p.x / (float)g_overlayW * (float)kMaskW;
    float my = (float)p.y / (float)g_overlayH * (float)kMaskH;
    int mode = (g_overlayPainting && g_overlayPaintButton == 2) ? 2 : g_overlayBrushMode;
    if (fromLast) {
        StampMaskSegment(g_overlayBrush, g_overlayBrushLastX, g_overlayBrushLastY, mx, my, mode,
                         g_overlayBrushRadius, g_overlayBrushFeather);
    } else {
        StampMaskCircle(g_overlayBrush, mx, my, mode, g_overlayBrushRadius, g_overlayBrushFeather);
    }
    g_overlayBrushLastX = mx;
    g_overlayBrushLastY = my;
}

static void DrawOverlayHintCapsule(Graphics& g, const wchar_t* hint, float sc, int mw) {
    FontFamily ff(L"Microsoft YaHei UI");
    Font fHint(&ff, 14.0f * sc, FontStyleBold, UnitPixel);
    RectF measureLayout(0, 0, 4000.0f * sc, 200.0f * sc);
    RectF measured;
    g.MeasureString(hint, -1, &fHint, measureLayout, &measured);
    float hh = 42.0f * sc;
    float hw = measured.Width + 52.0f * sc;
    float maxW = (float)mw - 16.0f * sc;
    if (hw > maxW) hw = maxW;
    float hx = ((float)mw - hw) * 0.5f;
    if (hx < 8.0f * sc) hx = 8.0f * sc;
    float hy = 26.0f * sc;
    RectF pill(hx, hy, hw, hh);
    FillRoundRect(g, pill, hh * 0.5f, Color(230, 14, 18, 26));
    StrokeRoundRect(g, pill, hh * 0.5f, Color(210, 78, 90, 112), 1.2f * sc);
    SolidBrush gdot(Color(255, 118, 185, 0));
    g.FillEllipse(&gdot, hx + 18.0f * sc, hy + hh * 0.5f - 4.5f * sc, 9.0f * sc, 9.0f * sc);
    SolidBrush hbr(Color(255, 244, 247, 252));
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    RectF tr(hx + 14.0f * sc, hy, hw - 14.0f * sc, hh);
    g.DrawString(hint, -1, &fHint, tr, &sf, &hbr);
}

static void DrawOverlayErrorPill(Graphics& g, const std::wstring& err, float sc, int mw, int mh) {
    FontFamily ff(L"Microsoft YaHei UI");
    Font fErr(&ff, 13.0f * sc, FontStyleBold, UnitPixel);
    RectF measureLayout(0, 0, 4000.0f * sc, 200.0f * sc);
    RectF measured;
    g.MeasureString(err.c_str(), -1, &fErr, measureLayout, &measured);
    float hh = 38.0f * sc;
    float hw = measured.Width + 44.0f * sc;
    if (hw > (float)mw - 16.0f * sc) hw = (float)mw - 16.0f * sc;
    float hx = ((float)mw - hw) * 0.5f;
    if (hx < 8.0f * sc) hx = 8.0f * sc;
    float hy = (float)mh - 88.0f * sc;
    RectF pill(hx, hy, hw, hh);
    FillRoundRect(g, pill, hh * 0.5f, Color(235, 14, 18, 26));
    StrokeRoundRect(g, pill, hh * 0.5f, Color(230, 245, 158, 11), 1.2f * sc);
    SolidBrush tbr(Color(255, 255, 214, 150));
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    g.DrawString(err.c_str(), -1, &fErr, pill, &sf, &tbr);
}

static void PaintOverlayNow() {
    if (!g_overlay || !g_overlayMemDc || !g_overlayBits) return;
    g_overlayLastPaint = GetTickCount();
    const int mw = g_overlayW, mh = g_overlayH;
    const float sc = OverlaySc();
    const int tool = g_overlayTool;

    {
        Graphics g(g_overlayMemDc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        g.SetCompositingMode(CompositingModeSourceCopy);
        g.Clear(Color(0, 0, 0, 0));
        g.SetCompositingMode(CompositingModeSourceOver);

        // Semi-transparent dark mask over the whole primary monitor.
        SolidBrush dim((tool == OT_EYEDROPPER) ? Color(36, 6, 8, 13)
                     : ((tool == OT_WAND) ? Color(86, 6, 8, 13)
                     : ((tool == OT_BRUSH) ? Color(102, 6, 8, 13) : Color(150, 6, 8, 13))));
        g.FillRectangle(&dim, 0, 0, mw, mh);
        g_overlayDoneRect = RECT{ 0, 0, 0, 0 };
        g_overlayToolbarBox = RECT{ 0, 0, 0, 0 };
        memset(g_overlayBarBtns, 0, sizeof(g_overlayBarBtns));
        memset(g_overlayPolyBtns, 0, sizeof(g_overlayPolyBtns));

        if (tool == OT_RECT || tool == OT_ELLIPSE) {
            if (g_overlayDrag) {
                RECT sel = OverlaySelRect();
                int selW = sel.right - sel.left;
                int selH = sel.bottom - sel.top;
                if (selW > 0 && selH > 0) {
                    // Punch a fully transparent hole so the desktop wallpaper shows through clearly.
                    g.SetCompositingMode(CompositingModeSourceCopy);
                    SolidBrush clear(Color(0, 0, 0, 0));
                    if (tool == OT_ELLIPSE) g.FillEllipse(&clear, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                    else g.FillRectangle(&clear, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                    g.SetCompositingMode(CompositingModeSourceOver);

                    Pen halo(Color(170, 0, 0, 0), 5.0f * sc);
                    Pen border(Color(255, 118, 185, 0), 2.4f * sc);
                    if (tool == OT_ELLIPSE) {
                        g.DrawEllipse(&halo, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                        g.DrawEllipse(&border, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                    } else {
                        g.DrawRectangle(&halo, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                        g.DrawRectangle(&border, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                    }

                    wchar_t info[128];
                    int xp = (int)std::lround(100.0 * sel.left / (double)mw);
                    int yp = (int)std::lround(100.0 * sel.top / (double)mh);
                    int wp = (int)std::lround(100.0 * selW / (double)mw);
                    int hpct = (int)std::lround(100.0 * selH / (double)mh);
                    swprintf_s(info, L"X%d%% Y%d%% · %d%%×%d%% · %d×%d px", xp, yp, wp, hpct, selW, selH);

                    FontFamily ff(L"Microsoft YaHei UI");
                    Font fInfo(&ff, 12.5f * sc, FontStyleBold, UnitPixel);
                    RectF measureLayout(0, 0, 4000.0f * sc, 200.0f * sc);
                    RectF measured;
                    g.MeasureString(info, -1, &fInfo, measureLayout, &measured);
                    float bw = measured.Width + 26.0f * sc;
                    float bh = 32.0f * sc;
                    float bx = (float)sel.right + 12.0f * sc;
                    float by = (float)sel.top + 12.0f * sc;
                    if (bx + bw > (float)mw - 8.0f * sc) bx = (float)sel.left - bw - 12.0f * sc;
                    if (bx < 8.0f * sc) bx = 8.0f * sc;
                    if (by + bh > (float)mh - 8.0f * sc) by = (float)mh - bh - 8.0f * sc;
                    if (by < 8.0f * sc) by = 8.0f * sc;
                    RectF pill(bx, by, bw, bh);
                    FillRoundRect(g, pill, 8.0f * sc, Color(235, 14, 18, 26));
                    StrokeRoundRect(g, pill, 8.0f * sc, Color(215, 118, 185, 0), 1.0f * sc);
                    SolidBrush tbr(Color(255, 236, 244, 220));
                    StringFormat sf;
                    sf.SetAlignment(StringAlignmentCenter);
                    sf.SetLineAlignment(StringAlignmentCenter);
                    sf.SetFormatFlags(StringFormatFlagsNoWrap);
                    g.DrawString(info, -1, &fInfo, pill, &sf, &tbr);
                }
            }
        } else if (tool == OT_GRADIENT) {
            if (g_overlayDrag) {
                float x0 = (float)g_overlayStart.x, y0 = (float)g_overlayStart.y;
                float x1 = (float)g_overlayCur.x, y1 = (float)g_overlayCur.y;
                float dx = x1 - x0, dy = y1 - y0;
                float len = std::sqrt(dx * dx + dy * dy);
                if (len > 1.0f) {
                    float ux = dx / len, uy = dy / len;
                    float nx = -uy, ny = ux;
                    float halfW = 58.0f * sc;
                    // transition-band preview: opaque green at the start, fading to transparent at the end
                    PointF band[4] = {
                        PointF(x0 - nx * halfW, y0 - ny * halfW),
                        PointF(x0 + nx * halfW, y0 + ny * halfW),
                        PointF(x1 + nx * halfW, y1 + ny * halfW),
                        PointF(x1 - nx * halfW, y1 - ny * halfW)
                    };
                    LinearGradientBrush lgb(PointF(x0, y0), PointF(x1, y1),
                                            Color(150, 118, 185, 0), Color(0, 118, 185, 0));
                    g.FillPolygon(&lgb, band, 4);
                    SolidBrush cap0(Color(96, 118, 185, 0));
                    g.FillEllipse(&cap0, x0 - halfW, y0 - halfW, halfW * 2.0f, halfW * 2.0f);

                    // direction arrow
                    Pen shadow(Color(200, 0, 0, 0), 7.0f * sc);
                    g.DrawLine(&shadow, x0, y0, x1, y1);
                    Pen line(Color(255, 150, 222, 24), 3.0f * sc);
                    g.DrawLine(&line, x0, y0, x1, y1);
                    float ah = 20.0f * sc, aw = 9.0f * sc;
                    PointF tip(x1 + ux * 2.0f * sc, y1 + uy * 2.0f * sc);
                    float bx = x1 - ux * ah, by = y1 - uy * ah;
                    PointF tri[3] = {
                        tip,
                        PointF(bx - uy * aw, by + ux * aw),
                        PointF(bx + uy * aw, by - ux * aw)
                    };
                    SolidBrush ab(Color(255, 150, 222, 24));
                    g.FillPolygon(&ab, tri, 3);

                    // 50% midpoint tick
                    float mx = x0 + dx * 0.5f, my = y0 + dy * 0.5f;
                    Pen mid(Color(215, 255, 255, 255), 2.0f * sc);
                    mid.SetDashStyle(DashStyleDash);
                    g.DrawLine(&mid, mx - nx * 34.0f * sc, my - ny * 34.0f * sc,
                               mx + nx * 34.0f * sc, my + ny * 34.0f * sc);

                    // draggable endpoint markers
                    SolidBrush endFill(Color(255, 248, 250, 252));
                    Pen endPen(Color(255, 118, 185, 0), 2.5f * sc);
                    g.FillEllipse(&endFill, x0 - 8.0f * sc, y0 - 8.0f * sc, 16.0f * sc, 16.0f * sc);
                    g.DrawEllipse(&endPen, x0 - 8.0f * sc, y0 - 8.0f * sc, 16.0f * sc, 16.0f * sc);
                    SolidBrush endFill1(Color(255, 14, 18, 26));
                    g.FillEllipse(&endFill1, x1 - 7.0f * sc, y1 - 7.0f * sc, 14.0f * sc, 14.0f * sc);
                    g.DrawEllipse(&endPen, x1 - 7.0f * sc, y1 - 7.0f * sc, 14.0f * sc, 14.0f * sc);

                    // "100% -> 0%" direction label near the start
                    FontFamily ff(L"Microsoft YaHei UI");
                    Font fTag(&ff, 11.5f * sc, FontStyleBold, UnitPixel);
                    SolidBrush tb(Color(255, 238, 246, 230));
                    StringFormat sf;
                    sf.SetAlignment(StringAlignmentCenter);
                    sf.SetLineAlignment(StringAlignmentCenter);
                    sf.SetFormatFlags(StringFormatFlagsNoWrap);
                    wchar_t tag[64];
                    swprintf_s(tag, L"渐变：起点 100%% → 终点 0%%");
                    RectF tagR(x0 - 90.0f * sc, y0 - 40.0f * sc, 180.0f * sc, 22.0f * sc);
                    if (tagR.Y < 78.0f * sc) tagR.Y = 78.0f * sc;
                    if (tagR.Y > (float)mh - 30.0f * sc) tagR.Y = (float)mh - 30.0f * sc;
                    g.DrawString(tag, -1, &fTag, tagR, &sf, &tb);
                }
            }
        } else if (tool == OT_POLYGON) {
            int n = (int)g_overlayPts.size();
            if (n > 0) {
                std::vector<PointF> pf((size_t)n);
                for (int i = 0; i < n; ++i) pf[(size_t)i] = PointF((REAL)g_overlayPts[(size_t)i].x, (REAL)g_overlayPts[(size_t)i].y);
                if (n >= 3) {
                    SolidBrush fill(Color(54, 118, 185, 0));
                    g.FillPolygon(&fill, pf.data(), n);
                }
                Pen line(Color(255, 150, 222, 24), 2.6f * sc);
                if (n >= 2) g.DrawLines(&line, pf.data(), n);
                if (n >= 3) {
                    Pen closePen(Color(140, 150, 222, 24), 1.6f * sc);
                    closePen.SetDashStyle(DashStyleDash);
                    g.DrawLine(&closePen, pf[(size_t)n - 1], pf[0]);
                }
                if (g_overlayMouseValid) {
                    PointF mp((REAL)g_overlayMouse.x, (REAL)g_overlayMouse.y);
                    Pen hov(Color(180, 244, 247, 252), 1.5f * sc);
                    hov.SetDashStyle(DashStyleDash);
                    g.DrawLine(&hov, pf[(size_t)n - 1], mp);
                    if (n >= 2) g.DrawLine(&hov, mp, pf[0]);
                }
                for (int i = 0; i < n; ++i) {
                    bool first = (i == 0);
                    float rad = (first && n >= 3) ? 10.0f * sc : 6.0f * sc;
                    SolidBrush vb(first ? Color(255, 150, 222, 24) : Color(255, 248, 250, 252));
                    g.FillEllipse(&vb, pf[(size_t)i].X - rad, pf[(size_t)i].Y - rad, rad * 2.0f, rad * 2.0f);
                    Pen vp(Color(255, 10, 13, 18), 1.5f * sc);
                    g.DrawEllipse(&vp, pf[(size_t)i].X - rad, pf[(size_t)i].Y - rad, rad * 2.0f, rad * 2.0f);
                    if (first && n >= 3) {
                        Pen ring(Color(255, 255, 255, 255), 1.5f * sc);
                        g.DrawEllipse(&ring, pf[0].X - rad - 3.0f * sc, pf[0].Y - rad - 3.0f * sc,
                                      (rad + 3.0f * sc) * 2.0f, (rad + 3.0f * sc) * 2.0f);
                    }
                }
            }
        } else if (tool == OT_BRUSH) {
            // live mask preview (green = HDR paint, amber = SDR exclude paint)
            PaintMaskPreview(g, RectF(0.0f, 0.0f, (REAL)mw, (REAL)mh), g_overlayBrush, 1.0f);
            if (g_overlayMouseValid) {
                float rad = g_overlayBrushRadius * (float)mh / 288.0f;
                float mx = (float)g_overlayMouse.x, my = (float)g_overlayMouse.y;
                bool erasing = (g_overlayPainting && g_overlayPaintButton == 2) || (!g_overlayPainting && g_overlayBrushMode == 2);
                Color ringC = erasing ? Color(255, 244, 247, 252)
                                      : (g_overlayBrushMode == 1 ? Color(255, 245, 158, 11) : Color(255, 118, 185, 0));
                Pen outer(Color(220, 0, 0, 0), 4.0f * sc);
                g.DrawEllipse(&outer, mx - rad - 2.0f * sc, my - rad - 2.0f * sc,
                              (rad + 2.0f * sc) * 2.0f, (rad + 2.0f * sc) * 2.0f);
                Pen inner(ringC, 2.0f * sc);
                g.DrawEllipse(&inner, mx - rad, my - rad, rad * 2.0f, rad * 2.0f);
                if (g_overlayBrushFeather > 0.01f) {
                    float ir = rad * (1.0f - g_overlayBrushFeather);
                    Pen ip(Color(135, 255, 255, 255), 1.0f * sc);
                    ip.SetDashStyle(DashStyleDash);
                    g.DrawEllipse(&ip, mx - ir, my - ir, ir * 2.0f, ir * 2.0f);
                }
            }
            // Floating top toolbar for brush painting: mode switches + undo + clear + done + cancel
            {
                FontFamily ff(L"Microsoft YaHei UI");
                Font fBar(&ff, 12.5f * sc, FontStyleBold, UnitPixel);
                const wchar_t* labels[7] = { L"点亮 HDR", L"排除 SDR", L"橡皮擦", L"撤销", L"清空", L"完成 ✓", L"取消" };
                const float widths[7] = { 84.0f, 84.0f, 68.0f, 56.0f, 56.0f, 82.0f, 56.0f };
                const float gap = 6.0f * sc;
                const float padX = 12.0f * sc;
                const float padY = 8.0f * sc;
                const float btnH = 32.0f * sc;
                float totalW = padX * 2.0f + gap * 6.0f;
                for (int i = 0; i < 7; i++) totalW += widths[i] * sc;
                float barH = btnH + padY * 2.0f;
                float barX = ((float)mw - totalW) * 0.5f;
                if (barX < 8.0f * sc) barX = 8.0f * sc;
                float barY = 22.0f * sc;

                RectF barR(barX, barY, totalW, barH);
                FillRoundRect(g, barR, barH * 0.5f, Color(236, 14, 18, 26));
                StrokeRoundRect(g, barR, barH * 0.5f, Color(210, 74, 86, 110), 1.2f * sc);
                g_overlayToolbarBox = RECT{ (LONG)std::floor(barX), (LONG)std::floor(barY),
                                            (LONG)std::ceil(barX + totalW), (LONG)std::ceil(barY + barH) };

                StringFormat sf;
                sf.SetAlignment(StringAlignmentCenter);
                sf.SetLineAlignment(StringAlignmentCenter);
                sf.SetFormatFlags(StringFormatFlagsNoWrap);

                float cx = barX + padX;
                for (int i = 0; i < 7; i++) {
                    float bw = widths[i] * sc;
                    RectF br(cx, barY + padY, bw, btnH);
                    g_overlayBarBtns[i] = RECT{ (LONG)std::floor(br.X), (LONG)std::floor(br.Y),
                                                (LONG)std::ceil(br.X + br.Width), (LONG)std::ceil(br.Y + br.Height) };
                    bool hov = g_overlayMouseValid && OverlayPtInRect(g_overlayBarBtns[i], g_overlayMouse);
                    bool active = (i < 3 && g_overlayBrushMode == i);
                    bool disabled = (i == 3 && g_overlayBrushUndo.empty());
                    Color bg = Color(255, 34, 40, 54);
                    Color fg = Color(255, 224, 232, 245);
                    if (disabled) {
                        bg = Color(255, 24, 28, 38);
                        fg = Color(255, 96, 106, 126);
                    } else if (i == 5) {
                        bg = hov ? Color(255, 134, 206, 12) : Color(255, 118, 185, 0);
                        fg = Color(255, 14, 18, 10);
                    } else if (active) {
                        bg = (i == 1) ? Color(255, 245, 158, 11)
                           : (i == 2) ? Color(255, 214, 222, 238)
                           : Color(255, 118, 185, 0);
                        fg = Color(255, 14, 18, 10);
                    } else if (hov) {
                        bg = Color(255, 52, 62, 82);
                    }
                    FillRoundRect(g, br, btnH * 0.5f, bg);
                    SolidBrush tbr(fg);
                    g.DrawString(labels[i], -1, &fBar, br, &sf, &tbr);
                    cx += bw + gap;
                }
                g_overlayDoneRect = g_overlayBarBtns[5];

                // Compact hint below the floating bar
                Font fSub(&ff, 11.5f * sc, FontStyleRegular, UnitPixel);
                wchar_t sub[128];
                swprintf_s(sub, L"滚轮调大小（当前 %d px）· 右键快速擦除 · Ctrl+Z 撤销 · Enter 完成 · ESC 取消",
                           (int)std::lround(g_overlayBrushRadius));
                RectF subR(barX, barY + barH + 8.0f * sc, totalW, 22.0f * sc);
                FillRoundRect(g, subR, 11.0f * sc, Color(185, 12, 16, 24));
                SolidBrush sbr(Color(235, 210, 220, 236));
                g.DrawString(sub, -1, &fSub, subR, &sf, &sbr);
            }
        } else if (tool == OT_WAND) {
            // Live mask preview for fullscreen magic wand
            PaintMaskPreview(g, RectF(0.0f, 0.0f, (REAL)mw, (REAL)mh), g_overlayBrush, 1.0f);
            FontFamily ff(L"Microsoft YaHei UI");
            Font fBar(&ff, 12.5f * sc, FontStyleBold, UnitPixel);
            const wchar_t* labels[7] = {
                L"点亮 HDR", L"排除 SDR", g_wandContiguous ? L"仅相邻" : L"全图同色",
                L"撤销", L"清空", L"完成 ✓", L"取消"
            };
            const float widths[7] = { 84.0f, 84.0f, 82.0f, 56.0f, 56.0f, 82.0f, 56.0f };
            const float gap = 6.0f * sc;
            const float padX = 12.0f * sc;
            const float padY = 8.0f * sc;
            const float btnH = 32.0f * sc;
            float totalW = padX * 2.0f + gap * 6.0f;
            for (int i = 0; i < 7; i++) totalW += widths[i] * sc;
            float barH = btnH + padY * 2.0f;
            float barX = ((float)mw - totalW) * 0.5f;
            if (barX < 8.0f * sc) barX = 8.0f * sc;
            float barY = 22.0f * sc;

            RectF barR(barX, barY, totalW, barH);
            FillRoundRect(g, barR, barH * 0.5f, Color(236, 14, 18, 26));
            StrokeRoundRect(g, barR, barH * 0.5f, Color(210, 74, 86, 110), 1.2f * sc);
            g_overlayToolbarBox = RECT{ (LONG)std::floor(barX), (LONG)std::floor(barY),
                                        (LONG)std::ceil(barX + totalW), (LONG)std::ceil(barY + barH) };

            StringFormat sf;
            sf.SetAlignment(StringAlignmentCenter);
            sf.SetLineAlignment(StringAlignmentCenter);
            sf.SetFormatFlags(StringFormatFlagsNoWrap);

            float cx = barX + padX;
            for (int i = 0; i < 7; i++) {
                float bw = widths[i] * sc;
                RectF br(cx, barY + padY, bw, btnH);
                g_overlayBarBtns[i] = RECT{ (LONG)std::floor(br.X), (LONG)std::floor(br.Y),
                                            (LONG)std::ceil(br.X + br.Width), (LONG)std::ceil(br.Y + br.Height) };
                bool hov = g_overlayMouseValid && OverlayPtInRect(g_overlayBarBtns[i], g_overlayMouse);
                bool disabled = (i == 3 && g_overlayBrushUndo.empty());
                Color bg = Color(255, 34, 40, 54);
                Color fg = Color(255, 224, 232, 245);
                if (disabled) {
                    bg = Color(255, 24, 28, 38);
                    fg = Color(255, 96, 106, 126);
                } else if (i == 5) {
                    bg = hov ? Color(255, 134, 206, 12) : Color(255, 118, 185, 0);
                    fg = Color(255, 14, 18, 10);
                } else if (i == 0 && g_wandTarget == 0) {
                    bg = Color(255, 118, 185, 0);
                    fg = Color(255, 14, 18, 10);
                } else if (i == 1 && g_wandTarget == 1) {
                    bg = Color(255, 245, 158, 11);
                    fg = Color(255, 14, 18, 10);
                } else if (i == 2) {
                    bg = hov ? Color(255, 56, 224, 246) : Color(255, 34, 211, 238);
                    fg = Color(255, 14, 18, 10);
                } else if (hov) {
                    bg = Color(255, 52, 62, 82);
                }
                FillRoundRect(g, br, btnH * 0.5f, bg);
                SolidBrush tbr(fg);
                g.DrawString(labels[i], -1, &fBar, br, &sf, &tbr);
                cx += bw + gap;
            }
            g_overlayDoneRect = g_overlayBarBtns[5];

            Font fSub(&ff, 11.5f * sc, FontStyleRegular, UnitPixel);
            wchar_t sub[128];
            swprintf_s(sub, L"单击桌面按颜色选区 · 滚轮调容差（当前 %d）· Ctrl+Z 撤销 · Enter 完成 · ESC 取消", g_wandTolerance);
            RectF subR(barX, barY + barH + 8.0f * sc, totalW, 22.0f * sc);
            FillRoundRect(g, subR, 11.0f * sc, Color(185, 12, 16, 24));
            SolidBrush sbr(Color(235, 210, 220, 236));
            g.DrawString(sub, -1, &fSub, subR, &sf, &sbr);
        } else if (tool == OT_EYEDROPPER) {
            if (g_overlayMouseValid && g_overlayDesktopBmp && mw > 0 && mh > 0) {
                double nx = ClampD((double)g_overlayMouse.x / (double)mw, 0.0, 1.0);
                double ny = ClampD((double)g_overlayMouse.y / (double)mh, 0.0, 1.0);
                uint8_t r8 = 0, g8 = 0, b8 = 0;
                if (SampleBitmapAvgRgb(g_overlayDesktopBmp, nx, ny, r8, g8, b8)) {
                    double hue = RgbToHueDeg(r8, g8, b8);
                    float mx = (float)g_overlayMouse.x, my = (float)g_overlayMouse.y;
                    float ringR = 16.0f * sc;
                    Pen outer(Color(225, 0, 0, 0), 4.5f * sc);
                    g.DrawEllipse(&outer, mx - ringR, my - ringR, ringR * 2.0f, ringR * 2.0f);
                    Pen inner(Color(255, r8, g8, b8), 3.0f * sc);
                    g.DrawEllipse(&inner, mx - ringR, my - ringR, ringR * 2.0f, ringR * 2.0f);

                    float bw = 136.0f * sc, bh = 32.0f * sc;
                    float bx = mx + 22.0f * sc, by = my - 36.0f * sc;
                    if (bx + bw > (float)mw - 8.0f * sc) bx = mx - bw - 22.0f * sc;
                    if (by < 82.0f * sc) by = my + 22.0f * sc;
                    RectF pill(bx, by, bw, bh);
                    FillRoundRect(g, pill, 9.0f * sc, Color(236, 14, 18, 26));
                    StrokeRoundRect(g, pill, 9.0f * sc, Color(220, 118, 185, 0), 1.2f * sc);
                    SolidBrush swBr(Color(255, r8, g8, b8));
                    g.FillEllipse(&swBr, bx + 9.0f * sc, by + 8.0f * sc, 16.0f * sc, 16.0f * sc);
                    FontFamily ff(L"Microsoft YaHei UI");
                    Font fSw(&ff, 12.5f * sc, FontStyleBold, UnitPixel);
                    wchar_t hbuf[48];
                    swprintf_s(hbuf, L"色相 %d°", (int)std::lround(hue));
                    SolidBrush tbr(Color(255, 240, 246, 252));
                    StringFormat sf;
                    sf.SetAlignment(StringAlignmentNear);
                    sf.SetLineAlignment(StringAlignmentCenter);
                    g.DrawString(hbuf, -1, &fSw, RectF(bx + 31.0f * sc, by, bw - 35.0f * sc, bh), &sf, &tbr);
                }
            }
        }

        // Top-centre hint capsule / polygon action bar.
        if (tool == OT_RECT || tool == OT_ELLIPSE) {
            DrawOverlayHintCapsule(g, L"左键拖拽框选区域 · 松手应用 · 右键 / ESC 取消", sc, mw);
        } else if (tool == OT_GRADIENT) {
            DrawOverlayHintCapsule(g, L"左键从起点拖到终点（起点 100% → 终点 0%）· 松手应用 · 右键 / ESC 取消", sc, mw);
        } else if (tool == OT_EYEDROPPER) {
            DrawOverlayHintCapsule(g, L"左键点击桌面任意位置吸取目标色相 · 右键 / ESC 取消", sc, mw);
        } else if (tool == OT_POLYGON) {
            FontFamily ff(L"Microsoft YaHei UI");
            Font fBar(&ff, 12.5f * sc, FontStyleBold, UnitPixel);
            const wchar_t* labels[3] = { L"撤销上一点", L"闭合完成 ✓", L"取消" };
            const float widths[3] = { 96.0f, 98.0f, 62.0f };
            const float gap = 8.0f * sc;
            const float padX = 14.0f * sc;
            const float padY = 8.0f * sc;
            const float btnH = 32.0f * sc;
            float totalW = padX * 2.0f + gap * 2.0f + (widths[0] + widths[1] + widths[2]) * sc;
            float barH = btnH + padY * 2.0f;
            float barX = ((float)mw - totalW) * 0.5f;
            float barY = 22.0f * sc;
            RectF barR(barX, barY, totalW, barH);
            FillRoundRect(g, barR, barH * 0.5f, Color(236, 14, 18, 26));
            StrokeRoundRect(g, barR, barH * 0.5f, Color(210, 74, 86, 110), 1.2f * sc);
            g_overlayToolbarBox = RECT{ (LONG)std::floor(barX), (LONG)std::floor(barY),
                                        (LONG)std::ceil(barX + totalW), (LONG)std::ceil(barY + barH) };
            StringFormat sf;
            sf.SetAlignment(StringAlignmentCenter);
            sf.SetLineAlignment(StringAlignmentCenter);
            sf.SetFormatFlags(StringFormatFlagsNoWrap);
            float cx = barX + padX;
            for (int i = 0; i < 3; i++) {
                float bw = widths[i] * sc;
                RectF br(cx, barY + padY, bw, btnH);
                g_overlayPolyBtns[i] = RECT{ (LONG)std::floor(br.X), (LONG)std::floor(br.Y),
                                             (LONG)std::ceil(br.X + br.Width), (LONG)std::ceil(br.Y + br.Height) };
                bool hov = g_overlayMouseValid && OverlayPtInRect(g_overlayPolyBtns[i], g_overlayMouse);
                bool disabled = (i == 0 && g_overlayPts.empty()) || (i == 1 && g_overlayPts.size() < 3);
                Color bg = disabled ? Color(255, 24, 28, 38)
                         : (i == 1 ? (hov ? Color(255, 134, 206, 12) : Color(255, 118, 185, 0))
                                   : (hov ? Color(255, 52, 62, 82) : Color(255, 34, 40, 54)));
                Color fg = disabled ? Color(255, 96, 106, 126)
                         : (i == 1 ? Color(255, 14, 18, 10) : Color(255, 224, 232, 245));
                FillRoundRect(g, br, btnH * 0.5f, bg);
                SolidBrush tbr(fg);
                g.DrawString(labels[i], -1, &fBar, br, &sf, &tbr);
                cx += bw + gap;
            }
            Font fSub(&ff, 11.5f * sc, FontStyleRegular, UnitPixel);
            wchar_t sub[128];
            swprintf_s(sub, L"左键逐点打点（已选 %d/12 点）· 双击 / 点起点 / Enter 闭合 · 右键撤销", (int)g_overlayPts.size());
            RectF subR(((float)mw - 460.0f * sc) * 0.5f, barY + barH + 8.0f * sc, 460.0f * sc, 22.0f * sc);
            FillRoundRect(g, subR, 11.0f * sc, Color(185, 12, 16, 24));
            SolidBrush sbr(Color(235, 210, 220, 236));
            g.DrawString(sub, -1, &fSub, subR, &sf, &sbr);
        }

        if (!g_overlayError.empty() && GetTickCount() < g_overlayErrorUntil) {
            DrawOverlayErrorPill(g, g_overlayError, sc, mw, mh);
        }
    }

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return;
    POINT ptDst = { g_overlayMon.left, g_overlayMon.top };
    POINT ptSrc = { 0, 0 };
    SIZE size = { mw, mh };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_overlay, screenDc, &ptDst, &size, g_overlayMemDc, &ptSrc, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, screenDc);
}

static void OverlayRequestPaint(bool force) {
    if (!g_overlay) return;
    DWORD now = GetTickCount();
    if (force || now - g_overlayLastPaint >= 15) {
        if (g_overlayPending) {
            g_overlayPending = false;
            KillTimer(g_overlay, 2);
        }
        PaintOverlayNow();
    } else if (!g_overlayPending) {
        g_overlayPending = true;
        SetTimer(g_overlay, 2, 10, nullptr);
    }
}

static LRESULT CALLBACK RegionOverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            CloseOverlay(false, L"");
            return 0;
        }
        if (wp == VK_RETURN) {
            if (g_overlayTool == OT_BRUSH || g_overlayTool == OT_WAND) CommitOverlayBrush();
            else if (g_overlayTool == OT_POLYGON) CloseOverlayPolygon();
            return 0;
        }
        if (wp == VK_SPACE) {
            if (g_overlayTool == OT_BRUSH || g_overlayTool == OT_WAND) CommitOverlayBrush();
            return 0;
        }
        if (wp == 'Z' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            if ((g_overlayTool == OT_BRUSH || g_overlayTool == OT_WAND) && !g_overlayBrushUndo.empty()) {
                g_overlayBrush = std::move(g_overlayBrushUndo.back());
                g_overlayBrushUndo.pop_back();
                OverlayRequestPaint(true);
            } else if (g_overlayTool == OT_POLYGON && !g_overlayPts.empty()) {
                g_overlayPts.pop_back();
                OverlayRequestPaint(true);
            }
            return 0;
        }
        return 0;

    case WM_TIMER:
        if (wp == 2) {
            KillTimer(hwnd, 2);
            g_overlayPending = false;
            PaintOverlayNow();
        }
        return 0;

    case WM_MOUSEMOVE: {
        POINT p = OverlayPtFromLParam(lp);
        g_overlayMouse = p;
        g_overlayMouseValid = true;
        if (g_overlayTool == OT_BRUSH) {
            if (g_overlayPainting) OverlayBrushStampTo(p, true);
            OverlayRequestPaint(false);
        } else if (g_overlayTool == OT_WAND || g_overlayTool == OT_EYEDROPPER || g_overlayTool == OT_POLYGON) {
            OverlayRequestPaint(false);
        } else if (g_overlayDrag) {
            if (p.x != g_overlayCur.x || p.y != g_overlayCur.y) {
                g_overlayCur = p;
                OverlayRequestPaint(false);
            }
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        POINT p = OverlayPtFromLParam(lp);
        g_overlayMouse = p;
        g_overlayMouseValid = true;
        if (g_overlayTool == OT_EYEDROPPER) {
            if (g_overlayDesktopBmp && g_overlayW > 0 && g_overlayH > 0) {
                double nx = ClampD((double)p.x / (double)g_overlayW, 0.0, 1.0);
                double ny = ClampD((double)p.y / (double)g_overlayH, 0.0, 1.0);
                uint8_t r8 = 0, g8 = 0, b8 = 0;
                if (SampleBitmapAvgRgb(g_overlayDesktopBmp, nx, ny, r8, g8, b8)) {
                    EnsureRegions();
                    HdrRegion& ar = g_cfg.regions[g_activeRegion];
                    ar.hueCenter = (double)(int)std::lround(RgbToHueDeg(r8, g8, b8));
                    ar.hueEnabled = true;
                    g_cfg.regionEnabled = true;
                    g_eyedropperActive = false;
                    SaveCurrentSettings();
                    wchar_t toastMsg[96];
                    swprintf_s(toastMsg, L"✓ 已从桌面吸取色相 %d° 并开启色相锁定", (int)std::lround(ar.hueCenter));
                    CloseOverlay(true, toastMsg);
                    return 0;
                }
            }
            CloseOverlay(false, L"");
            return 0;
        }
        if (g_overlayTool == OT_WAND) {
            if (OverlayPtInRect(g_overlayToolbarBox, p)) {
                if (OverlayPtInRect(g_overlayBarBtns[0], p)) { g_wandTarget = 0; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[1], p)) { g_wandTarget = 1; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[2], p)) { g_wandContiguous = !g_wandContiguous; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[3], p) && !g_overlayBrushUndo.empty()) {
                    g_overlayBrush = std::move(g_overlayBrushUndo.back());
                    g_overlayBrushUndo.pop_back();
                    OverlayRequestPaint(true);
                    return 0;
                }
                if (OverlayPtInRect(g_overlayBarBtns[4], p)) {
                    if (g_overlayBrushUndo.size() >= 16) g_overlayBrushUndo.erase(g_overlayBrushUndo.begin());
                    g_overlayBrushUndo.push_back(g_overlayBrush);
                    g_overlayBrush.assign(kMaskPixels, 0);
                    OverlayRequestPaint(true);
                    return 0;
                }
                if (OverlayPtInRect(g_overlayBarBtns[5], p)) { CommitOverlayBrush(); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[6], p)) { CloseOverlay(false, L""); return 0; }
                return 0;
            }
            if (g_overlayDesktopBmp && g_overlayW > 0 && g_overlayH > 0) {
                if (g_overlayBrushUndo.size() >= 16) g_overlayBrushUndo.erase(g_overlayBrushUndo.begin());
                g_overlayBrushUndo.push_back(g_overlayBrush);
                double nx = ClampD((double)p.x / (double)g_overlayW, 0.0, 1.0);
                double ny = ClampD((double)p.y / (double)g_overlayH, 0.0, 1.0);
                int filled = ApplyMagicWandOnBitmap(g_overlayDesktopBmp, g_overlayBrush, nx, ny,
                                                    g_wandTarget, g_wandTolerance, g_wandContiguous, g_wandFeather);
                if (filled <= 0) {
                    g_overlayBrushUndo.pop_back();
                    g_overlayError = L"未匹配到符合容差的像素，可滚轮调大容差";
                    g_overlayErrorUntil = GetTickCount() + 2500;
                }
                OverlayRequestPaint(true);
            }
            return 0;
        }
        if (g_overlayTool == OT_BRUSH) {
            // Check floating top toolbar clicks first so toolbar never paints onto the mask
            if (OverlayPtInRect(g_overlayToolbarBox, p)) {
                if (OverlayPtInRect(g_overlayBarBtns[0], p)) { g_overlayBrushMode = 0; g_brushMode = 0; g_regionTool = TOOL_BRUSH_HDR; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[1], p)) { g_overlayBrushMode = 1; g_brushMode = 1; g_regionTool = TOOL_BRUSH_SDR; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[2], p)) { g_overlayBrushMode = 2; g_brushMode = 2; g_regionTool = TOOL_BRUSH_ERASE; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[3], p) && !g_overlayBrushUndo.empty()) {
                    g_overlayBrush = std::move(g_overlayBrushUndo.back());
                    g_overlayBrushUndo.pop_back();
                    OverlayRequestPaint(true);
                    return 0;
                }
                if (OverlayPtInRect(g_overlayBarBtns[4], p)) {
                    if (g_overlayBrushUndo.size() >= 16) g_overlayBrushUndo.erase(g_overlayBrushUndo.begin());
                    g_overlayBrushUndo.push_back(g_overlayBrush);
                    g_overlayBrush.assign(kMaskPixels, 0);
                    OverlayRequestPaint(true);
                    return 0;
                }
                if (OverlayPtInRect(g_overlayBarBtns[5], p)) { CommitOverlayBrush(); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[6], p)) { CloseOverlay(false, L""); return 0; }
                return 0;
            }
            if (g_overlayPainting) return 0;
            if (g_overlayBrushUndo.size() >= 16) g_overlayBrushUndo.erase(g_overlayBrushUndo.begin());
            g_overlayBrushUndo.push_back(g_overlayBrush);
            g_overlayPainting = true;
            g_overlayPaintButton = 1;
            OverlayBrushStampTo(p, false);
            SetCapture(hwnd);
            OverlayRequestPaint(true);
            return 0;
        }
        if (g_overlayTool == OT_POLYGON) {
            if (OverlayPtInRect(g_overlayToolbarBox, p)) {
                if (OverlayPtInRect(g_overlayPolyBtns[0], p) && !g_overlayPts.empty()) { g_overlayPts.pop_back(); OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayPolyBtns[1], p)) { CloseOverlayPolygon(); return 0; }
                if (OverlayPtInRect(g_overlayPolyBtns[2], p)) { CloseOverlay(false, L""); return 0; }
                return 0;
            }
            if (OverlayPolygonNearFirst(p)) {
                CloseOverlayPolygon();
                return 0;
            }
            OverlayPolygonAdd(p);
            OverlayRequestPaint(true);
            return 0;
        }
        if (!g_overlayDrag) {
            g_overlayDrag = true;
            g_overlayDragButton = 1;
            g_overlayStart = p;
            g_overlayCur = p;
            SetCapture(hwnd);
            OverlayRequestPaint(true);
        }
        return 0;
    }

    case WM_LBUTTONDBLCLK:
        if (g_overlayTool == OT_POLYGON) CloseOverlayPolygon();
        return 0;

    case WM_LBUTTONUP: {
        POINT p = OverlayPtFromLParam(lp);
        g_overlayMouse = p;
        g_overlayMouseValid = true;
        if (g_overlayTool == OT_BRUSH) {
            if (g_overlayPainting && g_overlayPaintButton == 1) {
                OverlayBrushStampTo(p, true);
                OverlayReleaseCapture();
                g_overlayPainting = false;
                g_overlayPaintButton = 0;
                OverlayRequestPaint(false);
            }
            return 0;
        }
        if (g_overlayDrag && g_overlayDragButton == 1) {
            g_overlayCur = p;
            bool ok = (g_overlayTool == OT_GRADIENT) ? ApplyOverlayGradient() : ApplyOverlayRectEllipse();
            if (ok) return 0; // overlay closed + panel restored
            OverlayReleaseCapture();
            g_overlayDrag = false;
            g_overlayDragButton = 0;
            g_overlayStart = p;
            g_overlayCur = p;
            OverlayRequestPaint(true);
        }
        return 0;
    }

    case WM_RBUTTONDOWN: {
        POINT p = OverlayPtFromLParam(lp);
        g_overlayMouse = p;
        g_overlayMouseValid = true;
        if (g_overlayTool == OT_BRUSH) {
            if (OverlayPtInRect(g_overlayToolbarBox, p)) return 0;
            if (g_overlayPainting) return 0;
            if (g_overlayBrushUndo.size() >= 16) g_overlayBrushUndo.erase(g_overlayBrushUndo.begin());
            g_overlayBrushUndo.push_back(g_overlayBrush);
            g_overlayPainting = true;
            g_overlayPaintButton = 2; // right button = temporary eraser
            OverlayBrushStampTo(p, false);
            SetCapture(hwnd);
            OverlayRequestPaint(true);
            return 0;
        }
        if (g_overlayTool == OT_POLYGON) {
            if (!g_overlayPts.empty()) {
                g_overlayPts.pop_back();
                OverlayRequestPaint(true);
            }
            return 0;
        }
        CloseOverlay(false, L"");
        return 0;
    }

    case WM_RBUTTONUP: {
        POINT p = OverlayPtFromLParam(lp);
        if (g_overlayTool == OT_BRUSH && g_overlayPainting && g_overlayPaintButton == 2) {
            OverlayBrushStampTo(p, true);
            OverlayReleaseCapture();
            g_overlayPainting = false;
            g_overlayPaintButton = 0;
            OverlayRequestPaint(false);
        }
        return 0;
    }

    case WM_MOUSEWHEEL:
        if (g_overlayTool == OT_BRUSH) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta != 0) {
                float step = (std::max)(1.0f, g_overlayBrushRadius * 0.12f);
                if (delta > 0) g_overlayBrushRadius = (std::min)(120.0f, g_overlayBrushRadius + step);
                else g_overlayBrushRadius = (std::max)(4.0f, g_overlayBrushRadius - step);
                g_brushRadius = ClampI((int)std::lround(g_overlayBrushRadius), 4, 120);
                OverlayRequestPaint(true);
            }
            return 0;
        }
        if (g_overlayTool == OT_WAND) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta != 0) {
                g_wandTolerance = ClampI(g_wandTolerance + (delta > 0 ? 3 : -3), 5, 60);
                OverlayRequestPaint(true);
            }
            return 0;
        }
        return 0;

    case WM_CAPTURECHANGED:
        if ((HWND)lp != hwnd && !g_overlaySuppressCaptureChange) {
            g_overlayPainting = false;
            g_overlayPaintButton = 0;
            g_overlayDrag = false;
            g_overlayDragButton = 0;
            OverlayRequestPaint(true);
        }
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, IDC_CROSS));
            return TRUE;
        }
        break;

    case WM_ERASEBKGND:
        return 1;

    case WM_CLOSE:
        CloseOverlay(false, L"");
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool StartRegionOverlay(HWND panel, int tool) {
    if (g_overlay) return true;
    tool = ClampI(tool, (int)OT_RECT, (int)OT_EYEDROPPER);
    NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
    if (tool == OT_BRUSH || tool == OT_WAND) {
        EnsureBrushLoaded();
        if (g_brushMask.size() != kMaskPixels) g_brushMask.assign(kMaskPixels, 0);
    }

    // Primary monitor. rcMonitor is in physical pixels: the UI thread is Per-Monitor DPI v2 aware,
    // so layered-window pixels, mouse client coordinates and this rect share one coordinate space.
    HMONITOR hmon = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!hmon || !GetMonitorInfoW(hmon, &mi)) return false;
    g_overlayMon = mi.rcMonitor;
    const int mw = g_overlayMon.right - g_overlayMon.left;
    const int mh = g_overlayMon.bottom - g_overlayMon.top;
    if (mw <= 0 || mh <= 0) return false;

    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!g_overlayClassRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS; // needed for polygon double-click to close
        wc.lpfnWndProc = RegionOverlayProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.lpszClassName = kOverlayClass;
        if (!RegisterClassExW(&wc)) return false;
        g_overlayClassRegistered = true;
    }

    // Create the 32-bit top-down ARGB DIB surface first; bail out cleanly before hiding the panel.
    HDC screenDc = GetDC(nullptr);
    if (!screenDc) { UnregisterOverlayClass(); return false; }
    HDC memDc = CreateCompatibleDC(screenDc);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = mw;
    bi.bmiHeader.biHeight = -mh; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screenDc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screenDc);
    if (!memDc || !bmp || !bits) {
        if (memDc) DeleteDC(memDc);
        if (bmp) DeleteObject(bmp);
        UnregisterOverlayClass();
        return false;
    }
    HGDIOBJ oldBmp = SelectObject(memDc, bmp);

    HWND ov = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kOverlayClass, L"RTX HDR 屏幕绘制",
                              WS_POPUP, g_overlayMon.left, g_overlayMon.top, mw, mh,
                              nullptr, nullptr, inst, nullptr);
    if (!ov) {
        SelectObject(memDc, oldBmp);
        DeleteObject(bmp);
        DeleteDC(memDc);
        UnregisterOverlayClass();
        return false;
    }

    g_overlay = ov;
    g_overlayPanel = panel;
    g_overlayW = mw;
    g_overlayH = mh;
    g_overlayMemDc = memDc;
    g_overlayBmp = bmp;
    g_overlayOldBmp = oldBmp;
    g_overlayBits = bits;
    g_overlayTool = tool;
    g_overlayDrag = false;
    g_overlayDragButton = 0;
    g_overlayPainting = false;
    g_overlayPaintButton = 0;
    g_overlayStart = POINT{ 0, 0 };
    g_overlayCur = POINT{ 0, 0 };
    g_overlayMouse = POINT{ 0, 0 };
    g_overlayMouseValid = false;
    g_overlayLastPaint = 0;
    g_overlayPending = false;
    g_overlaySuppressCaptureChange = false;
    g_overlayPts.clear();
    g_overlayBrush.clear();
    g_overlayBrushUndo.clear();
    g_overlayDoneRect = RECT{ 0, 0, 0, 0 };
    g_overlayToolbarBox = RECT{ 0, 0, 0, 0 };
    memset(g_overlayBarBtns, 0, sizeof(g_overlayBarBtns));
    memset(g_overlayPolyBtns, 0, sizeof(g_overlayPolyBtns));
    g_overlayError.clear();
    g_overlayErrorUntil = 0;
    if (tool == OT_BRUSH || tool == OT_WAND) {
        g_overlayBrush = g_brushMask;
        g_overlayBrushMode = g_brushMode;
        g_overlayBrushRadius = (float)g_brushRadius;
        g_overlayBrushFeather = (float)g_brushFeather / 100.0f;
        g_overlayBrushLastX = 0.0f;
        g_overlayBrushLastY = 0.0f;
    }

    // Overlay fonts/buttons follow the primary monitor's DPI.
    g_overlayDpi = g_dpi;
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        typedef UINT(WINAPI* PFN_GetDpiForWindow)(HWND);
        auto fn = (PFN_GetDpiForWindow)GetProcAddress(u32, "GetDpiForWindow");
        if (fn) {
            UINT d = fn(ov);
            if (d >= 96) g_overlayDpi = d;
        }
    }

    if (panel) ShowWindow(panel, SW_HIDE); // temporarily hide panel while drawing
    if (tool == OT_WAND || tool == OT_EYEDROPPER) {
        Sleep(80); // let DWM finish hiding the panel before sampling the desktop
        if (g_overlayDesktopBmp) { delete g_overlayDesktopBmp; g_overlayDesktopBmp = nullptr; }
        g_overlayDesktopBmp = CapturePrimaryDesktopToBitmap(640, 360);
        if (!g_overlayDesktopBmp) {
            CloseOverlay(false, L"", true);
            return false;
        }
    }
    ShowWindow(ov, SW_SHOW);
    SetForegroundWindow(ov);
    SetFocus(ov);
    PaintOverlayNow();
    return true;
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
        if (wp == kTimerResizeAnim) {
            StepResizeAnimation(hwnd);
            return 0;
        }
        if (wp == 1) {
            if (g_overlay) return 0; // avoid reloading a profile under the modal-ish screen overlay
            std::string prevMon = g_activeMonKey;
            std::string prevId = g_wpId;
            bool prevOn = g_wpHdrOn;
            bool prevOk = g_installOk;
            bool prevProf = g_wpHasProfile;
            bool prevMulti = g_multiMon;
            RefreshWallpaperAndInstall(true);
            // Active monitor changed (unplugged / primary moved): reload that
            // monitor's merged config even when both screens show the same wallpaper.
            if (prevMon != g_activeMonKey) LoadConfigForCurrentWallpaper();
            // A display was added/removed: grow or shrink the window for the
            // multi-monitor strip while staying on the current tab.
            if (prevMulti != g_multiMon) ResizePanelForTab(hwnd, false);
            bool toastExpired = (!g_toastText.empty() && GetTickCount() >= g_toastExpire);
            if (toastExpired) g_toastText.clear();
            if (prevId != g_wpId || prevOn != g_wpHdrOn || prevOk != g_installOk || prevProf != g_wpHasProfile || toastExpired) {
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;

    case WM_DPICHANGED: {
        StopResizeAnimation(hwnd);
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
            if (g_activeTab == 2 && g_drag == CTL_NONE) {
                POINT pt;
                if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt)) {
                    float clx = U(pt.x), cly = U(pt.y) - g_monShift;
                    if (g_R.regionCanvas.Contains(clx, cly)) {
                        SetCursor(LoadCursorW(nullptr, CanvasCursorId(clx, cly)));
                        return TRUE;
                    }
                }
            }
            SetCursor(LoadCursorW(nullptr, (g_hover != CTL_NONE || g_drag != CTL_NONE) ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;

    case WM_MOUSEMOVE: {
        if (!g_trackingMouse) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_trackingMouse = true;
        }
        float lx = U((short)LOWORD(lp));
        float lyRaw = U((short)HIWORD(lp));
        float ly = lyRaw - g_monShift; // content-space y (below the monitor strip)
        g_canvasMouseLx = lx;
        g_canvasMouseLy = ly;
        bool wasIn = g_canvasMouseIn;
        g_canvasMouseIn = (g_activeTab == 2 && g_R.regionCanvas.Contains(lx, ly));
        if (g_drag != CTL_NONE) {
            if (g_drag == CTL_CANVAS) CanvasMouseMove(lx, ly);
            else if (g_drag == CTL_CURVE_GRAPH) CurveDragMove(lx - kTabShift, ly);
            else UpdateSliderFromX(g_drag, SliderInputX(g_drag, lx), true);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        ControlId h = HitTest(lx, lyRaw);
        int hoverCode = -1;
        if (g_activeTab == 2 && h == CTL_CANVAS) hoverCode = CanvasHoverCode(lx, ly);
        if (h != g_hover || hoverCode != g_canvasHoverCode
            || ((IsBrushTool() || g_eyedropperActive) && (g_canvasMouseIn || wasIn))
            || h == CTL_CURVE_GRAPH) {
            g_hover = h;
            g_canvasHoverCode = hoverCode;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        g_trackingMouse = false;
        if (g_hover != CTL_NONE || g_canvasHoverCode != -1 || g_canvasMouseIn) {
            g_hover = CTL_NONE;
            g_canvasHoverCode = -1;
            g_canvasMouseIn = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONDOWN: {
        float lx = U((short)LOWORD(lp));
        float lyRaw = U((short)HIWORD(lp));
        float ly = lyRaw - g_monShift;
        ControlId hit = HitTest(lx, lyRaw);
        switch (hit) {
        case CTL_TAB_HDR:
            if (g_activeTab != 0) {
                g_activeTab = 0; g_hover = CTL_NONE; g_canvasHoverCode = -1; g_canvasMouseIn = false; g_eyedropperActive = false;
                ResizePanelForTab(hwnd, true);
            }
            break;
        case CTL_TAB_POST:
            if (g_activeTab != 1) {
                g_activeTab = 1; g_hover = CTL_NONE; g_canvasHoverCode = -1; g_canvasMouseIn = false; g_eyedropperActive = false;
                ResizePanelForTab(hwnd, true);
            }
            break;
        case CTL_TAB_REGION:
            if (g_activeTab != 2) {
                g_activeTab = 2; g_hover = CTL_NONE; g_canvasHoverCode = -1; g_canvasMouseIn = false; g_eyedropperActive = false;
                EnsureRegions();
                EnsureBrushLoaded();
                EnsureWallpaperBackdrop();
                ResizePanelForTab(hwnd, true);
            }
            break;

        // v1.2.1 multi-monitor strip
        case CTL_MONITOR_0:
        case CTL_MONITOR_1:
        case CTL_MONITOR_2:
        case CTL_MONITOR_3:
        case CTL_MONITOR_4:
        case CTL_MONITOR_5:
        case CTL_MONITOR_6:
        case CTL_MONITOR_7: {
            const int idx = (int)hit - (int)CTL_MONITOR_0;
            if (idx >= 0 && idx < (int)g_monitors.size()) {
                const MonitorEntry m = g_monitors[(size_t)idx];
                if (!m.key.empty() && m.key != g_activeMonKey) {
                    SaveCurrentSettings();
                    g_activeMonKey = m.key;
                    RefreshWallpaperAndInstall(false);
                    LoadConfigForCurrentWallpaper();
                    EnsureRegions();
                    EnsureBrushLoaded();
                    g_hover = CTL_NONE;
                    g_canvasHoverCode = -1;
                    std::wstring lbl = (m.primary ? L"主屏" : L"副屏") + std::wstring(L" · ") +
                                       std::to_wstring(m.w) + L"×" + std::to_wstring(m.h);
                    ShowToast(hwnd, L"✓ 已切换到 " + lbl);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
            break;
        }
        case CTL_MON_COPY:
            SaveCurrentSettings();
            CopySettingsToOtherMonitors();
            ShowToast(hwnd, L"✓ 已把当前显示器的设置复制到其他屏");
            break;

        // Tab 0: HDR Basic (unchanged behaviour)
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
        case CTL_SLIDER_WB_TEMP:
        case CTL_SLIDER_WB_TINT:
        case CTL_SLIDER_BLOOM_STRENGTH:
        case CTL_SLIDER_BLOOM_THRESHOLD:
        case CTL_SLIDER_BLOOM_RADIUS:
            g_drag = hit;
            SetCapture(hwnd);
            UpdateSliderFromX(hit, SliderInputX(hit, lx), true);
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
        case CTL_BTN_REFRESH_WP: {
            const std::string prevMon = g_activeMonKey;
            const bool prevMulti = g_multiMon;
            QueryDisplay();
            RefreshWallpaperAndInstall(true);
            if (prevMon != g_activeMonKey) LoadConfigForCurrentWallpaper();
            if (prevMulti != g_multiMon) ResizePanelForTab(hwnd, false);
            ShowToast(hwnd, L"✓ 已刷新壁纸与显示器信息");
            break;
        }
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

        // Tab 1: Post-Processing (unchanged behaviour)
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
            // v1.2.1: the reset button also resets the 专业光影 parameters.
            g_cfg.whiteBalanceTemp = 0;
            g_cfg.whiteBalanceTint = 0;
            g_cfg.curveEnabled = false;
            for (int i = 0; i < 5; i++) g_cfg.curvePoints[i] = (double)i * 0.25;
            g_cfg.bloomStrength = 0;
            g_cfg.bloomThreshold = 150;
            g_cfg.bloomRadius = 50;
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已重置基础调色与专业光影参数");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_POST_SUB_BASIC:
            g_postSubTab = 0; g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_POST_SUB_PRO:
            g_postSubTab = 1; g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_CURVE_TOGGLE:
            g_cfg.curveEnabled = !g_cfg.curveEnabled;
            if (g_cfg.curveEnabled) g_cfg.postEnabled = true;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.curveEnabled ? L"✓ 已启用 5 点 HDR 光影曲线" : L"已关闭 5 点 HDR 光影曲线");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_CURVE_PRESET_0:
        case CTL_CURVE_PRESET_1:
        case CTL_CURVE_PRESET_2:
        case CTL_CURVE_PRESET_3: {
            const int pi = (int)hit - (int)CTL_CURVE_PRESET_0;
            for (int i = 0; i < 5; i++) g_cfg.curvePoints[i] = kCurvePreset[pi][i];
            g_cfg.curveEnabled = true;
            g_cfg.postEnabled = true;
            SaveCurrentSettings();
            ShowToast(hwnd, std::wstring(L"✓ 已应用光影曲线预设：") + kCurvePresetName[pi]);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_CURVE_GRAPH: {
            const int idx = CurvePointHitTest(lx - kTabShift, ly);
            if (idx >= 0) {
                g_curveDragPoint = idx;
                g_drag = CTL_CURVE_GRAPH;
                SetCapture(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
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

        // ================= Tab 2: Region HDR Studio =================
        case CTL_REG_BASE_SDR:
            if (g_cfg.regionBaseHdr) {
                g_cfg.regionBaseHdr = false;
                g_cfg.regionEnabled = true;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 未选中区域：保持原生 SDR");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_REG_BASE_HDR:
            if (!g_cfg.regionBaseHdr) {
                g_cfg.regionBaseHdr = true;
                g_cfg.regionEnabled = true;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 未选中区域：全屏开启 HDR");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_REG_BORDER:
            g_cfg.regionShowBorder = !g_cfg.regionShowBorder;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.regionShowBorder ? L"✓ 已在壁纸上显示分色轮廓线" : L"已隐藏壁纸轮廓线");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_CHIP_SHOW_BG:
            g_showCanvasBg = !g_showCanvasBg;
            if (g_showCanvasBg) EnsureWallpaperBackdrop();
            ShowToast(hwnd, g_showCanvasBg ? L"✓ 已显示壁纸画布底图" : L"已切换为纯网格画布");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BTN_GRAB_DESKTOP:
            if (CaptureDesktopBackdrop(hwnd)) {
                ShowToast(hwnd, L"✓ 已抓取当前桌面作为 1:1 画布底图");
            } else {
                ShowToast(hwnd, L"抓取桌面底图失败");
            }
            break;
        case CTL_TOGGLE_REGION:
            g_cfg.regionEnabled = !g_cfg.regionEnabled;
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.regionEnabled ? L"✓ 已启用自定义区域 HDR" : L"已关闭自定义区域 HDR");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_TOOL_0: // 选择
            g_regionTool = TOOL_SELECT;
            g_eyedropperActive = false;
            g_inspTab = 0;
            g_canvasHoverCode = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_TOOL_1: // 矩形
        case CTL_TOOL_2: // 椭圆
        case CTL_TOOL_3: // 渐变
        case CTL_TOOL_4: { // 多边形
            int sh = (int)hit - (int)CTL_TOOL_1;
            g_regionTool = TOOL_RECT + sh;
            g_eyedropperActive = false;
            g_inspTab = 0;
            EnsureRegions();
            if (g_cfg.regions[g_activeRegion].shape != sh) {
                SetActiveRegionShape(sh);
                g_cfg.regionEnabled = true;
                SaveCurrentSettings();
                ShowToast(hwnd, std::wstring(L"✓ 当前层已切换为：") + ShapeName(sh));
            }
            g_canvasHoverCode = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_TOOL_5: // 魔棒
            g_regionTool = TOOL_WAND;
            g_eyedropperActive = false;
            g_inspTab = 3;
            g_canvasHoverCode = -1;
            EnsureBrushLoaded();
            EnsureWallpaperBackdrop();
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_TOOL_6: // 点亮笔
        case CTL_TOOL_7: // 排除笔
        case CTL_TOOL_8: { // 橡皮
            int bm = (int)hit - (int)CTL_TOOL_6;
            g_regionTool = TOOL_BRUSH_HDR + bm;
            g_brushMode = bm;
            g_eyedropperActive = false;
            g_inspTab = 3;
            g_canvasHoverCode = -1;
            EnsureBrushLoaded();
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BTN_EYEDROPPER:
            EnsureRegions();
            EnsureWallpaperBackdrop();
            if (!g_wpBgBmp || !g_showCanvasBg) {
                g_eyedropperActive = false;
                if (!StartRegionOverlay(hwnd, OT_EYEDROPPER)) ShowToast(hwnd, L"无法启动全屏吸管取色");
            } else {
                g_eyedropperActive = !g_eyedropperActive;
                ShowToast(hwnd, g_eyedropperActive ? L"点击左侧壁纸即可吸取色相（或点全屏吸管）" : L"已取消吸管取色");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_WAND_TARGET_HDR:
            g_wandTarget = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_WAND_TARGET_SDR:
            g_wandTarget = 1;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_WAND_CONTIGUOUS:
            g_wandContiguous = true;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_WAND_GLOBAL:
            g_wandContiguous = false;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BTN_WAND_UNDO:
            if (!g_canvasMaskUndo.empty()) {
                g_brushMask = std::move(g_canvasMaskUndo.back());
                g_canvasMaskUndo.pop_back();
                WriteMaskAndCommit(g_brushMask, false);
                ShowToast(hwnd, L"✓ 已撤销上一步蒙版操作");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_BTN_WAND_FULLSCREEN:
            EnsureBrushLoaded();
            if (!StartRegionOverlay(hwnd, OT_WAND)) ShowToast(hwnd, L"无法启动全屏魔棒");
            break;
        case CTL_BTN_SCREEN_DRAW: {
            EnsureRegions();
            int tool = OT_RECT;
            if (g_eyedropperActive) {
                g_eyedropperActive = false;
                tool = OT_EYEDROPPER;
            } else if (IsWandTool()) {
                tool = OT_WAND;
            } else if (IsBrushTool()) {
                tool = OT_BRUSH;
            } else {
                int sh = g_cfg.regions[g_activeRegion].shape;
                tool = sh == 1 ? OT_ELLIPSE : (sh == 2 ? OT_GRADIENT : (sh == 3 ? OT_POLYGON : OT_RECT));
            }
            if (!StartRegionOverlay(hwnd, tool)) ShowToast(hwnd, L"无法启动屏幕绘制");
            break;
        }
        case CTL_BTN_RESET_REGION:
            ResetRegionLayers();
            g_regionTool = TOOL_SELECT;
            g_eyedropperActive = false;
            g_inspTab = 0;
            g_canvasHoverCode = -1;
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已重置为默认单层左半屏选区");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_LAYER_0:
        case CTL_LAYER_1:
        case CTL_LAYER_2:
        case CTL_LAYER_3:
        case CTL_LAYER_4:
        case CTL_LAYER_5:
        case CTL_LAYER_6:
        case CTL_LAYER_7: {
            int idx = (int)hit - (int)CTL_LAYER_0;
            if (idx >= 0 && idx < RegionCount() && idx < (int)g_cfg.regions.size()) {
                g_activeRegion = idx;
                g_eyedropperActive = false;
                if (IsBrushTool() || IsWandTool()) { g_regionTool = TOOL_SELECT; g_inspTab = 0; }
                g_canvasHoverCode = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case CTL_LAYER_DEL_0:
        case CTL_LAYER_DEL_1:
        case CTL_LAYER_DEL_2:
        case CTL_LAYER_DEL_3:
        case CTL_LAYER_DEL_4:
        case CTL_LAYER_DEL_5:
        case CTL_LAYER_DEL_6:
        case CTL_LAYER_DEL_7: {
            int idx = (int)hit - (int)CTL_LAYER_DEL_0;
            if (DeleteRegionAt(idx)) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已删除图层");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case CTL_BTN_ADD_LAYER:
            if (AddRegionLayer()) {
                g_eyedropperActive = false;
                if (IsBrushTool() || IsWandTool()) { g_regionTool = TOOL_SELECT; g_inspTab = 0; }
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已添加新区域图层并置顶");
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                ShowToast(hwnd, L"最多支持 8 个共存图层");
            }
            break;
        case CTL_BTN_DUP_LAYER:
            if (DuplicateActiveRegion()) {
                g_eyedropperActive = false;
                if (IsBrushTool() || IsWandTool()) { g_regionTool = TOOL_SELECT; g_inspTab = 0; }
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已复制当前图层");
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                ShowToast(hwnd, L"最多支持 8 个共存图层");
            }
            break;
        case CTL_BTN_DEL_LAYER:
            if (DeleteActiveRegion()) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已删除当前选中图层");
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                ShowToast(hwnd, L"至少保留 1 个图层");
            }
            break;
        case CTL_BTN_LAYER_UP:
            if (MoveActiveLayer(1)) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 图层已上移（优先覆盖下层）");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_BTN_LAYER_DOWN:
            if (MoveActiveLayer(-1)) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 图层已下移");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_CANVAS:
            CanvasMouseDown(hwnd, lx, ly, false);
            break;
        case CTL_TPL_SPLIT:
        case CTL_TPL_GLOW:
        case CTL_TPL_SKY:
        case CTL_TPL_EYE: {
            const int t = (int)hit - (int)CTL_TPL_SPLIT;
            ApplySceneTemplate(t);
            g_eyedropperActive = false;
            if (IsBrushTool() || IsWandTool()) { g_regionTool = TOOL_SELECT; g_inspTab = 0; }
            g_canvasHoverCode = -1;
            SaveCurrentSettings();
            static const wchar_t* kTplToast[4] = {
                L"✓ 已应用：左右对比模板", L"✓ 已应用：仅亮部发光（高光自发光）",
                L"✓ 已应用：顶部天空渐变", L"✓ 已应用：护眼避让桌面图标"
            };
            ShowToast(hwnd, kTplToast[ClampI(t, 0, 3)]);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_MODE_0:
        case CTL_MODE_1:
        case CTL_MODE_2: {
            int m = (int)hit - (int)CTL_MODE_0;
            SetActiveLayerMode(m);
            g_cfg.regionEnabled = true;
            SaveCurrentSettings();
            ShowToast(hwnd, std::wstring(L"✓ 当前层效果：") + ModeNameLong(m));
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_GRAD_UP:
        case CTL_GRAD_DOWN:
        case CTL_GRAD_RIGHT:
        case CTL_GRAD_DIAG: {
            EnsureRegions();
            if (g_cfg.regions[g_activeRegion].shape == 2) {
                int d = (int)hit - (int)CTL_GRAD_UP;
                SetActiveGradientDir(d);
                g_cfg.regionEnabled = true;
                SaveCurrentSettings();
                static const wchar_t* kDirToast[4] = {
                    L"✓ 渐变方向：上 → 下", L"✓ 渐变方向：下 → 上",
                    L"✓ 渐变方向：左 → 右", L"✓ 渐变方向：斜向 45°"
                };
                ShowToast(hwnd, kDirToast[ClampI(d, 0, 3)]);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        }
        case CTL_GRAD_INVERT:
            EnsureRegions();
            if (g_cfg.regions[g_activeRegion].shape == 2) {
                InvertActiveGradient();
                g_cfg.regionEnabled = true;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已反转渐变方向（起点 ↔ 终点）");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case CTL_POLY_TRI:
        case CTL_POLY_DIAMOND:
        case CTL_POLY_HEX: {
            int k = (int)hit - (int)CTL_POLY_TRI;
            EnsureRegions();
            SetActivePolygonPreset(k);
            g_cfg.regionEnabled = true;
            g_canvasHoverCode = -1;
            SaveCurrentSettings();
            ShowToast(hwnd, k == 0 ? L"✓ 已生成三角形" : (k == 1 ? L"✓ 已生成菱形" : L"✓ 已生成六边形"));
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BTN_POLY_PICK:
            if (!StartRegionOverlay(hwnd, OT_POLYGON)) ShowToast(hwnd, L"无法启动屏幕打点");
            break;
        case CTL_TOGGLE_HUE: {
            EnsureRegions();
            HdrRegion& a = g_cfg.regions[g_activeRegion];
            a.hueEnabled = !a.hueEnabled;
            g_cfg.regionEnabled = true;
            SaveCurrentSettings();
            ShowToast(hwnd, a.hueEnabled ? L"✓ 已开启色相锁定" : L"已关闭色相锁定");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_TOGGLE_BRUSH_ENABLED: {
            if (!g_cfg.regionBrushEnabled) {
                EnsureBrushLoaded();
                if (!WriteMaskAndCommit(g_brushMask, false)) {
                    ShowToast(hwnd, L"写入画笔蒙版失败，请检查磁盘/权限后重试");
                    InvalidateRect(hwnd, nullptr, FALSE);
                    break;
                }
                g_cfg.regionBrushEnabled = true;
                g_cfg.regionEnabled = true;
            } else {
                g_cfg.regionBrushEnabled = false;
            }
            SaveCurrentSettings();
            ShowToast(hwnd, g_cfg.regionBrushEnabled ? L"✓ 已启用画笔蒙版" : L"已关闭画笔蒙版");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BTN_FULLSCREEN_BRUSH:
            EnsureBrushLoaded();
            if (!StartRegionOverlay(hwnd, OT_BRUSH)) ShowToast(hwnd, L"无法启动全屏涂抹");
            break;
        case CTL_BTN_CLEAR_BRUSH:
        case CTL_BTN_CLEAR_BRUSH_ALL: {
            EnsureBrushLoaded();
            PushCanvasMaskUndo();
            bool ok = ClearBrushMask();
            ShowToast(hwnd, ok ? L"✓ 已清空全部画笔笔迹（Ctrl+Z 可撤销）" : L"写入画笔蒙版失败");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_BTN_CLEAR_BRUSH_CHANNEL: {
            EnsureBrushLoaded();
            PushCanvasMaskUndo();
            const bool sdr = (g_regionTool == TOOL_BRUSH_SDR);
            bool ok = ClearBrushMaskChannels(sdr ? 2 : 1);
            ShowToast(hwnd, ok ? (sdr ? L"✓ 已清空排除笔迹（保留点亮笔迹）" : L"✓ 已清空点亮笔迹（保留排除笔迹）")
                               : L"写入画笔蒙版失败");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        }
        case CTL_INSP_SUB_BASIC:
            g_inspSubTab = 0; g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_INSP_SUB_COLOR:
            g_inspSubTab = 1; g_hover = CTL_NONE;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BTN_RESET_REG_COLOR:
            EnsureRegions();
            g_cfg.regions[g_activeRegion].temp = 0;
            g_cfg.regions[g_activeRegion].contrast = 0;
            g_cfg.regions[g_activeRegion].saturation = 0;
            SaveCurrentSettings();
            ShowToast(hwnd, L"✓ 已重置本层局部调色");
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_BRUSH_MODE_0:
        case CTL_BRUSH_MODE_1:
        case CTL_BRUSH_MODE_2:
            g_brushMode = (int)hit - (int)CTL_BRUSH_MODE_0;
            g_regionTool = TOOL_BRUSH_HDR + g_brushMode;
            InvalidateRect(hwnd, nullptr, FALSE);
            break;
        case CTL_SLIDER_STRENGTH:
        case CTL_SLIDER_FEATHER:
        case CTL_SLIDER_RADIUS:
        case CTL_SLIDER_ANGLE:
        case CTL_SLIDER_LUMA:
        case CTL_SLIDER_HUE_CENTER:
        case CTL_SLIDER_HUE_RANGE:
        case CTL_SLIDER_BRUSH_SIZE:
        case CTL_SLIDER_BRUSH_FEATHER:
        case CTL_SLIDER_BRUSH_STRENGTH:
        case CTL_SLIDER_BRUSH_LUMA:
        case CTL_SLIDER_BRUSH_EXCLUDE:
        case CTL_SLIDER_WAND_TOL:
        case CTL_SLIDER_WAND_FEATHER:
        case CTL_SLIDER_REG_TEMP:
        case CTL_SLIDER_REG_CONTRAST:
        case CTL_SLIDER_REG_SATURATION:
            if (g_cfg.regions.empty()) { NormalizeRegions(g_cfg.regions); ClampActiveRegion(); }
            g_drag = hit;
            SetCapture(hwnd);
            UpdateSliderFromX(hit, lx, true);
            InvalidateRect(hwnd, nullptr, FALSE);
            break;

        // Footer
        case CTL_BTN_REPAIR:
            RunRepair(hwnd);
            break;
        case CTL_BTN_SAVE:
            EnsureRegions();
            SaveCurrentSettings();
            ShowToast(hwnd, g_wpHasProfile ? L"✓ 已保存（当前壁纸独立配置）" : L"✓ 已保存并即时生效");
            InvalidateRect(hwnd, nullptr, FALSE);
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
        if (g_drag == CTL_CANVAS) {
            CanvasMouseUp(hwnd);
        } else if (g_drag != CTL_NONE) {
            ReleaseCapture();
            const bool uiOnlySlider = (g_drag == CTL_SLIDER_WAND_TOL || g_drag == CTL_SLIDER_WAND_FEATHER
                                    || g_drag == CTL_SLIDER_BRUSH_SIZE || g_drag == CTL_SLIDER_BRUSH_FEATHER);
            if (g_drag == CTL_CURVE_GRAPH) g_curveDragPoint = -1;
            g_drag = CTL_NONE;
            if (!uiOnlySlider) {
                SaveCurrentSettings();
                ShowToast(hwnd, g_wpHasProfile ? L"✓ 独立配置已实时应用" : L"✓ 参数已实时应用");
            }
        }
        return 0;

    case WM_RBUTTONDOWN: {
        float lx = U((short)LOWORD(lp));
        float lyRaw = U((short)HIWORD(lp));
        float ly = lyRaw - g_monShift;
        if (g_activeTab == 2 && g_drag == CTL_NONE) {
            ControlId hit = HitTest(lx, lyRaw);
            if (hit == CTL_CANVAS) CanvasMouseDown(hwnd, lx, ly, true);
        }
        return 0;
    }

    case WM_RBUTTONUP:
        if (g_drag == CTL_CANVAS) CanvasMouseUp(hwnd);
        return 0;

    case WM_MOUSEWHEEL:
        if (g_activeTab == 2 && (IsBrushTool() || IsWandTool()) && g_drag == CTL_NONE) {
            POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
            ScreenToClient(hwnd, &pt);
            float clx = U(pt.x), cly = U(pt.y) - g_monShift;
            if (g_R.regionCanvas.Contains(clx, cly)) {
                int delta = GET_WHEEL_DELTA_WPARAM(wp);
                if (delta != 0) {
                    if (IsWandTool()) {
                        g_wandTolerance = ClampI(g_wandTolerance + (delta > 0 ? 3 : -3), 5, 60);
                        ShowToast(hwnd, L"魔棒颜色容差 " + std::to_wstring(g_wandTolerance));
                    } else {
                        int step = (std::max)(1, g_brushRadius / 10);
                        g_brushRadius = ClampI(g_brushRadius + (delta > 0 ? step : -step), 4, 120);
                        ShowToast(hwnd, L"笔刷大小 " + std::to_wstring(g_brushRadius) + L" px");
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
        }
        break;

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && g_eyedropperActive) {
            g_eyedropperActive = false;
            ShowToast(hwnd, L"已取消吸管取色");
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (g_activeTab == 2 && wp == 'Z' && (GetKeyState(VK_CONTROL) & 0x8000) && g_drag == CTL_NONE) {
            if (!g_canvasMaskUndo.empty()) {
                g_brushMask = std::move(g_canvasMaskUndo.back());
                g_canvasMaskUndo.pop_back();
                WriteMaskAndCommit(g_brushMask, false);
                ShowToast(hwnd, L"✓ 已撤销上一步蒙版操作");
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
        }
        if (g_activeTab == 2 && !IsBrushTool() && !IsWandTool() && wp == VK_DELETE && g_drag == CTL_NONE) {
            if (DeleteActiveRegion()) {
                g_canvasHoverCode = -1;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已删除当前选中图层");
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                ShowToast(hwnd, L"至少保留 1 个图层");
            }
            return 0;
        }
        break;

    case WM_DESTROY:
        StopResizeAnimation(hwnd);
        KillTimer(hwnd, 1);
        g_canvasMaskUndo.clear();
        if (g_overlay) {
            CloseOverlay(false, L"", false);
        }
        ReleaseWallpaperBackdrop();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

#ifndef RTX_PANEL_TEST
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
    RECT wr = {0, 0, SI(LOGICAL_W), SI((float)LogicalH())};
    AdjustWindowRectForDpi(&wr, style, FALSE, 0, g_dpi);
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
#endif
