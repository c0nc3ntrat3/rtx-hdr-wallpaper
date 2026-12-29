// RTX HDR panel — configuration, profiles, wallpaper isolation and mask storage.
#include "panel_internal.h"
#ifdef RTX_WEB_BRIDGE_TEST
#ifndef RTX_IPC_MAPPING_NAME
#define RTX_IPC_MAPPING_NAME L"Local\\RtxHdrIpcCtrlBridgeTestV2"
#endif
#elif defined(RTX_PANEL_TEST)
#ifndef RTX_IPC_MAPPING_NAME
#define RTX_IPC_MAPPING_NAME L"Local\\RtxHdrIpcCtrlPanelTestV2"
#endif
#endif
#include "../shared/live_ipc.h"

static RtxHdrIpcCtrl* PanelLiveIpc() {
    static LiveIpcHandle ipc = OpenOrCreateLiveIpc();
    return ipc.get();
}

void NotifyProxyConfigChanged() {
    RtxHdrIpcCtrl* ipc = PanelLiveIpc();
    if (ipc) InterlockedIncrement(&ipc->configSeq);
}

LONG GetPanelLiveConfigSeq() {
    RtxHdrIpcCtrl* ipc = PanelLiveIpc();
    return ipc ? InterlockedCompareExchange(&ipc->configSeq, 0, 0) : 0;
}

Config g_cfg;
PanelUiPrefs g_uiPrefs;
std::vector<uint8_t> g_brushMask(kMaskPixels, 0);
std::wstring g_brushLoadedFile;

// ---------------- File & UTF-8 / JSON helpers ----------------
std::wstring DataDir() {
    wchar_t b[MAX_PATH] = {0};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH);
    std::wstring d = std::wstring(n ? b : L".") + L"\\RtxHdrWallpaper";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

