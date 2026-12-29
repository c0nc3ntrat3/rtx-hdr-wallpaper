// tests/test_panel.cpp
// Permanent regression tests for the modularized RTX HDR control panel (phase 2A).
//
// The panel modules are compiled into separate object files with
// /DRTX_PANEL_TEST and linked against this white-box test. That flag removes
// wWinMain while keeping every shared state definition and module boundary
// identical to the production executable.
//
// IMPORTANT: before calling any panel function, main() points LOCALAPPDATA at
// a unique directory under %TEMP%. The test never reads or writes the real
// %LOCALAPPDATA%\RtxHdrWallpaper user data directory.
//
// Coverage:
//   1. Wallpaper-profile/global isolation, auto-promotion, mask isolation and
//      undo-stack reset when loading another wallpaper.
//   2. Multi-monitor partial override preservation (other raw monitor blocks
//      must survive a save byte-for-byte).
//   3. Eyedropper RGB->hue maths, average sampling, magic-wand connectivity,
//      global selection, tolerance, feather and R/G channel writes.
//   4. Panel EvalCurve vs rtxhdr::BakeCurveLut on all 256 LUT samples.
//   5. 200 offscreen RenderPanelToDC calls across all three tabs, including
//      the professional-grade sub-tab, local colour inspector, magic wand and
//      all three brush tools; GDI and USER handle counts must not increase.

#ifndef RTX_PANEL_TEST
#error "tests/test_panel.cpp must be compiled with /DRTX_PANEL_TEST"
#endif

#include "../src/panel/panel_internal.h"

#include <limits>

// ============================================================ test harness
static int g_checks = 0;
static int g_failures = 0;

static void ReportFailure(const char* file, int line, const char* expr) {
    ++g_failures;
    std::printf("  FAIL %s:%d: %s\n", file, line, expr);
}

#define CHECK(cond) do { \
    ++g_checks; \
    if (!(cond)) ReportFailure(__FILE__, __LINE__, #cond); \
} while (0)

#define CHECK_NEAR(actual, expected, eps) do { \
    ++g_checks; \
    const double a_ = (double)(actual); \
    const double e_ = (double)(expected); \
    const double t_ = (double)(eps); \
    if (!(std::fabs(a_ - e_) <= t_)) { \
        ++g_failures; \
        std::printf("  FAIL %s:%d: %s = %.9g, expected %.9g (tol %.3g)\n", \
                    __FILE__, __LINE__, #actual, a_, e_, t_); \
    } \
} while (0)

// ============================================================ isolated data dir
static std::wstring g_tempRoot;
static std::wstring g_prevLocalAppData;
static bool g_hadPrevLocalAppData = false;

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

static void RestoreLocalAppDataEnv() {
    SetEnvironmentVariableW(L"LOCALAPPDATA",
                            g_hadPrevLocalAppData ? g_prevLocalAppData.c_str() : nullptr);
    g_prevLocalAppData.clear();
    g_hadPrevLocalAppData = false;
}

static std::wstring TestExeDir() {
    wchar_t exe[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"";
    std::wstring path(exe, (size_t)n);
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"" : path.substr(0, slash);
}

static bool SetupIsolatedDataDir() {
    wchar_t tmp[MAX_PATH] = {};
    const DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (n == 0 || n >= MAX_PATH) {
        std::printf("  SETUP: GetTempPathW failed (%lu)\n", (unsigned long)GetLastError());
        return false;
    }
    std::wstring base(tmp, (size_t)n);
    wchar_t longTmp[MAX_PATH] = {};
    const DWORD m = GetLongPathNameW(base.c_str(), longTmp, MAX_PATH);
    if (m > 0 && m < MAX_PATH) base.assign(longTmp, (size_t)m);

    const DWORD pid = GetCurrentProcessId();
    const ULONGLONG tick = GetTickCount64();
    std::wstring dir;
    bool created = false;
    DWORD lastError = 0;
    // Prefer %TEMP%; some locked-down/CFA test hosts deny a freshly built test
    // executable write access there. The fallback is still an independent
    // temporary directory (next to the test executable), never the user's real
    // %LOCALAPPDATA%\RtxHdrWallpaper directory.
    const std::pair<std::wstring, std::wstring> candidates[2] = {
        { base, L"rtxhdr_panel_tests_" },
        { TestExeDir(), L"test_panel_tmp_data_" }
    };
    for (const auto& candidate : candidates) {
        if (candidate.first.empty()) continue;
        std::wstring b = candidate.first;
        if (b.back() != L'\\') b.push_back(L'\\');
        for (int attempt = 0; attempt < 100 && !created; ++attempt) {
            dir = b + candidate.second + std::to_wstring(pid) + L"_" + std::to_wstring(tick);
            if (attempt > 0) dir += L"_" + std::to_wstring(attempt);
            if (CreateDirectoryW(dir.c_str(), nullptr)) {
                created = true;
                break;
            }
            lastError = GetLastError();
            if (lastError != ERROR_ALREADY_EXISTS) break;
        }
        if (created) break;
    }
    if (!created) {
        std::printf("  SETUP: CreateDirectoryW failed in TEMP and next to the test exe (%lu)\n",
                    (unsigned long)lastError);
        return false;
    }

    wchar_t prev[32767] = {};
    const DWORD pn = GetEnvironmentVariableW(L"LOCALAPPDATA", prev, 32767);
    if (pn > 0) {
        g_prevLocalAppData.assign(prev, (size_t)pn);
        g_hadPrevLocalAppData = true;
    }
    if (!SetEnvironmentVariableW(L"LOCALAPPDATA", dir.c_str())) {
        std::printf("  SETUP: SetEnvironmentVariableW failed (%lu)\n", (unsigned long)GetLastError());
        RemoveDirTree(dir);
        return false;
    }

    g_tempRoot = dir;
    const std::wstring expectedDataDir = dir + L"\\RtxHdrWallpaper";
    if (DataDir() != expectedDataDir) {
        std::printf("  SETUP: DataDir mismatch: got %ls, expected %ls\n",
                    DataDir().c_str(), expectedDataDir.c_str());
        RestoreLocalAppDataEnv();
        RemoveDirTree(dir);
        g_tempRoot.clear();
        return false;
    }
    return true;
}

static void ClearAllTestData() {
    const std::wstring dir = DataDir();
    RemoveDirTree(dir);
    CreateDirectoryW(dir.c_str(), nullptr);
}

static bool WriteTestFile(const std::wstring& path, const std::string& text) {
    WriteAll(path, text);
    return ReadAll(path) == text;
}

static bool SameBlock(const std::map<std::string, std::string>& a,
                      const std::map<std::string, std::string>& b,
                      const std::string& key) {
    const auto ia = a.find(key);
    const auto ib = b.find(key);
    return ia != a.end() && ib != b.end() && ia->second == ib->second;
}

static bool ProfileBlockFor(const std::string& id, std::string& out) {
    const auto profiles = ReadProfilesMap();
    const auto it = profiles.find(id);
    if (it == profiles.end()) return false;
    out = it->second;
    return true;
}

// ============================================================ shared fixtures
static void ResetPanelState() {
    g_cfg = Config();
    g_uiPrefs = PanelUiPrefs();
    g_activeMonKey.clear();
    g_multiMon = false;
    g_postSubTab = 0;
    g_inspSubTab = 0;
    g_curveDragPoint = -1;
    g_sdrWhite = 200.0;
    g_maxLum = 1000.0;
    g_wpId.clear();
    g_wpTitle.clear();
    g_wpPreviewPath.clear();
    g_wpHdrOn = true;
    g_wpHasProfile = false;
    g_installOk = false;
    g_weDir.clear();
    g_activeTab = 0;
    g_toastText.clear();
    g_toastExpire = 0;
    g_dpi = 96;
    g_animActive = false;
    g_animStartW = 500.0f;
    g_animTargetW = 500.0f;
    g_animCurW = 500.0f;
    g_animStartH = 748.0f;
    g_animTargetH = 748.0f;
    g_animCurH = 748.0f;
    g_clientLogW = 0.0f;
    g_clientLogH = 0.0f;
    g_animStartTick = 0;
    g_animAnchorCenterX = 0;
    g_animTop = 0;
    g_animWork = RECT{};
    g_regionView = RVIEW_MASK_LIST;
    g_maskTarget = MTARGET_LAYER;
    g_createMenuMode = CMENU_NONE;
    g_inspScrollY = 0.0f;
    g_inspMaxScrollY = 0.0f;
    g_secEffectOpen = true;
    g_secShapeOpen = true;
    g_secRangeOpen = false;
    g_secColorOpen = false;
    g_layerLastClickTick = 0;
    g_layerLastClickId = -1;

    g_activeRegion = 0;
    g_regionTool = TOOL_SELECT;
    g_inspTab = 0;
    g_brushMode = 0;
    g_brushRadius = 24;
    g_brushFeather = 55;
    g_showCanvasBg = true;
    ReleaseWallpaperBackdrop();
    g_wpBgIsDesktopCapture = false;
    g_canvasMouseLx = 0.0f;
    g_canvasMouseLy = 0.0f;
    g_canvasMouseIn = false;
    g_eyedropperActive = false;
    g_wandTarget = 0;
    g_wandTolerance = 22;
    g_wandContiguous = true;
    g_wandFeather = 2;
    g_canvasMaskUndo.clear();
    g_brushMask.assign(kMaskPixels, 0);
    g_brushLoadedFile.clear();

    g_monitors.clear();
    g_L = Layout();
    g_R = LayoutV2();
    g_hover = CTL_NONE;
    g_drag = CTL_NONE;
    g_trackingMouse = false;
    g_lastDragSave = 0;
    g_monShift = 0.0f;
    for (int i = 0; i < 8; ++i) g_monPills[i] = RectL{ 0.0f, 0.0f, 0.0f, 0.0f };
    g_monPillCount = 0;
    g_monCopyRect = RectL{ 0.0f, 0.0f, 0.0f, 0.0f };

    g_canvasMode = CD_NONE;
    g_canvasHandle = -1;
    g_canvasHoverCode = -1;
    g_canvasStartNx = 0.0f;
    g_canvasStartNy = 0.0f;
    g_canvasStartLx = 0.0f;
    g_canvasStartLy = 0.0f;
    g_canvasOrig = HdrRegion();
    g_canvasLastSave = 0;
    g_canvasMoved = false;
    g_canvasLastClickTick = 0;
    g_canvasLastClickLx = 0.0f;
    g_canvasLastClickLy = 0.0f;
    g_canvasBrushMode = 0;
    g_canvasBrushLastX = 0.0f;
    g_canvasBrushLastY = 0.0f;
}

static std::string MakeBaseGlobalJson() {
    return R"JSON({
  "hdrEnabled": true,
  "vsrEnabled": false,
  "contrast": 0.510,
  "saturation": 0.520,
  "middleGrayAuto": false,
  "middleGrayNits": 42,
  "peakAuto": false,
  "peakNits": 900,
  "postEnabled": false,
  "highlightRolloff": 3,
  "shadowLift": -2,
  "vibrance": 4,
  "skinProtect": true,
  "lutPath": "",
  "lutStrength": 100,
  "whiteBalanceTemp": 0,
  "whiteBalanceTint": 0,
  "curveEnabled": false,
  "curvePoints": [0.000000, 0.250000, 0.500000, 0.750000, 1.000000],
  "bloomStrength": 0,
  "bloomThreshold": 150,
  "bloomRadius": 50,
  "regionEnabled": true,
  "regionBaseHdr": false,
  "regionShowBorder": false,
  "regionBrushEnabled": false,
  "regionBrushStrength": 90,
  "regionBrushLumaMin": 0,
  "regionBrushExcludeStrength": 100,
  "regionMaskFile": "global.rhm",
  "regionMaskRev": 2,
  "regionFeather": 3,
  "regions": [
    {"mode": 0, "shape": 0, "x": 0.111111, "y": 0.122222, "w": 0.333333, "h": 0.444444, "angle": 0.00, "radius": 0.00, "feather": 3.00, "strength": 81.00, "lumaMin": 9.00, "hueEnabled": false, "hueCenter": 180.00, "hueRange": 35.00, "temp": 1, "contrast": 2, "saturation": 3, "pts": []}
  ],
  "monitors": {
    "Monitor1": {"contrast": 0.530, "postEnabled": false, "regionEnabled": true, "regionMaskFile": "monitor1.rhm", "regionMaskRev": 4, "bloomStrength": 5},
    "Monitor2": {"contrast": 0.678, "vibrance": 12},
    "Monitor3": {"regionEnabled": true, "regionMaskFile": "monitor3.rhm", "regionMaskRev": 9, "regions": [{"mode": 1, "shape": 0, "x": 0.200000, "y": 0.200000, "w": 0.300000, "h": 0.300000, "strength": 70.00, "feather": 4.00}]}
  }
}
)JSON";
}

