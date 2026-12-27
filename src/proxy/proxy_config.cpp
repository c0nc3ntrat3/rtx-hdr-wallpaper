// Configuration parsing, hot reload, 3D LUT / curve LUT / RHM brush mask
// resource loading for the DXGI proxy.
#include "proxy_internal.h"

using rtxhdr::ClampToFloat;
using rtxhdr::ClampRoundToInt;
using rtxhdr::SanitizeCurvePoints;
using rtxhdr::CurveIsIdentity;
using rtxhdr::BakeCurveLut;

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
    const BOOL readOk = ReadFile(h, &out[0], (DWORD)out.size(), &rd, nullptr);
    CloseHandle(h);
    // A short/failed read means the file shrank or is being rewritten: report
    // failure instead of handing a torn JSON document to the parsers.
    if (!readOk || rd != (DWORD)out.size()) return "";
    return out;
}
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
// Clamp a parsed region into the valid v2 ranges. Non-finite numeric values fall
// back to neutral defaults; finite out-of-range values are clamped.
//   shape 0/1/3: w,h in [0.02,1] and x+w<=1, y+h<=1 (shape 3 keeps the bbox but
//                geometry comes from pts)
//   shape 2 (gradient): (x,y)=p0, (w,h)=p1; all four only clamped to [0,1]
//                (direction is free, x+w<=1 is NOT enforced)
HdrRegion SanitizeHdrRegion(const HdrRegion& in) {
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
        if (ReadJsonBool(block, "visible", b)) { r.visible = (b != 0); any = true; }
        if (ReadJsonBool(block, "inverted", b)) { r.inverted = (b != 0); any = true; }
        std::vector<float> rawPts;
        if (ParsePtsArray(block, rawPts)) { r.pts.swap(rawPts); any = true; }
        if (legacyMode1) r.mode = 1;
        if (any) out.push_back(SanitizeHdrRegion(r));
        p = brace + block.size();
    }
    return true;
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