std::wstring ConfigPath() { return DataDir() + L"\\config.json"; }
std::wstring CachePath() { return DataDir() + L"\\wallpapers.json"; }
std::wstring ProfilesPath() { return DataDir() + L"\\wallpaper-profiles.json"; }
std::wstring UiPrefsPath() { return DataDir() + L"\\panel-ui.json"; }
std::wstring MaskDir() {
    std::wstring d = DataDir() + L"\\masks";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

bool FileExistsW(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::string ReadAll(const std::wstring& p) {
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

void WriteAll(const std::wstring& p, const std::string& s) {
    const std::wstring tmp = p + L".tmp." + std::to_wstring(GetCurrentProcessId());
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (f) {
        const bool ok = (s.empty() || fwrite(s.data(), 1, s.size(), f) == s.size()) && fflush(f) == 0;
        fclose(f);
        if (ok && MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            return;
        }
        DeleteFileW(tmp.c_str());
    }
    f = _wfopen(p.c_str(), L"wb");
    if (!f) return;
    if (!s.empty()) fwrite(s.data(), 1, s.size(), f);
    fclose(f);
}

std::wstring Utf8ToWide(const std::string& u8) {
    if (u8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), &w[0], n);
    return w;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string u8((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &u8[0], n, nullptr, nullptr);
    return u8;
}

std::string JsonEscape(const std::string& s) {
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
bool JsonNum(const std::string& j, const char* key, double* out) {
    std::string k = std::string("\"") + key + "\"";
    size_t i = j.find(k);
    if (i == std::string::npos) return false;
    i = j.find(':', i + k.size());
    if (i == std::string::npos) return false;
    *out = atof(j.c_str() + i + 1);
    return true;
}

bool JsonStrOpt(const std::string& j, const char* key, std::string* out) {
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

std::string JsonStr(const std::string& j, const char* key) {
    std::string out;
    JsonStrOpt(j, key, &out);
    return out;
}

std::string ExtractBraceBlock(const std::string& s, size_t openBrace) {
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

bool ParseJson(const std::string& text, JVal& out) {
    if (text.size() >= 3 &&
        (unsigned char)text[0] == 0xEF &&
        (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF) {
        // JReader holds a const std::string&; keep the stripped string alive
        // until parsing finishes instead of binding to a temporary.
        std::string stripped = text.substr(3);
        JReader r(stripped);
        return r.Parse(out);
    }
    JReader r(text);
    return r.Parse(out);
}

// ---------------- Region sanitising / JSON model ----------------
static int RoundClampI(double v, int lo, int hi) {
    if (!std::isfinite(v)) return lo;
    if (v <= (double)lo) return lo;
    if (v >= (double)hi) return hi;
    return ClampI((int)std::llround(v), lo, hi);
}
static double Round6(double v) { return std::round(v * 1e6) / 1e6; }
static double Round2(double v) { return std::round(v * 100.0) / 100.0; }
double MaxRegionStrength(int mode) { return mode == 0 ? 150.0 : (mode == 1 ? 100.0 : 80.0); }

// ---------------- v1.2.1 5-point HDR curve helpers ----------------
// Evenly spaced control points (black / shadow / midtone / highlight / peak);
// only the output y values are stored in config["curvePoints"].
const double kCurvePreset[4][5] = {
    { 0.00, 0.25, 0.50, 0.75, 1.00 }, // 线性
    { 0.00, 0.20, 0.50, 0.81, 1.00 }, // 电影S
    { 0.06, 0.27, 0.50, 0.73, 0.95 }, // 柔和
    { 0.00, 0.16, 0.44, 0.80, 1.00 }, // 夜景爆发
};
const wchar_t* const kCurvePresetName[4] = { L"线性", L"电影S", L"柔和", L"夜景爆发" };

static bool CurvePointsAreIdentity(const double pts[5]) {
    for (int i = 0; i < 5; ++i) {
        if (std::fabs(pts[i] - (double)i * 0.25) > 0.0005) return false;
    }
    return true;
}
static bool CurveIsNonDefault(const Config& c) { return c.curveEnabled && !CurvePointsAreIdentity(c.curvePoints); }
void NormalizeCurvePoints(double pts[5]) {
    for (int i = 0; i < 5; ++i) {
        pts[i] = ClampD(std::isfinite(pts[i]) ? pts[i] : (double)i * 0.25, 0.0, 1.0);
    }
    for (int i = 1; i < 5; ++i) {
        if (pts[i] < pts[i - 1]) pts[i] = pts[i - 1]; // Fritsch-Carlson needs monotone data
    }
}
// The editor evaluates the same shared Fritsch-Carlson spline as the proxy's
// BakeCurveLut, so the preview and GPU result cannot drift apart.
double EvalCurve(const double in[5], double t) {
    double y[5];
    for (int i = 0; i < 5; ++i) y[i] = in[i];
    NormalizeCurvePoints(y);
    float pts[5];
    for (int i = 0; i < 5; ++i) pts[i] = (float)y[i];
    return (double)rtxhdr::EvalCurvePoint(pts, (float)ClampD(t, 0.0, 1.0));
}
bool ProLookNonDefault(const Config& c) {
    return c.whiteBalanceTemp != 0 || c.whiteBalanceTint != 0 || CurveIsNonDefault(c) || c.bloomStrength > 0;
}

int DetectPreset(double c, double s) {
    int ci = (int)std::round(c * 200.0);
    int si = (int)std::round(s * 200.0);
    if (ci == 84 && si == 90) return 0;
    if (ci == 100 && si == 100) return 1;
    if (ci == 124 && si == 116) return 2;
    return -1;
}

void ApplyPreset(Config& c, int p) {
    c.preset = p;
    switch (p) {
    case 0: c.contrast = 0.42; c.saturation = 0.45; break;
    case 1: c.contrast = 0.50; c.saturation = 0.50; break;
    case 2: c.contrast = 0.62; c.saturation = 0.58; break;
    default: break;
    }
}

int MiddleGrayFromWhite(double whiteNits) { return ClampI((int)(whiteNits * 0.18 + 0.5), 10, 100); }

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
HdrRegion SanitizeRegion(const HdrRegion& in) {
    HdrRegion r = in;
    auto fin = [](double v, double fb) { return std::isfinite(v) ? v : fb; };
    r.mode = ClampI(r.mode, 0, 2);
    r.shape = ClampI(r.shape, 0, 3);
    r.visible = in.visible;
    r.inverted = in.inverted;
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

void NormalizeRegions(std::vector<HdrRegion>& regs) {
    if (regs.size() > (size_t)kMaxRegions) regs.resize((size_t)kMaxRegions);
    for (auto& r : regs) r = SanitizeRegion(r);
}

static bool ParseRegionsValue(const JVal& root, double fallbackFeather, std::vector<HdrRegion>& out) {
    out.clear();
    const JVal* arr = root.Get("regions");
    if (!arr) return false;
    if (arr->kind != JVal::K_ARR) return false; // malformed -> keep caller's existing regions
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
        if (el.GetBool("visible", &b)) { r.visible = b; any = true; }
        if (el.GetBool("inverted", &b)) { r.inverted = b; any = true; }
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

void ParseConfigFields(const JVal& root, Config& c, bool includeMaster) {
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

void ParseConfigFields(const std::string& j, Config& c, bool includeMaster) {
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

// ---------------- panel-ui.json (window size / overlay preferences) ----------------
// Stored separately from config.json so saving window geometry never triggers
// the DXGI proxy's config hot-reload path.
void SanitizePanelUiPrefs(PanelUiPrefs& p) {
    if (p.theme != "system" && p.theme != "dark" && p.theme != "light") p.theme = "system";
    if (p.mode != "compact" && p.mode != "studio") p.mode = "compact";
    p.compactW = ClampI(p.compactW, 360, 640);
    p.compactH = ClampI(p.compactH, 660, 1000);
    p.studioW = ClampI(p.studioW, 860, 2400);
    p.studioH = ClampI(p.studioH, 620, 1500);
    p.narrowW = ClampI(p.narrowW, 460, 1600);
    p.narrowH = ClampI(p.narrowH, 620, 1400);
    p.wideW = ClampI(p.wideW, 780, 2400);
    p.wideH = ClampI(p.wideH, 620, 1400);
    p.showOverlay = p.showOverlay ? true : false;
}

void LoadPanelUiPrefs() {
    PanelUiPrefs p;
    const std::string j = ReadAll(UiPrefsPath());
    JVal root;
    std::string str;
    if (!j.empty() && ParseJson(j, root) && root.kind == JVal::K_OBJ) {
        double v = 0.0;
        bool b = false;
        if (root.GetStr("theme", &str)) p.theme = str;
        if (root.GetStr("mode", &str)) p.mode = str;
        if (root.GetBool("ghostDrag", &b)) p.ghostDrag = b;
        if (root.GetNum("compactW", &v)) p.compactW = RoundClampI(v, 360, 640);
        if (root.GetNum("compactH", &v)) p.compactH = RoundClampI(v, 660, 1000);
        if (root.GetNum("studioW", &v)) p.studioW = RoundClampI(v, 860, 2400);
        if (root.GetNum("studioH", &v)) p.studioH = RoundClampI(v, 620, 1500);
        if (root.GetNum("narrowW", &v)) p.narrowW = RoundClampI(v, 460, 1600);
        if (root.GetNum("narrowH", &v)) p.narrowH = RoundClampI(v, 620, 1400);
        if (root.GetNum("wideW", &v)) p.wideW = RoundClampI(v, 780, 2400);
        if (root.GetNum("wideH", &v)) p.wideH = RoundClampI(v, 620, 1400);
        if (root.GetBool("showOverlay", &b)) p.showOverlay = b;
    }
    SanitizePanelUiPrefs(p);
    g_uiPrefs = p;
}

void SavePanelUiPrefs() {
    PanelUiPrefs p = g_uiPrefs;
    SanitizePanelUiPrefs(p);
    const std::wstring path = UiPrefsPath();
    const size_t slash = path.find_last_of(L'\\');
    if (slash != std::wstring::npos) CreateDirectoryW(path.substr(0, slash).c_str(), nullptr);
    std::string out;
    AppendF(out, "{\n"
                 "  \"theme\": \"%s\",\n"
                 "  \"mode\": \"%s\",\n"
                 "  \"ghostDrag\": %s,\n"
                 "  \"compactW\": %d,\n"
                 "  \"compactH\": %d,\n"
                 "  \"studioW\": %d,\n"
                 "  \"studioH\": %d,\n"
                 "  \"narrowW\": %d,\n"
                 "  \"narrowH\": %d,\n"
                 "  \"wideW\": %d,\n"
                 "  \"wideH\": %d,\n"
                 "  \"showOverlay\": %s\n"
                 "}\n",
            JsonEscape(p.theme).c_str(), JsonEscape(p.mode).c_str(),
            p.ghostDrag ? "true" : "false",
            p.compactW, p.compactH, p.studioW, p.studioH,
            p.narrowW, p.narrowH, p.wideW, p.wideH,
            p.showOverlay ? "true" : "false");
    WriteAll(path, out);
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
    if (!g_wpId.empty()) {
        bool ok = true;
        if (g_wpId.size() > 48) ok = false;
        for (char c : g_wpId) {
            if (!ok) break;
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_' || c == '-')) {
                ok = false;
                break;
            }
        }
        if (ok) return "wp_" + g_wpId + ".rhm";
        // Wallpaper ids with unusual characters or an extreme length still need
        // a stable filename of their own; never fall back to the shared
        // "global.rhm" (which would let two wallpapers overwrite each other).
        unsigned long long h = 1469598103934665603ull; // FNV-1a 64-bit
        for (unsigned char c : g_wpId) {
            h ^= (unsigned long long)c;
            h *= 1099511628211ull;
        }
        char base[32];
        std::snprintf(base, sizeof(base), "wp_h%016llx", h);
        return std::string(base) + ".rhm";
    }
    return "global.rhm";
}

static void EnsureBrushVector() {
    if (g_brushMask.size() != kMaskPixels) g_brushMask.assign(kMaskPixels, 0);
}

bool MaskHasInk(const std::vector<uint8_t>& b) {
    for (size_t i = 0; i < b.size(); ++i) if (b[i]) return true;
    return false;
}

bool ReadMaskFile(const std::wstring& path, std::vector<uint8_t>& out) {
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
bool WriteMaskFileAtomic(const std::wstring& finalPath, const std::vector<uint8_t>& buf) {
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

std::wstring EnsureMaskFileNameW() {
    std::string safe = SanitizeMaskFileName(g_cfg.regionMaskFile);
    // Keep every wallpaper's brush/wand mask isolated in its own wp_<id>.rhm file
    // so editing one wallpaper never overwrites another wallpaper's mask.
    // This must not depend on g_wpHasProfile or the legacy g_activeTab: the
    // WebView2 host keeps g_activeTab at 0 and promotes the profile only when
    // the mask is committed, so any real wallpaper always resolves to the
    // g_wpId-bound basename while it still has no independent profile.
    if (!g_wpId.empty()) {
        std::string expected = DefaultMaskFileName();
        if (safe.empty() || safe != expected) safe = expected;
    } else if (safe.empty()) {
        safe = DefaultMaskFileName();
    }
    g_cfg.regionMaskFile = safe;
    return Utf8ToWide(safe);
}

void EnsureBrushLoaded(bool force) {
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

// ---------------- config/profiles serialisation ----------------
std::string SerializeConfigBody(const Config& c, bool includeMaster, const char* indent) {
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
        AppendF(out, "], \"visible\": %s, \"inverted\": %s}%s\n",
                r.visible ? "true" : "false", r.inverted ? "true" : "false",
                (i + 1 < regs.size()) ? "," : "");
    }
    AppendF(out, "%s]", indent);
    out += includeMaster ? "\n}\n" : "\n  }";
    return out;
}

std::map<std::string, std::string> ReadProfilesMap() {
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

void WriteProfilesMap(const std::map<std::string, std::string>& m) {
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

void LoadConfigForCurrentWallpaper() {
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
std::map<std::string, std::string> ReadMonitorBlockMap(const std::string& cfgJson) {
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

std::string SerializeMonitorBlock(const Config& c) {
    std::string body = SerializeConfigBody(c, true, "      ");
    while (!body.empty() && (body.back() == '\n' || body.back() == '\r' || body.back() == ' ' || body.back() == '\t')) body.pop_back();
    return body;
}

// Serialize the top-level config plus raw "monitors" object blocks.
void SaveConfigWithMonitors(const Config& top, const std::map<std::string, std::string>& monitors) {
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

void SaveCurrentSettings() {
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
    NotifyProxyConfigChanged();
}

void SaveAsWallpaperProfile() {
    if (g_wpId.empty()) return;
    auto profs = ReadProfilesMap();
    profs[g_wpId] = SerializeConfigBody(g_cfg, false, "    ");
    WriteProfilesMap(profs);
    g_wpHasProfile = true;
    NotifyProxyConfigChanged();
}

void ClearWallpaperProfile() {
    if (g_wpId.empty()) return;
    auto profs = ReadProfilesMap();
    profs.erase(g_wpId);
    WriteProfilesMap(profs);
    g_wpHasProfile = false;
    LoadConfigForCurrentWallpaper();
    // LoadConfigForCurrentWallpaper only clears the loaded-mask cache; reload
    // the brush buffer right away so callers that inspect maskHasInk or serve
    // /api/mask never observe the removed profile's ink.
    EnsureBrushLoaded();
    NotifyProxyConfigChanged();
}

// Atomically store a mask buffer, bump regionMaskRev, optionally enable brush/region and
// save the configuration (global or current wallpaper profile).
bool WriteMaskAndCommit(const std::vector<uint8_t>& buf, bool enableBrush) {
    if (buf.size() != kMaskPixels) return false;
    // Any mask commit on a real wallpaper belongs to that wallpaper alone.
    // Promote BEFORE EnsureMaskFileNameW() so both the .rhm basename
    // (wp_<id>.rhm) and SaveCurrentSettings() target the wallpaper profile
    // even when the legacy GDI tab (g_activeTab) is not the mask tab — the
    // WebView2 host always runs with g_activeTab == 0.
    if (!g_wpId.empty()) g_wpHasProfile = true;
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
bool CommitBrushMask() {
    EnsureBrushVector();
    return WriteMaskAndCommit(g_brushMask, true);
}

// Clear only the selected RG8 brush channels: bit 0 = R (HDR 点亮笔迹),
// bit 1 = G (SDR 排除笔迹). Keeps the other channel's pixels untouched.
bool ClearBrushMaskChannels(int channels) {
    EnsureBrushVector();
    std::vector<uint8_t> next = g_brushMask;
    if (next.size() != kMaskPixels) next.assign(kMaskPixels, 0);
    for (size_t i = 0; i + 1 < next.size(); i += 2) {
        if (channels & 1) next[i] = 0;
        if (channels & 2) next[i + 1] = 0;
    }
    return WriteMaskAndCommit(next, false);
}

bool ClearBrushMask() {
    return ClearBrushMaskChannels(3);
}
