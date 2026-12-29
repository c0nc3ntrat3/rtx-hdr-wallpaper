// RTX HDR for Wallpaper Engine v1.2.5 — WebView2 JSON bridge.
// Compiles both into the native host and into headless unit tests
// (/DRTX_WEB_BRIDGE_TEST) with no GUI or WebView2 dependency.
#include "host_internal.h"

#include <tlhelp32.h>

// ---------------- Small JSON building helpers ----------------
static std::string JBool(bool b) { return b ? "true" : "false"; }
static std::string JInt(int v) { char b[32]; std::snprintf(b, sizeof(b), "%d", v); return b; }
static std::string JDouble(double v) {
    char b[64];
    std::snprintf(b, sizeof(b), "%.6f", std::isfinite(v) ? v : 0.0);
    return b;
}
static std::string JStr(const std::string& s) { return "\"" + JsonEscape(s) + "\""; }
static std::string JWStr(const std::wstring& w) { return JStr(WideToUtf8(w)); }
static void Append(std::string& out, const char* key, const std::string& value, bool comma = true) {
    out += "\"";
    out += key;
    out += "\": ";
    out += value;
    if (comma) out += ",\n";
    else out += "\n";
}
static const JVal* PayloadObj(const JVal& root) {
    const JVal* p = root.Get("payload");
    return (p && p->kind == JVal::K_OBJ) ? p : &root;
}
static bool GetBoolField(const JVal& root, const char* key, bool* out) {
    const JVal* p = PayloadObj(root);
    return p->GetBool(key, out) || root.GetBool(key, out);
}
static bool GetNumField(const JVal& root, const char* key, double* out) {
    const JVal* p = PayloadObj(root);
    return p->GetNum(key, out) || root.GetNum(key, out);
}
static bool GetStrField(const JVal& root, const char* key, std::string* out) {
    const JVal* p = PayloadObj(root);
    return p->GetStr(key, out) || root.GetStr(key, out);
}

// ---------------- Structured panel logging ----------------
std::wstring HostLogsDir() {
    return RtxEnsureLogsDir(DataDir());
}

void HostLog(const char* level, _In_z_ _Printf_format_string_ const char* fmt, ...) {
    char buf[1536];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    buf[sizeof(buf) - 1] = '\0';
    RtxAppendLogLine(HostLogsDir() + L"\\panel.log", level, "panel", buf);
}

// ---------------- Shared live IPC (compare bypass + proxy liveness) ----------------
RtxHdrIpcCtrl* HostGetLiveIpc() {
    static LiveIpcHandle ipc = OpenOrCreateLiveIpc();
    if (!ipc.valid()) ipc = OpenOrCreateLiveIpc();
    return ipc.get();
}

bool HostIsLiveProxyRunning() {
    RtxHdrIpcCtrl* ipc = HostGetLiveIpc();
    return ipc && IsLiveProcessAlive(InterlockedCompareExchange(&ipc->proxyPid, 0, 0));
}

static bool g_compareFallbackActive = false;
static int g_compareFallbackHdrEnabled = 1;

void HostSetCompareBypass(bool active) {
    RtxHdrIpcCtrl* ipc = HostGetLiveIpc();
    const bool ipcLive = HostIsLiveProxyRunning();
    if (ipcLive && ipc) {
        // Zero disk IO when the new dxgi.dll is loaded: the proxy switches to
        // psNeutral on its very next Present frame.
        if (active) {
            InterlockedExchange(&ipc->compareOwnerPid, (LONG)GetCurrentProcessId());
            InterlockedExchange(&ipc->compareActive, 1);
        } else {
            InterlockedExchange(&ipc->compareActive, 0);
            InterlockedExchange(&ipc->compareOwnerPid, 0);
        }
    }
    // Legacy dxgi.dll (or no proxy yet): temporarily flip g_cfg.hdrEnabled and
    // persist it, then restore the exact original value on release.
    if (active && !g_compareFallbackActive && !ipcLive) {
        g_compareFallbackHdrEnabled = g_cfg.hdrEnabled;
        g_compareFallbackActive = true;
        g_cfg.hdrEnabled = 0;
        SaveCurrentSettings();
    } else if (!active && g_compareFallbackActive) {
        g_compareFallbackActive = false;
        g_cfg.hdrEnabled = g_compareFallbackHdrEnabled;
        SaveCurrentSettings();
    }
}