static Config MakeProfileConfig() {
    Config c;
    c.hdrEnabled = false;
    c.contrast = 0.63;
    c.saturation = 0.57;
    c.postEnabled = true;
    c.highlightRolloff = 42;
    c.shadowLift = 17;
    c.vibrance = 23;
    c.skinProtect = false;
    c.lutPath = "C:\\wallpapers\\profile-only.cube";
    c.lutStrength = 37;
    c.whiteBalanceTemp = 19;
    c.whiteBalanceTint = -11;
    c.curveEnabled = true;
    const double cp[5] = { 0.03, 0.18, 0.47, 0.79, 0.96 };
    for (int i = 0; i < 5; ++i) c.curvePoints[i] = cp[i];
    c.bloomStrength = 31;
    c.bloomThreshold = 187;
    c.bloomRadius = 77;

    c.regionEnabled = true;
    c.regionBaseHdr = true;
    c.regionShowBorder = true;
    c.regionBrushEnabled = true;
    c.regionBrushStrength = 121;
    c.regionBrushLumaMin = 38;
    c.regionBrushExcludeStrength = 67;
    c.regionMaskFile = "wp_wpA.rhm";
    c.regionMaskRev = 37;
    c.regionFeather = 5;

    HdrRegion r;
    r.mode = 0;
    r.shape = 2;
    r.x = 0.612345;
    r.y = 0.212345;
    r.w = 0.312345;
    r.h = 0.712345;
    r.angle = 12.0;
    r.radius = 33.0;
    r.feather = 7.0;
    r.strength = 123.0;
    r.lumaMin = 44.0;
    r.hueEnabled = true;
    r.hueCenter = 123.0;
    r.hueRange = 55.0;
    r.temp = 14;
    r.contrast = -9;
    r.saturation = 21;
    r.visible = false;
    r.inverted = true;
    c.regions.clear();
    c.regions.push_back(r);
    NormalizeRegions(c.regions);
    NormalizeCurvePoints(c.curvePoints);
    return c;
}

static void CheckCleanGlobalTop(const Config& c, bool expectedHdrEnabled) {
    CHECK(c.hdrEnabled == expectedHdrEnabled);
    CHECK_NEAR(c.contrast, 0.510, 1e-9);
    CHECK_NEAR(c.saturation, 0.520, 1e-9);
    CHECK(!c.middleGrayAuto);
    CHECK(c.middleGrayNits == 42);
    CHECK(!c.peakAuto);
    CHECK(c.peakNits == 900);
    CHECK(!c.postEnabled);
    CHECK(c.highlightRolloff == 3);
    CHECK(c.shadowLift == -2);
    CHECK(c.vibrance == 4);
    CHECK(c.skinProtect);
    CHECK(c.lutPath.empty());
    CHECK(c.lutStrength == 100);
    CHECK(c.whiteBalanceTemp == 0);
    CHECK(c.whiteBalanceTint == 0);
    CHECK(!c.curveEnabled);
    CHECK(c.bloomStrength == 0);
    CHECK(c.bloomThreshold == 150);
    CHECK(c.bloomRadius == 50);
    CHECK(c.regionEnabled);
    CHECK(!c.regionBaseHdr);
    CHECK(!c.regionShowBorder);
    CHECK(!c.regionBrushEnabled);
    CHECK(c.regionBrushStrength == 90);
    CHECK(c.regionBrushLumaMin == 0);
    CHECK(c.regionBrushExcludeStrength == 100);
    CHECK(c.regionMaskFile == "global.rhm");
    CHECK(c.regionMaskRev == 2);
    CHECK(c.regionFeather == 3);
    CHECK(c.regions.size() == 1);
    if (c.regions.size() == 1) {
        const HdrRegion& r = c.regions[0];
        CHECK(r.mode == 0);
        CHECK(r.shape == 0);
        CHECK_NEAR(r.x, 0.111111, 1e-6);
        CHECK_NEAR(r.y, 0.122222, 1e-6);
        CHECK_NEAR(r.w, 0.333333, 1e-6);
        CHECK_NEAR(r.h, 0.444444, 1e-6);
        CHECK_NEAR(r.strength, 81.0, 1e-6);
        CHECK_NEAR(r.lumaMin, 9.0, 1e-6);
        CHECK(!r.hueEnabled);
        CHECK_NEAR(r.hueCenter, 180.0, 1e-6);
        CHECK_NEAR(r.hueRange, 35.0, 1e-6);
        CHECK(r.temp == 1);
        CHECK(r.contrast == 2);
        CHECK(r.saturation == 3);
        CHECK(r.visible);          // legacy JSON without flags => defaults
        CHECK(!r.inverted);
    }
}

static void CheckProfilePayload(const Config& c, const std::string& expectedMask) {
    CHECK(c.postEnabled);
    CHECK(c.highlightRolloff == 42);
    CHECK(c.shadowLift == 17);
    CHECK(c.vibrance == 23);
    CHECK(!c.skinProtect);
    CHECK(c.lutPath == "C:\\wallpapers\\profile-only.cube");
    CHECK(c.lutStrength == 37);
    CHECK(c.whiteBalanceTemp == 19);
    CHECK(c.whiteBalanceTint == -11);
    CHECK(c.curveEnabled);
    CHECK_NEAR(c.curvePoints[0], 0.03, 1e-5);
    CHECK_NEAR(c.curvePoints[1], 0.18, 1e-5);
    CHECK_NEAR(c.curvePoints[2], 0.47, 1e-5);
    CHECK_NEAR(c.curvePoints[3], 0.79, 1e-5);
    CHECK_NEAR(c.curvePoints[4], 0.96, 1e-5);
    CHECK(c.bloomStrength == 31);
    CHECK(c.bloomThreshold == 187);
    CHECK(c.bloomRadius == 77);
    CHECK(c.regionEnabled);
    CHECK(c.regionBaseHdr);
    CHECK(c.regionShowBorder);
    CHECK(c.regionBrushEnabled);
    CHECK(c.regionBrushStrength == 121);
    CHECK(c.regionBrushLumaMin == 38);
    CHECK(c.regionBrushExcludeStrength == 67);
    CHECK(c.regionMaskFile == expectedMask);
    CHECK(c.regionMaskRev == 37);
    CHECK(c.regionFeather == 5);
    CHECK(c.regions.size() == 1);
    if (c.regions.size() == 1) {
        const HdrRegion& r = c.regions[0];
        CHECK(r.mode == 0);
        CHECK(r.shape == 2);
        CHECK_NEAR(r.x, 0.612345, 1e-6);
        CHECK_NEAR(r.y, 0.212345, 1e-6);
        CHECK_NEAR(r.w, 0.312345, 1e-6);
        CHECK_NEAR(r.h, 0.712345, 1e-6);
        CHECK_NEAR(r.angle, 12.0, 1e-6);
        CHECK_NEAR(r.radius, 33.0, 1e-6);
        CHECK_NEAR(r.feather, 7.0, 1e-6);
        CHECK_NEAR(r.strength, 123.0, 1e-6);
        CHECK_NEAR(r.lumaMin, 44.0, 1e-6);
        CHECK(r.hueEnabled);
        CHECK_NEAR(r.hueCenter, 123.0, 1e-6);
        CHECK_NEAR(r.hueRange, 55.0, 1e-6);
        CHECK(r.temp == 14);
        CHECK(r.contrast == -9);
        CHECK(r.saturation == 21);
        CHECK(!r.visible);         // profile flags survive serialization
        CHECK(r.inverted);
    }
}

static void CheckNoProfileLeak(const std::string& globalJson) {
    const char* const tokens[] = {
        "profile-only.cube",
        "wp_wpA.rhm",
        "0.612345",
        "0.712345",
        "\"regionMaskRev\": 37",
        "\"bloomRadius\": 77",
        "\"highlightRolloff\": 42",
        "\"vibrance\": 23"
    };
    for (const char* token : tokens) {
        CHECK(globalJson.find(token) == std::string::npos);
    }
}

