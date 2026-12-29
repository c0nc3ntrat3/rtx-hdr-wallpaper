// tests/test_panel_web_bridge.cpp
// Headless (/DRTX_WEB_BRIDGE_TEST) unit tests for the v1.2.5 WebView2 JSON bridge.
// Uses an isolated LOCALAPPDATA directory and never launches a GUI or WebView2.
#ifndef RTX_WEB_BRIDGE_TEST
#error "tests/test_panel_web_bridge.cpp must be compiled with /DRTX_WEB_BRIDGE_TEST"
#endif

#define RTX_IPC_MAPPING_NAME L"Local\\RtxHdrIpcCtrlBridgeTestV2"
#include "../src/panel-web/host/host_internal.h"

#include <tlhelp32.h>

static int g_checks = 0;
static int g_failures = 0;
static std::wstring g_tempRoot;
static std::wstring g_prevLocalAppData;
static bool g_hadPrev = false;

#define CHECK(cond) do { \
    ++g_checks; \
    if (!(cond)) ReportFailure(__FILE__, __LINE__, #cond); \
} while (0)
#define CHECK_NEAR(a, e, eps) do { \
    ++g_checks; \
    const double av_ = (double)(a), ev_ = (double)(e); \
    if (!(std::fabs(av_ - ev_) <= (eps))) { \
        ++g_failures; \
        std::printf("  FAIL %s:%d: %s = %.9g, expected %.9g\n", __FILE__, __LINE__, #a, av_, ev_); \
    } \
} while (0)

static void ReportFailure(const char* file, int line, const char* expr) {
    ++g_failures;
    std::printf("  FAIL %s:%d: %s\n", file, line, expr);
}