void ApplyParamsFromJson(const std::string& json, Params& p, bool includeGlobalMaster) {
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
        // An explicit empty "regions": [] genuinely means 0 geometric layers.
        p.regions = regs;
        p.regionsExplicit = true;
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
std::string CurrentWallpaperId(const wchar_t* weDir, HWND hwnd) {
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
Params BuildParamsForMonitor(const std::string& cfgJson, const std::string& monitorKey,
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

int LookupWallpaper(const std::string& id) {
    if (id.empty()) return -1;
    std::string j = ReadFileA(DataDir() + L"\\wallpapers.json");
    std::string key = "\"" + id + "\"";
    size_t k = j.find(key);
    if (k == std::string::npos) return -1;
    size_t c = j.find(':', k + key.size());
    if (c == std::string::npos) return -1;
    return atoi(j.c_str() + c + 1) != 0 ? 1 : 0;
}
// Per-swapchain hot reload. Normal cadence (>= 250 ms):
//   1. stat the four config files (the only I/O on the steady-state path);
//   2. refresh the CCD monitor path at most every 2000 ms (immediately on the
//      first tick and whenever WE's config.json timestamp changes);
//   3. otherwise reuse the cached WE config.json and monitor key, returning
//      without any further ReadFileA() or CCD calls.
// Rebuilds ScState::params using top-level config.json ->
// config.json["monitors"][monitorKey] -> wallpaper profile.
void ReloadParamsForState(ScState* s) {
    if (!s) return;
    const DWORD now = GetTickCount();
    RtxHdrIpcCtrl* ipc = ProxyLiveIpc();
    const LONG ipcSeq = ipc ? InterlockedCompareExchange(&ipc->configSeq, 0, 0) : 0;
    const bool ipcBumped = (ipc != nullptr && ipcSeq != s->lastConfigSeq);
    if (!ipcBumped && s->paramsTick && now - s->paramsTick < 250) return;
    s->paramsTick = now;

    // The WE directory never moves while the process runs; resolve it once.
    static const std::wstring weDir = []() {
        wchar_t exe[MAX_PATH] = {0};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir = exe;
        const size_t slash = dir.find_last_of(L'\\');
        if (slash != std::wstring::npos) dir.resize(slash);
        return dir;
    }();
    const std::wstring dataDir = DataDir(); // process-cached (no CreateDirectory syscall)
    const std::wstring cfgPath = dataDir + L"\\config.json";
    const std::wstring wpPath = dataDir + L"\\wallpapers.json";
    const std::wstring profPath = dataDir + L"\\wallpaper-profiles.json";
    const std::wstring weCfgPath = weDir + L"\\config.json";

    const ULONGLONG cfgStamp = GetFileStamp(cfgPath);
    const ULONGLONG wpStamp = GetFileStamp(wpPath);
    const ULONGLONG profStamp = GetFileStamp(profPath);
    const ULONGLONG weStamp = GetFileStamp(weCfgPath);

    // ---- Monitor path + WE config.json caching ------------------------------
    // GetMonitorPathForWindow() goes through the CCD API
    // (GetDisplayConfigBufferSizes / QueryDisplayConfig / DisplayConfigGetDeviceInfo)
    // and ReadFileA() reads WE's config.json. Both used to run on every 250 ms
    // tick; now the CCD query runs at most once per 2000 ms, immediately on the
    // first tick, or immediately when WE rewrote config.json (weStamp changed).
    // weJson is re-read only when weStamp changes or the resolved path changes.
    const bool weStampChanged = (weStamp != s->stampWe);
    bool weReadFailed = false;
    auto readWeConfig = [&]() -> bool {
        // ReadFileA() returns "" for a missing file as well as for a transient
        // open/read failure (e.g. WE is rewriting config.json). Only cache the
        // bytes when the read is consistent with the timestamp sample: either
        // the file is absent (stamp == 0), or non-empty bytes were read and the
        // timestamp did not move during the read. Otherwise keep the previous
        // cache and let the next 250 ms tick retry; never pin an empty config.
        const std::string fresh = ReadFileA(weCfgPath);
        const ULONGLONG afterStamp = GetFileStamp(weCfgPath);
        if ((!fresh.empty() || weStamp == 0) && afterStamp == weStamp) {
            s->weJson = fresh;
            s->weJsonValid = true;
            return true;
        }
        return false;
    };
    const bool needWeRefresh = !s->monPathValid || !s->weJsonValid || weStampChanged;
    if (needWeRefresh) {
        s->monPath = GetMonitorPathForWindow(s->hwnd);
        s->monPathTick = now;
        s->monPathValid = true;
        if (!readWeConfig()) {
            s->weJsonValid = false;
            weReadFailed = true;
        }
    } else if ((DWORD)(now - s->monPathTick) >= 2000) {
        s->monPathTick = now;
        const std::string monPath = GetMonitorPathForWindow(s->hwnd);
        if (monPath != s->monPath) {
            s->monPath = monPath;
            // The window moved to another monitor (or the CCD query failed):
            // re-read WE's config.json because the selected wallpaper is per path.
            if (!readWeConfig()) {
                s->weJsonValid = false;
                weReadFailed = true;
            }
        }
    }
    // WE's config.json changed while we were reading it, or could not be read:
    // do not commit new stamps / rebuild from a torn cache. The pending
    // !weJsonValid or stamp mismatch forces a retry on the next 250 ms tick.
    if (weReadFailed) return;

    std::string monKey = MonitorKeyFromWeConfig(s->weJson, s->monPath);
    // A transient CCD query failure returns no path at all: keep the last known
    // monitor key instead of flickering to the top-level-only config.
    if (monKey.empty() && s->monPath.empty() && s->paramsValid) monKey = s->monitorKey;

    if (!ipcBumped && s->paramsValid && cfgStamp == s->stampCfg && wpStamp == s->stampWp &&
        profStamp == s->stampProf && weStamp == s->stampWe && monKey == s->monitorKey) {
        return;
    }
    s->stampCfg = cfgStamp;
    s->stampWp = wpStamp;
    s->stampProf = profStamp;
    s->stampWe = weStamp;
    if (ipc) s->lastConfigSeq = ipcSeq;

    const std::string cfgJson = ReadFileA(cfgPath);
    const std::string wpId = WallpaperIdFromWeConfig(s->weJson, monKey);
    const int known = LookupWallpaper(wpId);
    const std::string profJson = ReadFileA(profPath);
    s->params = BuildParamsForMonitor(cfgJson, monKey, profJson, wpId, known);
    s->monitorKey = monKey;
    s->wpId = wpId;
    const bool firstLoad = !s->paramsValid;
    s->paramsValid = true;
    if (firstLoad || !ipcBumped || s->lastParamsLogTick == 0 || (DWORD)(now - s->lastParamsLogTick) >= 500) {
        s->lastParamsLogTick = now;
        HdrLog("params reloaded: hwnd=%p monitor=%s wp=%s known=%d hdr=%d wb=%d/%d curve=%d bloom=%d/%d/%d exclude=%d",
               (void*)s->hwnd, monKey.c_str(), wpId.c_str(), known,
               s->params.hdrEnabled, s->params.whiteBalanceTemp, s->params.whiteBalanceTint,
               s->params.curveEnabled, s->params.bloomStrength, s->params.bloomThreshold,
               s->params.bloomRadius, (int)(s->params.regionBrushExcludeStrength + 0.5));
    }
}

void ReleaseLut3D(ScState* s) {
    if (!s) return;
    if (s->lutSrv) { s->lutSrv->Release(); s->lutSrv = nullptr; }
    if (s->lutTex) { s->lutTex->Release(); s->lutTex = nullptr; }
    s->lutSize = 0;
    s->loadedLutPath.clear();
}

void ReleaseBrushMask(ScState* s) {
    if (!s) return;
    if (s->brushSrv) { s->brushSrv->Release(); s->brushSrv = nullptr; }
    if (s->brushTex) { s->brushTex->Release(); s->brushTex = nullptr; }
}

void ReleaseCurveLut(ScState* s) {
    if (!s) return;
    if (s->curveSrv) { s->curveSrv->Release(); s->curveSrv = nullptr; }
    if (s->curveTex) { s->curveTex->Release(); s->curveTex = nullptr; }
    s->curveKeyValid = false;
}

static std::wstring Utf8ToWideLocal(const std::string& u8) {
    if (u8.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u8.data(), (int)u8.size(), &w[0], n);
    return w;
}

void EnsureLut3D(ScState* s, const std::string& utf8Path) {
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
void EnsureCurveLut(ScState* s) {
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
bool IsSafeMaskFileName(const std::string& name) {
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
void EnsureBrushMask(ScState* s) {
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