// ============================================================ 1. config / wallpaper isolation
static void TestWallpaperProfileIsolation() {
    ResetPanelState();
    ClearAllTestData();
    const std::string base = MakeBaseGlobalJson();
    CHECK(WriteTestFile(ConfigPath(), base));
    const auto beforeMons = ReadMonitorBlockMap(base);
    CHECK(beforeMons.size() == 3);

    // ---- 1a. Existing wallpaper profile: multi-monitor save.
    // Only the master hdrEnabled switch may be synchronised; every other field
    // in config.json (top level and monitors[key]) must stay untouched.
    g_activeMonKey = "Monitor1";
    g_multiMon = true;
    g_wpId = "wpA";
    g_wpHasProfile = true;
    g_activeTab = 0;
    g_cfg = MakeProfileConfig();
    CHECK(!g_cfg.hdrEnabled);
    SaveCurrentSettings();

    const std::string afterA = ReadAll(ConfigPath());
    Config topA;
    ParseConfigFields(afterA, topA, true);
    CheckCleanGlobalTop(topA, true);
    CheckNoProfileLeak(afterA);

    const auto monsA = ReadMonitorBlockMap(afterA);
    CHECK(monsA.size() == 3);
    if (beforeMons.size() == 3 && monsA.size() == 3) {
        CHECK(beforeMons.at("Monitor1") != monsA.at("Monitor1")); // only hdr sync rewrote it
        CHECK(SameBlock(beforeMons, monsA, "Monitor2"));
        CHECK(SameBlock(beforeMons, monsA, "Monitor3"));
    }
    const auto m1It = monsA.find("Monitor1");
    CHECK(m1It != monsA.end());
    if (m1It != monsA.end()) {
        Config m1 = topA;
        ParseConfigFields(m1It->second, m1, true);
        CHECK(!m1.hdrEnabled); // master switch sync is allowed
        CHECK_NEAR(m1.contrast, 0.530, 1e-9);
        CHECK(!m1.postEnabled);
        CHECK_NEAR(m1.vibrance, 4.0, 1e-9); // inherited top-level value, not the profile's 23
        CHECK(m1.regionEnabled);
        CHECK(m1.regionMaskFile == "monitor1.rhm"); // not wp_wpA.rhm
        CHECK(m1.regionMaskRev == 4);
        CHECK(m1.bloomStrength == 5);
        CHECK(!m1.regionBrushEnabled);
        CHECK_NEAR(m1.highlightRolloff, 3.0, 1e-9);
        CHECK(m1.regions.size() == 1);
        if (m1.regions.size() == 1) {
            CHECK_NEAR(m1.regions[0].x, 0.111111, 1e-6); // global region, not 0.612345
            CHECK_NEAR(m1.regions[0].strength, 81.0, 1e-6);
        }
    }
    {
        std::string block;
        const bool found = ProfileBlockFor("wpA", block);
        CHECK(found);
        if (found) {
            Config parsed;
            ParseConfigFields(block, parsed, false);
            CheckProfilePayload(parsed, "wp_wpA.rhm");
        }
    }

    // ---- 1b. Existing wallpaper profile: single-monitor save path.
    // The profile master switch may sync the top-level hdrEnabled (the only
    // allowed global write). Every other global field and every monitor block
    // must stay clean; Monitor1 already carries the matching hdrEnabled=false.
    g_multiMon = false;
    Config singleCfg = MakeProfileConfig();
    singleCfg.hdrEnabled = false;
    g_cfg = singleCfg;
    const std::string beforeB = ReadAll(ConfigPath());
    SaveCurrentSettings();
    const std::string afterB = ReadAll(ConfigPath());
    CHECK(afterB != beforeB);
    CheckNoProfileLeak(afterB);
    Config topB;
    ParseConfigFields(afterB, topB, true);
    CheckCleanGlobalTop(topB, false);
    const auto monsB = ReadMonitorBlockMap(afterB);
    CHECK(monsB.size() == 3);
    if (monsB.size() == 3) {
        CHECK(SameBlock(beforeMons, monsB, "Monitor2"));
        CHECK(SameBlock(beforeMons, monsB, "Monitor3"));
        CHECK(SameBlock(monsA, monsB, "Monitor1")); // no monitor rewrite needed this time
    }
    const auto m1bIt = monsB.find("Monitor1");
    CHECK(m1bIt != monsB.end());
    if (m1bIt != monsB.end()) {
        Config m1b = topB;
        ParseConfigFields(m1bIt->second, m1b, true);
        CHECK(!m1b.hdrEnabled);
        CHECK_NEAR(m1b.contrast, 0.530, 1e-9);
        CHECK(m1b.regionMaskFile == "monitor1.rhm");
        CHECK(m1b.regionMaskRev == 4);
        CHECK(m1b.bloomStrength == 5);
        CHECK(!m1b.regionBrushEnabled);
    }
}

static void TestAutoPromotionToWallpaperProfile() {
    ResetPanelState();
    ClearAllTestData();
    const std::string base = MakeBaseGlobalJson();
    CHECK(WriteTestFile(ConfigPath(), base));

    g_activeMonKey = "Monitor1";
    g_multiMon = true;
    g_activeTab = 2;
    g_wpId = "123456";
    g_wpHasProfile = false;
    Config c = MakeProfileConfig();
    c.hdrEnabled = true; // equal to the inherited global master switch
    c.regionMaskFile = "wp_123456.rhm";
    g_cfg = c;
    CHECK(!g_wpHasProfile);

    SaveCurrentSettings();

    CHECK(g_wpHasProfile); // auto-promoted by the Tab-2 save
    CHECK(ReadAll(ConfigPath()) == base); // no global or monitor write happened
    CHECK(ReadProfilesMap().size() == 1);
    std::string block;
    const bool found = ProfileBlockFor("123456", block);
    CHECK(found);
    if (found) {
        Config parsed;
        ParseConfigFields(block, parsed, false);
        CheckProfilePayload(parsed, "wp_123456.rhm");
    }
}

static void TestMaskIsolationAndLoadUndo() {
    ResetPanelState();
    ClearAllTestData();
    g_activeTab = 2;
    g_wpId = "wpA";
    g_wpHasProfile = false;
    g_cfg = Config();
    g_cfg.regionMaskFile = "wp_wpA.rhm";
    CHECK(EnsureMaskFileNameW() == L"wp_wpA.rhm");

    std::vector<uint8_t> bufA(kMaskPixels, 0);
    std::vector<uint8_t> bufB(kMaskPixels, 0);
    const size_t total = (size_t)kMaskW * (size_t)kMaskH;
    for (size_t p = 0; p < total; ++p) {
        bufA[p * 2] = (uint8_t)((p * 7 + 3) % 256);
        bufA[p * 2 + 1] = (uint8_t)((p * 5 + 11) % 251);
        bufB[p * 2] = (uint8_t)((p * 13 + 17) % 251);
        bufB[p * 2 + 1] = (uint8_t)((p * 11 + 7) % 256);
    }
    CHECK(bufA != bufB);

    CHECK(WriteMaskAndCommit(bufA, true));
    CHECK(g_wpHasProfile); // Tab-2 edit was auto-promoted and saved with its own mask
    const std::wstring maskA = MaskDir() + L"\\wp_wpA.rhm";
    const std::wstring maskB = MaskDir() + L"\\wp_wpB.rhm";
    std::vector<uint8_t> diskA;
    CHECK(ReadMaskFile(maskA, diskA));
    CHECK(diskA == bufA);

    // Simulate switching wallpaper while the old mask basename is still in
    // memory. The mask name must follow the new wallpaper immediately.
    g_wpId = "wpB";
    g_wpHasProfile = false;
    g_cfg.regionMaskFile = "wp_wpA.rhm";
    g_activeTab = 2;
    CHECK(EnsureMaskFileNameW() == L"wp_wpB.rhm");
    CHECK(g_cfg.regionMaskFile == "wp_wpB.rhm");
    CHECK(WriteMaskAndCommit(bufB, true));

    // Writing wallpaper B must not overwrite wallpaper A's mask.
    std::vector<uint8_t> diskB;
    CHECK(ReadMaskFile(maskB, diskB));
    CHECK(diskB == bufB);
    CHECK(ReadMaskFile(maskA, diskA));
    CHECK(diskA == bufA);
    const auto profiles = ReadProfilesMap();
    CHECK(profiles.size() == 2);
    CHECK(profiles.find("wpA") != profiles.end());
    CHECK(profiles.find("wpB") != profiles.end());

    // The independent-profile branch must also force the per-wallpaper name
    // even when the editor is not on Tab 2.
    g_activeTab = 0;
    g_wpHasProfile = true;
    g_wpId = "wpC";
    g_cfg.regionMaskFile = "wp_wpA.rhm";
    CHECK(EnsureMaskFileNameW() == L"wp_wpC.rhm");
    CHECK(g_cfg.regionMaskFile == "wp_wpC.rhm");

    // Loading another wallpaper must discard the old canvas undo history.
    g_activeTab = 2;
    g_wpId = "wpA";
    g_wpHasProfile = true;
    g_activeMonKey.clear();
    g_activeRegion = 2;
    g_brushLoadedFile = L"wp_wpA.rhm";
    g_canvasMaskUndo.clear();
    g_canvasMaskUndo.push_back(bufA);
    g_canvasMaskUndo.push_back(bufB);
    CHECK(g_canvasMaskUndo.size() == 2);
    LoadConfigForCurrentWallpaper();
    CHECK(g_canvasMaskUndo.empty());
    CHECK(g_activeRegion == 0);
    CHECK(g_brushLoadedFile.empty());
    CHECK(g_wpHasProfile);
    CHECK(g_cfg.regionMaskFile == "wp_wpA.rhm");
}