static bool RemoveDirTree(const std::wstring& dir) {
    const std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    bool ok = true;
    do {
        if (std::wcscmp(fd.cFileName, L".") == 0 || std::wcscmp(fd.cFileName, L"..") == 0) continue;
        const std::wstring child = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!RemoveDirTree(child)) ok = false;
        } else if (!DeleteFileW(child.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
            ok = false;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (!RemoveDirectoryW(dir.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) ok = false;
    return ok;
}

static bool SetupIsolatedDataDir() {
    wchar_t tmp[MAX_PATH] = {};
    const DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (n == 0 || n >= MAX_PATH) return false;
    std::wstring base(tmp, (size_t)n);
    wchar_t longTmp[MAX_PATH] = {};
    const DWORD m = GetLongPathNameW(base.c_str(), longTmp, MAX_PATH);
    if (m > 0 && m < MAX_PATH) base.assign(longTmp, (size_t)m);

    wchar_t exe[MAX_PATH] = {};
    const DWORD en = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring exeDir;
    if (en > 0 && en < MAX_PATH) {
        std::wstring ep(exe, (size_t)en);
        const size_t slash = ep.find_last_of(L"\\/");
        if (slash != std::wstring::npos) exeDir = ep.substr(0, slash);
    }
    wchar_t prev[32767] = {};
    const DWORD pn = GetEnvironmentVariableW(L"LOCALAPPDATA", prev, 32767);
    if (pn > 0) { g_prevLocalAppData.assign(prev, (size_t)pn); g_hadPrev = true; }
    const std::pair<std::wstring, std::wstring> candidates[2] = {
        { base, L"rtxhdr_web_bridge_" },
        { exeDir, L"test_web_bridge_tmp_data_" }
    };
    for (const auto& cand : candidates) {
        if (cand.first.empty()) continue;
        std::wstring b = cand.first;
        if (b.back() != L'\\') b.push_back(L'\\');
        for (int attempt = 0; attempt < 100; ++attempt) {
            std::wstring dir = b + cand.second + std::to_wstring(GetCurrentProcessId()) +
                               L"_" + std::to_wstring(GetTickCount64()) +
                               (attempt ? L"_" + std::to_wstring(attempt) : L"");
            if (CreateDirectoryW(dir.c_str(), nullptr)) {
                if (SetEnvironmentVariableW(L"LOCALAPPDATA", dir.c_str())) {
                    g_tempRoot = dir;
                    const std::wstring expected = dir + L"\\RtxHdrWallpaper";
                    if (DataDir() != expected) {
                        std::printf("  SETUP: DataDir mismatch: got %ls, expected %ls\n",
                                    DataDir().c_str(), expected.c_str());
                        return false;
                    }
                    return true;
                }
                RemoveDirTree(dir);
                return false;
            }
            if (GetLastError() != ERROR_ALREADY_EXISTS) break;
        }
    }
    return false;
}

static void RestoreEnv() {
    SetEnvironmentVariableW(L"LOCALAPPDATA", g_hadPrev ? g_prevLocalAppData.c_str() : nullptr);
    if (!g_tempRoot.empty()) RemoveDirTree(g_tempRoot);
    g_tempRoot.clear();
}

static void ClearAllTestData() {
    const std::wstring dir = DataDir();
    RemoveDirTree(dir);
    CreateDirectoryW(dir.c_str(), nullptr);
}

static void ResetBridgeState() {
    g_cfg = Config();
    g_uiPrefs = PanelUiPrefs();
    g_activeMonKey.clear();
    g_multiMon = false;
    g_sdrWhite = 200.0;
    g_maxLum = 1000.0;
    g_wpId.clear();
    g_wpTitle.clear();
    g_wpPreviewPath.clear();
    g_wpHdrOn = true;
    g_wpHasProfile = false;
    g_installOk = false;
    g_weDir.clear();
    g_monitors.clear();
    ReleaseWallpaperBackdrop();
    g_wpBgIsDesktopCapture = false;
    g_wpBgIsLivePreview = false;
    g_brushMask.assign(kMaskPixels, 0);
    g_brushLoadedFile.clear();
    g_canvasMaskUndo.clear();
    g_wandTarget = 0;
    g_wandTolerance = 22;
    g_wandContiguous = true;
    g_wandFeather = 2;
    HostSetSystemDark(false);
    // Reset previewRev via bumping is not needed; BuildStateJson receives explicit rev.
}

static bool ParseState(const std::string& json, JVal& out) {
    return ParseJson(json, out) && out.kind == JVal::K_OBJ;
}

static double Num(const JVal& v, const char* key) {
    double d = 0.0;
    v.GetNum(key, &d);
    return d;
}
static bool Bool(const JVal& v, const char* key) {
    bool b = false;
    v.GetBool(key, &b);
    return b;
}
static std::string Str(const JVal& v, const char* key) {
    std::string s;
    v.GetStr(key, &s);
    return s;
}
static std::string ReplyType(const std::string& json) {
    JVal v;
    return ParseState(json, v) ? Str(v, "type") : "";
}

// ============================================================ 1. BuildStateJson
static void TestBuildStateJson() {
    ResetBridgeState();
    ClearAllTestData();
    g_installOk = true;
    g_activeMonKey = "Monitor1";
    g_wpId = "wp_12345";
    g_wpTitle = L"Sunset HDR";
    g_wpPreviewPath = DataDir() + L"\\preview.jpg";
    WriteAll(g_wpPreviewPath, "preview");
    g_wpHdrOn = true;
    g_wpHasProfile = true;
    g_wpBgIsDesktopCapture = true;
    g_cfg.regionMaskRev = 17;
    g_uiPrefs.theme = "dark";
    g_uiPrefs.mode = "studio";
    g_uiPrefs.ghostDrag = false;
    g_uiPrefs.compactW = 480; g_uiPrefs.compactH = 720;
    g_uiPrefs.studioW = 1440; g_uiPrefs.studioH = 900;

    MonitorEntry m;
    m.key = "Monitor1";
    m.device = L"\\\\.\\DISPLAY1";
    m.devicePath = "\\\\?\\DISPLAY#DEL1234";
    m.x = 0; m.y = 0; m.w = 2560; m.h = 1440;
    m.primary = true;
    m.hdrOn = true;
    m.sdrWhite = 220.0;
    m.maxLum = 1100.0;
    m.wpId = "wp_12345";
    m.wpTitle = L"Sunset HDR";
    m.previewPath = g_wpPreviewPath;
    g_monitors.push_back(m);

    Config& c = g_cfg;
    c.hdrEnabled = true;
    c.vsrEnabled = true;
    c.preset = 2;
    c.middleGrayAuto = false; c.middleGrayNits = 48;
    c.peakAuto = false; c.peakNits = 1400;
    c.contrast = 0.62; c.saturation = 0.58;
    c.postEnabled = true;
    c.highlightRolloff = 22; c.shadowLift = -7; c.vibrance = 13;
    c.skinProtect = false; c.lutPath = "C:\\luts\\film.cube"; c.lutStrength = 80;
    c.whiteBalanceTemp = -12; c.whiteBalanceTint = 9;
    c.curveEnabled = true;
    c.curvePoints[0] = 0.01; c.curvePoints[1] = 0.22; c.curvePoints[2] = 0.55;
    c.curvePoints[3] = 0.80; c.curvePoints[4] = 0.99;
    c.bloomStrength = 35; c.bloomThreshold = 175; c.bloomRadius = 65;
    c.regionEnabled = true; c.regionBaseHdr = true;
    c.regionShowBorder = true; c.regionBrushEnabled = true;
    c.regionBrushStrength = 120; c.regionBrushLumaMin = 15;
    c.regionBrushExcludeStrength = 70;
    c.regionMaskFile = "wp_wp_12345.rhm";
    c.regionMaskRev = 17; c.regionFeather = 5;
    HdrRegion r;
    r.mode = 2; r.shape = 3;
    r.x = 0.1; r.y = 0.2; r.w = 0.4; r.h = 0.5;
    r.angle = 15.0; r.radius = 30.0; r.feather = 6.5;
    r.strength = 65.0; r.lumaMin = 12.0;
    r.hueEnabled = true; r.hueCenter = 210.0; r.hueRange = 45.0;
    r.temp = -18; r.contrast = 24; r.saturation = -31;
    r.visible = false; r.inverted = true;
    r.pts.push_back(PtNorm(0.1, 0.2));
    r.pts.push_back(PtNorm(0.5, 0.2));
    r.pts.push_back(PtNorm(0.3, 0.7));
    c.regions.clear();
    c.regions.push_back(r);
    g_brushMask[0] = 200;

    const std::string json = BuildStateJson(true, 42);
    JVal root;
    CHECK(ParseState(json, root));
    CHECK(Str(root, "type") == "state");
    CHECK(Str(root, "version") == "1.2.7");
    CHECK(Bool(root, "systemDark"));
    CHECK(Bool(root, "proxyInstalled"));
    const JVal* we = root.Get("weRunning");
    CHECK(we && we->kind == JVal::K_BOOL);
    CHECK(Str(root, "activeMonitor") == "Monitor1");
    CHECK(Bool(root, "maskHasInk"));
    CHECK(Num(root, "maskRev") == 17.0);

    const JVal* mons = root.Get("monitors");
    CHECK(mons && mons->kind == JVal::K_ARR && mons->arr.size() == 1);
    if (mons && !mons->arr.empty()) {
        const JVal& mv = mons->arr[0];
        CHECK(Str(mv, "key") == "Monitor1");
        CHECK(Str(mv, "device") == "\\\\.\\DISPLAY1");
        CHECK(Num(mv, "w") == 2560.0 && Num(mv, "h") == 1440.0);
        CHECK(Bool(mv, "primary"));
        CHECK(Bool(mv, "hdrOn"));
        CHECK_NEAR(Num(mv, "sdrWhite"), 220.0, 1e-6);
        CHECK_NEAR(Num(mv, "maxLum"), 1100.0, 1e-6);
        CHECK(Str(mv, "wpId") == "wp_12345");
        CHECK(Str(mv, "wpTitle") == "Sunset HDR");
        CHECK(Bool(mv, "hasPreview"));
    }
    const JVal* wp = root.Get("wallpaper");
    CHECK(wp && wp->kind == JVal::K_OBJ);
    if (wp) {
        CHECK(Str(*wp, "id") == "wp_12345");
        CHECK(Str(*wp, "title") == "Sunset HDR");
        CHECK(Bool(*wp, "hasProfile"));
        CHECK(Bool(*wp, "hdrOn"));
        CHECK(Bool(*wp, "hasPreview"));
        CHECK(Bool(*wp, "isDesktopCapture"));
        CHECK(Str(*wp, "previewSource") == "thumbnail");
        CHECK(Num(*wp, "previewRev") == 42.0);
    }
    const JVal* cfg = root.Get("config");
    CHECK(cfg && cfg->kind == JVal::K_OBJ);
    if (cfg) {
        CHECK(Bool(*cfg, "hdrEnabled"));
        CHECK(Bool(*cfg, "vsrEnabled"));
        CHECK(Num(*cfg, "preset") == 2.0);
        CHECK(Num(*cfg, "middleGrayAuto") == 0.0);
        CHECK(Num(*cfg, "middleGrayNits") == 48.0);
        CHECK(Num(*cfg, "peakAuto") == 0.0);
        CHECK(Num(*cfg, "peakNits") == 1400.0);
        CHECK_NEAR(Num(*cfg, "contrast"), 0.62, 1e-6);
        CHECK_NEAR(Num(*cfg, "saturation"), 0.58, 1e-6);
        CHECK(Bool(*cfg, "postEnabled"));
        CHECK(Num(*cfg, "highlightRolloff") == 22.0);
        CHECK(Num(*cfg, "shadowLift") == -7.0);
        CHECK(Num(*cfg, "vibrance") == 13.0);
        CHECK(!Bool(*cfg, "skinProtect"));
        CHECK(Str(*cfg, "lutPath") == "C:\\luts\\film.cube");
        CHECK(Num(*cfg, "lutStrength") == 80.0);
        CHECK(Num(*cfg, "whiteBalanceTemp") == -12.0);
        CHECK(Num(*cfg, "whiteBalanceTint") == 9.0);
        CHECK(Bool(*cfg, "curveEnabled"));
        const JVal* cp = cfg->Get("curvePoints");
        CHECK(cp && cp->kind == JVal::K_ARR && cp->arr.size() == 5);
        if (cp && cp->arr.size() == 5) CHECK_NEAR(cp->arr[2].number, 0.55, 1e-6);
        CHECK(Num(*cfg, "bloomStrength") == 35.0);
        CHECK(Num(*cfg, "bloomThreshold") == 175.0);
        CHECK(Num(*cfg, "bloomRadius") == 65.0);
        CHECK(Bool(*cfg, "regionEnabled"));
        CHECK(Bool(*cfg, "regionBaseHdr"));
        CHECK(Bool(*cfg, "regionShowBorder"));
        CHECK(Bool(*cfg, "regionBrushEnabled"));
        CHECK(Num(*cfg, "regionBrushStrength") == 120.0);
        CHECK(Num(*cfg, "regionBrushLumaMin") == 15.0);
        CHECK(Num(*cfg, "regionBrushExcludeStrength") == 70.0);
        CHECK(Str(*cfg, "regionMaskFile") == "wp_wp_12345.rhm");
        CHECK(Num(*cfg, "regionMaskRev") == 17.0);
        CHECK(Num(*cfg, "regionFeather") == 5.0);
        const JVal* regs = cfg->Get("regions");
        CHECK(regs && regs->kind == JVal::K_ARR && regs->arr.size() == 1);
        if (regs && !regs->arr.empty()) {
            const JVal& rv = regs->arr[0];
            CHECK(Num(rv, "mode") == 2.0 && Num(rv, "shape") == 3.0);
            CHECK_NEAR(Num(rv, "x"), 0.1, 1e-6);
            CHECK_NEAR(Num(rv, "y"), 0.2, 1e-6);
            CHECK_NEAR(Num(rv, "w"), 0.4, 1e-6);
            CHECK_NEAR(Num(rv, "h"), 0.5, 1e-6);
            CHECK_NEAR(Num(rv, "angle"), 15.0, 1e-6);
            CHECK_NEAR(Num(rv, "radius"), 30.0, 1e-6);
            CHECK_NEAR(Num(rv, "feather"), 6.5, 1e-6);
            CHECK_NEAR(Num(rv, "strength"), 65.0, 1e-6);
            CHECK_NEAR(Num(rv, "lumaMin"), 12.0, 1e-6);
            CHECK(Bool(rv, "hueEnabled"));
            CHECK_NEAR(Num(rv, "hueCenter"), 210.0, 1e-6);
            CHECK_NEAR(Num(rv, "hueRange"), 45.0, 1e-6);
            CHECK(Num(rv, "temp") == -18.0);
            CHECK(Num(rv, "contrast") == 24.0);
            CHECK(Num(rv, "saturation") == -31.0);
            CHECK(!Bool(rv, "visible"));
            CHECK(Bool(rv, "inverted"));
            const JVal* pts = rv.Get("pts");
            CHECK(pts && pts->kind == JVal::K_ARR && pts->arr.size() == 3);
        }
    }
    const JVal* ui = root.Get("uiPrefs");
    CHECK(ui && ui->kind == JVal::K_OBJ);
    if (ui) {
        CHECK(Str(*ui, "theme") == "dark");
        CHECK(Str(*ui, "mode") == "studio");
        CHECK(!Bool(*ui, "ghostDrag"));
        CHECK(Num(*ui, "compactW") == 480.0 && Num(*ui, "compactH") == 720.0);
        CHECK(Num(*ui, "studioW") == 1440.0 && Num(*ui, "studioH") == 900.0);
        CHECK(Num(*ui, "narrowW") == LOGICAL_W);
        CHECK(Num(*ui, "wideW") == LOGICAL_W_WIDE);
        CHECK(Bool(*ui, "showOverlay"));
    }
}

// ============================================================ 2. ApplyConfigPatchJson
static void TestApplyConfigPatchJson() {
    ResetBridgeState();
    bool saveToWp = true;
    std::string err;
    CHECK(ApplyConfigPatchJson("{\"contrast\": 0.77}", saveToWp, err));
    CHECK(err.empty());
    CHECK_NEAR(g_cfg.contrast, 0.77, 1e-6);
    CHECK_NEAR(g_cfg.saturation, 0.50, 1e-6);
    CHECK(g_cfg.hdrEnabled);

    // Full patch with explicit empty regions (0-mask clear) and curve normalization.
    const std::string full = R"JSON({
      "hdrEnabled": false, "vsrEnabled": true, "preset": 2,
      "middleGrayAuto": false, "middleGrayNits": 66, "peakAuto": false, "peakNits": 1800,
      "contrast": 0.80, "saturation": 0.70,
      "postEnabled": true, "highlightRolloff": 40, "shadowLift": -20, "vibrance": 30,
      "skinProtect": false, "lutPath": "C:\\a.cube", "lutStrength": 55,
      "whiteBalanceTemp": -40, "whiteBalanceTint": 40,
      "curveEnabled": true, "curvePoints": [-0.2, 0.9, 0.4, 1.5, 0.2],
      "bloomStrength": 60, "bloomThreshold": 250, "bloomRadius": 90,
      "regionEnabled": true, "regionBaseHdr": true, "regionShowBorder": true,
      "regionBrushEnabled": true, "regionBrushStrength": 140,
      "regionBrushLumaMin": 30, "regionBrushExcludeStrength": 45,
      "regionMaskFile": "global.rhm", "regionMaskRev": 9, "regionFeather": 8,
      "regions": []
    })JSON";
    CHECK(ApplyConfigPatchJson(full, saveToWp, err));
    CHECK(g_cfg.regions.empty());
    CHECK(!g_cfg.hdrEnabled && g_cfg.vsrEnabled);
    CHECK(g_cfg.middleGrayNits == 66 && g_cfg.peakNits == 1800);
    CHECK(g_cfg.postEnabled && g_cfg.highlightRolloff == 40 && g_cfg.shadowLift == -20);
    CHECK(g_cfg.vibrance == 30 && !g_cfg.skinProtect && g_cfg.lutStrength == 55);
    CHECK(g_cfg.whiteBalanceTemp == -40 && g_cfg.whiteBalanceTint == 40);
    CHECK(g_cfg.curveEnabled && g_cfg.bloomStrength == 60 && g_cfg.bloomThreshold == 250);
    CHECK(g_cfg.regionBaseHdr && g_cfg.regionShowBorder && g_cfg.regionBrushEnabled);
    CHECK(g_cfg.regionBrushStrength == 140 && g_cfg.regionBrushLumaMin == 30);
    CHECK(g_cfg.regionBrushExcludeStrength == 45 && g_cfg.regionMaskRev == 9);
    CHECK_NEAR(g_cfg.curvePoints[0], 0.0, 1e-9);
    CHECK_NEAR(g_cfg.curvePoints[1], 0.9, 1e-9);
    CHECK_NEAR(g_cfg.curvePoints[2], 0.9, 1e-9);
    CHECK_NEAR(g_cfg.curvePoints[3], 1.0, 1e-9);
    CHECK_NEAR(g_cfg.curvePoints[4], 1.0, 1e-9);

    // Per-layer local grade + visible/inverted/pts patch.
    const std::string regionPatch = R"JSON({"regions": [
      {"mode": 1, "shape": 3, "temp": -25, "contrast": 33, "saturation": -44,
       "visible": false, "inverted": true,
       "pts": [[0.1, 0.1], [0.9, 0.1], [0.5, 0.8]]}
    ]})JSON";
    CHECK(ApplyConfigPatchJson(regionPatch, saveToWp, err));
    CHECK(g_cfg.regions.size() == 1);
    if (!g_cfg.regions.empty()) {
        const HdrRegion& r = g_cfg.regions[0];
        CHECK(r.mode == 1 && r.shape == 3);
        CHECK(r.temp == -25 && r.contrast == 33 && r.saturation == -44);
        CHECK(!r.visible && r.inverted);
        CHECK(r.pts.size() == 3);
    }

    CHECK(!ApplyConfigPatchJson("{broken", saveToWp, err));
    CHECK(!err.empty());
    CHECK(!ApplyConfigPatchJson("[]", saveToWp, err));
    CHECK(!err.empty());
}

