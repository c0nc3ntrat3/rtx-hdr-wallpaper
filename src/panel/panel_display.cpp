// RTX HDR panel — monitor enumeration, wallpaper discovery and backdrop capture.
#include "panel_internal.h"

std::string g_activeMonKey;
bool g_multiMon = false;
double g_sdrWhite = 200.0;
double g_maxLum = 1000.0;
std::string g_wpId;
std::wstring g_wpTitle;
std::wstring g_wpPreviewPath;
bool g_wpHdrOn = true;
bool g_wpHasProfile = false;
bool g_installOk = false;
std::wstring g_weDir;
std::vector<MonitorEntry> g_monitors;
Bitmap* g_wpBgBmp = nullptr;
std::wstring g_wpBgLoadedPath;
bool g_wpBgIsDesktopCapture = false;

// ---------------- Display & Wallpaper Engine detection ----------------
static void RefreshMonitors();

// Re-enumerate displays and refresh the selected monitor's HDR/SDR readouts.
void QueryDisplay() {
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

void SetWallpaperHdr(const std::string& id, int on) {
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
void CopySettingsToOtherMonitors() {
    // A wallpaper with an independent profile lives in wallpaper-profiles.json:
    // copying its wallpaper-specific regions / masks into config.json["monitors"]
    // would leak them to every other wallpaper. Skip that copy entirely.
    if (g_wpHasProfile && !g_wpId.empty()) return;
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

void ReleaseWallpaperBackdrop();

void RefreshWallpaperAndInstall(bool reloadProfileIfChanged) {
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

void ReleaseWallpaperBackdrop() {
    if (g_wpBgBmp) { delete g_wpBgBmp; g_wpBgBmp = nullptr; }
    g_wpBgLoadedPath.clear();
}

void EnsureWallpaperBackdrop() {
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

Bitmap* CapturePrimaryDesktopToBitmap(int dstW, int dstH) {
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

bool CaptureDesktopBackdrop(HWND hwnd) {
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