// A mask commit on a real wallpaper must promote it to an independent profile
// even when the legacy GDI mask tab is not active (g_activeTab == 0 is what the
// WebView2 host always runs with). Global config.json must stay untouched.
static void TestMaskCommitPromotesOutsideMaskTab() {
    ResetPanelState();
    ClearAllTestData();

    // Clean global baseline: no regions, no mask file.
    g_wpId.clear();
    g_wpHasProfile = false;
    g_activeTab = 0;
    g_cfg = Config();
    g_cfg.regions.clear();
    g_cfg.regionEnabled = false;
    g_cfg.regionBrushEnabled = false;
    g_cfg.regionMaskFile.clear();
    g_cfg.regionMaskRev = 0;
    g_cfg.contrast = 0.57;
    SaveCurrentSettings();
    const std::string globalBefore = ReadAll(ConfigPath());
    CHECK(!globalBefore.empty());
    CHECK(globalBefore.find("wp_") == std::string::npos);
    CHECK(ReadProfilesMap().empty());

    g_wpId = "wpTab0";
    g_wpHasProfile = false;
    g_activeTab = 0;
    LoadConfigForCurrentWallpaper();
    CHECK(!g_wpHasProfile);
    CHECK(g_cfg.regions.empty());
    CHECK(g_cfg.regionMaskFile.empty());
    CHECK_NEAR(g_cfg.contrast, 0.57, 1e-9);

    std::vector<uint8_t> buf(kMaskPixels, 0);
    buf[0] = 42;
    buf[1] = 200;
    buf[100] = 7;
    CHECK(WriteMaskAndCommit(buf, true));

    CHECK(g_wpHasProfile);                       // auto-promoted even on Tab 0
    CHECK(g_cfg.regionMaskFile == "wp_wpTab0.rhm"); // bound to the wallpaper id
    CHECK(g_cfg.regionBrushEnabled && g_cfg.regionEnabled);
    CHECK(ReadAll(ConfigPath()) == globalBefore); // global config.json untouched
    CHECK(g_cfg.regionMaskRev == 1);

    const std::wstring maskPath = MaskDir() + L"\\wp_wpTab0.rhm";
    std::vector<uint8_t> disk;
    CHECK(ReadMaskFile(maskPath, disk));
    CHECK(disk == buf);

    std::string profileBlock;
    CHECK(ProfileBlockFor("wpTab0", profileBlock));
    if (!profileBlock.empty()) {
        Config prof;
        ParseConfigFields(profileBlock, prof, false);
        CHECK(prof.regionBrushEnabled && prof.regionEnabled);
        CHECK(prof.regionMaskFile == "wp_wpTab0.rhm");
        CHECK(prof.regionMaskRev == 1);
        CHECK(prof.regions.empty());
    }

    // Another wallpaper without a profile inherits the clean global config —
    // never wpTab0's mask / brush / regions.
    g_wpId = "wpOther";
    g_wpHasProfile = false;
    LoadConfigForCurrentWallpaper();
    CHECK(!g_wpHasProfile);
    CHECK(!g_cfg.regionBrushEnabled && !g_cfg.regionEnabled);
    CHECK(g_cfg.regionMaskFile.empty());
    CHECK(g_cfg.regionMaskRev == 0);
    CHECK(g_cfg.regions.empty());
    CHECK(ReadAll(ConfigPath()) == globalBefore);
    EnsureBrushLoaded(true);
    CHECK(!MaskHasInk(g_brushMask));

    // Unusual / overlong wallpaper ids still get a unique g_wpId-bound mask
    // basename instead of sharing the legacy global.rhm fallback.
    g_wpId = std::string(60, 'a');
    g_wpHasProfile = false;
    g_cfg.regionMaskFile.clear();
    const std::wstring longA = EnsureMaskFileNameW();
    CHECK(longA.rfind(L"wp_h", 0) == 0);
    CHECK(longA != L"global.rhm");
    g_wpId = std::string(60, 'b');
    g_cfg.regionMaskFile.clear();
    const std::wstring longB = EnsureMaskFileNameW();
    CHECK(longB.rfind(L"wp_h", 0) == 0);
    CHECK(longA != longB);
    g_wpId = "abc/def?x";
    g_cfg.regionMaskFile.clear();
    const std::wstring oddId = EnsureMaskFileNameW();
    CHECK(oddId.rfind(L"wp_h", 0) == 0);
    CHECK(oddId != L"global.rhm");
}

// ============================================================ 2. multi-monitor partial overrides
static void TestMultiMonitorPartialOverridePreserved() {
    ResetPanelState();
    ClearAllTestData();
    const std::string base = MakeBaseGlobalJson();
    CHECK(WriteTestFile(ConfigPath(), base));
    const auto beforeMons = ReadMonitorBlockMap(base);
    CHECK(beforeMons.size() == 3);
    if (beforeMons.size() == 3) {
        CHECK(beforeMons.at("Monitor2") == "{\"contrast\": 0.678, \"vibrance\": 12}");
    }

    g_activeMonKey = "Monitor1";
    g_multiMon = true;
    g_wpId.clear();
    g_wpHasProfile = false;
    g_activeTab = 0;
    LoadConfigForCurrentWallpaper();
    CHECK_NEAR(g_cfg.contrast, 0.530, 1e-9);
    CHECK_NEAR(g_cfg.vibrance, 4.0, 1e-9);
    CHECK(g_cfg.regionMaskFile == "monitor1.rhm");
    CHECK(g_cfg.regionMaskRev == 4);

    g_cfg.contrast = 0.61;
    g_cfg.postEnabled = true;
    SaveCurrentSettings();

    const std::string after = ReadAll(ConfigPath());
    const auto afterMons = ReadMonitorBlockMap(after);
    CHECK(afterMons.size() == 3);
    if (afterMons.size() == 3) {
        CHECK(SameBlock(beforeMons, afterMons, "Monitor2"));
        CHECK(SameBlock(beforeMons, afterMons, "Monitor3"));
        CHECK(beforeMons.count("Monitor1") && afterMons.count("Monitor1"));
        CHECK(beforeMons.at("Monitor1") != afterMons.at("Monitor1"));
    }

    Config top;
    ParseConfigFields(after, top, true);
    CheckCleanGlobalTop(top, true);
    {
        const auto it = afterMons.find("Monitor1");
        CHECK(it != afterMons.end());
        if (it != afterMons.end()) {
            Config m1 = top;
            ParseConfigFields(it->second, m1, true);
            CHECK_NEAR(m1.contrast, 0.61, 1e-9);
            CHECK(m1.postEnabled);
            CHECK_NEAR(m1.vibrance, 4.0, 1e-9);
            CHECK(m1.regionMaskFile == "monitor1.rhm");
            CHECK(m1.regionMaskRev == 4);
            CHECK(m1.bloomStrength == 5);
        }
    }

    // Monitor2 only overrides contrast+vibrance. All other fields must still
    // inherit the top-level defaults rather than a fully expanded block or
    // Monitor1's saved values.
    g_activeMonKey = "Monitor2";
    LoadConfigForCurrentWallpaper();
    CHECK_NEAR(g_cfg.contrast, 0.678, 1e-9);
    CHECK(g_cfg.vibrance == 12);
    CHECK(g_cfg.highlightRolloff == 3);
    CHECK(g_cfg.bloomStrength == 0);
    CHECK(!g_cfg.postEnabled);
    CHECK(g_cfg.regionMaskFile == "global.rhm");
    CHECK(g_cfg.regionMaskRev == 2);

    // Monitor3 overrides a nested region block; it must also survive intact.
    g_activeMonKey = "Monitor3";
    LoadConfigForCurrentWallpaper();
    CHECK_NEAR(g_cfg.contrast, 0.510, 1e-9);
    CHECK(g_cfg.vibrance == 4);
    CHECK(g_cfg.regionEnabled);
    CHECK(g_cfg.regionMaskFile == "monitor3.rhm");
    CHECK(g_cfg.regionMaskRev == 9);
    CHECK(g_cfg.regions.size() == 1);
    if (g_cfg.regions.size() == 1) {
        const HdrRegion& r = g_cfg.regions[0];
        CHECK(r.mode == 1);
        CHECK(r.shape == 0);
        CHECK_NEAR(r.x, 0.2, 1e-6);
        CHECK_NEAR(r.y, 0.2, 1e-6);
        CHECK_NEAR(r.w, 0.3, 1e-6);
        CHECK_NEAR(r.h, 0.3, 1e-6);
        CHECK_NEAR(r.strength, 70.0, 1e-6);
        CHECK_NEAR(r.feather, 4.0, 1e-6);
    }
}

// ============================================================ 3. eyedropper + magic wand
static size_t MaskOffset(int x, int y) {
    return ((size_t)y * (size_t)kMaskW + (size_t)x) * 2;
}

static std::vector<uint8_t> MaskFilled(uint8_t r, uint8_t g) {
    std::vector<uint8_t> mask(kMaskPixels, 0);
    for (size_t i = 0; i < kMaskPixels; i += 2) {
        mask[i] = r;
        mask[i + 1] = g;
    }
    return mask;
}

static Bitmap* MakeWandFixtureBitmap() {
    std::vector<uint32_t> pixels((size_t)kMaskW * (size_t)kMaskH, 0);
    auto fillRect = [&](int x0, int x1, uint8_t r, uint8_t g, uint8_t b) {
        const uint32_t argb = 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
        for (int y = 0; y < kMaskH; ++y) {
            for (int x = x0; x < x1; ++x) {
                pixels[(size_t)y * (size_t)kMaskW + (size_t)x] = argb;
            }
        }
    };
    // A (left) + near-A (tolerance match) + far barrier + a disconnected A block.
    fillRect(0, 180, 204, 60, 60);
    fillRect(180, 260, 212, 64, 62);
    fillRect(260, 320, 60, 170, 220);
    fillRect(320, 512, 204, 60, 60);

    Bitmap* bmp = new Bitmap(kMaskW, kMaskH, PixelFormat32bppARGB);
    if (!bmp || bmp->GetLastStatus() != Ok) {
        delete bmp;
        return nullptr;
    }
    Rect rc(0, 0, kMaskW, kMaskH);
    BitmapData bd{};
    if (bmp->LockBits(&rc, ImageLockModeWrite, PixelFormat32bppARGB, &bd) != Ok) {
        delete bmp;
        return nullptr;
    }
    for (int y = 0; y < kMaskH; ++y) {
        uint32_t* row = (uint32_t*)((uint8_t*)bd.Scan0 + (size_t)y * (size_t)bd.Stride);
        std::memcpy(row, &pixels[(size_t)y * (size_t)kMaskW], (size_t)kMaskW * sizeof(uint32_t));
    }
    bmp->UnlockBits(&bd);
    return bmp;
}

static Bitmap* MakeEyedropperFixtureBitmap() {
    Bitmap* bmp = new Bitmap(4, 4, PixelFormat32bppARGB);
    if (!bmp || bmp->GetLastStatus() != Ok) {
        delete bmp;
        return nullptr;
    }
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            const Color c = (x == 1 && y == 1) ? Color(255, 100, 110, 120)
                                               : Color(255, 10, 20, 30);
            bmp->SetPixel(x, y, c);
        }
    }
    return bmp;
}