// ============================================================ 3. Base64 mask codec
static void TestBase64Mask() {
    std::vector<uint8_t> src(kMaskRawBytes);
    for (size_t i = 0; i < src.size(); ++i) src[i] = (uint8_t)((i * 37 + 11) & 0xFF);
    const std::string b64 = Base64Encode(src.data(), src.size());
    CHECK(b64.size() == (kMaskRawBytes / 3) * 4);
    std::vector<uint8_t> dec;
    CHECK(Base64DecodeMask(b64, dec));
    CHECK(dec == src);
    CHECK(!Base64DecodeMask(b64.substr(0, b64.size() - 4), dec));
    CHECK(dec.empty());
    CHECK(!Base64DecodeMask(b64 + "AAAA", dec));
    std::string corrupted = b64;
    corrupted[10] = '!';
    CHECK(!Base64DecodeMask(corrupted, dec));
    CHECK(!Base64DecodeMask("", dec));
}

// ============================================================ 4. Bridge message dispatch
static void TestBridgeMessages() {
    ResetBridgeState();
    ClearAllTestData();
    g_wpId = "wallpaper_42";
    g_wpTitle = L"Test Wallpaper";
    g_installOk = true;
    MonitorEntry m;
    m.key = "Monitor0"; m.device = L"\\\\.\\DISPLAY1"; m.w = 1920; m.h = 1080;
    m.primary = true; m.hdrOn = true; m.wpId = "wallpaper_42"; m.wpTitle = g_wpTitle;
    g_monitors.push_back(m);
    g_activeMonKey = "Monitor0";

    // ready
    JVal root;
    CHECK(ParseState(HandleBridgeMessage("{\"type\":\"ready\"}", nullptr), root));
    CHECK(Str(root, "version") == "1.2.7");

    // setUiPrefs + panel-ui.json persistence
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setUiPrefs","theme":"light","mode":"studio","ghostDrag":false,"showOverlay":false})JSON",
                                        nullptr), root));
    const JVal* ui = root.Get("uiPrefs");
    CHECK(ui && Str(*ui, "theme") == "light" && Str(*ui, "mode") == "studio");
    CHECK(ui && !Bool(*ui, "ghostDrag") && !Bool(*ui, "showOverlay"));
    LoadPanelUiPrefs();
    CHECK(g_uiPrefs.theme == "light" && g_uiPrefs.mode == "studio");
    CHECK(!g_uiPrefs.ghostDrag && !g_uiPrefs.showOverlay);
    CHECK(!FileExistsW(ConfigPath())); // ui prefs never touch config.json

    CHECK(!ParseState(HandleBridgeMessage(R"JSON({"type":"setUiPrefs","theme":"rainbow"})JSON", nullptr), root)
          || Str(root, "type") == "error");

    // setWindowMode persists mode and geometry into panel-ui.json only
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setWindowMode","mode":"compact"})JSON", nullptr), root));
    ui = root.Get("uiPrefs");
    CHECK(ui && Str(*ui, "mode") == "compact");
    LoadPanelUiPrefs();
    CHECK(g_uiPrefs.mode == "compact");
    CHECK(!FileExistsW(ConfigPath()));
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setWindowMode","mode":"studio"})JSON", nullptr), root));
    LoadPanelUiPrefs();
    CHECK(g_uiPrefs.mode == "studio");
    CHECK(!FileExistsW(ConfigPath()));
    CHECK(ReplyType(HandleBridgeMessage(R"JSON({"type":"setWindowMode","mode":"bad"})JSON", nullptr)) == "error");

    // setConfig (global) and setConfig with saveToWallpaper
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setConfig","contrast":0.73})JSON", nullptr), root));
    CHECK_NEAR(g_cfg.contrast, 0.73, 1e-6);
    CHECK(FileExistsW(ConfigPath()));
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setConfig","saveToWallpaper":true,"saturation":0.66})JSON",
                                        nullptr), root));
    CHECK_NEAR(g_cfg.saturation, 0.66, 1e-6);
    auto profiles = ReadProfilesMap();
    CHECK(profiles.find("wallpaper_42") != profiles.end());

    // setWallpaperHdr
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setWallpaperHdr","enabled":false})JSON", nullptr), root));
    const JVal* wp = root.Get("wallpaper");
    CHECK(wp && !Bool(*wp, "hdrOn"));
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setWallpaperHdr","enabled":true})JSON", nullptr), root));

    // saveWallpaperProfile / clearWallpaperProfile
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"saveWallpaperProfile"})JSON", nullptr), root));
    CHECK(g_wpHasProfile);
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"clearWallpaperProfile"})JSON", nullptr), root));
    CHECK(!g_wpHasProfile);

    // updateMask (valid & invalid size) / clearMask
    std::vector<uint8_t> mask(kMaskRawBytes, 0);
    mask[0] = 123; mask[1] = 200;
    const std::string b64 = Base64Encode(mask.data(), mask.size());
    CHECK(ParseState(HandleBridgeMessage("{\"type\":\"updateMask\",\"dataBase64\":\"" + b64 +
                                         "\",\"enableBrush\":true}", nullptr), root));
    CHECK(g_brushMask[0] == 123 && g_brushMask[1] == 200);
    CHECK(Bool(root, "maskHasInk"));
    CHECK(ReplyType(HandleBridgeMessage("{\"type\":\"updateMask\",\"dataBase64\":\"AAAA\"}", nullptr)) == "error");
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"clearMask","channels":1})JSON", nullptr), root));
    CHECK(g_brushMask[0] == 0 && g_brushMask[1] == 200);
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"clearMask","channels":3})JSON", nullptr), root));
    CHECK(!Bool(root, "maskHasInk"));

    // setGhostAlpha (ghostDrag disabled by setUiPrefs -> still reports computed alpha)
    CHECK(ReplyType(HandleBridgeMessage(R"JSON({"type":"setGhostAlpha","active":true})JSON", nullptr)) == "ok");
    CHECK(ReplyType(HandleBridgeMessage(R"JSON({"type":"setGhostAlpha","active":false,"alpha":255})JSON", nullptr)) == "ok");

    // selectMonitor / copyToOtherMonitors
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"selectMonitor","index":0})JSON", nullptr), root));
    CHECK(ReplyType(HandleBridgeMessage(R"JSON({"type":"selectMonitor","index":99})JSON", nullptr)) == "error");
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"copyToOtherMonitors"})JSON", nullptr), root));

    // setConfig single-field nested inside payload + saveToWallpaper must apply cleanly without bumping previewRev
    {
        const int revBefore = HostGetPreviewRev();
        CHECK(ParseState(HandleBridgeMessage(
            R"JSON({"type":"setConfig","payload":{"bloomStrength":65,"saveToWallpaper":true}})JSON", nullptr), root));
        CHECK(g_cfg.bloomStrength == 65);
        CHECK(g_wpHasProfile);
        CHECK(HostGetPreviewRev() == revBefore);
    }

    // openOverlay / pickLutFile are guarded in headless mode; runRepair / openDataDir are safe no-ops
    CHECK(ReplyType(HandleBridgeMessage(R"JSON({"type":"openOverlay","tool":0})JSON", nullptr)) == "ok");
    CHECK(ReplyType(HandleBridgeMessage(R"JSON({"type":"pickLutFile"})JSON", nullptr)) == "error");
    CHECK(ReplyType(HandleBridgeMessage(R"JSON({"type":"runRepair"})JSON", nullptr)) == "ok");
    CHECK(ReplyType(HandleBridgeMessage(R"JSON({"type":"openDataDir"})JSON", nullptr)) == "ok");
    CHECK(ReplyType(HandleBridgeMessage("{}", nullptr)) == "error");
    CHECK(ReplyType(HandleBridgeMessage("not json", nullptr)) == "error");
}