std::string HostPreviewSource() {
    const bool hasThumb = !g_wpPreviewPath.empty() && FileExistsW(g_wpPreviewPath);
    if (g_wpBgIsLivePreview && g_wpBgBmp) return "backbuffer";
    if (hasThumb) return "thumbnail";
    return "none";
}

// ---------------- Base64 mask codec (strict 294,912-byte payload) ----------------
static int Base64Val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool Base64DecodeMask(const std::string& b64, std::vector<uint8_t>& out) {
    out.clear();
    std::string clean;
    clean.reserve(b64.size());
    for (unsigned char c : b64) {
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        clean.push_back((char)c);
    }
    if (clean.size() != (kMaskRawBytes / 3) * 4) return false;
    out.reserve(kMaskRawBytes);
    for (size_t i = 0; i < clean.size(); i += 4) {
        int a = Base64Val((unsigned char)clean[i]);
        int b = Base64Val((unsigned char)clean[i + 1]);
        int c = Base64Val((unsigned char)clean[i + 2]);
        int d = Base64Val((unsigned char)clean[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0) { out.clear(); return false; }
        unsigned int v = ((unsigned int)a << 18) | ((unsigned int)b << 12) |
                         ((unsigned int)c << 6) | (unsigned int)d;
        out.push_back((uint8_t)((v >> 16) & 0xFF));
        out.push_back((uint8_t)((v >> 8) & 0xFF));
        out.push_back((uint8_t)(v & 0xFF));
    }
    if (out.size() != kMaskRawBytes) { out.clear(); return false; }
    return true;
}

std::string Base64Encode(const uint8_t* data, size_t len) {
    static const char* kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        unsigned int v = (unsigned int)data[i] << 16;
        if (i + 1 < len) v |= (unsigned int)data[i + 1] << 8;
        if (i + 2 < len) v |= (unsigned int)data[i + 2];
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(i + 1 < len ? kAlphabet[(v >> 6) & 0x3F] : '=');
        out.push_back(i + 2 < len ? kAlphabet[v & 0x3F] : '=');
    }
    return out;
}

// ---------------- Full state serialization ----------------
static bool IsWallpaperEngineRunning() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"wallpaper64.exe") == 0 ||
                _wcsicmp(pe.szExeFile, L"wallpaper32.exe") == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

std::string BuildStateJson(bool systemDark, int previewRev) {
    PanelUiPrefs prefs = g_uiPrefs;
    SanitizePanelUiPrefs(prefs);
    std::string out;
    out.reserve(4096);
    out += "{\n";
    Append(out, "type", JStr("state"));
    Append(out, "version", JStr(kPanelVersion));
    Append(out, "systemDark", JBool(systemDark));
    Append(out, "proxyInstalled", JBool(g_installOk));
    Append(out, "weRunning", JBool(IsWallpaperEngineRunning()));
    Append(out, "activeMonitor", JStr(g_activeMonKey));

    out += "\"monitors\": [\n";
    for (size_t i = 0; i < g_monitors.size(); ++i) {
        const MonitorEntry& m = g_monitors[i];
        out += "  {\n";
        Append(out, "key", JStr(m.key));
        Append(out, "device", JWStr(m.device));
        Append(out, "x", JInt(m.x));
        Append(out, "y", JInt(m.y));
        Append(out, "w", JInt(m.w));
        Append(out, "h", JInt(m.h));
        Append(out, "primary", JBool(m.primary));
        Append(out, "hdrOn", JBool(m.hdrOn));
        Append(out, "sdrWhite", JDouble(m.sdrWhite));
        Append(out, "maxLum", JDouble(m.maxLum));
        Append(out, "wpId", JStr(m.wpId));
        Append(out, "wpTitle", JWStr(m.wpTitle));
        Append(out, "hasPreview", JBool(!m.previewPath.empty() && FileExistsW(m.previewPath)), false);
        out += "  }";
        if (i + 1 < g_monitors.size()) out += ",";
        out += "\n";
    }
    out += "],\n";

    out += "\"wallpaper\": {\n";
    Append(out, "id", JStr(g_wpId));
    Append(out, "title", JWStr(g_wpTitle));
    Append(out, "hasProfile", JBool(g_wpHasProfile));
    Append(out, "hdrOn", JBool(g_wpHdrOn));
    Append(out, "hasPreview", JBool(HostPreviewSource() != "none"));
    Append(out, "isDesktopCapture", JBool(g_wpBgIsDesktopCapture));
    Append(out, "previewSource", JStr(HostPreviewSource()));
    Append(out, "previewRev", JInt(previewRev), false);
    out += "},\n";

    // Reuse the exact config serializer (including every region field).
    out += "\"config\": ";
    out += SerializeConfigBody(g_cfg, true, "    ");
    out += ",\n";

    out += "\"uiPrefs\": {\n";
    Append(out, "theme", JStr(prefs.theme));
    Append(out, "mode", JStr(prefs.mode));
    Append(out, "ghostDrag", JBool(prefs.ghostDrag));
    Append(out, "compactW", JInt(prefs.compactW));
    Append(out, "compactH", JInt(prefs.compactH));
    Append(out, "studioW", JInt(prefs.studioW));
    Append(out, "studioH", JInt(prefs.studioH));
    Append(out, "narrowW", JInt(prefs.narrowW));
    Append(out, "narrowH", JInt(prefs.narrowH));
    Append(out, "wideW", JInt(prefs.wideW));
    Append(out, "wideH", JInt(prefs.wideH));
    Append(out, "showOverlay", JBool(prefs.showOverlay), false);
    out += "},\n";

    Append(out, "maskHasInk", JBool(MaskHasInk(g_brushMask)));
    Append(out, "maskRev", JInt(g_cfg.regionMaskRev), false);
    out += "}\n";
    return out;
}