static void TestEyedropperAndMagicWand() {
    // Primary + secondary hues.
    double sat = 0.0;
    CHECK_NEAR(RgbToHueDeg(255, 0, 0, &sat), 0.0, 1e-9);
    CHECK_NEAR(sat, 1.0, 1e-9);
    CHECK_NEAR(RgbToHueDeg(0, 255, 0), 120.0, 1e-9);
    CHECK_NEAR(RgbToHueDeg(0, 0, 255), 240.0, 1e-9);
    CHECK_NEAR(RgbToHueDeg(0, 255, 255), 180.0, 1e-9);
    CHECK_NEAR(RgbToHueDeg(255, 255, 0), 60.0, 1e-9);
    CHECK_NEAR(RgbToHueDeg(255, 0, 255), 300.0, 1e-9);
    CHECK_NEAR(RgbToHueDeg(128, 128, 128, &sat), 0.0, 1e-9);
    CHECK_NEAR(sat, 0.0, 1e-9);
    CHECK_NEAR(RgbToHueDeg(0, 0, 0, &sat), 0.0, 1e-9);
    CHECK_NEAR(sat, 0.0, 1e-9);

    // 3x3 average with clamping.
    {
        Bitmap* ave = MakeEyedropperFixtureBitmap();
        CHECK(ave != nullptr);
        if (ave) {
            uint8_t r = 0, g = 0, b = 0;
            CHECK(SampleBitmapAvgRgb(ave, 0.5, 0.5, r, g, b));
            CHECK(r == 20 && g == 30 && b == 40);
            r = g = b = 0;
            CHECK(SampleBitmapAvgRgb(ave, 1.0, 1.0, r, g, b));
            CHECK(r == 10 && g == 20 && b == 30);
            r = g = b = 0;
            CHECK(SampleBitmapAvgRgb(ave, -100.0, -100.0, r, g, b));
            CHECK(r == 20 && g == 30 && b == 40);
            CHECK(!SampleBitmapAvgRgb(nullptr, 0.5, 0.5, r, g, b));
            delete ave;
        }
    }

    Bitmap* bmp = MakeWandFixtureBitmap();
    CHECK(bmp != nullptr);
    if (!bmp) return;

    // ---- contiguous selection, tolerance 5, target R (HDR 点亮)
    std::vector<uint8_t> mContig = MaskFilled(20, 190);
    const int affectedContig = ApplyMagicWandOnBitmap(bmp, mContig, 0.10, 0.50, 0, 5, true, 0);
    CHECK(affectedContig > 0);
    CHECK(mContig[MaskOffset(51, 144) + 0] == 255);
    CHECK(mContig[MaskOffset(51, 144) + 1] == 0);
    CHECK(mContig[MaskOffset(220, 144) + 0] == 255); // near-A is inside tolerance, connected
    CHECK(mContig[MaskOffset(290, 144) + 0] == 20);  // far barrier rejected by tolerance
    CHECK(mContig[MaskOffset(290, 144) + 1] == 190);
    CHECK(mContig[MaskOffset(400, 144) + 0] == 20);  // remote same-colour block is disconnected
    CHECK(mContig[MaskOffset(400, 144) + 1] == 190);

    // Invalid mask size is rejected without touching the buffer.
    std::vector<uint8_t> wrongMask(16, 7);
    CHECK(ApplyMagicWandOnBitmap(bmp, wrongMask, 0.10, 0.50, 0, 5, true, 0) == 0);
    CHECK(wrongMask.size() == 16 && wrongMask[0] == 7);

    // ---- same-colour full-image selection, target G (SDR 排除)
    std::vector<uint8_t> mGlobal = MaskFilled(190, 20);
    const int affectedGlobal = ApplyMagicWandOnBitmap(bmp, mGlobal, 0.10, 0.50, 1, 5, false, 0);
    CHECK(affectedGlobal > affectedContig);
    CHECK(mGlobal[MaskOffset(51, 144) + 1] == 255);
    CHECK(mGlobal[MaskOffset(51, 144) + 0] == 0);
    CHECK(mGlobal[MaskOffset(400, 144) + 1] == 255); // remote same-colour block selected
    CHECK(mGlobal[MaskOffset(400, 144) + 0] == 0);
    CHECK(mGlobal[MaskOffset(290, 144) + 0] == 190); // barrier still excluded
    CHECK(mGlobal[MaskOffset(290, 144) + 1] == 20);

    // ---- soft edge feathering passes
    std::vector<uint8_t> mFeather = MaskFilled(20, 190);
    const int affectedFeather = ApplyMagicWandOnBitmap(bmp, mFeather, 0.10, 0.50, 0, 5, true, 4);
    CHECK(affectedFeather > affectedContig);
    bool sawSoftEdge = false;
    for (int x = 258; x <= 266; ++x) {
        const uint8_t rv = mFeather[MaskOffset(x, 144) + 0];
        if (rv > 20 && rv < 255) sawSoftEdge = true;
    }
    CHECK(sawSoftEdge);
    CHECK(mFeather[MaskOffset(290, 144) + 0] == 20); // interior of barrier remains untouched
    CHECK(mFeather[MaskOffset(400, 144) + 0] == 20);

    // ---- raised tolerance lets the BFS cross the formerly rejected barrier
    std::vector<uint8_t> mHighTol = MaskFilled(20, 190);
    const int affectedHighTol = ApplyMagicWandOnBitmap(bmp, mHighTol, 0.10, 0.50, 0, 60, true, 0);
    CHECK(affectedHighTol > affectedContig);
    CHECK(mHighTol[MaskOffset(290, 144) + 0] > 20);  // barrier passes the wider tolerance
    CHECK(mHighTol[MaskOffset(400, 144) + 0] == 255); // now reachable through the barrier

    delete bmp;
}

// ============================================================ 4. 5-point curve consistency
static void CheckCurveMatchesLut(const double pts[5], const char* name) {
    float f[5];
    for (int i = 0; i < 5; ++i) f[i] = (float)pts[i];
    float lut[256];
    rtxhdr::BakeCurveLut(f, lut);

    int firstBad = -1;
    double firstActual = 0.0;
    for (int k = 0; k < 256; ++k) {
        const double actual = EvalCurve(pts, (double)k / 255.0);
        if (actual != (double)lut[k]) {
            firstBad = k;
            firstActual = actual;
            break;
        }
    }
    ++g_checks;
    if (firstBad >= 0) {
        ++g_failures;
        std::printf("  FAIL curve %s: sample %d EvalCurve=%.9g BakeCurveLut=%.9g\n",
                    name, firstBad, firstActual, (double)lut[firstBad]);
    }
}

static void TestCurveConsistency() {
    for (int i = 0; i < 4; ++i) {
        static const char* const names[4] = { "preset-identity", "preset-cinemaS", "preset-soft", "preset-night" };
        CheckCurveMatchesLut(kCurvePreset[i], names[i]);
    }
    const double extra[][5] = {
        { 0.0, 0.10, 0.50, 0.90, 1.0 },   // S-curve
        { 0.0, 0.50, 0.50, 0.50, 1.0 },   // flat mid section
        { 0.0, 0.0, 0.0, 0.50, 1.0 },     // crushed shadows
        { 0.0, 0.20, 0.20, 0.20, 1.0 },   // long plateau
        { 0.10, 0.40, 0.90, 0.95, 1.0 },  // bright lift
        { 1.0, 1.0, 1.0, 1.0, 1.0 },      // all white
        { 0.0, 0.0, 0.0, 0.0, 0.0 }       // all black
    };
    for (size_t i = 0; i < sizeof(extra) / sizeof(extra[0]); ++i) {
        CheckCurveMatchesLut(extra[i], "extra");
    }

    // Dirty input must normalise identically on both sides of the shared spline.
    const double qnan = std::numeric_limits<double>::quiet_NaN();
    const double dirty[5] = { 0.0, qnan, 0.50, 2.0, 0.75 };
    CheckCurveMatchesLut(dirty, "dirty-nan-clamp");

    const double identity[5] = { 0.0, 0.25, 0.50, 0.75, 1.0 };
    float identityF[5] = { 0.0f, 0.25f, 0.50f, 0.75f, 1.0f };
    float identityLut[256];
    rtxhdr::BakeCurveLut(identityF, identityLut);
    CHECK(EvalCurve(identity, -0.5) == (double)identityLut[0]);
    CHECK(EvalCurve(identity, 1.5) == (double)identityLut[255]);
    CHECK(EvalCurve(identity, qnan) == (double)identityLut[0]);
}

// ============================================================ 4b. per-layer mask flags
static void TestRegionMaskFlags() {
    ResetPanelState();
    ClearAllTestData();

    static const bool kFlags[4][2] = {
        { true,  false }, // visible, not inverted
        { false, false }, // hidden
        { true,  true  }, // visible, inverted
        { false, true  }, // hidden + inverted
    };

    // Old JSON without visible/inverted must default to visible=true, inverted=false.
    const std::string legacy = R"JSON({"regionEnabled":true,"regions":[
        {"mode":0,"shape":0,"x":0.0,"y":0.0,"w":0.5,"h":1.0,"strength":100.0}
    ]})JSON";
    Config legacyCfg;
    ParseConfigFields(legacy, legacyCfg, true);
    CHECK(legacyCfg.regions.size() == 1);
    if (legacyCfg.regions.size() == 1) {
        CHECK(legacyCfg.regions[0].visible);
        CHECK(!legacyCfg.regions[0].inverted);
    }
    HdrRegion sanIn;
    sanIn.visible = false;
    sanIn.inverted = true;
    const HdrRegion sanOut = SanitizeRegion(sanIn);
    CHECK(!sanOut.visible && sanOut.inverted);

    // Serialise / parse round-trip for all four flag combinations.
    Config cfg;
    cfg.regions.clear();
    for (int i = 0; i < 4; ++i) {
        HdrRegion r;
        r.mode = i % 3;
        r.shape = 0;
        r.x = 0.0; r.y = 0.0; r.w = 0.25; r.h = 1.0;
        r.visible = kFlags[i][0];
        r.inverted = kFlags[i][1];
        cfg.regions.push_back(r);
    }
    NormalizeRegions(cfg.regions);
    const std::string body = SerializeConfigBody(cfg, false, "    ");
    CHECK(body.find("\"visible\": false") != std::string::npos);
    CHECK(body.find("\"inverted\": true") != std::string::npos);
    Config parsed;
    ParseConfigFields(body, parsed, false);
    CHECK(parsed.regions.size() == 4);
    if (parsed.regions.size() == 4) {
        for (int i = 0; i < 4; ++i) {
            CHECK(parsed.regions[i].visible == kFlags[i][0]);
            CHECK(parsed.regions[i].inverted == kFlags[i][1]);
        }
    }

    // Independent wallpaper profile round-trip; config.json must stay untouched.
    g_wpId = "wpFlags";
    g_wpHasProfile = false;
    g_cfg = cfg;
    CHECK(WriteTestFile(ConfigPath(), MakeBaseGlobalJson()));
    const std::string cfgBefore = ReadAll(ConfigPath());
    SaveAsWallpaperProfile();
    CHECK(ReadAll(ConfigPath()) == cfgBefore);
    std::string profileBlock;
    CHECK(ProfileBlockFor("wpFlags", profileBlock));
    Config prof;
    ParseConfigFields(profileBlock, prof, false);
    CHECK(prof.regions.size() == 4);
    if (prof.regions.size() == 4) {
        for (int i = 0; i < 4; ++i) {
            CHECK(prof.regions[i].visible == kFlags[i][0]);
            CHECK(prof.regions[i].inverted == kFlags[i][1]);
        }
    }
    g_wpHasProfile = true;
    LoadConfigForCurrentWallpaper();
    CHECK(g_cfg.regions.size() == 4);
    if (g_cfg.regions.size() == 4) {
        for (int i = 0; i < 4; ++i) {
            CHECK(g_cfg.regions[i].visible == kFlags[i][0]);
            CHECK(g_cfg.regions[i].inverted == kFlags[i][1]);
        }
    }
}