// ============================================================ 5. setConfig hdrEnabled sync
static void TestSetConfigHdrSync() {
    ResetBridgeState();
    ClearAllTestData();
    g_wpId = "wp_hdr_sync";
    g_activeMonKey = "Monitor0";
    g_wpHasProfile = true;
    g_cfg.hdrEnabled = true;
    SaveCurrentSettings();

    JVal root;
    CHECK(ParseState(HandleBridgeMessage(
        R"JSON({"type":"setConfig","saveToWallpaper":true,"hdrEnabled":false,"contrast":0.71})JSON",
        nullptr), root));
    Config globalCfg;
    ParseConfigFields(ReadAll(ConfigPath()), globalCfg, true);
    CHECK(!globalCfg.hdrEnabled);
    CHECK_NEAR(globalCfg.contrast, 0.50, 1e-6); // wallpaper-specific params stay out of config.json
    auto profs = ReadProfilesMap();
    CHECK(profs.find("wp_hdr_sync") != profs.end());
    if (profs.find("wp_hdr_sync") != profs.end()) {
        Config profCfg;
        ParseConfigFields(profs["wp_hdr_sync"], profCfg, true);
        CHECK_NEAR(profCfg.contrast, 0.71, 1e-6);
    }
    CHECK(g_wpHasProfile);
    CHECK(!g_cfg.hdrEnabled);

    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setConfig","hdrEnabled":true})JSON", nullptr), root));
    ParseConfigFields(ReadAll(ConfigPath()), globalCfg, true);
    CHECK(globalCfg.hdrEnabled);
    profs = ReadProfilesMap();
    CHECK(profs.find("wp_hdr_sync") != profs.end());
    CHECK(g_cfg.hdrEnabled);
}