// ---------------- Config patch parsing ----------------
static bool NearlySameRegionField(double a, double b) { return std::fabs(a - b) <= 1e-9; }

// True when a setConfig patch actually changes region-HDR / mask state.
// The React UI posts the complete Config snapshot (not a minimal diff), so mere
// key presence would promote every ordinary grade tweak to a wallpaper profile
// and silently disable global editing. Comparing the sanitized result with the
// previous config keeps global grading untouched while guaranteeing that any
// real region/mask edit on a wallpaper is persisted only to that wallpaper.
static bool RegionMaskStateChanged(const Config& prev, const Config& next) {
    if (prev.regionEnabled != next.regionEnabled ||
        prev.regionBaseHdr != next.regionBaseHdr ||
        prev.regionShowBorder != next.regionShowBorder ||
        prev.regionBrushEnabled != next.regionBrushEnabled ||
        prev.regionBrushStrength != next.regionBrushStrength ||
        prev.regionBrushLumaMin != next.regionBrushLumaMin ||
        prev.regionBrushExcludeStrength != next.regionBrushExcludeStrength ||
        prev.regionMaskFile != next.regionMaskFile ||
        prev.regionMaskRev != next.regionMaskRev ||
        prev.regionFeather != next.regionFeather) {
        return true;
    }
    if (prev.regions.size() != next.regions.size()) return true;
    for (size_t i = 0; i < prev.regions.size(); ++i) {
        const HdrRegion& a = prev.regions[i];
        const HdrRegion& b = next.regions[i];
        if (a.mode != b.mode || a.shape != b.shape ||
            a.visible != b.visible || a.inverted != b.inverted ||
            a.hueEnabled != b.hueEnabled ||
            a.temp != b.temp || a.contrast != b.contrast || a.saturation != b.saturation ||
            !NearlySameRegionField(a.x, b.x) || !NearlySameRegionField(a.y, b.y) ||
            !NearlySameRegionField(a.w, b.w) || !NearlySameRegionField(a.h, b.h) ||
            !NearlySameRegionField(a.angle, b.angle) || !NearlySameRegionField(a.radius, b.radius) ||
            !NearlySameRegionField(a.feather, b.feather) ||
            !NearlySameRegionField(a.strength, b.strength) ||
            !NearlySameRegionField(a.lumaMin, b.lumaMin) ||
            !NearlySameRegionField(a.hueCenter, b.hueCenter) ||
            !NearlySameRegionField(a.hueRange, b.hueRange) ||
            a.pts.size() != b.pts.size()) {
            return true;
        }
        for (size_t k = 0; k < a.pts.size(); ++k) {
            if (!NearlySameRegionField(a.pts[k].x, b.pts[k].x) ||
                !NearlySameRegionField(a.pts[k].y, b.pts[k].y)) {
                return true;
            }
        }
    }
    return false;
}