// ============================================================ 4c. panel-ui.json preferences
static void TestPanelUiPrefs() {
    ResetPanelState();
    ClearAllTestData();
    CHECK(UiPrefsPath() == DataDir() + L"\\panel-ui.json");
    CHECK(UiPrefsPath() != ConfigPath());

    // Missing file => defaults.
    LoadPanelUiPrefs();
    CHECK(g_uiPrefs.theme == "system");
    CHECK(g_uiPrefs.mode == "compact");
    CHECK(g_uiPrefs.ghostDrag);
    CHECK(g_uiPrefs.compactW == 420);
    CHECK(g_uiPrefs.compactH == 680);
    CHECK(g_uiPrefs.studioW == 1120);
    CHECK(g_uiPrefs.studioH == 740);
    CHECK(g_uiPrefs.narrowW == LOGICAL_W);
    CHECK(g_uiPrefs.narrowH == LOGICAL_H);
    CHECK(g_uiPrefs.wideW == LOGICAL_W_WIDE);
    CHECK(g_uiPrefs.wideH == LOGICAL_H);
    CHECK(g_uiPrefs.showOverlay);

    // Save/load round-trip; config.json must not be touched (no proxy hot-reload).
    CHECK(WriteTestFile(ConfigPath(), MakeBaseGlobalJson()));
    const std::string cfgBefore = ReadAll(ConfigPath());
    g_uiPrefs.theme = "dark";
    g_uiPrefs.mode = "studio";
    g_uiPrefs.ghostDrag = false;
    g_uiPrefs.compactW = 480;
    g_uiPrefs.compactH = 720;
    g_uiPrefs.studioW = 1440;
    g_uiPrefs.studioH = 900;
    g_uiPrefs.narrowW = 640;
    g_uiPrefs.narrowH = 800;
    g_uiPrefs.wideW = 1200;
    g_uiPrefs.wideH = 820;
    g_uiPrefs.showOverlay = false;
    SavePanelUiPrefs();
    CHECK(ReadAll(ConfigPath()) == cfgBefore);
    const std::string uiJson = ReadAll(UiPrefsPath());
    CHECK(!uiJson.empty());
    CHECK(uiJson.find("\"theme\": \"dark\"") != std::string::npos);
    CHECK(uiJson.find("\"mode\": \"studio\"") != std::string::npos);
    CHECK(uiJson.find("\"ghostDrag\": false") != std::string::npos);
    CHECK(uiJson.find("\"compactW\": 480") != std::string::npos);
    CHECK(uiJson.find("\"compactH\": 720") != std::string::npos);
    CHECK(uiJson.find("\"studioW\": 1440") != std::string::npos);
    CHECK(uiJson.find("\"studioH\": 900") != std::string::npos);
    CHECK(uiJson.find("\"narrowW\": 640") != std::string::npos);
    CHECK(uiJson.find("\"showOverlay\": false") != std::string::npos);
    LoadPanelUiPrefs();
    CHECK(g_uiPrefs.theme == "dark");
    CHECK(g_uiPrefs.mode == "studio");
    CHECK(!g_uiPrefs.ghostDrag);
    CHECK(g_uiPrefs.compactW == 480);
    CHECK(g_uiPrefs.compactH == 720);
    CHECK(g_uiPrefs.studioW == 1440);
    CHECK(g_uiPrefs.studioH == 900);
    CHECK(g_uiPrefs.narrowW == 640);
    CHECK(g_uiPrefs.narrowH == 800);
    CHECK(g_uiPrefs.wideW == 1200);
    CHECK(g_uiPrefs.wideH == 820);
    CHECK(!g_uiPrefs.showOverlay);

    // Out-of-range values on load are clamped to the safe ranges.
    CHECK(WriteTestFile(UiPrefsPath(),
        R"JSON({"theme":"invalid","mode":"invalid","compactW":1,"compactH":9999,"studioW":1,"studioH":9999,"narrowW":100,"narrowH":9999,"wideW":10,"wideH":9999,"showOverlay":true})JSON"));
    LoadPanelUiPrefs();
    CHECK(g_uiPrefs.theme == "system");
    CHECK(g_uiPrefs.mode == "compact");
    CHECK(g_uiPrefs.compactW == 360);
    CHECK(g_uiPrefs.compactH == 1000);
    CHECK(g_uiPrefs.studioW == 860);
    CHECK(g_uiPrefs.studioH == 1500);
    CHECK(g_uiPrefs.narrowW == 460);
    CHECK(g_uiPrefs.narrowH == 1400);
    CHECK(g_uiPrefs.wideW == 780);
    CHECK(g_uiPrefs.wideH == 1400);
    CHECK(g_uiPrefs.showOverlay);

    // Out-of-range values on save are clamped as well.
    g_uiPrefs.compactW = 9999; g_uiPrefs.compactH = 10;
    g_uiPrefs.studioW = 9999; g_uiPrefs.studioH = 10;
    g_uiPrefs.narrowW = 5000; g_uiPrefs.narrowH = 10;
    g_uiPrefs.wideW = 5000; g_uiPrefs.wideH = 10;
    SavePanelUiPrefs();
    LoadPanelUiPrefs();
    CHECK(g_uiPrefs.compactW == 640);
    CHECK(g_uiPrefs.compactH == 660);
    CHECK(g_uiPrefs.studioW == 2400);
    CHECK(g_uiPrefs.studioH == 620);
    CHECK(g_uiPrefs.narrowW == 1600);
    CHECK(g_uiPrefs.narrowH == 620);
    CHECK(g_uiPrefs.wideW == 2400);
    CHECK(g_uiPrefs.wideH == 620);

    // Corrupted / wrong-root / wrong-type files fall back to defaults.
    const char* const kCorrupt[] = {
        "{not valid json",
        "[]",
        R"JSON({"narrowW":"bad","showOverlay":1})JSON",
        R"JSON({"theme":123,"mode":true,"ghostDrag":1,"compactW":"bad"})JSON",
        ""
    };
    for (const char* text : kCorrupt) {
        CHECK(WriteTestFile(UiPrefsPath(), text));
        LoadPanelUiPrefs();
        CHECK(g_uiPrefs.theme == "system");
        CHECK(g_uiPrefs.mode == "compact");
        CHECK(g_uiPrefs.ghostDrag);
        CHECK(g_uiPrefs.compactW == 420);
        CHECK(g_uiPrefs.compactH == 680);
        CHECK(g_uiPrefs.studioW == 1120);
        CHECK(g_uiPrefs.studioH == 740);
        CHECK(g_uiPrefs.narrowW == LOGICAL_W);
        CHECK(g_uiPrefs.narrowH == LOGICAL_H);
        CHECK(g_uiPrefs.wideW == LOGICAL_W_WIDE);
        CHECK(g_uiPrefs.wideH == LOGICAL_H);
        CHECK(g_uiPrefs.showOverlay);
    }

    // Save recreates the parent directory and still never writes config.json.
    CHECK(RemoveDirTree(DataDir()));
    SavePanelUiPrefs();
    CHECK(FileExistsW(UiPrefsPath()));
    CHECK(!FileExistsW(ConfigPath()));
    LoadPanelUiPrefs();
    CHECK(g_uiPrefs.theme == "system" && g_uiPrefs.mode == "compact" && g_uiPrefs.ghostDrag);
    CHECK(g_uiPrefs.compactW == 420 && g_uiPrefs.compactH == 680);
    CHECK(g_uiPrefs.studioW == 1120 && g_uiPrefs.studioH == 740);
    CHECK(g_uiPrefs.narrowW == LOGICAL_W && g_uiPrefs.showOverlay);
}

// ============================================================ 5. offscreen rendering stability
static void InitRenderFixture() {
    ResetPanelState();
    g_cfg = Config();
    g_cfg.postEnabled = true;
    g_cfg.highlightRolloff = 25;
    g_cfg.shadowLift = 8;
    g_cfg.vibrance = 14;
    g_cfg.skinProtect = true;
    g_cfg.lutPath = "C:\\test\\demo.cube";
    g_cfg.lutStrength = 65;
    g_cfg.whiteBalanceTemp = 17;
    g_cfg.whiteBalanceTint = -9;
    g_cfg.curveEnabled = true;
    const double cp[5] = { 0.0, 0.20, 0.46, 0.80, 1.0 };
    for (int i = 0; i < 5; ++i) g_cfg.curvePoints[i] = cp[i];
    g_cfg.bloomStrength = 27;
    g_cfg.bloomThreshold = 175;
    g_cfg.bloomRadius = 64;

    g_cfg.regionEnabled = true;
    g_cfg.regionBaseHdr = false;
    g_cfg.regionShowBorder = true;
    g_cfg.regionBrushEnabled = true;
    g_cfg.regionBrushStrength = 110;
    g_cfg.regionBrushLumaMin = 20;
    g_cfg.regionBrushExcludeStrength = 75;
    g_cfg.regionMaskFile = "wp_render.rhm";
    g_cfg.regionMaskRev = 11;
    g_cfg.regionFeather = 4;
    g_cfg.regions.clear();

    HdrRegion rect;
    rect.mode = 0;
    rect.shape = 0;
    rect.x = 0.05;
    rect.y = 0.08;
    rect.w = 0.40;
    rect.h = 0.35;
    rect.angle = -12.0;
    rect.radius = 18.0;
    rect.feather = 5.0;
    rect.strength = 110.0;
    rect.lumaMin = 20.0;
    rect.hueEnabled = true;
    rect.hueCenter = 120.0;
    rect.hueRange = 40.0;
    rect.temp = 8;
    rect.contrast = 5;
    rect.saturation = -7;
    g_cfg.regions.push_back(rect);

    HdrRegion ellipse;
    ellipse.mode = 1;
    ellipse.shape = 1;
    ellipse.x = 0.55;
    ellipse.y = 0.12;
    ellipse.w = 0.30;
    ellipse.h = 0.40;
    ellipse.angle = 25.0;
    ellipse.feather = 8.0;
    ellipse.strength = 70.0;
    ellipse.temp = -5;
    ellipse.contrast = -3;
    ellipse.saturation = 6;
    g_cfg.regions.push_back(ellipse);

    HdrRegion grad;
    grad.mode = 2;
    grad.shape = 2;
    grad.x = 0.5;
    grad.y = 0.0;
    grad.w = 0.5;
    grad.h = 0.65;
    grad.feather = 6.0;
    grad.strength = 55.0;
    g_cfg.regions.push_back(grad);

    HdrRegion poly;
    poly.mode = 0;
    poly.shape = 3;
    poly.x = 0.20;
    poly.y = 0.55;
    poly.w = 0.34;
    poly.h = 0.30;
    poly.feather = 4.0;
    poly.strength = 125.0;
    poly.lumaMin = 30.0;
    poly.pts.push_back(PtNorm(0.22, 0.58));
    poly.pts.push_back(PtNorm(0.48, 0.55));
    poly.pts.push_back(PtNorm(0.52, 0.82));
    poly.pts.push_back(PtNorm(0.25, 0.85));
    g_cfg.regions.push_back(poly);
    NormalizeRegions(g_cfg.regions);

    g_wpId = "render";
    g_wpTitle = L"离线渲染回归测试壁纸";
    g_wpPreviewPath.clear();
    g_wpHdrOn = true;
    g_wpHasProfile = true;
    g_installOk = true;
    g_activeMonKey = "Monitor1";
    g_multiMon = false;
    g_monitors.clear();
    g_showCanvasBg = true;
    g_activeTab = 2;
    g_postSubTab = 0;
    g_inspSubTab = 0;
    g_regionTool = TOOL_SELECT;
    g_brushMode = 0;
    g_brushRadius = 36;
    g_brushFeather = 55;
    g_activeRegion = 0;

    g_brushMask.assign(kMaskPixels, 0);
    for (int y = 20; y < 268; ++y) {
        for (int x = 20; x < 492; ++x) {
            const size_t o = MaskOffset(x, y);
            g_brushMask[o] = (uint8_t)((x * 255) / kMaskW);
            g_brushMask[o + 1] = (uint8_t)((y * 255) / kMaskH);
        }
    }
    const std::wstring maskPath = MaskDir() + L"\\wp_render.rhm";
    CHECK(WriteMaskFileAtomic(maskPath, g_brushMask));
    g_brushLoadedFile.clear();
    CHECK(g_cfg.regions.size() == 4);
}