// ============================================================ 6. setCompare IPC + fallback
static void TestSetCompare() {
    ResetBridgeState();
    ClearAllTestData();
    g_wpId = "wp_compare";
    g_activeMonKey = "Monitor0";
    g_cfg.hdrEnabled = true;
    SaveCurrentSettings();
    const std::string cfgBefore = ReadAll(ConfigPath());

    RtxHdrIpcCtrl* ipc = HostGetLiveIpc();
    CHECK(ipc != nullptr);
    if (!ipc) return;
    InterlockedExchange(&ipc->compareActive, 0);
    InterlockedExchange(&ipc->compareOwnerPid, 0);
    InterlockedExchange(&ipc->proxyPid, (LONG)GetCurrentProcessId()); // simulate live proxy

    JVal root;
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setCompare","active":true})JSON", nullptr), root));
    CHECK(Bool(root, "compareActive"));
    CHECK(InterlockedCompareExchange(&ipc->compareActive, 0, 0) == 1);
    CHECK(InterlockedCompareExchange(&ipc->compareOwnerPid, 0, 0) == (LONG)GetCurrentProcessId());
    CHECK(g_cfg.hdrEnabled);
    CHECK(ReadAll(ConfigPath()) == cfgBefore); // zero disk writes with live IPC

    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setCompare","active":false})JSON", nullptr), root));
    CHECK(!Bool(root, "compareActive"));
    CHECK(InterlockedCompareExchange(&ipc->compareActive, 0, 0) == 0);
    CHECK(ReadAll(ConfigPath()) == cfgBefore);

    // Legacy fallback: no live proxy -> temporary hdrEnabled toggle + precise restore
    InterlockedExchange(&ipc->proxyPid, 0);
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setCompare","active":true})JSON", nullptr), root));
    CHECK(!g_cfg.hdrEnabled);
    Config c;
    ParseConfigFields(ReadAll(ConfigPath()), c, true);
    CHECK(!c.hdrEnabled);
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"setCompare","active":false})JSON", nullptr), root));
    CHECK(g_cfg.hdrEnabled);
    ParseConfigFields(ReadAll(ConfigPath()), c, true);
    CHECK(c.hdrEnabled);
    CHECK(ReadAll(ConfigPath()) == cfgBefore);
}

// ============================================================ 7. saveWallpaperProfile
static void TestSaveWallpaperProfile() {
    ResetBridgeState();
    ClearAllTestData();
    g_wpId = "wp_profile_save";
    g_activeMonKey = "Monitor0";
    g_cfg.hdrEnabled = false;
    g_cfg.contrast = 0.81;
    g_cfg.vibrance = 19;
    g_wpHasProfile = false;
    g_brushMask[0] = 200; // brush has ink
    g_cfg.regionMaskFile.clear();

    JVal root;
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"saveWallpaperProfile"})JSON", nullptr), root));
    CHECK(g_wpHasProfile);
    CHECK(!g_cfg.regionMaskFile.empty());
    CHECK(FileExistsW(MaskDir() + L"\\" + Utf8ToWide(g_cfg.regionMaskFile)));
    auto profs = ReadProfilesMap();
    CHECK(profs.find("wp_profile_save") != profs.end());
    if (profs.find("wp_profile_save") != profs.end()) {
        Config pc;
        ParseConfigFields(profs["wp_profile_save"], pc, true);
        CHECK_NEAR(pc.contrast, 0.81, 1e-6);
        CHECK(pc.vibrance == 19);
    }
    Config gc;
    ParseConfigFields(ReadAll(ConfigPath()), gc, true);
    CHECK(!gc.hdrEnabled);
    CHECK(g_toastText == L"✓ 已保存当前预设为该壁纸的独立预设");
}

// ============================================================ 8. captureBackbuffer
static bool WriteTestBmp24(const std::wstring& path, int w, int h, uint8_t b, uint8_t g, uint8_t r) {
    const DWORD stride = ((DWORD)w * 3u + 3u) / 4u * 4u;
    const DWORD image = stride * (DWORD)h;
    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + image;
    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = w;
    bih.biHeight = h;
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biSizeImage = image;
    std::string bytes((size_t)bfh.bfSize, '\0');
    memcpy(&bytes[0], &bfh, sizeof(bfh));
    memcpy(&bytes[sizeof(bfh)], &bih, sizeof(bih));
    std::vector<uint8_t> row(stride, 0);
    for (int x = 0; x < w; ++x) {
        row[(size_t)x * 3 + 0] = b;
        row[(size_t)x * 3 + 1] = g;
        row[(size_t)x * 3 + 2] = r;
    }
    for (int y = 0; y < h; ++y) {
        memcpy(&bytes[(size_t)bfh.bfOffBits + (size_t)y * stride], row.data(), stride);
    }
    WriteAll(path, bytes);
    return FileExistsW(path);
}