bool ApplyConfigPatchJson(const std::string& payloadJson, bool& outSaveToWallpaper,
                          std::string& outErr) {
    outSaveToWallpaper = false;
    outErr.clear();
    JVal root;
    if (!ParseJson(payloadJson, root) || root.kind != JVal::K_OBJ) {
        outErr = "invalid JSON object";
        return false;
    }
    const JVal* payloadObj = root.Get("payload");
    const JVal* cfg = root.Get("config");
    const JVal* patch = nullptr;
    if (cfg && cfg->kind == JVal::K_OBJ) {
        patch = cfg;
    } else if (payloadObj && payloadObj->kind == JVal::K_OBJ) {
        const JVal* nestedCfg = payloadObj->Get("config");
        if (nestedCfg && nestedCfg->kind == JVal::K_OBJ) {
            patch = nestedCfg;
        } else {
            patch = payloadObj;
        }
    } else {
        patch = &root;
    }

    Config next = g_cfg;
    ParseConfigFields(*patch, next, true);
    NormalizeCurvePoints(next.curvePoints);
    NormalizeRegions(next.regions);
    const bool regionMaskChanged = RegionMaskStateChanged(g_cfg, next);
    g_cfg = next;
    if (g_brushMask.size() != kMaskPixels) g_brushMask.assign(kMaskPixels, 0);

    bool saveFlag = false;
    outSaveToWallpaper = GetBoolField(root, "saveToWallpaper", &saveFlag) ? saveFlag : g_wpHasProfile;
    // A real region/mask edit on a wallpaper always belongs to that
    // wallpaper's independent profile, even when the caller omitted
    // saveToWallpaper (or explicitly asked for a global save).
    if (regionMaskChanged && !g_wpId.empty()) outSaveToWallpaper = true;
    return true;
}

static std::string StateWithChangedPixels(int changedPixels) {
    std::string s = BuildStateJson(HostGetSystemDark(), HostGetPreviewRev());
    const size_t open = s.find('{');
    if (open != std::string::npos) {
        s.insert(open + 1, std::string("\"changedPixels\": ") + JInt(changedPixels) + ",");
    }
    return s;
}

// ---------------- Bridge message dispatch ----------------
static std::string PushState() {
    return BuildStateJson(HostGetSystemDark(), HostGetPreviewRev());
}

static std::string ErrorReply(const std::string& msg) {
    return "{\"type\":\"error\",\"error\":" + JStr(msg) + "}";
}