static void PrepareRenderCase(int slot, int iteration) {
    g_animActive = false;
    g_dpi = 96;
    g_hover = CTL_NONE;
    g_drag = CTL_NONE;
    g_canvasHoverCode = -1;
    g_canvasMode = CD_NONE;
    g_canvasMouseIn = false;
    g_eyedropperActive = false;
    g_postSubTab = 0;
    g_inspSubTab = 0;
    g_regionTool = TOOL_SELECT;
    g_brushMode = 0;
    g_inspTab = 0;
    g_activeRegion = 0;
    g_createMenuMode = CMENU_NONE;
    g_inspScrollY = 0.0f;
    g_clientLogW = 0.0f;
    g_clientLogH = 0.0f;

    if (slot == 0) {
        g_activeTab = 0;
    } else if (slot == 1) {
        g_activeTab = 1;
        g_postSubTab = 0;
    } else if (slot == 2) {
        g_activeTab = 1;
        g_postSubTab = 1; // 专业光影: curve editor + white balance + bloom
    } else if (slot == 3) {
        // Level 1: Mask Layer List (with "+ 创建新蒙版" popover toggled on alternate passes)
        g_activeTab = 2;
        ReturnToMaskListView();
        g_createMenuMode = (iteration % 2 == 0) ? CMENU_NEW_MASK : CMENU_NONE;
    } else if (slot == 4) {
        // Level 2: Magic Wand
        g_activeTab = 2;
        EnterMaskEditView(MTARGET_WAND);
        g_wandContiguous = (iteration % 2 == 0);
        g_canvasMaskUndo.clear();
        g_canvasMaskUndo.push_back(g_brushMask);
    } else if (slot >= 5 && slot <= 7) {
        // Level 2: Brush (HDR / SDR / Erase)
        g_activeTab = 2;
        g_brushMode = slot - 5;
        EnterMaskEditView(MTARGET_BRUSH);
        ComputeStudioLayout();
        g_canvasMouseIn = true;
        g_canvasMouseLx = g_R.regionCanvas.x + g_R.regionCanvas.w * 0.45f;
        g_canvasMouseLy = g_R.regionCanvas.y + g_R.regionCanvas.h * 0.55f;
    } else if (slot == 8) {
        // Level 2: Layer Edit with all 4 collapsible sections open + scrolled
        g_activeTab = 2;
        g_activeRegion = iteration % 4;
        EnterMaskEditView(MTARGET_LAYER);
        g_secEffectOpen = true;
        g_secShapeOpen = true;
        g_secRangeOpen = true;
        g_secColorOpen = true;
        g_inspScrollY = (iteration % 2 == 0) ? 0.0f : 120.0f;
    } else {
        // Level 2: Layer Edit with shape switcher popover + custom resized canvas
        g_activeTab = 2;
        g_activeRegion = 1;
        EnterMaskEditView(MTARGET_LAYER);
        g_createMenuMode = CMENU_CHANGE_SHAPE;
    }
}

static void TestHierarchicalMaskingAndDynamicResize() {
    ResetPanelState();
    ClearAllTestData();
    g_activeTab = 2;
    EnsureRegions();

    // 1. Popover creation of all 8 mask kinds
    CHECK(CreateTypedMaskLayer(MASK_CREATE_GRADIENT));
    CHECK(g_regionView == RVIEW_MASK_EDIT && g_maskTarget == MTARGET_LAYER);
    CHECK(g_cfg.regions[g_activeRegion].shape == 2);
    CHECK(MaskKindDisplayName(g_cfg.regions[g_activeRegion]) == L"线性渐变");

    CHECK(CreateTypedMaskLayer(MASK_CREATE_RADIAL));
    CHECK(g_cfg.regions[g_activeRegion].shape == 1);
    CHECK(MaskKindDisplayName(g_cfg.regions[g_activeRegion]) == L"径向渐变");

    CHECK(CreateTypedMaskLayer(MASK_CREATE_RECT));
    CHECK(g_cfg.regions[g_activeRegion].shape == 0);

    CHECK(CreateTypedMaskLayer(MASK_CREATE_POLYGON));
    CHECK(g_cfg.regions[g_activeRegion].shape == 3);
    CHECK(g_cfg.regions[g_activeRegion].pts.size() == 6);

    CHECK(CreateTypedMaskLayer(MASK_CREATE_COLOR_RANGE));
    CHECK(IsRangeOnlyMask(g_cfg.regions[g_activeRegion]));
    CHECK(g_cfg.regions[g_activeRegion].hueEnabled);
    CHECK(g_secRangeOpen && !g_secShapeOpen);
    CHECK(MaskKindDisplayName(g_cfg.regions[g_activeRegion]) == L"颜色范围");

    CHECK(CreateTypedMaskLayer(MASK_CREATE_LUMA_RANGE));
    CHECK(IsRangeOnlyMask(g_cfg.regions[g_activeRegion]));
    CHECK(g_cfg.regions[g_activeRegion].lumaMin >= 39.0);
    CHECK(MaskKindDisplayName(g_cfg.regions[g_activeRegion]) == L"亮度范围");

    // ResetActiveMaskLayer keeps shape/geometry while resetting flags & adjustments
    g_cfg.regions[g_activeRegion].inverted = true;
    g_cfg.regions[g_activeRegion].visible = false;
    g_cfg.regions[g_activeRegion].temp = 20;
    ResetActiveMaskLayer();
    CHECK(!g_cfg.regions[g_activeRegion].inverted);
    CHECK(g_cfg.regions[g_activeRegion].visible);
    CHECK(g_cfg.regions[g_activeRegion].temp == 0);
    CHECK(g_cfg.regions[g_activeRegion].lumaMin == 0.0);

    CHECK(CreateTypedMaskLayer(MASK_CREATE_BRUSH));
    CHECK(g_regionView == RVIEW_MASK_EDIT && g_maskTarget == MTARGET_BRUSH && IsBrushTool());

    CHECK(CreateTypedMaskLayer(MASK_CREATE_WAND));
    CHECK(g_regionView == RVIEW_MASK_EDIT && g_maskTarget == MTARGET_WAND && IsWandTool());

    // 2. Dynamic window resizing grows canvas monotonically and preserves 16:9
    ReturnToMaskListView();
    CHECK(g_regionView == RVIEW_MASK_LIST);
    g_clientLogW = 780.0f; g_clientLogH = 620.0f;
    ComputeMonitorStrip(); ComputeStudioLayout();
    const float wSmall = g_R.regionCanvas.w;
    CHECK_NEAR(g_R.regionCanvas.w / g_R.regionCanvas.h, 16.0 / 9.0, 0.02);

    g_clientLogW = 1280.0f; g_clientLogH = 860.0f;
    ComputeMonitorStrip(); ComputeStudioLayout();
    const float wLarge = g_R.regionCanvas.w;
    CHECK(wLarge > wSmall + 200.0f);
    CHECK_NEAR(g_R.regionCanvas.w / g_R.regionCanvas.h, 16.0 / 9.0, 0.02);

    // 3. Level 1 popover intercepts clicks cleanly
    g_createMenuMode = CMENU_NEW_MASK;
    ComputeStudioLayout();
    const RectL& itemGrad = g_R.createMenuItem[MASK_CREATE_GRADIENT];
    CHECK(HitTest(itemGrad.x + 12.0f, itemGrad.y + 12.0f) == CTL_CMENU_GRADIENT);
    CHECK(HitTest(g_R.regionCanvas.x + 10.0f, g_R.regionCanvas.y + 10.0f) == CTL_POPOVER_DISMISS);

    // 4. Level 1 eye, edit & per-row delete buttons hit cleanly; Level 2 back & invert hit cleanly
    g_createMenuMode = CMENU_NONE;
    ComputeStudioLayout();
    CHECK(HitTest(g_R.layerEye[0].x + 10.0f, g_R.layerEye[0].y + 10.0f) == CTL_LAYER_EYE_0);
    CHECK(HitTest(g_R.layerEdit[0].x + 12.0f, g_R.layerEdit[0].y + 10.0f) == CTL_LAYER_EDIT_0);
    CHECK(HitTest(g_R.layerDel[0].x + 10.0f, g_R.layerDel[0].y + 10.0f) == CTL_LAYER_DEL_0);
    CHECK(HitTest(g_R.brushDel.x + 10.0f, g_R.brushDel.y + 10.0f) == CTL_BRUSH_DEL);

    EnterMaskEditView(MTARGET_LAYER);
    ComputeStudioLayout();
    CHECK(HitTest(g_R.btnBackMasks.x + 12.0f, g_R.btnBackMasks.y + 10.0f) == CTL_BTN_BACK_MASKS);
    CHECK(HitTest(g_R.chkInvert.x + 12.0f, g_R.chkInvert.y + 10.0f) == CTL_TOGGLE_INVERT);
    CHECK(HitTest(g_R.btnShapeMenu.x + 20.0f, g_R.btnShapeMenu.y + 10.0f) == CTL_BTN_SHAPE_MENU);

    // 5. Deleting down to 0 masks & ClearAllMasks() leave a valid interactive 0-mask state
    ReturnToMaskListView();
    g_brushMask[0] = 200;
    g_cfg.regionBrushEnabled = true;
    g_cfg.regionEnabled = true;
    ClearAllMasks();
    CHECK(g_cfg.regions.empty());
    CHECK(RegionCount() == 0);
    CHECK(!g_cfg.regionBrushEnabled);
    CHECK(!g_cfg.regionEnabled);
    CHECK(!MaskHasInk(g_brushMask));
    ComputeStudioLayout();
    CHECK(g_R.emptyMaskBox.h > 40.0f);
    CHECK(HitTest(g_R.btnCreateMask.x + 20.0f, g_R.btnCreateMask.y + 12.0f) == CTL_BTN_CREATE_MASK);
    // Deleting the single remaining layer also reaches 0 cleanly
    CHECK(CreateTypedMaskLayer(MASK_CREATE_RECT));
    CHECK(RegionCount() == 1);
    CHECK(DeleteRegionAt(0));
    CHECK(RegionCount() == 0);

    // Explicit "regions": [] must stay 0 on reload (aligned with proxy regionsExplicit);
    // malformed non-array "regions" must preserve existing layers.
    {
        Config reloaded;
        reloaded.regions.assign(1, HdrRegion());
        ParseConfigFields("{\"regionEnabled\":false,\"regions\":[]}", reloaded, true);
        CHECK(reloaded.regions.empty());

        Config malformedKeep;
        malformedKeep.regions.assign(1, HdrRegion());
        malformedKeep.regions[0].x = 0.25;
        ParseConfigFields("{\"regions\":123}", malformedKeep, true);
        CHECK(malformedKeep.regions.size() == 1);
        CHECK_NEAR(malformedKeep.regions[0].x, 0.25, 1e-4);

        // Save/reload round-trip with 0 masks keeps 0 masks
        Config emptySrc;
        emptySrc.regions.clear();
        emptySrc.regionEnabled = false;
        std::string savedJson = SerializeConfigBody(emptySrc, true, "  ");
        Config roundTrip;
        roundTrip.regions.assign(1, HdrRegion());
        ParseConfigFields(savedJson, roundTrip, true);
        CHECK(roundTrip.regions.empty());
    }
    // 6. Responsive Tab 0 & Tab 1 layout (narrow 1-col vs wide/maximized 2-col)
    g_activeTab = 0;
    g_wpId = "123456";
    g_wpHasProfile = true;
    g_clientLogW = 500.0f; g_clientLogH = 748.0f;
    ComputeMonitorStrip(); ComputeTab01Layout();
    CHECK(!g_L.wideMode);
    CHECK(g_L.wpPreview.h == 0.0f);
    CHECK(g_L.cardWp.y > g_L.cardLum.y + g_L.cardLum.h);
    CHECK(DynTabBarRect().w <= 460.5f);
    CHECK(HitTest(g_L.toggleHdr.x + 10.0f, g_L.toggleHdr.y + 10.0f) == CTL_TOGGLE_HDR);

    g_clientLogW = 2048.0f; g_clientLogH = 1280.0f;
    ComputeMonitorStrip(); ComputeTab01Layout();
    CHECK(g_L.wideMode);
    CHECK(DynTabBarRect().w <= 720.5f);
    CHECK_NEAR(DynTabBarRect().x + DynTabBarRect().w * 0.5f, 1024.0f, 2.0f);
    CHECK(g_L.cardWp.x > g_L.cardEnhance.x + g_L.cardEnhance.w);
    CHECK(g_L.wpPreview.h > 140.0f);
    CHECK_NEAR(g_L.cardWp.y + g_L.cardWp.h, g_L.cardLum.y + g_L.cardLum.h, 1.5f);
    CHECK(HitTest(g_L.toggleHdr.x + 10.0f, g_L.toggleHdr.y + 10.0f) == CTL_TOGGLE_HDR);
    CHECK(HitTest(g_L.btnSaveProf.x + 20.0f, g_L.btnSaveProf.y + 10.0f) == CTL_BTN_SAVE_PROFILE);

    g_activeTab = 1;
    g_postSubTab = 0;
    ComputeTab01Layout();
    CHECK(g_L.wideMode);
    CHECK(g_L.cardPostCurve.x > g_L.cardPostGrade.x + g_L.cardPostGrade.w);
    CHECK_NEAR(g_L.cardPostLut.y + g_L.cardPostLut.h, g_L.cardPostBloom.y + g_L.cardPostBloom.h, 1.5f);
    // Both Basic Grade and Pro Look controls hit-test simultaneously in wide mode
    CHECK(HitTest(g_L.sliderRolloff.x + 20.0f, g_L.sliderRolloff.y + 10.0f) == CTL_SLIDER_ROLLOFF);
    CHECK(HitTest(g_L.curveToggle.x + 10.0f, g_L.curveToggle.y + 10.0f) == CTL_CURVE_TOGGLE);
    CHECK(HitTest(g_L.sliderBloomStrength.x + 20.0f, g_L.sliderBloomStrength.y + 6.0f) == CTL_SLIDER_BLOOM_STRENGTH);

    // 7. Live slider/curve drag pushes atomic config writes + increments IPC configSeq
    {
        g_activeTab = 0;
        ComputeMonitorStrip(); ComputeTab01Layout();
        g_cfg.contrast = 0.5;
        g_lastDragSave = 0;
        const LONG seq0 = GetPanelLiveConfigSeq();
        const float targetX = g_L.sliderContrast.x + g_L.sliderContrast.w * 0.85f;
        UpdateSliderFromX(CTL_SLIDER_CONTRAST, targetX, true);
        const LONG seq1 = GetPanelLiveConfigSeq();
        CHECK(seq1 == seq0 + 1);
        // Atomic write leaves no leftover .tmp.<pid> file
        const std::wstring tmpPath = ConfigPath() + L".tmp." + std::to_wstring(GetCurrentProcessId());
        CHECK(!FileExistsW(tmpPath));
        // Same position -> value unchanged -> no redundant save/bump
        g_lastDragSave = 0;
        UpdateSliderFromX(CTL_SLIDER_CONTRAST, targetX, true);
        CHECK(GetPanelLiveConfigSeq() == seq1);
        // UI-only brush size slider must NOT bump configSeq
        g_activeTab = 2;
        ComputeMonitorStrip(); ComputeStudioLayout();
        g_lastDragSave = 0;
        UpdateSliderFromX(CTL_SLIDER_BRUSH_SIZE, g_R.sliderBrushSize.x + g_R.sliderBrushSize.w * 0.7f, true);
        CHECK(GetPanelLiveConfigSeq() == seq1);
        // Curve node drag live-saves & bumps configSeq
        g_activeTab = 1;
        ComputeMonitorStrip(); ComputeTab01Layout();
        g_curveDragPoint = 2;
        g_cfg.curvePoints[2] = 0.5;
        g_lastDragSave = 0;
        CurveDragMove(g_L.curveGraph.x + g_L.curveGraph.w * 0.5f, g_L.curveGraph.y + g_L.curveGraph.h * 0.25f);
        CHECK(GetPanelLiveConfigSeq() == seq1 + 1);
        g_curveDragPoint = -1;
    }
}