static void TestCaptureBackbuffer() {
    ResetBridgeState();
    ClearAllTestData();
    g_wpId = "wp_cap";
    g_activeMonKey = "Monitor0";
    g_wpPreviewPath = DataDir() + L"\\preview.jpg";
    WriteAll(g_wpPreviewPath, "not an image"); // thumbnail fallback must not be used when live BMP exists
    RtxHdrIpcCtrl* ipc = HostGetLiveIpc();
    if (ipc) {
        ipc->captureWpId[0] = '\0';
        ipc->captureMonitorKey[0] = '\0';
    }
    const std::wstring livePath = LivePreviewBmpPath(DataDir(), "Monitor0");
    CHECK(WriteTestBmp24(livePath, 16, 16, 40, 120, 220));

    JVal root;
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"captureBackbuffer"})JSON", nullptr), root));
    CHECK(g_wpBgBmp != nullptr);
    CHECK(!g_wpBgIsDesktopCapture);
    CHECK(g_wpBgIsLivePreview);
    const JVal* wp = root.Get("wallpaper");
    CHECK(wp && Bool(*wp, "hasPreview"));
    CHECK(wp && Str(*wp, "previewSource") == "backbuffer");
    uint8_t rr = 0, gg = 0, bb = 0;
    CHECK(SampleBitmapAvgRgb(g_wpBgBmp, 0.5, 0.5, rr, gg, bb));
    CHECK_NEAR(rr, 220, 8); CHECK_NEAR(gg, 120, 8); CHECK_NEAR(bb, 40, 8);

    // captureDesktop is a compatibility alias forwarding to backbuffer capture.
    CHECK(WriteTestBmp24(livePath, 16, 16, 200, 30, 10));
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"captureDesktop"})JSON", nullptr), root));
    CHECK(!g_wpBgIsDesktopCapture && g_wpBgIsLivePreview);
    CHECK(SampleBitmapAvgRgb(g_wpBgBmp, 0.5, 0.5, rr, gg, bb));
    CHECK_NEAR(rr, 10, 8); CHECK_NEAR(gg, 30, 8); CHECK_NEAR(bb, 200, 8);

    // No live BMP -> thumbnail fallback, never a desktop BitBlt capture.
    DeleteFileW(livePath.c_str());
    DeleteFileW(LivePreviewBmpPath(DataDir(), "").c_str());
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"captureBackbuffer"})JSON", nullptr), root));
    CHECK(!g_wpBgIsDesktopCapture && !g_wpBgIsLivePreview);
    wp = root.Get("wallpaper");
    CHECK(wp && Str(*wp, "previewSource") == "thumbnail");

    // Live slider drag setConfig (live: true) persists atomically, bumps IPC
    // configSeq, and returns empty string (no PushState echo).
    RtxHdrIpcCtrl* liveIpc = HostGetLiveIpc();
    CHECK(liveIpc != nullptr);
    const LONG seqBefore = liveIpc ? InterlockedCompareExchange(&liveIpc->configSeq, 0, 0) : 0;
    const std::string liveReply = HandleBridgeMessage(
        R"JSON({"type":"setConfig","live":true,"config":{"contrast":0.82,"bloomStrength":38}})JSON",
        nullptr);
    CHECK(liveReply.empty());
    CHECK_NEAR(g_cfg.contrast, 0.82, 1e-6);
    CHECK(g_cfg.bloomStrength == 38);
    if (liveIpc) {
        CHECK(InterlockedCompareExchange(&liveIpc->configSeq, 0, 0) == seqBefore + 1);
    }
    // Commit setConfig (without live: true) still returns full state snapshot.
    CHECK(ParseState(HandleBridgeMessage(
        R"JSON({"type":"setConfig","config":{"contrast":0.84,"bloomStrength":40}})JSON",
        nullptr), root));
    CHECK_NEAR(g_cfg.contrast, 0.84, 1e-6);
    if (liveIpc) {
        CHECK(InterlockedCompareExchange(&liveIpc->configSeq, 0, 0) == seqBefore + 2);
    }

    // openLogsDir and clientError bridge messages create logs/panel.log and crash-ui-*.log
    const std::string logsReply = HandleBridgeMessage(R"JSON({"type":"openLogsDir"})JSON", nullptr);
    CHECK(logsReply.find("\"ok\"") != std::string::npos);
    const std::string errReply = HandleBridgeMessage(
        R"JSON({"type":"clientError","source":"ReactErrorBoundary","message":"boom test","stack":"at App.tsx:1"})JSON",
        nullptr);
    CHECK(errReply.find("\"ok\"") != std::string::npos);
    const std::string panelLog = ReadAll(HostLogsDir() + L"\\panel.log");
    CHECK(panelLog.find("boom test") != std::string::npos);
    WIN32_FIND_DATAW fd{};
    HANDLE fh = FindFirstFileW((HostLogsDir() + L"\\crash-ui-*.log").c_str(), &fd);
    CHECK(fh != INVALID_HANDLE_VALUE);
    if (fh != INVALID_HANDLE_VALUE) FindClose(fh);
}

// ============================================================ 9-11. wallpaper profile/global isolation
static bool ProfileConfigFor(const std::string& id, Config& out) {
    const auto profs = ReadProfilesMap();
    const auto it = profs.find(id);
    if (it == profs.end()) return false;
    out = Config();
    ParseConfigFields(it->second, out, false);
    return true;
}

static void SeedCleanGlobal() {
    g_wpId.clear();
    g_wpTitle.clear();
    g_wpHasProfile = false;
    g_activeMonKey.clear();
    g_multiMon = false;
    g_activeTab = 0;
    g_cfg = Config();
    g_cfg.regions.clear();
    g_cfg.regionEnabled = false;
    g_cfg.regionBaseHdr = false;
    g_cfg.regionShowBorder = false;
    g_cfg.regionBrushEnabled = false;
    g_cfg.regionMaskFile.clear();
    g_cfg.regionMaskRev = 0;
    g_cfg.contrast = 0.58;
    SaveCurrentSettings();
}

// Scenario A: a region/mask edit through setConfig on a profile-less wallpaper
// promotes it to wallpaper-profiles.json[wpA] and never touches config.json.
static void TestWallpaperIsolationSetConfig() {
    ResetBridgeState();
    ClearAllTestData();
    SeedCleanGlobal();
    const std::string cleanGlobal = ReadAll(ConfigPath());
    CHECK(!cleanGlobal.empty());
    CHECK(ReadProfilesMap().empty());

    JVal root;
    g_wpId = "wpA";
    g_wpTitle = L"Wallpaper A";
    g_wpHasProfile = false;
    LoadConfigForCurrentWallpaper();
    CHECK(!g_wpHasProfile);
    CHECK(g_cfg.regions.empty());

    // Grade-only setConfig: the React UI posts the complete Config snapshot
    // (including unchanged default region keys), so this must remain a global
    // edit and must NOT silently promote the wallpaper to an independent profile.
    CHECK(ParseState(HandleBridgeMessage(
        R"JSON({"type":"setConfig","payload":{"config":{"contrast":0.61,"regionEnabled":false,"regionShowBorder":false,"regionBrushEnabled":false,"regionMaskFile":"","regionMaskRev":0,"regions":[]}}})JSON",
        nullptr), root));
    CHECK(!g_wpHasProfile);
    CHECK(ReadProfilesMap().empty());
    CHECK_NEAR(g_cfg.contrast, 0.61, 1e-6);
    const std::string globalAfterGrade = ReadAll(ConfigPath());
    CHECK(globalAfterGrade != cleanGlobal);
    Config gradeGlobal;
    ParseConfigFields(globalAfterGrade, gradeGlobal, true);
    CHECK_NEAR(gradeGlobal.contrast, 0.61, 1e-6);
    CHECK(gradeGlobal.regions.empty() && !gradeGlobal.regionEnabled);

    // Region/mask edit WITHOUT saveToWallpaper -> auto-promote to wpA's profile.
    CHECK(ParseState(HandleBridgeMessage(
        R"JSON({"type":"setConfig","payload":{"config":{
            "regionEnabled":true,"regionShowBorder":true,"regionBrushEnabled":true,
            "regionBrushStrength":77,"regionBrushLumaMin":12,"regionBrushExcludeStrength":66,
            "regionMaskFile":"wp_wpA.rhm","regionMaskRev":5,"regionFeather":4,
            "regions":[{"mode":0,"shape":0,"x":0.1,"y":0.2,"w":0.3,"h":0.4,"feather":4,"strength":90}]}}})JSON",
        nullptr), root));
    CHECK(g_wpHasProfile);
    const JVal* wp = root.Get("wallpaper");
    CHECK(wp && Bool(*wp, "hasProfile"));
    Config profA;
    CHECK(ProfileConfigFor("wpA", profA));
    CHECK(profA.regionEnabled && profA.regionBrushEnabled && profA.regionShowBorder);
    CHECK(profA.regionBrushStrength == 77 && profA.regionBrushLumaMin == 12 &&
          profA.regionBrushExcludeStrength == 66);
    CHECK(profA.regionMaskFile == "wp_wpA.rhm" && profA.regionMaskRev == 5);
    CHECK(profA.regions.size() == 1);
    if (profA.regions.size() == 1) CHECK_NEAR(profA.regions[0].x, 0.1, 1e-9);

    // config.json is byte-for-byte untouched by the region edit.
    CHECK(ReadAll(ConfigPath()) == globalAfterGrade);
    CHECK(ReadAll(ConfigPath()).find("wp_wpA.rhm") == std::string::npos);
    Config globalAfterRegion;
    ParseConfigFields(ReadAll(ConfigPath()), globalAfterRegion, true);
    CHECK(globalAfterRegion.regions.empty());
    CHECK(!globalAfterRegion.regionEnabled && !globalAfterRegion.regionBrushEnabled);
    CHECK(globalAfterRegion.regionMaskFile.empty() && globalAfterRegion.regionMaskRev == 0);

    // Even an explicit saveToWallpaper=false must not push a region edit into
    // the global config while a real wallpaper is active.
    CHECK(ParseState(HandleBridgeMessage(
        R"JSON({"type":"setConfig","saveToWallpaper":false,"payload":{"config":{"regionShowBorder":false}}})JSON",
        nullptr), root));
    CHECK(g_wpHasProfile);
    CHECK(ReadAll(ConfigPath()) == globalAfterGrade);
    CHECK(ProfileConfigFor("wpA", profA));
    CHECK(!profA.regionShowBorder);

    // copyToOtherMonitors must not copy the wallpaper profile into the global
    // per-monitor blocks of config.json.
    MonitorEntry mon0, mon1;
    mon0.key = "Monitor0";
    mon0.wpId = "wpA";
    mon1.key = "Monitor1";
    mon1.wpId = "wpB";
    g_monitors.push_back(mon0);
    g_monitors.push_back(mon1);
    g_activeMonKey = "Monitor0";
    g_multiMon = true;
    const std::string beforeCopy = ReadAll(ConfigPath());
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"copyToOtherMonitors"})JSON", nullptr), root));
    CHECK(ReadAll(ConfigPath()) == beforeCopy);
    CHECK(ReadAll(ConfigPath()).find("wp_wpA.rhm") == std::string::npos);
}