static std::string RunRepair(HWND hwnd) {
    wchar_t self[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    std::wstring dir = self;
    const size_t sl = dir.find_last_of(L'\\');
    if (sl != std::wstring::npos) dir = dir.substr(0, sl);
    const std::wstring script = dir + L"\\repair.ps1";
    if (!FileExistsW(script)) {
        ShowToast(hwnd, L"未找到 repair.ps1，请使用安装包修复");
        return "{\"type\":\"ok\",\"ran\":false}";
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
        return "{\"type\":\"ok\",\"ran\":false}";
    }
    if (sei.hProcess) {
        WaitForSingleObject(sei.hProcess, 60000);
        CloseHandle(sei.hProcess);
    }
    RefreshWallpaperAndInstall(false);
    ShowToast(hwnd, g_installOk ? L"✓ 修复完成，组件正常" : L"修复已执行，请检查 WE 路径");
    return "{\"type\":\"ok\",\"ran\":true}";
}

std::string HandleBridgeMessage(const std::string& rawJson, HWND hwnd) {
    JVal root;
    if (!ParseJson(rawJson, root) || root.kind != JVal::K_OBJ) {
        return ErrorReply("invalid JSON message");
    }
    std::string type;
    if (!root.GetStr("type", &type)) return ErrorReply("missing message type");

    if (type == "ready") {
        HostRequestBackbufferCapture(true);
        HostBumpPreviewRev();
        return PushState();
    }

    if (type == "uiPainted") {
        return "{\"type\":\"ok\"}";
    }

    if (type == "setConfig") {
        bool saveToWallpaper = false;
        bool live = false;
        GetBoolField(root, "live", &live);
        std::string msgWpId;
        if (GetStrField(root, "wallpaperId", &msgWpId) && !msgWpId.empty() && msgWpId != g_wpId) {
            // A queued live save / undo from the previously active wallpaper
            // must never be applied or persisted onto the newly selected one.
            return live ? "" : PushState();
        }
        std::string err;
        if (!ApplyConfigPatchJson(rawJson, saveToWallpaper, err)) return ErrorReply(err);
        if (saveToWallpaper && !g_wpId.empty()) g_wpHasProfile = true;
        // SaveCurrentSettings syncs hdrEnabled to config.json, writes the
        // per-wallpaper profile when g_wpHasProfile is set, and bumps IPC configSeq.
        SaveCurrentSettings();
        // During live slider/curve/canvas dragging, omit PushState() so async
        // state echoes never snap back the active drag handle in React.
        return live ? "" : PushState();
    }

    if (type == "setWallpaperHdr") {
        bool enabled = false;
        if (!GetBoolField(root, "enabled", &enabled)) return ErrorReply("missing enabled");
        if (!g_wpId.empty()) {
            SetWallpaperHdr(g_wpId, enabled ? 1 : 0);
            g_wpHdrOn = enabled;
        }
        return PushState();
    }

    if (type == "selectMonitor") {
        double idxD = -1.0;
        if (!GetNumField(root, "index", &idxD)) return ErrorReply("missing index");
        const int idx = (int)std::llround(idxD);
        if (idx < 0 || idx >= (int)g_monitors.size()) return ErrorReply("monitor index out of range");
        const MonitorEntry m = g_monitors[(size_t)idx];
        if (!m.key.empty() && m.key != g_activeMonKey) {
            SaveCurrentSettings();
            g_activeMonKey = m.key;
            RefreshWallpaperAndInstall(false);
            LoadConfigForCurrentWallpaper();
            EnsureRegions();
            EnsureBrushLoaded();
            HostRequestBackbufferCapture(true);
            HostBumpPreviewRev();
            ShowToast(hwnd, (m.primary ? L"✓ 已切换到主屏" : L"✓ 已切换到副屏"));
        }
        return PushState();
    }

    if (type == "copyToOtherMonitors") {
        SaveCurrentSettings();
        if (g_wpHasProfile && !g_wpId.empty()) {
            // A wallpaper profile must never be copied into global monitor blocks.
            ShowToast(hwnd, L"当前壁纸使用独立预设，未复制到全局显示器配置");
        } else {
            CopySettingsToOtherMonitors();
            HostBumpPreviewRev();
            ShowToast(hwnd, L"✓ 已把当前显示器的设置复制到其他屏");
        }
        return PushState();
    }

    if (type == "saveWallpaperProfile") {
        if (!g_wpId.empty()) {
            if (MaskHasInk(g_brushMask) && g_cfg.regionMaskFile.empty()) {
                WriteMaskFileAtomic(MaskDir() + L"\\" + EnsureMaskFileNameW(), g_brushMask);
            }
            g_wpHasProfile = true;
            SaveAsWallpaperProfile();
            SaveCurrentSettings();
        }
        ShowToast(hwnd, L"✓ 已保存当前预设为该壁纸的独立预设");
        return PushState();
    }

    if (type == "clearWallpaperProfile") {
        ClearWallpaperProfile();
        EnsureRegions();
        EnsureBrushLoaded();
        HostBumpPreviewRev();
        ShowToast(hwnd, L"✓ 已清除当前壁纸独立配置，恢复全局设置");
        return PushState();
    }

    if (type == "updateMask") {
        std::string b64;
        if (!GetStrField(root, "dataBase64", &b64)) return ErrorReply("missing dataBase64");
        std::vector<uint8_t> buf;
        if (!Base64DecodeMask(b64, buf)) return ErrorReply("mask size must be 294912 bytes");
        bool enableBrush = false;
        if (!GetBoolField(root, "enableBrush", &enableBrush)) enableBrush = true;
        // A mask edit must never fall through into global config.json.
        if (!g_wpId.empty() && !g_wpHasProfile) g_wpHasProfile = true;
        if (!WriteMaskAndCommit(buf, enableBrush)) return ErrorReply("failed to write mask");
        return PushState();
    }

    if (type == "clearMask") {
        double ch = 3.0;
        if (!GetNumField(root, "channels", &ch)) ch = 3.0;
        if (!g_wpId.empty() && !g_wpHasProfile) g_wpHasProfile = true;
        if (!ClearBrushMaskChannels((int)std::llround(ch))) return ErrorReply("failed to clear mask");
        return PushState();
    }

    if (type == "magicWand") {
        double nx = 0.0, ny = 0.0, target = 0.0, tolerance = 22.0, feather = 2.0;
        bool contiguous = true;
        if (!GetNumField(root, "nx", &nx) || !GetNumField(root, "ny", &ny))
            return ErrorReply("missing nx/ny");
        GetNumField(root, "target", &target);
        GetNumField(root, "tolerance", &tolerance);
        GetNumField(root, "feather", &feather);
        GetBoolField(root, "contiguous", &contiguous);
        if (!g_wpId.empty() && !g_wpHasProfile) g_wpHasProfile = true;

        if (!g_wpBgBmp) {
            if (!HostRequestBackbufferCapture(false)) EnsureWallpaperBackdrop();
        }
        if (!g_wpBgBmp) return ErrorReply("no preview image available");
        EnsureBrushLoaded();
        PushCanvasMaskUndo();
        const int changed = ApplyMagicWandOnBitmap(g_wpBgBmp, g_brushMask, nx, ny,
                                                   (int)std::llround(target),
                                                   (int)std::llround(tolerance),
                                                   contiguous,
                                                   (int)std::llround(feather));
        if (!CommitBrushMask()) return ErrorReply("failed to commit magic wand mask");
        return StateWithChangedPixels(changed);
    }

    if (type == "captureBackbuffer" || type == "captureDesktop") {
        const bool ok = HostRequestBackbufferCapture(true);
        if (!ok && !HostIsLiveProxyRunning()) {
            ShowToast(hwnd, L"未检测到运行中的新版 dxgi.dll，当前使用壁纸缩略图预览");
        }
        (void)hwnd;
        HostBumpPreviewRev();
        return PushState();
    }

    if (type == "setCompare") {
        bool active = false;
        if (!GetBoolField(root, "active", &active)) return ErrorReply("missing active");
        HostSetCompareBypass(active);
        return "{\"type\":\"compareChanged\",\"active\":" + JBool(active) +
               ",\"compareActive\":" + JBool(active) + "}";
    }

    if (type == "openOverlay") {
        double toolD = 0.0;
        GetNumField(root, "tool", &toolD);
#ifndef RTX_WEB_BRIDGE_TEST
        if (hwnd) StartRegionOverlay(hwnd, (int)std::llround(toolD));
#endif
        return "{\"type\":\"ok\"}";
    }

    if (type == "pickLutFile") {
#ifndef RTX_WEB_BRIDGE_TEST
        wchar_t buf[1024] = {0};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwnd;
        ofn.lpstrFilter = L"3D LUT (*.cube)\0*.cube\0All Files (*.*)\0*.*\0";
        ofn.lpstrFile = buf;
        ofn.nMaxFile = 1024;
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        if (GetOpenFileNameW(&ofn)) {
            std::wstring path(buf);
            if (path.size() >= 5 && _wcsicmp(path.c_str() + path.size() - 5, L".cube") == 0) {
                g_cfg.lutPath = WideToUtf8(path);
                g_cfg.postEnabled = true;
                SaveCurrentSettings();
                ShowToast(hwnd, L"✓ 已加载 3D LUT 并应用");
                HostBumpPreviewRev();
                return PushState();
            }
        }
        return ErrorReply("lut selection cancelled or unsupported");
#else
        (void)hwnd;
        return ErrorReply("lut picker unavailable in headless test");
#endif
    }

    if (type == "runRepair") {
        return RunRepair(hwnd);
    }

    if (type == "setUiPrefs") {
        std::string theme, mode;
        bool ghostDrag = false, showOverlay = false;
        bool changed = false;
        if (GetStrField(root, "theme", &theme)) {
            if (theme == "system" || theme == "dark" || theme == "light") {
                g_uiPrefs.theme = theme; changed = true;
            } else return ErrorReply("invalid theme");
        }
        if (GetStrField(root, "mode", &mode)) {
            if (mode == "compact" || mode == "studio") {
                g_uiPrefs.mode = mode; changed = true;
            } else return ErrorReply("invalid mode");
        }
        if (GetBoolField(root, "ghostDrag", &ghostDrag)) { g_uiPrefs.ghostDrag = ghostDrag; changed = true; }
        if (GetBoolField(root, "showOverlay", &showOverlay)) { g_uiPrefs.showOverlay = showOverlay; changed = true; }
        SanitizePanelUiPrefs(g_uiPrefs);
        SavePanelUiPrefs();
        const bool systemDark = HostGetSystemDark();
        const bool dark = g_uiPrefs.theme == "dark" ? true :
                          (g_uiPrefs.theme == "light" ? false : systemDark);
        HostSetWindowTheme(dark);
        if (!g_uiPrefs.ghostDrag) HostSetGhostAlpha(false, 255);
        (void)changed;
        return PushState();
    }

    if (type == "setWindowMode") {
        std::string mode;
        if (!GetStrField(root, "mode", &mode)) return ErrorReply("missing mode");
        if (mode != "compact" && mode != "studio") return ErrorReply("invalid mode");
        // Persist the current window's logical client size before switching (skip when maximized/minimized).
        RECT cr{};
        if (hwnd && IsWindow(hwnd) && !IsZoomed(hwnd) && !IsIconic(hwnd)) {
            GetClientRect(hwnd, &cr);
            const int cw = (int)std::lround((double)(cr.right - cr.left) * (96.0 / (double)g_dpi));
            const int ch = (int)std::lround((double)(cr.bottom - cr.top) * (96.0 / (double)g_dpi));
            if (cw > 0 && ch > 0) {
                if (g_uiPrefs.mode == "compact") { g_uiPrefs.compactW = cw; g_uiPrefs.compactH = ch; }
                else { g_uiPrefs.studioW = cw; g_uiPrefs.studioH = ch; }
            }
        }
        g_uiPrefs.mode = mode;
        SanitizePanelUiPrefs(g_uiPrefs);
        SavePanelUiPrefs();
        HostApplyWindowMode(mode);
        if (mode == "studio") {
            HostRequestBackbufferCapture(true);
            HostBumpPreviewRev();
        }
        return PushState();
    }

    if (type == "setGhostAlpha") {
        bool active = false;
        if (!GetBoolField(root, "active", &active)) return ErrorReply("missing active");
        double alphaD = 0.0;
        const bool hasAlpha = GetNumField(root, "alpha", &alphaD);
        const int alpha = hasAlpha ? ClampI((int)std::llround(alphaD), 0, 255) : (active ? 78 : 255);
        if (g_uiPrefs.ghostDrag) HostSetGhostAlpha(active, alpha);
        return "{\"type\":\"ok\",\"active\":" + JBool(active) + ",\"alpha\":" + JInt(alpha) + "}";
    }

    if (type == "openDataDir") {
#ifndef RTX_WEB_BRIDGE_TEST
        ShellExecuteW(hwnd, L"open", DataDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
        (void)hwnd;
#endif
        return "{\"type\":\"ok\"}";
    }

    if (type == "openLogsDir") {
        const std::wstring logs = HostLogsDir();
#ifndef RTX_WEB_BRIDGE_TEST
        ShellExecuteW(hwnd, L"open", logs.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
        (void)hwnd;
        (void)logs;
#endif
        return "{\"type\":\"ok\"}";
    }

    if (type == "clientError") {
        std::string source, message, stack;
        GetStrField(root, "source", &source);
        GetStrField(root, "message", &message);
        GetStrField(root, "stack", &stack);
        if (source.empty()) source = "ui";
        if (message.size() > 600) message.resize(600);
        if (stack.size() > 2400) stack.resize(2400);
        HostLog("ERROR", "UI error (%s): %s", source.c_str(), message.c_str());
        std::string reason = source + ": " + message;
        if (!stack.empty()) {
            reason += "\r\n--- JS Stack ---\r\n";
            reason += stack;
        }
        RtxWriteCrashReport(DataDir(), "ui", kPanelVersion, reason.c_str(), nullptr, false);
        return "{\"type\":\"ok\"}";
    }

    return ErrorReply("unknown bridge type: " + type);
}