static void TestOffscreenRenderStability() {
    InitRenderFixture();
    if (g_cfg.regions.size() != 4) return;

    HDC screenDc = GetDC(nullptr);
    CHECK(screenDc != nullptr);
    if (!screenDc) return;
    HDC dstDc = CreateCompatibleDC(screenDc);
    HBITMAP dstBmp = CreateCompatibleBitmap(screenDc, LOGICAL_W_WIDE, LOGICAL_H);
    ReleaseDC(nullptr, screenDc);
    CHECK(dstDc != nullptr && dstBmp != nullptr);
    if (!dstDc || !dstBmp) {
        if (dstBmp) DeleteObject(dstBmp);
        if (dstDc) DeleteDC(dstDc);
        return;
    }
    HGDIOBJ oldBmp = SelectObject(dstDc, dstBmp);
    CHECK(oldBmp != nullptr && oldBmp != HGDI_ERROR);

    // Warm up GDI+/GDI caches and every layout branch before measuring handles.
    for (int i = 0; i < 10; ++i) {
        PrepareRenderCase(i, i);
        RenderPanelToDC(dstDc, CurrentLogicalW(), LogicalH());
    }
    const COLORREF corner = GetPixel(dstDc, 4, 4);
    CHECK(corner != CLR_INVALID);

    GdiFlush();
    const DWORD gdiBefore = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    const DWORD userBefore = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);

    for (int i = 0; i < 200; ++i) {
        PrepareRenderCase(i % 10, i / 10);
        // Exercise DPI font-cache rebuilds mid-stream too (96 -> 144 -> 96).
        g_dpi = (i == 100) ? 144 : 96;
        RenderPanelToDC(dstDc, CurrentLogicalW(), LogicalH());
    }
    g_dpi = 96;

    GdiFlush();
    const DWORD gdiAfter = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    const DWORD userAfter = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    if (gdiAfter != gdiBefore || userAfter != userBefore) {
        std::printf("  GDI handles %lu -> %lu, USER handles %lu -> %lu\n",
                    (unsigned long)gdiBefore, (unsigned long)gdiAfter,
                    (unsigned long)userBefore, (unsigned long)userAfter);
    }
    CHECK(gdiAfter == gdiBefore);
    CHECK(userAfter == userBefore);

    // Ensure explicit cache teardown releases its cached GDI surface cleanly
    // before GdiplusShutdown().
    ReleasePanelRenderCache();
    GdiFlush();
    const DWORD gdiAfterRelease = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    CHECK(gdiAfterRelease <= gdiBefore);

    SelectObject(dstDc, oldBmp);
    DeleteObject(dstBmp);
    DeleteDC(dstDc);
}

// ============================================================ main
int main() {
    std::printf("RTX HDR panel regression tests (isolated temporary data directory)\n");
    if (!SetupIsolatedDataDir()) {
        std::printf("FATAL: could not create an isolated LOCALAPPDATA test directory\n");
        return 1;
    }

    GdiplusStartupInput gsi;
    ULONG_PTR gdipToken = 0;
    const Status gdipStatus = GdiplusStartup(&gdipToken, &gsi, nullptr);
    CHECK(gdipStatus == Ok);

    if (gdipStatus == Ok) {
        std::printf("[1/8] config/profile/global isolation + wallpaper mask switching\n");
        TestWallpaperProfileIsolation();
        TestAutoPromotionToWallpaperProfile();
        TestMaskIsolationAndLoadUndo();
        TestMaskCommitPromotesOutsideMaskTab();
        std::printf("[2/8] multi-monitor partial override preservation\n");
        TestMultiMonitorPartialOverridePreserved();
        std::printf("[3/8] eyedropper + magic wand (connectivity/tolerance/feather/channels)\n");
        TestEyedropperAndMagicWand();
        std::printf("[4/8] 5-point curve consistency (all 256 samples)\n");
        TestCurveConsistency();
        std::printf("[5/8] per-layer visible/inverted flags round-trip\n");
        TestRegionMaskFlags();
        std::printf("[6/8] panel-ui.json window preferences\n");
        TestPanelUiPrefs();
        std::printf("[7/8] hierarchical masking + popover creation + dynamic window resize\n");
        TestHierarchicalMaskingAndDynamicResize();
        std::printf("[8/8] offscreen rendering (200 iterations, GDI/USER handles)\n");
        TestOffscreenRenderStability();
    }

    if (gdipStatus == Ok) GdiplusShutdown(gdipToken);
    RestoreLocalAppDataEnv();
    const bool cleaned = RemoveDirTree(g_tempRoot);
    CHECK(cleaned);
    g_tempRoot.clear();

    std::printf("\n%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