// updateMask / clearMask / magicWand must also promote a profile-less
// wallpaper before any mask/brush state is committed.
static void TestWallpaperIsolationMaskBranches() {
    ResetBridgeState();
    ClearAllTestData();
    SeedCleanGlobal();
    const std::string savedGlobal = ReadAll(ConfigPath());
    g_activeTab = 0;
    JVal root;

    // updateMask
    g_wpId = "wpMask";
    g_wpHasProfile = false;
    LoadConfigForCurrentWallpaper();
    CHECK(!g_wpHasProfile);
    CHECK(g_cfg.regions.empty());
    std::vector<uint8_t> mask(kMaskRawBytes, 0);
    mask[0] = 111;
    mask[1] = 222;
    mask[2] = 33;
    const std::string b64 = Base64Encode(mask.data(), mask.size());
    CHECK(ParseState(HandleBridgeMessage("{\"type\":\"updateMask\",\"dataBase64\":\"" + b64 +
                                         "\",\"enableBrush\":true}", nullptr), root));
    CHECK(g_wpHasProfile);
    CHECK(g_cfg.regionMaskFile == "wp_wpMask.rhm");
    CHECK(g_cfg.regionBrushEnabled && g_cfg.regionEnabled);
    CHECK(FileExistsW(MaskDir() + L"\\wp_wpMask.rhm"));
    Config prof;
    CHECK(ProfileConfigFor("wpMask", prof));
    CHECK(prof.regionMaskFile == "wp_wpMask.rhm" && prof.regionEnabled && prof.regionBrushEnabled);
    CHECK(ReadAll(ConfigPath()) == savedGlobal); // global config.json untouched
    CHECK(ReadAll(ConfigPath()).find("wp_wpMask.rhm") == std::string::npos);
    std::vector<uint8_t> disk;
    CHECK(ReadMaskFile(MaskDir() + L"\\wp_wpMask.rhm", disk) && disk == mask);

    // clearMask
    g_wpId = "wpClear";
    g_wpHasProfile = false;
    LoadConfigForCurrentWallpaper();
    CHECK(!g_wpHasProfile);
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"clearMask","channels":3})JSON", nullptr), root));
    CHECK(g_wpHasProfile);
    CHECK(g_cfg.regionMaskFile == "wp_wpClear.rhm");
    CHECK(FileExistsW(MaskDir() + L"\\wp_wpClear.rhm"));
    CHECK(ProfileConfigFor("wpClear", prof));
    CHECK(ReadAll(ConfigPath()) == savedGlobal);

    // magicWand (needs a captured preview bitmap; reuse the seeded live BMP stub)
    g_wpId = "wpWand";
    g_wpHasProfile = false;
    LoadConfigForCurrentWallpaper();
    CHECK(!g_wpHasProfile);
    g_activeMonKey = "Monitor0";
    g_wpPreviewPath = DataDir() + L"\\preview_wand.jpg";
    RtxHdrIpcCtrl* ipc = HostGetLiveIpc();
    if (ipc) {
        ipc->captureWpId[0] = '\0';
        ipc->captureMonitorKey[0] = '\0';
    }
    CHECK(WriteTestBmp24(LivePreviewBmpPath(DataDir(), "Monitor0"), 16, 16, 120, 120, 240));
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"captureBackbuffer"})JSON", nullptr), root));
    CHECK(g_wpBgBmp != nullptr);
    CHECK(ParseState(HandleBridgeMessage(
        R"JSON({"type":"magicWand","nx":0.5,"ny":0.5,"target":0,"tolerance":30,"feather":1,"contiguous":true})JSON",
        nullptr), root));
    CHECK(g_wpHasProfile);
    CHECK(g_cfg.regionMaskFile == "wp_wpWand.rhm");
    CHECK(FileExistsW(MaskDir() + L"\\wp_wpWand.rhm"));
    CHECK(ProfileConfigFor("wpWand", prof));
    CHECK(ReadAll(ConfigPath()) == savedGlobal);
    CHECK(ReadAll(ConfigPath()).find("wp_wp") == std::string::npos);

    g_activeMonKey.clear();
    g_wpPreviewPath.clear();
    ReleaseWallpaperBackdrop();
    g_wpBgIsLivePreview = false;
}

// Scenario B/C: switching from wpA (independent profile) to profile-less wpB
// gives wpB the clean global config; switching back restores wpA completely.
static void TestWallpaperIsolationProfileSwitch() {
    ResetBridgeState();
    ClearAllTestData();
    SeedCleanGlobal();
    const std::string cleanGlobal = ReadAll(ConfigPath());
    JVal root;
    g_activeTab = 0;

    g_wpId = "wpA";
    g_wpTitle = L"Wallpaper A";
    g_wpHasProfile = false;
    LoadConfigForCurrentWallpaper();
    std::vector<uint8_t> maskA(kMaskRawBytes, 0);
    maskA[10] = 77;
    maskA[11] = 180;
    const std::string b64A = Base64Encode(maskA.data(), maskA.size());
    CHECK(ParseState(HandleBridgeMessage("{\"type\":\"updateMask\",\"dataBase64\":\"" + b64A +
                                         "\",\"enableBrush\":true}", nullptr), root));
    CHECK(g_wpHasProfile);
    CHECK(ParseState(HandleBridgeMessage(
        R"JSON({"type":"setConfig","saveToWallpaper":true,"payload":{"config":{
            "contrast":0.73,"saturation":0.66,"vibrance":21,
            "regionEnabled":true,"regionShowBorder":true,"regionBrushEnabled":true,
            "regionBrushStrength":125,"regionBrushExcludeStrength":55,"regionBrushLumaMin":9,
            "regions":[{"mode":1,"shape":1,"x":0.2,"y":0.25,"w":0.4,"h":0.3,"feather":5,"strength":70,
                        "hueEnabled":true,"hueCenter":210,"hueRange":30,"temp":-5,"contrast":10,
                        "saturation":-8,"visible":true,"inverted":false}]}}})JSON",
        nullptr), root));
    CHECK(g_wpHasProfile);

    // "Save wallpaper preset": only wallpaper-profiles.json is (re)written.
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"saveWallpaperProfile"})JSON", nullptr), root));
    const JVal* wp = root.Get("wallpaper");
    CHECK(wp && Bool(*wp, "hasProfile") && Str(*wp, "id") == "wpA");
    CHECK(ReadAll(ConfigPath()) == cleanGlobal);
    Config profA;
    CHECK(ProfileConfigFor("wpA", profA));
    CHECK_NEAR(profA.contrast, 0.73, 1e-6);
    CHECK_NEAR(profA.saturation, 0.66, 1e-6);
    CHECK(profA.vibrance == 21);
    CHECK(profA.regionEnabled && profA.regionShowBorder && profA.regionBrushEnabled);
    CHECK(profA.regionBrushStrength == 125 && profA.regionBrushExcludeStrength == 55 &&
          profA.regionBrushLumaMin == 9);
    CHECK(profA.regionMaskFile == "wp_wpA.rhm");
    CHECK(profA.regions.size() == 1);
    if (profA.regions.size() == 1) {
        CHECK(profA.regions[0].mode == 1 && profA.regions[0].shape == 1);
        CHECK_NEAR(profA.regions[0].x, 0.2, 1e-9);
        CHECK(profA.regions[0].hueEnabled && profA.regions[0].hueCenter == 210);
        CHECK(profA.regions[0].temp == -5 && profA.regions[0].contrast == 10 &&
              profA.regions[0].saturation == -8);
    }

    // Scenario B: wpB has no profile -> clean global config, no wpA leak.
    g_wpId = "wpB";
    g_wpTitle = L"Wallpaper B";
    g_wpHasProfile = false;
    LoadConfigForCurrentWallpaper();
    CHECK(!g_wpHasProfile);
    CHECK(g_cfg.regions.empty());
    CHECK(!g_cfg.regionEnabled && !g_cfg.regionBaseHdr && !g_cfg.regionShowBorder);
    CHECK(!g_cfg.regionBrushEnabled);
    CHECK(g_cfg.regionMaskFile.empty());
    CHECK(g_cfg.regionMaskRev == 0);
    CHECK_NEAR(g_cfg.contrast, 0.58, 1e-6);
    CHECK_NEAR(g_cfg.saturation, 0.50, 1e-6);
    CHECK(g_cfg.vibrance == 0);
    auto profs = ReadProfilesMap();
    CHECK(profs.find("wpA") != profs.end());
    CHECK(profs.find("wpB") == profs.end());
    EnsureBrushLoaded(true);
    CHECK(!MaskHasInk(g_brushMask));

    // State JSON for wpB: hasProfile=false, clean regions/mask/brush, no ink.
    CHECK(ParseState(HandleBridgeMessage(R"JSON({"type":"ready"})JSON", nullptr), root));
    wp = root.Get("wallpaper");
    CHECK(wp && Str(*wp, "id") == "wpB" && !Bool(*wp, "hasProfile"));
    const JVal* cfgJson = root.Get("config");
    CHECK(cfgJson && !Bool(*cfgJson, "regionEnabled") && !Bool(*cfgJson, "regionBrushEnabled"));
    CHECK(cfgJson && cfgJson->Get("regionMaskFile") && Str(*cfgJson, "regionMaskFile").empty());
    const JVal* regs = cfgJson ? cfgJson->Get("regions") : nullptr;
    CHECK(regs && regs->kind == JVal::K_ARR && regs->arr.empty());
    CHECK(!Bool(root, "maskHasInk"));
    CHECK(ReadAll(ConfigPath()) == cleanGlobal);

    // Scenario C: switch back to wpA -> whole profile restored.
    g_wpId = "wpA";
    g_wpTitle = L"Wallpaper A";
    LoadConfigForCurrentWallpaper();
    CHECK(g_wpHasProfile);
    CHECK_NEAR(g_cfg.contrast, 0.73, 1e-6);
    CHECK_NEAR(g_cfg.saturation, 0.66, 1e-6);
    CHECK(g_cfg.vibrance == 21);
    CHECK(g_cfg.regionEnabled && g_cfg.regionShowBorder && g_cfg.regionBrushEnabled);
    CHECK(g_cfg.regionMaskFile == "wp_wpA.rhm");
    CHECK(g_cfg.regions.size() == 1);
    EnsureBrushLoaded(true);
    CHECK(g_brushMask[10] == 77 && g_brushMask[11] == 180);
    CHECK(MaskHasInk(g_brushMask));

    // ... and wpB is still clean afterwards.
    g_wpId = "wpB";
    g_wpHasProfile = false;
    LoadConfigForCurrentWallpaper();
    CHECK(!g_wpHasProfile && g_cfg.regions.empty() && g_cfg.regionMaskFile.empty());
    CHECK(!g_cfg.regionBrushEnabled && !g_cfg.regionEnabled);
    EnsureBrushLoaded(true);
    CHECK(!MaskHasInk(g_brushMask));
    CHECK(ReadAll(ConfigPath()) == cleanGlobal);
}

int main() {
    std::printf("RTX HDR WebView2 bridge tests (headless, isolated data dir)\n");
    if (!SetupIsolatedDataDir()) {
        std::printf("FATAL: could not create isolated LOCALAPPDATA directory\n");
        return 1;
    }
    GdiplusStartupInput gsi;
    ULONG_PTR gdipToken = 0;
    const Status gdipStatus = GdiplusStartup(&gdipToken, &gsi, nullptr);
    CHECK(gdipStatus == Ok);
    HostInitShims();
    if (gdipStatus == Ok) {
        std::printf("[1/11] BuildStateJson completeness\n");
        TestBuildStateJson();
        std::printf("[2/11] ApplyConfigPatchJson partial/full/empty-regions/curve\n");
        TestApplyConfigPatchJson();
        std::printf("[3/11] Base64 mask codec strict length\n");
        TestBase64Mask();
        std::printf("[4/11] bridge dispatch + uiPrefs/windowMode persistence\n");
        TestBridgeMessages();
        std::printf("[5/11] setConfig hdrEnabled sync with independent profile\n");
        TestSetConfigHdrSync();
        std::printf("[6/11] setCompare IPC fast path and legacy fallback\n");
        TestSetCompare();
        std::printf("[7/11] saveWallpaperProfile independent preset\n");
        TestSaveWallpaperProfile();
        std::printf("[8/11] captureBackbuffer clean preview (no desktop BitBlt)\n");
        TestCaptureBackbuffer();
        std::printf("[9/11] wallpaper isolation: region setConfig promotes, grade stays global\n");
        TestWallpaperIsolationSetConfig();
        std::printf("[10/11] wallpaper isolation: updateMask/clearMask/magicWand promote\n");
        TestWallpaperIsolationMaskBranches();
        std::printf("[11/11] wallpaper isolation: save/restore profile, clean switch to wpB\n");
        TestWallpaperIsolationProfileSwitch();
    }
    if (gdipStatus == Ok) GdiplusShutdown(gdipToken);
    RestoreEnv();
    std::printf("\n%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
