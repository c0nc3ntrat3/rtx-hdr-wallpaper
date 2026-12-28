// tests/test_proxy.cpp
// Permanent regression tests for the refactored DXGI proxy (phase 1).
//
// White-box build: the proxy .cpp modules are compiled directly into this
// translation unit so the test can be built with a single cl command and
// without the NVIDIA NGX SDK. All GPU rendering runs on the D3D11 WARP
// software adapter; NGX is replaced by tiny stubs.
//
// Coverage:
//   1. src/shared/hdr_math.h          Fritsch-Carlson curve + numeric helpers
//   2. BuildParamsForMonitor         three-level config merge, nested-key
//                                    isolation, clamping, legacy migration
//   3. RegionCB / PostCB layouts     RegionP=1456, PostP=64, P=16, plus
//                                    D3DCompile + reflection of all 8 shaders
//   4. WARP end-to-end rendering     bloom extract soft knee, curve LUT,
//                                    per-layer local colour grade, brush
//                                    exclusion strength, cached RTV lifecycle
//   5. ReloadParamsForState          file-change reload + throttles
//   6. Shared live IPC               layout, compareActive bypass, clean
//                                    shadow-backbuffer BMP capture

#define RTX_IPC_MAPPING_NAME L"Local\\RtxHdrIpcCtrlProxyTestV1"
#include "hdr_math.h"
#include "proxy_internal.h"
#include "proxy_shaders.h"
#include "../src/shared/crash_log.h"

#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <cmath>
#include <cfloat>
#include <limits>
#include <string>
#include <vector>
#include <algorithm>

// The documented single-command test build links only d3d11/d3dcompiler/dxgi/
// dxguid; proxy_config.cpp additionally resolves the CCD / monitor APIs from
// user32, so pull that default library in via pragma.
#pragma comment(lib, "user32.lib")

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
    const double a_ = (double)(actual), e_ = (double)(expected), tol_ = (double)(eps); \
    if (!(std::fabs(a_ - e_) <= tol_)) { \
        ++g_failures; \
        std::printf("  FAIL %s:%d: %s = %.6f, expected %.6f (tol %.6f)\n", \
                    __FILE__, __LINE__, #actual, a_, e_, tol_); \
    } \
} while (0)

// ============================================================ stubs for the proxy modules
bool g_enabled = true;
bool g_hdr10 = false;

static std::wstring g_testDataDir;
static char g_lastHdrLog[1024] = {};

// Scratch-dir backed so tests never touch the real %LOCALAPPDATA%\RtxHdrWallpaper.
// Prefers %TEMP%\rtxhdr_proxy_tests; restricted/sandboxed test hosts may deny
// writes there, in which case a scratch folder next to the test exe is used.
std::wstring DataDir() {
    if (g_testDataDir.empty()) {
        wchar_t tmp[MAX_PATH] = {};
        const DWORD n = GetTempPathW(MAX_PATH, tmp);
        wchar_t longTmp[MAX_PATH] = {};
        const DWORD m = n > 0 ? GetLongPathNameW(tmp, longTmp, MAX_PATH) : 0;
        std::wstring base = (m > 0) ? std::wstring(longTmp, (size_t)m)
                                    : std::wstring(tmp, n > 0 ? (size_t)n : 0);
        if (!base.empty() && base.back() != L'\\') base.push_back(L'\\');
        std::wstring dir = base + L"rtxhdr_proxy_tests";
        if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
            wchar_t exe[MAX_PATH] = {};
            GetModuleFileNameW(nullptr, exe, MAX_PATH);
            std::wstring exeDir = exe;
            const size_t slash = exeDir.find_last_of(L'\\');
            if (slash != std::wstring::npos) exeDir.resize(slash + 1); else exeDir = L".\\";
            dir = exeDir + L"test_proxy_tmp_data";
            CreateDirectoryW(dir.c_str(), nullptr);
        }
        g_testDataDir = dir;
    }
    return g_testDataDir;
}

bool FlagExists(const wchar_t* name) {
    (void)name;
    return false;
}

void HdrLog(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_lastHdrLog, sizeof(g_lastHdrLog), fmt, ap);
    va_end(ap);
}

void QueryWindowsDisplayState(HWND hwnd, bool& hdrOn, double& sdrWhite, bool logChanges) {
    (void)hwnd; (void)hdrOn; (void)sdrWhite; (void)logChanges;
}

// NGX stubs: the proxy treats a null context as "NGX unavailable".
struct NgxHdrContext {};
NgxHdrContext* NgxHdrCreate(ID3D11Device* dev, UINT width, UINT height) {
    (void)dev; (void)width; (void)height;
    return nullptr;
}
void NgxHdrDestroy(NgxHdrContext* ctx) {
    (void)ctx;
}
bool NgxHdrEvaluate(NgxHdrContext* ctx, ID3D11DeviceContext* dc, ID3D11Texture2D* in, ID3D11Texture2D* out,
                    UINT contrast, UINT saturation, UINT middleGray, UINT maxLuminance) {
    (void)ctx; (void)dc; (void)in; (void)out;
    (void)contrast; (void)saturation; (void)middleGray; (void)maxLuminance;
    return false;
}
bool NgxHdrAvailable() { return false; }

#include "../src/proxy/proxy_config.cpp"
#include "../src/proxy/proxy_pipeline.cpp"
#include "../src/proxy/proxy_swapchain.cpp"

// ============================================================ 1. hdr_math.h
static void TestHdrMath() {
    using namespace rtxhdr;
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();

    // ---- numeric safety helpers
    CHECK(ClampF(-1.0f, 0.0f, 1.0f) == 0.0f);
    CHECK(ClampF(0.25f, 0.0f, 1.0f) == 0.25f);
    CHECK(ClampF(2.0f, 0.0f, 1.0f) == 1.0f);
    CHECK(ClampF(qnan, 0.0f, 1.0f) == 0.0f);
    CHECK(ClampF(-inf, -1.0f, 1.0f) == -1.0f);
    CHECK(ClampF(inf, -1.0f, 1.0f) == 1.0f);

    CHECK(ClampD(-5.0, 0.0, 10.0) == 0.0);
    CHECK(ClampD(5.0, 0.0, 10.0) == 5.0);
    CHECK(ClampD(50.0, 0.0, 10.0) == 10.0);
    CHECK(ClampD(std::numeric_limits<double>::quiet_NaN(), 0.0, 10.0) == 0.0);

    CHECK(ClampI(-3, 0, 10) == 0);
    CHECK(ClampI(4, 0, 10) == 4);
    CHECK(ClampI(99, 0, 10) == 10);

    CHECK(ClampToFloat(3.25, 9.0f) == 3.25f);
    CHECK(ClampToFloat(qnan, 9.0f) == 9.0f);
    CHECK(ClampToFloat(inf, 9.0f) == 9.0f);
    CHECK(ClampToFloat(-inf, 9.0f) == 9.0f);
    CHECK(ClampToFloat(1e300, 9.0f) == FLT_MAX);
    CHECK(ClampToFloat(-1e300, 9.0f) == -FLT_MAX);
    CHECK(ClampToFloat(1e300, 9.0f) > 1e38f);

    CHECK(ClampRoundToInt(2.5, 0, 10) == 3);
    CHECK(ClampRoundToInt(2.49, 0, 10) == 2);
    CHECK(ClampRoundToInt(-0.4, 0, 10) == 0);
    CHECK(ClampRoundToInt(-1e300, 0, 10) == 0);
    CHECK(ClampRoundToInt(1e300, 0, 10) == 10);
    CHECK(ClampRoundToInt(std::numeric_limits<double>::quiet_NaN(), 2, 10) == 2);
    CHECK(ClampRoundToInt(10.0, 0, 10) == 10);
    CHECK(ClampRoundToInt(9.99, 0, 10) == 10);
    CHECK(ClampRoundToInt(-3.2, -50, 50) == -3);

    // ---- SanitizeCurvePoints: out-of-order / out-of-range / NaN
    float identity[5] = { 0.0f, 0.25f, 0.50f, 0.75f, 1.0f };
    float idCopy[5];
    memcpy(idCopy, identity, sizeof(identity));
    SanitizeCurvePoints(idCopy);
    CHECK(memcmp(idCopy, identity, sizeof(identity)) == 0);
    CHECK(CurveIsIdentity(identity));

    float nanPts[5] = { qnan, 0.2f, qnan, 0.8f, qnan };
    SanitizeCurvePoints(nanPts);
    CHECK(nanPts[0] == 0.0f);
    CHECK(nanPts[1] == 0.2f);
    CHECK(nanPts[2] == 0.5f);
    CHECK(nanPts[3] == 0.8f);
    CHECK(nanPts[4] == 1.0f);

    float allNan[5] = { qnan, qnan, qnan, qnan, qnan };
    SanitizeCurvePoints(allNan);
    CHECK(memcmp(allNan, identity, sizeof(identity)) == 0);
    CHECK(CurveIsIdentity(allNan));

    // clamp to [0,1], then force non-decreasing
    float messy[5] = { -1.0f, 0.8f, 0.2f, 2.0f, 0.5f };
    SanitizeCurvePoints(messy);
    CHECK(messy[0] == 0.0f && messy[1] == 0.8f && messy[2] == 0.8f && messy[3] == 1.0f && messy[4] == 1.0f);
    for (int i = 1; i < 5; i++) CHECK(messy[i] >= messy[i - 1]);

    // CurveIsIdentity: tolerance 1e-4, NaN => non-identity
    float nearId[5] = { 0.0f, 0.25005f, 0.50f, 0.75f, 1.0f };
    CHECK(CurveIsIdentity(nearId));
    float offId[5] = { 0.0f, 0.251f, 0.50f, 0.75f, 1.0f };
    CHECK(!CurveIsIdentity(offId));
    float badId[5] = { 0.0f, qnan, 0.50f, 0.75f, 1.0f };
    CHECK(!CurveIsIdentity(badId));

    // ---- identity fast path: exact ramp for all 256 entries
    float lut[256];
    BakeCurveLut(identity, lut);
    bool exactRamp = true;
    for (int k = 0; k < 256; k++) {
        if (lut[k] != (float)k / 255.0f) exactRamp = false;
        if (EvalCurvePoint(identity, (float)k / 255.0f) != lut[k]) exactRamp = false;
    }
    CHECK(exactRamp);
    CHECK(lut[0] == 0.0f);
    CHECK(lut[255] == 1.0f);
    CHECK(EvalCurvePoint(identity, 0.123456f) == 0.123456f);

    // ---- non-identity curves: monotone, bounded, LUT == single-point eval
    static const float kCurves[][5] = {
        { 0.0f, 0.10f, 0.50f, 0.90f, 1.0f },   // S-curve
        { 0.0f, 0.50f, 0.50f, 0.50f, 1.0f },   // flat mid section
        { 0.0f, 0.0f, 0.0f, 0.50f, 1.0f },     // crushed shadows
        { 0.0f, 0.20f, 0.20f, 0.20f, 1.0f },   // long flat plateau
        { 0.10f, 0.40f, 0.90f, 0.95f, 1.0f },  // bright lift
        { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f },      // all white
        { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },      // all black
        { 0.0f, 0.49f, 0.50f, 0.51f, 1.0f },   // steep mid slope
    };
    for (size_t ci = 0; ci < sizeof(kCurves) / sizeof(kCurves[0]); ci++) {
        const float* pts = kCurves[ci];
        float san[5];
        memcpy(san, pts, sizeof(san));
        SanitizeCurvePoints(san);
        float curveLut[256];
        BakeCurveLut(pts, curveLut);

        bool monotone = true, inRange = true, matchesEval = true;
        for (int k = 0; k < 256; k++) {
            if (curveLut[k] < 0.0f || curveLut[k] > 1.0f) inRange = false;
            if (k > 0 && curveLut[k] + 1e-6f < curveLut[k - 1]) monotone = false;
            if (EvalCurvePoint(pts, (float)k / 255.0f) != curveLut[k]) matchesEval = false;
        }
        CHECK(monotone);
        CHECK(inRange);
        CHECK(matchesEval);
        CHECK(curveLut[0] == san[0]);
        CHECK(curveLut[255] == san[4]);

        // dense monotonicity of the single-point evaluator (Fritsch-Carlson)
        bool denseMonotone = true;
        float prev = EvalCurvePoint(pts, 0.0f);
        for (int i = 1; i <= 1000; i++) {
            const float v = EvalCurvePoint(pts, (float)i / 1000.0f);
            if (v + 1e-6f < prev) denseMonotone = false;
            if (v < 0.0f || v > 1.0f) inRange = false;
            prev = v;
        }
        CHECK(denseMonotone);
        CHECK(inRange);
        CHECK(prev == curveLut[255]);
    }

    // Analytic spot checks on the flat-mid curve {0, .5, .5, .5, 1}:
    //   segment 0: y0=0, y1=.5, m0=m1=2  ->  H(.5) = .5*.25*2*.125 + .5*.5 = .3125
    //   segment 1 is constant .5.
    {
        static const float flat[5] = { 0.0f, 0.5f, 0.5f, 0.5f, 1.0f };
        CHECK_NEAR(EvalCurvePoint(flat, 0.125f), 0.3125f, 1e-6);
        CHECK_NEAR(EvalCurvePoint(flat, 0.375f), 0.5f, 1e-6);
        CHECK_NEAR(EvalCurvePoint(flat, 0.625f), 0.5f, 1e-6);
        CHECK_NEAR(EvalCurvePoint(flat, 0.875f), 0.6875f, 1e-6);
    }

    // ---- t clamping, dirty input equals sanitized input, LUT boundary precision
    {
        static const float flat[5] = { 0.0f, 0.5f, 0.5f, 0.5f, 1.0f };
        float flatLut[256];
        BakeCurveLut(flat, flatLut);
        CHECK(EvalCurvePoint(flat, -1.0f) == flatLut[0]);
        CHECK(EvalCurvePoint(flat, -inf) == flatLut[0]);
        CHECK(EvalCurvePoint(flat, qnan) == flatLut[0]);
        CHECK(EvalCurvePoint(flat, 2.0f) == flatLut[255]);
        CHECK(EvalCurvePoint(flat, 1e9f) == flatLut[255]);
        CHECK(EvalCurvePoint(flat, 1.0f) == flatLut[255]);

        float dirty[5] = { 0.0f, qnan, 0.5f, 2.0f, 0.75f };
        float clean[5] = { 0.0f, 0.25f, 0.5f, 1.0f, 1.0f };
        float dirtyLut[256], cleanLut[256];
        BakeCurveLut(dirty, dirtyLut);
        BakeCurveLut(clean, cleanLut);
        CHECK(memcmp(dirtyLut, cleanLut, sizeof(dirtyLut)) == 0);
        for (int k = 0; k < 256; k++) {
            if (EvalCurvePoint(dirty, (float)k / 255.0f) != cleanLut[k]) { CHECK(false); break; }
        }

        // First non-trivial LUT entries stay close to the black endpoint.
        static const float bright[5] = { 0.0f, 0.5f, 0.5f, 0.5f, 1.0f };
        float brightLut[256];
        BakeCurveLut(bright, brightLut);
        CHECK(brightLut[0] == 0.0f);
        CHECK(brightLut[1] > 0.0f && brightLut[1] < 0.05f);
        CHECK(brightLut[254] < 1.0f && brightLut[254] > 0.95f);
        CHECK(brightLut[255] == 1.0f);
    }
}

// ============================================================ 2. parameter merge
static void TestParams() {
    static const char* kCfg = R"JSON({
  "hdrEnabled": true,
  "contrast": 0.40, "saturation": 0.45, "middleGrayNits": 42, "peakNits": 1500,
  "postEnabled": true, "highlightRolloff": 30, "shadowLift": -5, "vibrance": 12, "skinProtect": true,
  "lutPath": "C:/lut/base.cube", "lutStrength": 70,
  "whiteBalanceTemp": 10, "whiteBalanceTint": -6,
  "curveEnabled": true, "curvePoints": [0.0, 0.2, 0.55, 0.82, 1.0],
  "bloomStrength": 35, "bloomThreshold": 170, "bloomRadius": 55,
  "regionEnabled": true, "regionBaseHdr": 1, "regionFeather": 3.5, "regionShowBorder": true,
  "regionBrushEnabled": true, "regionBrushStrength": 110, "regionBrushLumaMin": 12,
  "regionBrushExcludeStrength": 65, "regionMaskFile": "base.rhm", "regionMaskRev": 7,
  "regions": [
    { "x": 0.10, "y": 0.20, "w": 0.30, "h": 0.25, "mode": 0, "shape": 1, "angle": 15, "radius": 20,
      "feather": 4, "strength": 130, "lumaMin": 10, "hueEnabled": true, "hueCenter": 120, "hueRange": 40,
      "temp": 12, "contrast": -20, "saturation": 8, "pts": [[0.1,0.1],[0.9,0.1],[0.5,0.9]] }
  ],
  "monitors": {
    "Monitor1": {
      "contrast": 0.70, "bloomStrength": 50, "whiteBalanceTemp": 22,
      "curvePoints": [0.0, 0.30, 0.50, 0.70, 1.0],
      "regionBrushExcludeStrength": 45, "regionBrushStrength": 130, "regionBrushLumaMin": 33,
      "hdrEnabled": false,
      "unknownNested": { "saturation": 0.99, "shadowLift": 44, "bloomThreshold": 290, "regions": [ {"temp": 50} ] },
      "regions": [
        { "x": 0.5, "y": 0.0, "w": 0.5, "h": 1.0, "mode": 0, "shape": 0, "strength": 100,
          "temp": 25, "contrast": 5, "saturation": -10 }
      ]
    },
    "Monitor2": {
      "saturation": 0.80, "postEnabled": false, "whiteBalanceTint": 55,
      "bloomThreshold": 50, "bloomRadius": 500, "regionFeather": -4
    }
  }
})JSON";
    static const char* kProf = R"JSON({
  "431960": {},
  "123456": {
    "contrast": 0.90, "hdrEnabled": false, "vibrance": 25, "bloomRadius": 80,
    "regionBrushExcludeStrength": 88, "curvePoints": [0.05, 0.25, 0.5, 0.75, 0.95], "skinProtect": false,
    "nested": { "contrast": 0.11, "shadowLift": 49 },
    "regions": [
      { "x": 0.0, "y": 0.0, "w": 0.25, "h": 0.25, "mode": 1, "feather": 6,
        "temp": -15, "contrast": 30, "saturation": 40 }
    ]
  }
})JSON";

    // ---- level 1: top-level config.json only
    Params p = BuildParamsForMonitor(kCfg, "", "", "", -1);
    CHECK(p.hdrEnabled == 1);
    CHECK(p.wpHdrEnabled == 1);
    CHECK(p.contrast == 0.40);
    CHECK(p.saturation == 0.45);
    CHECK(p.middleGray == 42.0);
    CHECK(p.peak == 1500.0);
    CHECK(p.postEnabled == 1);
    CHECK(p.highlightRolloff == 30.0);
    CHECK(p.shadowLift == -5.0);
    CHECK(p.vibrance == 12.0);
    CHECK(p.skinProtect == 1);
    CHECK(p.lutPath == "C:/lut/base.cube");
    CHECK(p.lutStrength == 70.0);
    CHECK(p.whiteBalanceTemp == 10);
    CHECK(p.whiteBalanceTint == -6);
    CHECK(p.curveEnabled == 1);
    CHECK(p.curvePoints[0] == 0.0f);
    CHECK(p.curvePoints[1] == 0.2f);
    CHECK(p.curvePoints[2] == 0.55f);
    CHECK(p.curvePoints[3] == 0.82f);
    CHECK(p.curvePoints[4] == 1.0f);
    CHECK(p.bloomStrength == 35);
    CHECK(p.bloomThreshold == 170);
    CHECK(p.bloomRadius == 55);
    CHECK(p.regionEnabled == 1);
    CHECK(p.regionBaseHdr == 1);
    CHECK(p.regionFeather == 3.5);
    CHECK(p.regionShowBorder == 1);
    CHECK(p.regionBrushEnabled == 1);
    CHECK(p.regionBrushStrength == 110.0);
    CHECK(p.regionBrushLumaMin == 12.0);
    CHECK(p.regionBrushExcludeStrength == 65.0);
    CHECK(p.regionMaskFile == "base.rhm");
    CHECK(p.regionMaskRev == 7);
    CHECK(p.regions.size() == 1);
    if (p.regions.size() == 1) {
        const HdrRegion& r = p.regions[0];
        CHECK_NEAR(r.x, 0.10f, 1e-6f); CHECK_NEAR(r.y, 0.20f, 1e-6f);
        CHECK_NEAR(r.w, 0.30f, 1e-6f); CHECK_NEAR(r.h, 0.25f, 1e-6f);
        CHECK(r.mode == 0); CHECK(r.shape == 1);
        CHECK_NEAR(r.angle, 15.0f, 1e-5f); CHECK_NEAR(r.radius, 20.0f, 1e-5f);
        CHECK_NEAR(r.feather, 4.0f, 1e-5f); CHECK(!r.featherInherit);
        CHECK_NEAR(r.strength, 130.0f, 1e-5f); CHECK_NEAR(r.lumaMin, 10.0f, 1e-5f);
        CHECK(r.hueEnabled == 1);
        CHECK_NEAR(r.hueCenter, 120.0f, 1e-5f); CHECK_NEAR(r.hueRange, 40.0f, 1e-5f);
        CHECK_NEAR(r.temp, 12.0f, 1e-5f); CHECK_NEAR(r.contrast, -20.0f, 1e-5f);
        CHECK_NEAR(r.saturation, 8.0f, 1e-5f);
        CHECK(r.pts.size() == 6);
        if (r.pts.size() == 6) {
            CHECK_NEAR(r.pts[0], 0.1f, 1e-6f); CHECK_NEAR(r.pts[1], 0.1f, 1e-6f);
            CHECK_NEAR(r.pts[4], 0.5f, 1e-6f); CHECK_NEAR(r.pts[5], 0.9f, 1e-6f);
        }
    }

    // ---- level 2: config.json["monitors"]["Monitor1"] overrides top-level
    Params m1 = BuildParamsForMonitor(kCfg, "Monitor1", kProf, "777777", -1);
    CHECK(m1.hdrEnabled == 0);                 // monitor-level hdrEnabled override applies
    CHECK(m1.wpHdrEnabled == 1);               // unknown wallpaper id => enabled
    CHECK(m1.contrast == 0.70);                // monitor beats top-level
    CHECK(m1.bloomStrength == 50);
    CHECK(m1.whiteBalanceTemp == 22);
    CHECK(m1.whiteBalanceTint == -6);          // inherited from top-level
    CHECK(m1.curvePoints[0] == 0.0f);
    CHECK(m1.curvePoints[1] == 0.30f);
    CHECK(m1.curvePoints[2] == 0.50f);
    CHECK(m1.curvePoints[3] == 0.70f);
    CHECK(m1.curvePoints[4] == 1.0f);
    CHECK(m1.regionBrushExcludeStrength == 45.0);
    CHECK(m1.regionBrushStrength == 130.0);
    CHECK(m1.regionBrushLumaMin == 33.0);
    // nested keys inside the Monitor1 block must NOT leak to top-level fields
    CHECK(m1.saturation == 0.45);
    CHECK(m1.shadowLift == -5.0);
    CHECK(m1.bloomThreshold == 170);
    CHECK(m1.postEnabled == 1);
    CHECK(m1.regions.size() == 1);
    if (m1.regions.size() == 1) {
        CHECK(m1.regions[0].temp == 25.0f);
        CHECK(m1.regions[0].contrast == 5.0f);
        CHECK(m1.regions[0].saturation == -10.0f);
        CHECK(m1.regions[0].featherInherit);    // omitted feather => inherit regionFeather
        CHECK(m1.regions[0].feather == 0.0f);
        CHECK_NEAR(m1.regions[0].x, 0.5f, 1e-6f);
        CHECK_NEAR(m1.regions[0].w, 0.5f, 1e-6f);
        CHECK(m1.regions[0].hueCenter == 180.0f);
        CHECK(m1.regions[0].strength == 100.0f);
    }

    // unknown monitor key falls back to top-level only
    Params m9 = BuildParamsForMonitor(kCfg, "Monitor9", kProf, "", -1);
    CHECK(m9.contrast == 0.40);
    CHECK(m9.hdrEnabled == 1);
    CHECK(m9.bloomStrength == 35);

    // Monitor2 clamping of integer/enum fields
    Params m2 = BuildParamsForMonitor(kCfg, "Monitor2", "", "", -1);
    CHECK(m2.saturation == 0.80);
    CHECK(m2.postEnabled == 0);
    CHECK(m2.whiteBalanceTint == 50);          // 55 -> clamp 50
    CHECK(m2.bloomThreshold == 100);           // 50 -> clamp 100
    CHECK(m2.bloomRadius == 100);              // 500 -> clamp 100
    CHECK(m2.regionFeather == 0.0);            // -4 -> clamp 0
    CHECK(m2.hdrEnabled == 1);                 // inherited

    // ---- level 3: wallpaper profile beats monitor and top-level
    Params pm = BuildParamsForMonitor(kCfg, "Monitor1", kProf, "123456", -1);
    CHECK(pm.hdrEnabled == 0);                 // profile hdrEnabled is ignored (master only)
    CHECK(pm.wpHdrEnabled == 1);
    CHECK(pm.contrast == 0.90);                // profile > monitor > top-level
    CHECK(pm.vibrance == 25.0);
    CHECK(pm.bloomRadius == 80);
    CHECK(pm.regionBrushExcludeStrength == 88.0);
    CHECK(pm.curvePoints[0] == 0.05f);
    CHECK(pm.curvePoints[1] == 0.25f);
    CHECK(pm.curvePoints[2] == 0.50f);
    CHECK(pm.curvePoints[3] == 0.75f);
    CHECK(pm.curvePoints[4] == 0.95f);
    CHECK(pm.skinProtect == 0);
    CHECK(pm.postEnabled == 1);
    CHECK(pm.shadowLift == -5.0);              // nested profile "shadowLift" ignored
    CHECK(pm.bloomStrength == 50);             // inherited from monitor
    CHECK(pm.whiteBalanceTemp == 22);          // inherited from monitor
    CHECK(pm.regions.size() == 1);
    if (pm.regions.size() == 1) {
        CHECK(pm.regions[0].mode == 1);
        CHECK(pm.regions[0].temp == -15.0f);
        CHECK(pm.regions[0].contrast == 30.0f);
        CHECK(pm.regions[0].saturation == 40.0f);
        CHECK(pm.regions[0].feather == 6.0f);
        CHECK(!pm.regions[0].featherInherit);
        CHECK_NEAR(pm.regions[0].w, 0.25f, 1e-6f);
    }

    // wallpapers.json switch: known == 0 disables HDR for that wallpaper only
    Params off = BuildParamsForMonitor(kCfg, "Monitor1", kProf, "123456", 0);
    CHECK(off.wpHdrEnabled == 0);
    CHECK(off.contrast == 0.90);
    Params knownOn = BuildParamsForMonitor("{}", "", "", "", 1);
    CHECK(knownOn.wpHdrEnabled == 1);
    CHECK(knownOn.contrast == 0.50);
    CHECK(knownOn.hdrEnabled == 1);
    CHECK_NEAR(knownOn.curvePoints[2], 0.50f, 0.0f);

    // ---- nesting isolation: local layer fields never act as global fields
    {
        Params nested;
        ApplyParamsFromJson(
            "{\"nested\":{\"contrast\":0.99,\"saturation\":0.11},"
            "\"regions\":[{\"contrast\":50,\"saturation\":50,\"strength\":150,\"hdrEnabled\":false}]}",
            nested, true);
        CHECK(nested.contrast == 0.50);
        CHECK(nested.saturation == 0.50);
        CHECK(nested.hdrEnabled == 1);
        CHECK(nested.regionEnabled == 0);
        CHECK(nested.regions.size() == 1);
        if (nested.regions.size() == 1) {
            CHECK(nested.regions[0].contrast == 50.0f);
            CHECK(nested.regions[0].saturation == 50.0f);
            CHECK(nested.regions[0].strength == 150.0f);
        }
    }

    // ---- clamping of out-of-range values
    {
        static const char* kClamp = R"JSON({
  "whiteBalanceTemp": -999, "whiteBalanceTint": 999,
  "bloomStrength": 250, "bloomThreshold": 20, "bloomRadius": 5,
  "regionBrushStrength": 500, "regionBrushLumaMin": -10, "regionBrushExcludeStrength": 250,
  "regionFeather": 100, "regionMaskRev": 1e30,
  "curvePoints": [0.9, 0.1, 0.5, 0.2, 1.4],
  "regions": [
    { "x": -5, "y": 2, "w": 0.01, "h": 5, "mode": 9, "shape": 8, "angle": 900, "radius": 500,
      "feather": 99, "strength": 999, "lumaMin": 999, "hueCenter": 999, "hueRange": 1,
      "temp": 80, "contrast": -80, "saturation": 20,
      "pts": [[2,2],[0.5,-1],[0.5,0.5]] },
    { "x": 0.1, "mode": 2, "strength": 500, "regions": [ {"x": 0.9, "temp": 50} ] }
  ],
  "monitors": { "Monitor1": { "regions": [], "nested": { "bloomStrength": 99 } } }
})JSON";
        Params c = BuildParamsForMonitor(kClamp, "Monitor1", "", "", -1);
        CHECK(c.whiteBalanceTemp == -50);
        CHECK(c.whiteBalanceTint == 50);
        CHECK(c.bloomStrength == 100);
        CHECK(c.bloomThreshold == 100);
        CHECK(c.bloomRadius == 10);
        CHECK(c.regionBrushStrength == 150.0);
        CHECK(c.regionBrushLumaMin == 0.0);
        CHECK(c.regionBrushExcludeStrength == 100.0);
        CHECK(c.regionFeather == 20.0);
        CHECK(c.regionMaskRev == 2147483647);
        // curve: clamp => {.9,.1,.5,.2,1.0} then monotone => {.9,.9,.9,.9,1.0}
        CHECK(c.curvePoints[0] == 0.9f);
        CHECK(c.curvePoints[1] == 0.9f);
        CHECK(c.curvePoints[2] == 0.9f);
        CHECK(c.curvePoints[3] == 0.9f);
        CHECK(c.curvePoints[4] == 1.0f);
        // Monitor1 override carries regions: [] -> list replaced by empty (no stale layers)
        CHECK(c.regions.empty());
    }
    {
        Params c;
        ApplyParamsFromJson(
            "{\"regions\":["
            "{\"x\":-5,\"y\":2,\"w\":0.01,\"h\":5,\"mode\":9,\"shape\":8,\"angle\":900,\"radius\":500,"
            "\"feather\":99,\"strength\":999,\"lumaMin\":999,\"hueCenter\":999,\"hueRange\":1,"
            "\"temp\":80,\"contrast\":-80,\"saturation\":20,"
            "\"pts\":[[2,2],[0.5,-1],[0.5,0.5]]},"
            "{\"x\":0.1,\"mode\":2,\"strength\":500,\"regions\":[{\"x\":0.9}]}"
            "]}",
            c, true);
        CHECK(c.regions.size() == 2);
        if (c.regions.size() == 2) {
            const HdrRegion& a = c.regions[0];
            CHECK(a.x == 0.0f); CHECK(a.y == 0.0f);
            CHECK(a.w == 0.02f); CHECK(a.h == 1.0f);
            CHECK(a.mode == 2);              // 9 -> clamp 2 (dim, max strength 80)
            CHECK(a.shape == 3);             // 8 -> clamp 3 (polygon)
            CHECK(a.angle == 180.0f);
            CHECK(a.radius == 100.0f);
            CHECK(a.feather == 20.0f); CHECK(!a.featherInherit);
            CHECK(a.strength == 80.0f);      // mode 2 caps at 80
            CHECK(a.lumaMin == 95.0f);
            CHECK(a.hueCenter == 360.0f);
            CHECK(a.hueRange == 5.0f);
            CHECK(a.temp == 50.0f);
            CHECK(a.contrast == -50.0f);
            CHECK(a.saturation == 20.0f);
            CHECK(a.pts.size() == 6);        // three finite vertices kept (clamped to [0,1])
            if (a.pts.size() == 6) {
                CHECK(a.pts[0] == 1.0f && a.pts[1] == 1.0f);
                CHECK(a.pts[2] == 0.5f && a.pts[3] == 0.0f);
                CHECK(a.pts[4] == 0.5f && a.pts[5] == 0.5f);
            }
            const HdrRegion& b = c.regions[1];
            CHECK(b.mode == 2);
            CHECK(b.shape == 0);
            CHECK(b.strength == 80.0f);      // dim mode cap, 500 -> 80
            CHECK(b.x == 0.1f);
            CHECK(b.temp == 0.0f);           // nested "regions" ignored
            CHECK(b.pts.empty());
        }
    }

    // ---- curvePoints parsing: partial arrays keep the linear default tail
    {
        Params cp;
        ApplyParamsFromJson("{\"curvePoints\":[0.1, 0.2]}", cp, true);
        CHECK(cp.curvePoints[0] == 0.1f);
        CHECK(cp.curvePoints[1] == 0.2f);
        CHECK(cp.curvePoints[2] == 0.50f);
        CHECK(cp.curvePoints[3] == 0.75f);
        CHECK(cp.curvePoints[4] == 1.0f);

        Params empty;
        ApplyParamsFromJson("{\"curvePoints\":[]}", empty, true);
        CHECK(memcmp(empty.curvePoints, Params{}.curvePoints, sizeof(empty.curvePoints)) == 0);

        Params missing;
        ApplyParamsFromJson("{\"curveEnabled\":true}", missing, true);
        CHECK(missing.curvePoints[0] == 0.0f && missing.curvePoints[1] == 0.25f &&
              missing.curvePoints[2] == 0.50f && missing.curvePoints[3] == 0.75f &&
              missing.curvePoints[4] == 1.0f);
        CHECK(rtxhdr::CurveIsIdentity(missing.curvePoints));
    }

    // ---- polygon fallback: fewer than 3 valid vertices => diamond in bbox
    {
        Params pg;
        ApplyParamsFromJson(
            "{\"regions\":[{\"shape\":3,\"x\":0.2,\"y\":0.2,\"w\":0.4,\"h\":0.4,\"pts\":[[0.1,0.1]]}]}",
            pg, true);
        CHECK(pg.regions.size() == 1);
        if (pg.regions.size() == 1) {
            const HdrRegion& r = pg.regions[0];
            CHECK(r.shape == 3);
            CHECK(r.pts.size() == 8);
            if (r.pts.size() == 8) {
                CHECK_NEAR(r.pts[0], 0.4f, 1e-6f); CHECK_NEAR(r.pts[1], 0.2f, 1e-6f); // top
                CHECK_NEAR(r.pts[2], 0.6f, 1e-6f); CHECK_NEAR(r.pts[3], 0.4f, 1e-6f); // right
                CHECK_NEAR(r.pts[4], 0.4f, 1e-6f); CHECK_NEAR(r.pts[5], 0.6f, 1e-6f); // bottom
                CHECK_NEAR(r.pts[6], 0.2f, 1e-6f); CHECK_NEAR(r.pts[7], 0.4f, 1e-6f); // left
            }
        }
    }

    // ---- gradient geometry: x+w > 1 is allowed, w/h may reach 0
    {
        Params pg;
        ApplyParamsFromJson("{\"regions\":[{\"shape\":2,\"x\":0.8,\"y\":0.9,\"w\":0.5,\"h\":0.2}]}", pg, true);
        CHECK(pg.regions.size() == 1);
        if (pg.regions.size() == 1) {
            CHECK_NEAR(pg.regions[0].x, 0.8f, 1e-6f);
            CHECK_NEAR(pg.regions[0].y, 0.9f, 1e-6f);
            CHECK_NEAR(pg.regions[0].w, 0.5f, 1e-6f);
            CHECK_NEAR(pg.regions[0].h, 0.2f, 1e-6f);
        }
    }

    // ---- v1 regionInvert -> v2 regionBaseHdr migration
    {
        Params v1a;
        ApplyParamsFromJson(
            "{\"regionInvert\":true,\"regions\":[{\"x\":0,\"y\":0,\"w\":0.5,\"h\":1,\"mode\":0},"
            "{\"x\":0.5,\"y\":0,\"w\":0.5,\"h\":1,\"mode\":2}]}",
            v1a, true);
        CHECK(v1a.regionInvert == 1);
        CHECK(v1a.regionBaseHdr == 1);
        CHECK(v1a.regions.size() == 2);
        if (v1a.regions.size() == 2) {
            CHECK(v1a.regions[0].mode == 1);
            CHECK(v1a.regions[1].mode == 1);
        }

        Params v1b;
        ApplyParamsFromJson("{\"regionInvert\":false,\"regions\":[{\"mode\":2}]}", v1b, true);
        CHECK(v1b.regionInvert == 0);
        CHECK(v1b.regionBaseHdr == 0);
        CHECK(v1b.regions.size() == 1 && v1b.regions[0].mode == 2);

        // explicit regionBaseHdr wins over legacy regionInvert
        Params v2;
        ApplyParamsFromJson(
            "{\"regionBaseHdr\":false,\"regionInvert\":true,\"regions\":[{\"x\":0,\"y\":0,\"w\":0.5,\"h\":1,\"mode\":0}]}",
            v2, true);
        CHECK(v2.regionBaseHdr == 0);
        CHECK(v2.regionInvert == 1);
        CHECK(v2.regions.size() == 1 && v2.regions[0].mode == 0);
    }

    // ---- boolean/number parse robustness (missing, wrong type, trailing junk)
    {
        Params rb;
        ApplyParamsFromJson(
            "{\"hdrEnabled\":\"yes\",\"postEnabled\":1,\"skinProtect\":0,\"regionEnabled\":false,"
            "\"contrast\":1e999,\"whiteBalanceTemp\":12.6,\"regionMaskRev\":-3}",
            rb, true);
        CHECK(rb.hdrEnabled == 1);      // wrong type ignored -> default
        CHECK(rb.postEnabled == 1);
        CHECK(rb.skinProtect == 0);
        CHECK(rb.regionEnabled == 0);
        CHECK(rb.contrast == 0.50);     // non-finite number rejected -> default
        CHECK(rb.whiteBalanceTemp == 13); // round to nearest
        CHECK(rb.regionMaskRev == 0);   // negative -> clamp 0
    }

    // ---- per-layer visible / inverted flags (true/false/1/0 + backwards-compatible defaults)
    {
        Params vf;
        ApplyParamsFromJson(
            "{\"regions\":["
            "{\"x\":0.0,\"y\":0.0,\"w\":0.5,\"h\":1.0},"
            "{\"x\":0.0,\"y\":0.0,\"w\":0.5,\"h\":1.0,\"visible\":false,\"inverted\":true},"
            "{\"x\":0.0,\"y\":0.0,\"w\":0.5,\"h\":1.0,\"visible\":1,\"inverted\":0},"
            "{\"x\":0.0,\"y\":0.0,\"w\":0.5,\"h\":1.0,\"visible\":0,\"inverted\":1},"
            "{\"x\":0.0,\"y\":0.0,\"w\":0.5,\"h\":1.0,\"visible\":\"no\",\"inverted\":null}"
            "]}", vf, true);
        CHECK(vf.regions.size() == 5);
        if (vf.regions.size() == 5) {
            CHECK(vf.regions[0].visible && !vf.regions[0].inverted); // omitted => defaults
            CHECK(!vf.regions[1].visible && vf.regions[1].inverted);
            CHECK(vf.regions[2].visible && !vf.regions[2].inverted); // numeric 1/0
            CHECK(!vf.regions[3].visible && vf.regions[3].inverted);
            CHECK(vf.regions[4].visible && !vf.regions[4].inverted); // wrong types => defaults
        }
        // SanitizeHdrRegion must preserve both flags.
        HdrRegion in;
        in.visible = false; in.inverted = true;
        const HdrRegion san = SanitizeHdrRegion(in);
        CHECK(!san.visible && san.inverted);
    }
}

// ============================================================ 3. cbuffers + shader compile/reflection
static bool CheckCbVariables(ID3D11ShaderReflectionConstantBuffer* cb, const char* cbName) {
    struct Expect { const char* name; UINT offset; UINT size; };
    static const Expect kP[] = {
        { "g_white", 0, 4 }, { "g_peak", 4, 4 }, { "g_contrast", 8, 4 }, { "g_saturation", 12, 4 },
    };
    static const Expect kPost[] = {
        { "g_pp0", 0, 16 }, { "g_pp1", 16, 16 }, { "g_pp2", 32, 16 }, { "g_pp3", 48, 16 },
    };
    static const Expect kRegion[] = {
        { "g_regMeta", 0, 16 }, { "g_regScreen", 16, 16 }, { "g_regBrush", 32, 16 },
        { "g_regRects", 48, 128 }, { "g_regStyle", 176, 128 }, { "g_regEffect", 304, 128 },
        { "g_regHue", 432, 128 }, { "g_regPolyPts", 560, 768 }, { "g_regColor", 1328, 128 },
    };
    const Expect* table = nullptr;
    size_t count = 0;
    if (strcmp(cbName, "P") == 0) { table = kP; count = sizeof(kP) / sizeof(kP[0]); }
    else if (strcmp(cbName, "PostP") == 0) { table = kPost; count = sizeof(kPost) / sizeof(kPost[0]); }
    else if (strcmp(cbName, "RegionP") == 0) { table = kRegion; count = sizeof(kRegion) / sizeof(kRegion[0]); }
    else return false;

    D3D11_SHADER_BUFFER_DESC bd{};
    if (FAILED(cb->GetDesc(&bd))) return false;
    // D3DCompile strips unused members from a cbuffer's reflection list, so
    // validate every surviving variable's offset/size against the C++ layout
    // and require at least one active member.
    if (bd.Variables == 0) return false;
    for (UINT i = 0; i < bd.Variables; i++) {
        ID3D11ShaderReflectionVariable* v = cb->GetVariableByIndex(i);
        if (!v) return false;
        D3D11_SHADER_VARIABLE_DESC vd{};
        if (FAILED(v->GetDesc(&vd))) return false;
        const Expect* found = nullptr;
        for (size_t e = 0; e < count; e++) {
            if (vd.Name && strcmp(vd.Name, table[e].name) == 0) { found = &table[e]; break; }
        }
        if (!found) {
            std::printf("  cbuffer %s: unexpected reflected variable %s\n", cbName, vd.Name ? vd.Name : "?");
            return false;
        }
        if (vd.StartOffset != found->offset || vd.Size != found->size) {
            std::printf("  cbuffer %s variable %s: offset %u size %u, expected %u/%u\n",
                        cbName, found->name, vd.StartOffset, vd.Size, found->offset, found->size);
            return false;
        }
    }
    return true;
}

static void TestShaderLayouts() {
    // C++ side layout guarantees (compile-time; mirrored by runtime reflection below)
    static_assert(sizeof(RegionCB) == 1456, "RegionCB must be 1456 bytes");
    static_assert(sizeof(PostCB) == 64, "PostCB must be 64 bytes");
    static_assert(kBaseCbBytes == 16, "base cbuffer P must be 16 bytes");
    static_assert(sizeof(RegionCB) == 91 * 16, "RegionCB must be 91 float4");
    static_assert(sizeof(PostCB) == 4 * 16, "PostCB must be 4 float4");
    static_assert(offsetof(RegionCB, meta) == 0, "g_regMeta slot");
    static_assert(offsetof(RegionCB, screen) == 16, "g_regScreen slot");
    static_assert(offsetof(RegionCB, brush) == 32, "g_regBrush slot");
    static_assert(offsetof(RegionCB, rects) == 48, "g_regRects slot");
    static_assert(offsetof(RegionCB, style) == 176, "g_regStyle slot");
    static_assert(offsetof(RegionCB, effect) == 304, "g_regEffect slot");
    static_assert(offsetof(RegionCB, hue) == 432, "g_regHue slot");
    static_assert(offsetof(RegionCB, polyPts) == 560, "g_regPolyPts slot");
    static_assert(offsetof(RegionCB, color) == 1328, "g_regColor slot");
    static_assert(offsetof(PostCB, pp0) == 0, "g_pp0 slot");
    static_assert(offsetof(PostCB, pp1) == 16, "g_pp1 slot");
    static_assert(offsetof(PostCB, pp2) == 32, "g_pp2 slot");
    static_assert(offsetof(PostCB, pp3) == 48, "g_pp3 slot");

    const std::string src = GetShadersHlsl();
    CHECK(src.size() > 10000);
    CHECK(src.find("PSBloomExtract") != std::string::npos);
    CHECK(src.find("PSPostProcess") != std::string::npos);
    CHECK(std::string(kShadersHlslPartA).find("VSMain") != std::string::npos);
    CHECK(std::string(kShadersHlslPartB).find("PSBloomBlurV") != std::string::npos);

    struct Entry {
        const char* name;
        const char* target;
        const char* required[3];
        int requiredCount;
    };
    static const Entry kEntries[] = {
        { "VSMain",        "vs_5_0", { nullptr, nullptr, nullptr }, 0 },
        { "PSCopy",        "ps_5_0", { nullptr, nullptr, nullptr }, 0 },
        { "PSNeutral",     "ps_5_0", { "P", nullptr, nullptr }, 1 },
        { "PSHdrFallback", "ps_5_0", { "P", "PostP", "RegionP" }, 3 },
        { "PSPostProcess", "ps_5_0", { "PostP", "RegionP", nullptr }, 2 },
        { "PSBloomExtract","ps_5_0", { "PostP", nullptr, nullptr }, 1 },
        { "PSBloomBlurH",  "ps_5_0", { "PostP", "RegionP", nullptr }, 2 },
        { "PSBloomBlurV",  "ps_5_0", { "PostP", "RegionP", nullptr }, 2 },
    };

    for (size_t ei = 0; ei < sizeof(kEntries) / sizeof(kEntries[0]); ei++) {
        const Entry& e = kEntries[ei];
        ID3DBlob* blob = nullptr;
        ID3DBlob* err = nullptr;
        // WARNINGS_ARE_ERRORS: any HLSL warning fails this CHECK.
        const HRESULT hr = D3DCompile(src.data(), src.size(), "rtxhdr", nullptr, nullptr, e.name, e.target,
                                      D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, &blob, &err);
        const bool compiled = SUCCEEDED(hr) && blob != nullptr;
        ++g_checks;
        if (!compiled) {
            ++g_failures;
            std::printf("  FAIL shader %s (%s) compile hr=0x%08lX\n", e.name, e.target, (unsigned long)hr);
            if (err) std::printf("  %.*s\n", (int)err->GetBufferSize(), (const char*)err->GetBufferPointer());
        } else if (err && err->GetBufferSize() > 1) {
            // A non-fatal warning blob (should not happen with WARNINGS_ARE_ERRORS).
            ++g_failures;
            std::printf("  FAIL shader %s emitted warnings: %.*s\n", e.name, (int)err->GetBufferSize(), (const char*)err->GetBufferPointer());
        }
        if (err) err->Release();
        if (!compiled) { if (blob) blob->Release(); continue; }

        ID3D11ShaderReflection* refl = nullptr;
        const HRESULT rhr = D3DReflect(blob->GetBufferPointer(), blob->GetBufferSize(), IID_ID3D11ShaderReflection, (void**)&refl);
        CHECK(SUCCEEDED(rhr) && refl != nullptr);
        if (refl) {
            D3D11_SHADER_DESC sd{};
            CHECK(SUCCEEDED(refl->GetDesc(&sd)));

            bool seenP = false, seenPost = false, seenRegion = false;
            for (UINT bi = 0; bi < sd.ConstantBuffers; bi++) {
                ID3D11ShaderReflectionConstantBuffer* cb = refl->GetConstantBufferByIndex(bi);
                D3D11_SHADER_BUFFER_DESC bd{};
                CHECK(cb != nullptr && SUCCEEDED(cb->GetDesc(&bd)));
                const std::string name = bd.Name;

                UINT expectSize = 0, expectSlot = 0;
                if (name == "P") { expectSize = 16; expectSlot = 0; seenP = true; }
                else if (name == "PostP") { expectSize = sizeof(PostCB); expectSlot = 1; seenPost = true; }
                else if (name == "RegionP") { expectSize = sizeof(RegionCB); expectSlot = 2; seenRegion = true; }
                else {
                    ++g_checks; ++g_failures;
                    std::printf("  FAIL shader %s: unexpected constant buffer '%s'\n", e.name, name.c_str());
                    continue;
                }
                ++g_checks;
                if (bd.Type != D3D_CT_CBUFFER || bd.Size != expectSize) {
                    ++g_failures;
                    std::printf("  FAIL shader %s cbuffer %s: size %u type %d, expected %u/%d\n",
                                e.name, name.c_str(), bd.Size, (int)bd.Type, expectSize, (int)D3D_CT_CBUFFER);
                }
                D3D11_SHADER_INPUT_BIND_DESC bind{};
                const HRESULT bhr = refl->GetResourceBindingDescByName(bd.Name, &bind);
                ++g_checks;
                if (FAILED(bhr) || bind.Type != D3D_SIT_CBUFFER || bind.BindPoint != expectSlot) {
                    ++g_failures;
                    std::printf("  FAIL shader %s cbuffer %s: bind point %u type %d, expected %u (cbuffer)\n",
                                e.name, name.c_str(), bind.BindPoint, (int)bind.Type, expectSlot);
                }
                ++g_checks;
                if (!CheckCbVariables(cb, bd.Name)) ++g_failures;
            }
            for (int ri = 0; ri < e.requiredCount; ri++) {
                const char* req = e.required[ri];
                const bool seen = (strcmp(req, "P") == 0) ? seenP : (strcmp(req, "PostP") == 0) ? seenPost : seenRegion;
                ++g_checks;
                if (!seen) {
                    ++g_failures;
                    std::printf("  FAIL shader %s: required cbuffer %s was optimized away\n", e.name, req);
                }
            }
            refl->Release();
        }
        blob->Release();
    }
}

// ============================================================ 4. WARP rendering helpers
template <typename T>
static void SafeRelease(T*& p) {
    if (p) { p->Release(); p = nullptr; }
}

static ID3D11Texture2D* CreateTex2D(ID3D11Device* dev, UINT w, UINT h, DXGI_FORMAT fmt, UINT bindFlags) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = fmt;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = bindFlags;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &tex))) return nullptr;
    return tex;
}

static unsigned short FloatToHalfBits(float f) {
    unsigned int bits = 0;
    memcpy(&bits, &f, sizeof(bits));
    const unsigned int sign = (bits >> 16) & 0x8000u;
    const unsigned int exp = (bits >> 23) & 0xFFu;
    const unsigned int mant = bits & 0x7FFFFFu;
    if (exp == 0) return (unsigned short)sign;              // zero / denormal -> signed zero
    const int he = (int)exp - 127 + 15;
    if (he >= 0x1F) return (unsigned short)(sign | 0x7C00u); // overflow -> inf
    if (he <= 0) return (unsigned short)sign;                // underflow -> signed zero
    return (unsigned short)(sign | ((unsigned int)he << 10) | (mant >> 13));
}

static void Upload16f(ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, UINT w, UINT h,
                      float r, float g, float b, float a = 1.0f) {
    const unsigned short hr = FloatToHalfBits(r), hg = FloatToHalfBits(g);
    const unsigned short hb = FloatToHalfBits(b), ha = FloatToHalfBits(a);
    std::vector<unsigned short> data((size_t)w * h * 4);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        data[i * 4 + 0] = hr; data[i * 4 + 1] = hg; data[i * 4 + 2] = hb; data[i * 4 + 3] = ha;
    }
    ctx->UpdateSubresource(tex, 0, nullptr, data.data(), w * 4 * sizeof(unsigned short), 0);
}

static void UploadRgba8(ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, UINT w, UINT h,
                        unsigned char r, unsigned char g, unsigned char b) {
    std::vector<unsigned char> data((size_t)w * h * 4);
    for (size_t i = 0; i < (size_t)w * h; i++) {
        data[i * 4 + 0] = r; data[i * 4 + 1] = g; data[i * 4 + 2] = b; data[i * 4 + 3] = 255;
    }
    ctx->UpdateSubresource(tex, 0, nullptr, data.data(), w * 4, 0);
}

static bool Readback16f(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex, std::vector<float>& out) {
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = td.Width;
    sd.Height = td.Height;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.Format = td.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* stg = nullptr;
    if (FAILED(dev->CreateTexture2D(&sd, nullptr, &stg)) || !stg) return false;
    ctx->CopyResource(stg, tex);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m))) { stg->Release(); return false; }
    out.assign((size_t)td.Width * td.Height * 4, 0.0f);
    for (UINT y = 0; y < td.Height; y++) {
        const unsigned short* p = (const unsigned short*)((const unsigned char*)m.pData + (size_t)y * m.RowPitch);
        for (UINT x = 0; x < td.Width * 4; x++) {
            out[(size_t)y * td.Width * 4 + x] = HalfToFloat(p[x]);
        }
    }
    ctx->Unmap(stg, 0);
    stg->Release();
    return true;
}

static const float* PixelAt(const std::vector<float>& img, UINT w, UINT x, UINT y) {
    return &img[((size_t)y * w + x) * 4];
}

static float SrgbToLinearF(float c) {
    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

static float LumaF(float r, float g, float b) {
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

static void CheckPixelNear(const char* what, const float* px, float er, float eg, float eb, float tol) {
    ++g_checks;
    const bool ok = std::fabs(px[0] - er) <= tol * (1.0f + std::fabs(er)) &&
                    std::fabs(px[1] - eg) <= tol * (1.0f + std::fabs(eg)) &&
                    std::fabs(px[2] - eb) <= tol * (1.0f + std::fabs(eb));
    if (!ok) {
        ++g_failures;
        std::printf("  FAIL %s: got (%.4f, %.4f, %.4f), expected (%.4f, %.4f, %.4f) tol %.4f\n",
                    what, px[0], px[1], px[2], er, eg, eb, tol);
    }
}

// Minimal mirror of the EvalHdrStrength() shader helper for expected values.
static float EvalHdrStrengthF(float sdrLin, float hdrCol, float strength, float peakW) {
    const float s = std::max(strength, 0.0f);
    if (s <= 1.0f) return sdrLin + (hdrCol - sdrLin) * s;
    return std::min(hdrCol + std::max(hdrCol - sdrLin, 0.0f) * ((s - 1.0f) * 1.4f), peakW);
}

// Mirror of the per-layer local colour grade shader helper (single channel).
static void RegionLocalColorCpu(float& r, float& g, float& b, float lcT, float lcC, float lcS, float sdrW) {
    if (std::max(std::max(std::fabs(lcT), std::fabs(lcC)), std::fabs(lcS)) < 1e-4f) return;
    if (std::fabs(lcT) > 1e-4f) {
        float gr = 1.0f + lcT * 0.18f, gg = 1.0f, gb = 1.0f - lcT * 0.18f;
        const float norm = std::max(LumaF(gr, gg, gb), 1e-4f);
        gr /= norm; gg /= norm; gb /= norm;
        r *= gr; g *= gg; b *= gb;
    }
    if (std::fabs(lcC) > 1e-4f) {
        const float pivot = std::max(sdrW * 0.5f, 1e-3f);
        const float slope = 1.0f + lcC * 0.75f;
        r = std::max((r - pivot) * slope + pivot, 0.0f);
        g = std::max((g - pivot) * slope + pivot, 0.0f);
        b = std::max((b - pivot) * slope + pivot, 0.0f);
    }
    if (std::fabs(lcS) > 1e-4f) {
        const float y = LumaF(r, g, b);
        const float s = 1.0f + lcS;
        r = std::max(y + (r - y) * s, 0.0f);
        g = std::max(y + (g - y) * s, 0.0f);
        b = std::max(y + (b - y) * s, 0.0f);
    }
}

static float SampleCurveLutLinear(const float lut[256], float t) {
    t = rtxhdr::ClampF(t, 0.0f, 1.0f);
    float pos = t * 256.0f - 0.5f;
    if (pos < 0.0f) pos = 0.0f;
    if (pos > 255.0f) pos = 255.0f;
    int i0 = (int)pos;
    if (i0 > 254) i0 = 254;
    const float f = pos - (float)i0;
    return lut[i0] * (1.0f - f) + lut[i0 + 1] * f;
}

struct Gpu {
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;

    bool Init() {
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        const HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                             D3D11_SDK_VERSION, &dev, &fl, &ctx);
        if (FAILED(hr) || !dev || !ctx) {
            std::printf("  D3D11CreateDevice(WARP) failed hr=0x%08lX\n", (unsigned long)hr);
            SafeRelease(ctx);
            SafeRelease(dev);
            return false;
        }
        return true;
    }
    ~Gpu() {
        SafeRelease(ctx);
        SafeRelease(dev);
    }
};

// One WARP fixture: real compiled proxy shaders/resources via
// EnsureProcessingResources() plus a readable FP16 target ("realBack").
struct PipeFixture {
    Gpu gpu;
    ScState s;
    ID3D11Texture2D* realBack = nullptr;
    UINT W = 64, H = 64;

    bool Init(UINT w, UINT h) {
        W = w;
        H = h;
        if (!gpu.Init()) return false;
        s.dev = gpu.dev;
        s.dev->AddRef();
        s.ctx = gpu.ctx;
        s.ctx->AddRef();
        s.hwnd = nullptr;
        s.winHdrEnabled = true;
        s.winSdrWhiteNits = 80.0;
        if (!EnsureProcessingResources(&s, W, H, DXGI_FORMAT_R16G16B16A16_FLOAT)) {
            std::printf("  EnsureProcessingResources failed: %s\n", g_lastHdrLog);
            return false;
        }
        // SDR shadow texture normally created by EnsureShadowBuffer().
        s.shadowTex = CreateTex2D(s.dev, W, H, DXGI_FORMAT_R8G8B8A8_UNORM,
                                  D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
        if (!s.shadowTex || FAILED(s.dev->CreateShaderResourceView(s.shadowTex, nullptr, &s.shadowSrv))) {
            std::printf("  shadow texture setup failed\n");
            return false;
        }
        s.shadowW = W;
        s.shadowH = H;
        s.shadowFmt = DXGI_FORMAT_R8G8B8A8_UNORM;
        // Stand-in for a real swap-chain back buffer.
        realBack = CreateTex2D(s.dev, W, H, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET);
        if (!realBack) {
            std::printf("  realBack texture setup failed\n");
            return false;
        }
        s.params = Params{};
        return true;
    }

    ~PipeFixture() {
        ReleaseProcessingResources(&s);
        ReleaseShadowBuffer(&s);
        SafeRelease(realBack);
        SafeRelease(s.ctx);
        SafeRelease(s.dev);
    }
};

static bool RenderPostToRealBack(ScState* s, ID3D11Texture2D* target, bool postActive) {
    D3D11StateGuard guard(s->ctx);
    return RunPostProcessToRealBack(s, target, guard, postActive);
}

// ---- 4a. PSBloomExtract soft-knee threshold
static float BloomExtractExpected(float v, float sdrW, float thresholdPct) {
    const float threshold = sdrW * rtxhdr::ClampF(thresholdPct / 100.0f, 1.0f, 3.0f);
    const float knee = std::max(threshold * 0.5f, 1e-3f);
    const float over = std::max(v - threshold, 0.0f);
    const float soft = rtxhdr::ClampF(over / knee, 0.0f, 1.0f);
    const float kw = soft * soft * (3.0f - 2.0f * soft);
    const float contrib = over * kw / std::max(v, 1e-5f);
    return std::max(v * contrib, 0.0f);
}

static void TestBloomExtract(PipeFixture& f) {
    ScState& s = f.s;
    const UINT N = 8;
    ID3D11Texture2D* in = CreateTex2D(f.gpu.dev, N, N, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_SHADER_RESOURCE);
    ID3D11Texture2D* out = CreateTex2D(f.gpu.dev, N, N, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET);
    CHECK(in != nullptr && out != nullptr);
    if (!in || !out) { SafeRelease(in); SafeRelease(out); return; }
    ID3D11ShaderResourceView* inSrv = nullptr;
    ID3D11RenderTargetView* outRtv = nullptr;
    CHECK(SUCCEEDED(f.gpu.dev->CreateShaderResourceView(in, nullptr, &inSrv)) && inSrv);
    CHECK(SUCCEEDED(f.gpu.dev->CreateRenderTargetView(out, nullptr, &outRtv)) && outRtv);
    if (!inSrv || !outRtv) { SafeRelease(inSrv); SafeRelease(outRtv); SafeRelease(in); SafeRelease(out); return; }

    struct Case { float whiteNits; int thresholdPct; float v; };
    static const Case kCases[] = {
        {  80.0f, 150, 1.00f }, // below threshold 1.5
        {  80.0f, 150, 1.50f }, // exactly at threshold -> zero
        {  80.0f, 150, 1.875f }, // knee halfway (soft=0.5, weight=0.5)
        {  80.0f, 150, 2.25f }, // knee top (soft=1, weight=1)
        {  80.0f, 150, 4.00f }, // fully above knee: out = v - threshold
        {  80.0f, 100, 2.00f }, // threshold 1.0
        {  80.0f, 250, 3.00f }, // threshold 2.5
        { 160.0f, 150, 2.00f }, // threshold scales with sdrWhite: 2*1.5=3.0 -> zero
        { 160.0f, 150, 4.00f }, // over=1.0, knee=1.5 -> soft=0.667
        { 160.0f, 150, 6.00f }, // over=3.0, knee=1.5 -> soft=1 -> out=3.0
    };
    for (size_t i = 0; i < sizeof(kCases) / sizeof(kCases[0]); i++) {
        const Case& c = kCases[i];
        Upload16f(f.gpu.ctx, in, N, N, c.v, c.v, c.v);
        s.winSdrWhiteNits = c.whiteNits;
        s.params = Params{};
        s.params.postEnabled = 1;
        s.params.bloomStrength = 100;
        s.params.bloomThreshold = c.thresholdPct;
        s.params.bloomRadius = 50;
        FillPostCb(&s);

        {
            D3D11StateGuard guard(s.ctx);
            guard.SetCleanFullscreenState(f.W, f.H);
            if (s.rsNoCull) s.ctx->RSSetState(s.rsNoCull);
            D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)N, (float)N, 0.0f, 1.0f };
            s.ctx->RSSetViewports(1, &vp);
            s.ctx->OMSetRenderTargets(1, &outRtv, nullptr);
            s.ctx->VSSetShader(s.vs, nullptr, 0);
            s.ctx->PSSetShader(s.psBloomExtract, nullptr, 0);
            ID3D11ShaderResourceView* srvs[6] = { inSrv, nullptr, nullptr, nullptr, nullptr, nullptr };
            s.ctx->PSSetShaderResources(0, 6, srvs);
            s.ctx->PSSetSamplers(0, 1, &s.smp);
            ID3D11Buffer* cbs[3] = { s.cb, s.postCb, s.regionCb };
            s.ctx->PSSetConstantBuffers(0, 3, cbs);
            s.ctx->Draw(3, 0);
        }

        std::vector<float> img;
        CHECK(Readback16f(f.gpu.dev, f.gpu.ctx, out, img));
        if (img.empty()) continue;
        const float* px = PixelAt(img, N, N / 2, N / 2);
        const float sdrW = c.whiteNits / 80.0f;
        const float expected = BloomExtractExpected(c.v, sdrW, (float)c.thresholdPct);
        char label[128];
        std::snprintf(label, sizeof(label), "bloom extract white=%.0f th=%d v=%.3f", c.whiteNits, c.thresholdPct, c.v);
        CheckPixelNear(label, px, expected, expected, expected, 4e-3f);
        CHECK_NEAR(px[3], 1.0f, 1e-3f);
        if (i == 0 || i == 1 || i == 7) CHECK(px[0] == 0.0f && px[1] == 0.0f && px[2] == 0.0f);
    }

    // document the expected values themselves (guards against a wrong oracle)
    CHECK_NEAR(BloomExtractExpected(1.875f, 1.0f, 150.0f), 0.1875f, 1e-6f);
    CHECK_NEAR(BloomExtractExpected(2.25f, 1.0f, 150.0f), 0.75f, 1e-6f);
    CHECK_NEAR(BloomExtractExpected(4.0f, 1.0f, 150.0f), 2.5f, 1e-6f);
    CHECK_NEAR(BloomExtractExpected(6.0f, 2.0f, 150.0f), 3.0f, 1e-6f);

    SafeRelease(inSrv);
    SafeRelease(outRtv);
    SafeRelease(in);
    SafeRelease(out);
}

// ---- 4b. full post process: identity, curve LUT, region local grade, RTV cache
static void TestPostProcess(PipeFixture& f) {
    ScState& s = f.s;
    const UINT W = f.W, H = f.H;
    std::vector<float> img;

    // (1) neutral post pass is a pass-through
    s.winSdrWhiteNits = 80.0;
    s.params = Params{};
    s.params.postEnabled = 1;
    Upload16f(s.ctx, s.outTex, W, H, 1.2f, 0.6f, 0.3f);
    CHECK(RenderPostToRealBack(&s, f.realBack, true));
    CHECK(Readback16f(s.dev, s.ctx, f.realBack, img));
    if (!img.empty()) {
        const float* px = PixelAt(img, W, W / 2, H / 2);
        CheckPixelNear("neutral post pass-through", px, 1.2f, 0.6f, 0.3f, 3e-3f);
    }

    // RTV cache is populated after the first render and reused on the next one.
    CHECK(s.cachedRtvs[0].rtv != nullptr);
    CHECK(s.cachedRtvs[0].tex == f.realBack);
    ID3D11RenderTargetView* firstRtv = s.cachedRtvs[0].rtv;
    int used = 0;
    for (int i = 0; i < kMaxCachedRtvs; i++) if (s.cachedRtvs[i].rtv) used++;
    CHECK(used == 1);
    {
        D3D11StateGuard guard(s.ctx);
        CHECK(RunPostProcessToRealBack(&s, f.realBack, guard, true));
    }
    CHECK(s.cachedRtvs[0].rtv == firstRtv);
    used = 0;
    for (int i = 0; i < kMaxCachedRtvs; i++) if (s.cachedRtvs[i].rtv) used++;
    CHECK(used == 1);

    // (2) 5-point curve LUT
    {
        s.params = Params{};
        s.params.postEnabled = 1;
        s.params.curveEnabled = 1;
        static const float kPts[5] = { 0.0f, 0.18f, 0.42f, 0.78f, 1.0f };
        memcpy(s.params.curvePoints, kPts, sizeof(kPts));
        EnsureCurveLut(&s);
        CHECK(s.curveSrv != nullptr);
        CHECK(s.curveKeyValid);

        const float inR = 1.0f, inG = 0.7f, inB = 0.4f;
        Upload16f(s.ctx, s.outTex, W, H, inR, inG, inB);
        CHECK(RenderPostToRealBack(&s, f.realBack, true));
        CHECK(Readback16f(s.dev, s.ctx, f.realBack, img));

        float lut[256];
        rtxhdr::BakeCurveLut(kPts, lut);
        const float sdrW = (float)(s.winSdrWhiteNits / 80.0);
        const float peakW = std::max((float)(s.params.peak / 80.0), sdrW * 1.2f);
        const float y = LumaF(inR, inG, inB);
        const float denom = std::max(std::log2(1.0f + peakW / sdrW * 4.0f), 1e-5f);
        const float t = rtxhdr::ClampF(std::log2(1.0f + y / sdrW * 4.0f) / denom, 0.0f, 1.0f);
        const float tNew = SampleCurveLutLinear(lut, t);
        const float yNew = std::max(std::pow(2.0f, tNew * denom) - 1.0f, 0.0f) * sdrW * 0.25f;
        const float scale = yNew / y;
        if (!img.empty()) {
            const float* px = PixelAt(img, W, W / 2, H / 2);
            CheckPixelNear("5-point curve LUT", px, inR * scale, inG * scale, inB * scale, 6e-3f);
            CHECK(std::fabs(px[0] - inR) > 0.05f); // curve is definitely active
        }

        // changing the points re-bakes the 1D LUT
        s.params.curvePoints[1] = 0.35f;
        EnsureCurveLut(&s);
        CHECK(s.curveKeyValid);
        CHECK(s.curveKey[1] == 0.35f);

        // identity curve => exact fast path, output unchanged
        static const float kIdentity[5] = { 0.0f, 0.25f, 0.50f, 0.75f, 1.0f };
        memcpy(s.params.curvePoints, kIdentity, sizeof(kIdentity));
        Upload16f(s.ctx, s.outTex, W, H, inR, inG, inB);
        CHECK(RenderPostToRealBack(&s, f.realBack, true));
        CHECK(Readback16f(s.dev, s.ctx, f.realBack, img));
        if (!img.empty()) {
            const float* px = PixelAt(img, W, W / 2, H / 2);
            CheckPixelNear("identity curve pass-through", px, inR, inG, inB, 3e-3f);
        }

        // disabled curve => shader skips the LUT even if it was baked before
        s.params.curveEnabled = 0;
        Upload16f(s.ctx, s.outTex, W, H, inR, inG, inB);
        CHECK(RenderPostToRealBack(&s, f.realBack, true));
        CHECK(Readback16f(s.dev, s.ctx, f.realBack, img));
        if (!img.empty()) {
            const float* px = PixelAt(img, W, W / 2, H / 2);
            CheckPixelNear("disabled curve pass-through", px, inR, inG, inB, 3e-3f);
        }
    }

    // (3) per-layer local colour grade inside a left-half region (baseHdr = 1)
    {
        const float hdrCol[3] = { 1.0f, 0.6f, 0.3f };
        HdrRegion region;
        region.x = 0.0f; region.y = 0.0f; region.w = 0.5f; region.h = 1.0f;
        region.mode = 0; region.shape = 0; region.strength = 100.0f;
        region.featherInherit = false; region.feather = 0.0f; region.radius = 0.0f;

        s.params = Params{};
        s.params.regionEnabled = 1;
        s.params.regionBaseHdr = 1;
        s.params.regionFeather = 0.0;
        s.params.regions.push_back(region);
        UploadRgba8(s.ctx, s.shadowTex, W, H, 128, 128, 128);
        Upload16f(s.ctx, s.outTex, W, H, hdrCol[0], hdrCol[1], hdrCol[2]);

        // zero local grade => both halves equal the ungraded HDR colour
        CHECK(RenderPostToRealBack(&s, f.realBack, false));
        CHECK(Readback16f(s.dev, s.ctx, f.realBack, img));
        if (!img.empty()) {
            CheckPixelNear("region zero-grade left", PixelAt(img, W, W / 4, H / 2), hdrCol[0], hdrCol[1], hdrCol[2], 4e-3f);
            CheckPixelNear("region zero-grade right", PixelAt(img, W, 3 * W / 4, H / 2), hdrCol[0], hdrCol[1], hdrCol[2], 4e-3f);
        }

        // local temp=+20, contrast=+15, saturation=-25 (percent)
        s.params.regions[0].temp = 20.0f;
        s.params.regions[0].contrast = 15.0f;
        s.params.regions[0].saturation = -25.0f;
        CHECK(RenderPostToRealBack(&s, f.realBack, false));
        CHECK(Readback16f(s.dev, s.ctx, f.realBack, img));
        float er = hdrCol[0], eg = hdrCol[1], eb = hdrCol[2];
        RegionLocalColorCpu(er, eg, eb, 20.0f / 50.0f, 15.0f / 50.0f, -25.0f / 50.0f, 1.0f);
        if (!img.empty()) {
            const float* left = PixelAt(img, W, W / 4, H / 2);
            const float* right = PixelAt(img, W, 3 * W / 4, H / 2);
            CheckPixelNear("region local grade left", left, er, eg, eb, 8e-3f);
            CheckPixelNear("region local grade right untouched", right, hdrCol[0], hdrCol[1], hdrCol[2], 4e-3f);
            CHECK(std::fabs(left[0] - hdrCol[0]) + std::fabs(left[1] - hdrCol[1]) + std::fabs(left[2] - hdrCol[2]) > 0.05f);
        }
    }
}

// ---- 4b2. real bloom chain (EnsureBloom + RunBloomPasses) feeding PSPostProcess
static void TestBloomPipeline(PipeFixture& f) {
    ScState& s = f.s;
    const UINT W = f.W, H = f.H;
    std::vector<float> img;

    s.winSdrWhiteNits = 80.0;
    s.params = Params{};
    s.params.postEnabled = 1;
    s.params.bloomStrength = 100;
    s.params.bloomThreshold = 150;
    s.params.bloomRadius = 50;
    Upload16f(s.ctx, s.outTex, W, H, 3.0f, 3.0f, 3.0f);
    UploadRgba8(s.ctx, s.shadowTex, W, H, 128, 128, 128); // unused (regions off) but keep valid

    s.bloomUsed = false;
    bool bloomOk = false;
    {
        D3D11StateGuard guard(s.ctx);
        bloomOk = RunBloomPasses(&s, guard, true);
    }
    CHECK(bloomOk);
    if (bloomOk) {
        CHECK(s.bloomUsed == false); // set by WrapperProcessFrame from the return value
        s.bloomUsed = true;
        CHECK(s.bloomTexA != nullptr && s.bloomTexB != nullptr);
        CHECK(s.bloomSrvA != nullptr && s.bloomSrvB != nullptr);
        CHECK(s.bloomRtvA != nullptr && s.bloomRtvB != nullptr);
        CHECK(s.bloomW == std::max(W / 4u, 16u));
        CHECK(s.bloomH == std::max(H / 4u, 16u));
    }
    CHECK(RenderPostToRealBack(&s, f.realBack, true));
    CHECK(Readback16f(s.dev, s.ctx, f.realBack, img));
    if (!img.empty()) {
        const float* px = PixelAt(img, W, W / 2, H / 2);
        // Uniform 3.0 input: extract yields 1.5, the separable Gaussian keeps a
        // uniform field at ~1.5, and PSPostProcess adds glow * bloomStrength * 0.65.
        CheckPixelNear("bloom composite", px, 3.0f + 1.5f * 0.65f, 3.0f + 1.5f * 0.65f, 3.0f + 1.5f * 0.65f, 2e-2f);
        CHECK(px[0] > 3.5f);
    }

    // With bloomStrength == 0 the glow must not be added even though bloom resources exist.
    s.params.bloomStrength = 0;
    s.bloomUsed = true; // stale flag must be harmless: pp2.w == 0 disables the composite
    CHECK(RenderPostToRealBack(&s, f.realBack, true));
    CHECK(Readback16f(s.dev, s.ctx, f.realBack, img));
    if (!img.empty()) {
        const float* px = PixelAt(img, W, W / 2, H / 2);
        CheckPixelNear("bloom disabled composite", px, 3.0f, 3.0f, 3.0f, 4e-3f);
    }
    s.bloomUsed = false;
}

// ---- 4b3. RunShaderToRealBack (neutral sRGB -> linear scRGB) through the cached RTV
static void TestNeutralPass(PipeFixture& f) {
    ScState& s = f.s;
    const UINT W = f.W, H = f.H;
    s.winSdrWhiteNits = 80.0;
    s.params = Params{};
    UploadRgba8(s.ctx, s.shadowTex, W, H, 128, 128, 128);
    {
        D3D11StateGuard guard(s.ctx);
        RunShaderToRealBack(&s, f.realBack, s.psNeutral, 1.0f, 100.0f, 0.5f, 0.5f, guard);
    }
    std::vector<float> img;
    CHECK(Readback16f(s.dev, s.ctx, f.realBack, img));
    if (!img.empty()) {
        const float expected = SrgbToLinearF(128.0f / 255.0f); // white = 1.0 => sdrW = 1.0
        const float* px = PixelAt(img, W, W / 4, H / 2);
        CheckPixelNear("neutral shader sRGB->linear", px, expected, expected, expected, 5e-3f);
        CHECK(expected > 0.21f && expected < 0.22f);
    }
    // The neutral path must reuse the same cached RTV as the post-process path.
    CHECK(s.cachedRtvs[0].tex == f.realBack && s.cachedRtvs[0].rtv != nullptr);
}

// ---- 4c. freehand brush: R channel (HDR enhance weight) and G channel (SDR exclude strength)
static void TestBrushMask(PipeFixture& f) {
    ScState& s = f.s;
    const UINT W = f.W, H = f.H;
    const float hdrCol[3] = { 2.0f, 1.0f, 0.5f };
    const float sdrLin = SrgbToLinearF(128.0f / 255.0f); // sdrW = 1.0

    // 8x8 RG8: left 4 columns R=255,G=0 (HDR enhance weight); right 4 columns R=0,G=255 (exclude weight).
    unsigned char pixels[8 * 8 * 2];
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            const size_t i = ((size_t)y * 8 + x) * 2;
            if (x < 4) { pixels[i] = 255; pixels[i + 1] = 0; }
            else { pixels[i] = 0; pixels[i + 1] = 255; }
        }
    }
    D3D11_TEXTURE2D_DESC td{};
    td.Width = 8; td.Height = 8; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_IMMUTABLE; td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = pixels;
    init.SysMemPitch = 8 * 2;
    ReleaseBrushMask(&s);
    CHECK(SUCCEEDED(s.dev->CreateTexture2D(&td, &init, &s.brushTex)) && s.brushTex);
    if (s.brushTex) CHECK(SUCCEEDED(s.dev->CreateShaderResourceView(s.brushTex, nullptr, &s.brushSrv)) && s.brushSrv);
    CHECK(s.brushSrv != nullptr);
    if (!s.brushSrv) return;

    HdrRegion tiny; // top-left patch only; sampled pixels are far away from it
    tiny.x = 0.0f; tiny.y = 0.0f; tiny.w = 0.02f; tiny.h = 0.02f;
    tiny.mode = 0; tiny.shape = 0; tiny.strength = 100.0f;
    tiny.featherInherit = false; tiny.feather = 0.0f;

    s.winSdrWhiteNits = 80.0;
    s.params = Params{};
    s.params.regionEnabled = 1;
    s.params.regionBaseHdr = 1;
    s.params.regionFeather = 0.0;
    s.params.regions.push_back(tiny);
    Upload16f(s.ctx, s.outTex, W, H, hdrCol[0], hdrCol[1], hdrCol[2]);
    UploadRgba8(s.ctx, s.shadowTex, W, H, 128, 128, 128);

    struct Case { int brushEnabled; int brushStrengthPct; int excludePct; };
    static const Case kCases[] = {
        { 1, 100, 100 }, // exclude fully: right = sdrLin, left = hdrCol
        { 1, 100,  40 }, // exclude 40%: right = lerp(hdrCol, sdrLin, 0.4)
        { 1, 100,   0 }, // exclude off: right stays hdrCol
        { 0, 100, 100 }, // brush disabled: no R/G effect at all
        { 1,  50, 100 }, // R channel at 50% strength: left = lerp(sdrLin, hdrCol, 0.5)
        { 1, 150, 100 }, // R channel boosted (>100%)
    };
    const float peakW = std::max((float)(s.params.peak / 80.0), 1.2f);
    for (size_t i = 0; i < sizeof(kCases) / sizeof(kCases[0]); i++) {
        const Case& c = kCases[i];
        s.params.regionBrushEnabled = c.brushEnabled;
        s.params.regionBrushStrength = c.brushStrengthPct;
        s.params.regionBrushLumaMin = 0.0;
        s.params.regionBrushExcludeStrength = c.excludePct;
        std::vector<float> img;
        CHECK(RenderPostToRealBack(&s, f.realBack, false));
        CHECK(Readback16f(s.dev, s.ctx, f.realBack, img));
        if (img.empty()) continue;
        const float* left = PixelAt(img, W, W / 4, H / 2);
        const float* right = PixelAt(img, W, 3 * W / 4, H / 2);

        const float sBr = (float)c.brushStrengthPct / 100.0f;
        const float sEx = c.brushEnabled ? (float)c.excludePct / 100.0f : 0.0f;
        // left: R weight = 1 -> cur = hdrBrush; G = 0 -> no exclusion
        const float expLeft[3] = {
            c.brushEnabled ? EvalHdrStrengthF(sdrLin, hdrCol[0], sBr, peakW) : hdrCol[0],
            c.brushEnabled ? EvalHdrStrengthF(sdrLin, hdrCol[1], sBr, peakW) : hdrCol[1],
            c.brushEnabled ? EvalHdrStrengthF(sdrLin, hdrCol[2], sBr, peakW) : hdrCol[2],
        };
        // right: R weight = 0 -> no enhance blend; G = 1 -> exclude blend by exclude strength
        const float expRight[3] = {
            hdrCol[0] + (sdrLin - hdrCol[0]) * sEx,
            hdrCol[1] + (sdrLin - hdrCol[1]) * sEx,
            hdrCol[2] + (sdrLin - hdrCol[2]) * sEx,
        };
        char label[128];
        std::snprintf(label, sizeof(label), "brush case %zu left", i);
        CheckPixelNear(label, left, expLeft[0], expLeft[1], expLeft[2], 8e-3f);
        std::snprintf(label, sizeof(label), "brush case %zu right", i);
        CheckPixelNear(label, right, expRight[0], expRight[1], expRight[2], 8e-3f);
    }
    // specific qualitative expectations for the default 100%/100% case
    CHECK(sdrLin > 0.21f && sdrLin < 0.22f);
    ReleaseBrushMask(&s);
}

// ---- 4e. per-layer visible / inverted: RegionCB flags (0..3) + WARP compositing
static void TestRegionFlags(PipeFixture& f) {
    ScState& s = f.s;
    const UINT W = f.W, H = f.H;
    std::vector<float> img;
    const float hdrCol[3] = { 2.0f, 1.0f, 0.5f };
    const float sdrLin = SrgbToLinearF(128.0f / 255.0f); // sdrW = 1.0
    const float dim = 0.2f * sdrLin;                     // mode 2 strength 80% => sdrLin * 0.2

    s.winSdrWhiteNits = 80.0;
    s.params = Params{};
    s.params.regionEnabled = 1;
    s.params.regionBaseHdr = 1;
    s.params.regionFeather = 0.0;
    s.params.regionShowBorder = 1;
    s.params.regions.clear();

    static const bool kFlags[4][2] = {
        { true,  false }, // 0: visible, not inverted
        { false, false }, // 1: hidden
        { true,  true  }, // 2: visible, inverted
        { false, true  }, // 3: hidden + inverted
    };
    for (int i = 0; i < 4; ++i) {
        HdrRegion r;
        r.x = 0.0f; r.y = 0.0f; r.w = 0.5f; r.h = 1.0f;
        r.mode = 2; r.shape = 0; r.strength = 80.0f;
        r.featherInherit = false; r.feather = 0.0f;
        r.visible = kFlags[i][0];
        r.inverted = kFlags[i][1];
        s.params.regions.push_back(r);
    }
    FillRegionCb(&s, false);

    // Read the uploaded RegionP back through a staging buffer to verify the bitmask.
    D3D11_BUFFER_DESC sd{};
    sd.ByteWidth = sizeof(RegionCB);
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Buffer* stg = nullptr;
    CHECK(SUCCEEDED(s.dev->CreateBuffer(&sd, nullptr, &stg)) && stg);
    if (!stg) return;
    s.ctx->CopyResource(stg, s.regionCb);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (SUCCEEDED(s.ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m))) {
        RegionCB cb{};
        memcpy(&cb, m.pData, sizeof(cb));
        for (int i = 0; i < 4; ++i) {
            const float expected = (kFlags[i][0] ? 0.0f : 1.0f) + (kFlags[i][1] ? 2.0f : 0.0f);
            CHECK_NEAR(cb.color[i][3], expected, 0.0f);
        }
        for (int i = 4; i < 8; ++i) CHECK_NEAR(cb.color[i][3], 0.0f, 0.0f);
        s.ctx->Unmap(stg, 0);
    } else {
        CHECK(false);
    }
    SafeRelease(stg);

    UploadRgba8(s.ctx, s.shadowTex, W, H, 128, 128, 128);
    Upload16f(s.ctx, s.outTex, W, H, hdrCol[0], hdrCol[1], hdrCol[2]);
    const float br = SrgbToLinearF(96.0f / 255.0f);
    const float bg = SrgbToLinearF(165.0f / 255.0f);
    const float bb = SrgbToLinearF(250.0f / 255.0f); // mode 2 border colour (#60A5FA)

    auto render = [&]() -> bool {
        return RenderPostToRealBack(&s, f.realBack, false) &&
               Readback16f(s.dev, s.ctx, f.realBack, img) && !img.empty();
    };
    s.params.regions.resize(1);

    // (a) visible=true, inverted=false: left half dimmed, right untouched, border drawn.
    s.params.regions[0].visible = true;
    s.params.regions[0].inverted = false;
    CHECK(render());
    if (!img.empty()) {
        CheckPixelNear("visible layer inside", PixelAt(img, W, W / 4, H / 2), dim, dim, dim, 5e-3f);
        CheckPixelNear("visible layer outside", PixelAt(img, W, 3 * W / 4, H / 2),
                       hdrCol[0], hdrCol[1], hdrCol[2], 4e-3f);
        CheckPixelNear("visible layer border", PixelAt(img, W, W / 2 - 1, H / 2), br, bg, bb, 5e-3f);
    }

    // (b) visible=false: no dim on either side and no border on the wallpaper.
    s.params.regions[0].visible = false;
    CHECK(render());
    if (!img.empty()) {
        CheckPixelNear("hidden layer inside", PixelAt(img, W, W / 4, H / 2),
                       hdrCol[0], hdrCol[1], hdrCol[2], 4e-3f);
        CheckPixelNear("hidden layer outside", PixelAt(img, W, 3 * W / 4, H / 2),
                       hdrCol[0], hdrCol[1], hdrCol[2], 4e-3f);
        CheckPixelNear("hidden layer no border", PixelAt(img, W, W / 2 - 1, H / 2),
                       hdrCol[0], hdrCol[1], hdrCol[2], 4e-3f);
    }

    // (c) inverted=true: spatialMask * gate inverted => inside/outside weights swapped.
    s.params.regions[0].visible = true;
    s.params.regions[0].inverted = true;
    CHECK(render());
    if (!img.empty()) {
        CheckPixelNear("inverted layer inside", PixelAt(img, W, W / 4, H / 2),
                       hdrCol[0], hdrCol[1], hdrCol[2], 4e-3f);
        CheckPixelNear("inverted layer outside", PixelAt(img, W, 3 * W / 4, H / 2),
                       dim, dim, dim, 5e-3f);
    }

    // (d) hidden + inverted (flags=3): bit0 still wins, layer fully skipped.
    s.params.regions[0].visible = false;
    s.params.regions[0].inverted = true;
    CHECK(render());
    if (!img.empty()) {
        CheckPixelNear("hidden inverted inside", PixelAt(img, W, W / 4, H / 2),
                       hdrCol[0], hdrCol[1], hdrCol[2], 4e-3f);
        CheckPixelNear("hidden inverted outside", PixelAt(img, W, 3 * W / 4, H / 2),
                       hdrCol[0], hdrCol[1], hdrCol[2], 4e-3f);
        CheckPixelNear("hidden inverted no border", PixelAt(img, W, W / 2 - 1, H / 2),
                       hdrCol[0], hdrCol[1], hdrCol[2], 4e-3f);
    }
}

// ---- 4d. cached RTV lifecycle: reuse, 4-entry eviction, zero leak
static void TestCachedRtvLifecycle(Gpu& gpu) {
    ScState s;
    s.dev = gpu.dev;
    s.dev->AddRef();
    s.ctx = gpu.ctx;
    s.ctx->AddRef();

    ID3D11Texture2D* tex[5] = {};
    for (int i = 0; i < 5; i++) {
        tex[i] = CreateTex2D(gpu.dev, 8, 8, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET);
        CHECK(tex[i] != nullptr);
        if (tex[i]) tex[i]->AddRef(); // probe reference: final Release()==0 proves nothing else holds the resource
    }

    // Same texture => same cached RTV, no new entry.
    ID3D11RenderTargetView* r0 = GetOrCreateRealRtv(&s, tex[0]);
    CHECK(r0 != nullptr);
    CHECK(GetOrCreateRealRtv(&s, tex[0]) == r0);
    CHECK(s.cachedRtvs[0].tex == tex[0] && s.cachedRtvs[0].rtv == r0);
    CHECK(s.cachedRtvs[1].rtv == nullptr);

    ID3D11RenderTargetView* r1 = GetOrCreateRealRtv(&s, tex[1]);
    ID3D11RenderTargetView* r2 = GetOrCreateRealRtv(&s, tex[2]);
    ID3D11RenderTargetView* r3 = GetOrCreateRealRtv(&s, tex[3]);
    CHECK(r1 && r2 && r3 && r1 != r0 && r2 != r0 && r3 != r0 && r1 != r2 && r2 != r3);
    CHECK(s.cachedRtvs[1].tex == tex[1] && s.cachedRtvs[2].tex == tex[2] && s.cachedRtvs[3].tex == tex[3]);

    // Fifth distinct buffer evicts the oldest slot (round-robin starts at 0).
    ID3D11RenderTargetView* r4 = GetOrCreateRealRtv(&s, tex[4]);
    CHECK(r4 != nullptr);
    CHECK(s.cachedRtvs[0].tex == tex[4] && s.cachedRtvs[0].rtv == r4);
    CHECK(s.cachedRtvs[1].rtv == r1 && s.cachedRtvs[2].rtv == r2 && s.cachedRtvs[3].rtv == r3);
    // evicted RTV released: tex[0] has only our two references left (creation + probe)
    CHECK(tex[0]->AddRef() == 3);
    CHECK(tex[0]->Release() == 2);

    // ReleaseCachedRealRtvs must drop every RTV without leaking a back-buffer reference.
    ReleaseCachedRealRtvs(&s);
    for (int i = 0; i < kMaxCachedRtvs; i++) {
        CHECK(s.cachedRtvs[i].rtv == nullptr);
        CHECK(s.cachedRtvs[i].tex == nullptr);
    }
    CHECK(s.cachedRtvNext == 0);
    for (int i = 0; i < 5; i++) {
        if (!tex[i]) continue;
        const ULONG c1 = tex[i]->Release(); // -> probe reference only
        const ULONG c2 = tex[i]->Release(); // -> 0 destroys the texture
        CHECK(c1 == 1);
        CHECK(c2 == 0);
    }
    // Idempotent second call must be harmless.
    ReleaseCachedRealRtvs(&s);

    SafeRelease(s.dev);
    SafeRelease(s.ctx);
}

static void TestWarpRendering() {
    Gpu gpu;
    if (!gpu.Init()) {
        CHECK(false);
        return;
    }
    {
        PipeFixture f;
        CHECK(f.Init(64, 64));
        if (f.s.ready) {
            TestBloomExtract(f);
            TestPostProcess(f);
            TestBloomPipeline(f);
            TestNeutralPass(f);

            // ReleaseProcessingResources (called by WrapperBeforeResize) must drop cached RTVs.
            ReleaseProcessingResources(&f.s);
            for (int i = 0; i < kMaxCachedRtvs; i++) {
                CHECK(f.s.cachedRtvs[i].rtv == nullptr);
                CHECK(f.s.cachedRtvs[i].tex == nullptr);
            }
            // Resources were torn down; re-create them for the brush test.
            CHECK(EnsureProcessingResources(&f.s, f.W, f.H, DXGI_FORMAT_R16G16B16A16_FLOAT));
            if (f.s.ready) {
                TestBrushMask(f);
                TestRegionFlags(f);

                // ---- Global post-processing applies uniformly outside Region HDR masks
                //      (decoupled from Region HDR) + explicit empty regions: [] => 0 layers.
                ScState& s = f.s;
                s.params = Params();
                s.params.hdrEnabled = 1;
                s.params.wpHdrEnabled = 1;
                s.params.postEnabled = 1;
                s.params.whiteBalanceTemp = 50; // warm shift R > B
                s.params.regionEnabled = 1;
                s.params.regionBaseHdr = 0;     // SDR outside mask
                s.params.regionsExplicit = true;
                s.params.regions.clear();
                HdrRegion leftOnly;
                leftOnly.mode = 0; leftOnly.shape = 0;
                leftOnly.x = 0.0f; leftOnly.y = 0.0f; leftOnly.w = 0.5f; leftOnly.h = 1.0f;
                leftOnly.feather = 0.0f; leftOnly.strength = 100.0f;
                s.params.regions.push_back(leftOnly);
                s.winSdrWhiteNits = 80.0;
                s.bloomUsed = false;

                UploadRgba8(s.ctx, s.shadowTex, f.W, f.H, 128, 128, 128);
                Upload16f(s.ctx, s.outTex, f.W, f.H, 1.5f, 1.5f, 1.5f);
                std::vector<float> img;
                CHECK(RenderPostToRealBack(&s, f.realBack, true));
                CHECK(Readback16f(s.dev, s.ctx, f.realBack, img) && !img.empty());
                if (!img.empty()) {
                    const float* pxIn = PixelAt(img, f.W, 8, 32);
                    const float* pxOut = PixelAt(img, f.W, 56, 32);
                    CHECK(pxIn[0] > 1.0f && pxIn[0] > pxIn[2] * 1.15f);
                    CHECK(pxOut[0] < 0.5f && pxOut[0] > pxOut[2] * 1.15f);
                }

                // Explicit empty regions ([]) with regionBaseHdr=0 keeps BOTH halves at SDR
                // (no legacy left-half HDR fallback injected).
                s.params.postEnabled = 0;
                s.params.whiteBalanceTemp = 0;
                s.params.regions.clear();
                s.params.regionsExplicit = true;
                CHECK(RenderPostToRealBack(&s, f.realBack, false));
                CHECK(Readback16f(s.dev, s.ctx, f.realBack, img) && !img.empty());
                if (!img.empty()) {
                    const float* pxIn = PixelAt(img, f.W, 8, 32);
                    const float* pxOut = PixelAt(img, f.W, 56, 32);
                    CHECK(pxIn[0] < 0.5f && pxOut[0] < 0.5f);
                    CHECK_NEAR(pxIn[0], pxOut[0], 1e-3f);
                }
            }
        } else {
            CHECK(false);
            std::printf("  WARP pipeline resources unavailable: %s\n", g_lastHdrLog);
        }
    }
    TestCachedRtvLifecycle(gpu);
}

// ============================================================ 5. hot-reload state machine
static bool WriteTextFile(const std::wstring& path, const std::string& text) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const BOOL ok = WriteFile(h, text.data(), (DWORD)text.size(), &written, nullptr);
    CloseHandle(h);
    return ok != FALSE && (size_t)written == text.size();
}

static void TestReloadParams() {
    const std::wstring dir = DataDir();
    const std::wstring cfgPath = dir + L"\\config.json";
    const std::wstring wpPath = dir + L"\\wallpapers.json";
    const std::wstring profPath = dir + L"\\wallpaper-profiles.json";
    DeleteFileW(cfgPath.c_str());
    DeleteFileW(wpPath.c_str());
    DeleteFileW(profPath.c_str());

    CHECK(WriteTextFile(wpPath, "{\"123456\": 0, \"654321\": 1}"));
    CHECK(LookupWallpaper("123456") == 0);
    CHECK(LookupWallpaper("654321") == 1);
    CHECK(LookupWallpaper("999999") == -1);
    CHECK(LookupWallpaper("") == -1);

    CHECK(WriteTextFile(cfgPath, "{\"hdrEnabled\":false,\"contrast\":0.61,\"bloomStrength\":21}"));
    ScState s;
    s.hwnd = nullptr;
    ReloadParamsForState(&s);
    CHECK(s.paramsValid);
    CHECK(s.params.hdrEnabled == 0);
    CHECK(s.params.contrast == 0.61);
    CHECK(s.params.bloomStrength == 21);
    CHECK(s.monPathValid);
    CHECK(s.weJsonValid);
    const DWORD firstMonTick = s.monPathTick;

    // 250 ms throttle: an immediate second call must not touch anything even
    // though the file already changed.
    CHECK(WriteTextFile(cfgPath, "{\"hdrEnabled\":true,\"contrast\":0.77,\"bloomStrength\":33}"));
    s.params.hdrEnabled = 123; // sentinel: only a rebuild overwrites it
    s.paramsTick = GetTickCount(); // simulate an immediate (same-tick) repeat call
    ReloadParamsForState(&s);
    CHECK(s.params.hdrEnabled == 123);

    // Advance past the 250 ms poll window (without sleeping). The changed
    // timestamp triggers a rebuild, while the CCD monitor path stays cached
    // (2000 ms window) -> monPathTick unchanged.
    s.paramsTick -= 300;
    ReloadParamsForState(&s);
    CHECK(s.paramsValid);
    CHECK(s.params.hdrEnabled == 1);
    CHECK_NEAR(s.params.contrast, 0.77, 1e-12);
    CHECK(s.params.bloomStrength == 33);
    CHECK(s.monPathTick == firstMonTick);

    // A wallpapers.json timestamp change triggers another rebuild while the CCD
    // path is still cached (well inside the 2000 ms window).
    CHECK(WriteTextFile(wpPath, "{\"123456\": 1, \"654321\": 1}"));
    s.params.hdrEnabled = 123; // sentinel again
    s.paramsTick -= 300;       // advance past the 250 ms poll window
    ReloadParamsForState(&s);
    CHECK(s.params.hdrEnabled == 1);
    CHECK(s.monPathTick == firstMonTick);

    // Live IPC configSeq bump: bypasses the 250 ms throttle AND same-timestamp
    // short-circuit so slider dragging applies on the very next frame.
    RtxHdrIpcCtrl* ipc = ProxyLiveIpc();
    CHECK(ipc != nullptr);
    if (ipc) {
        CHECK(WriteTextFile(cfgPath, "{\"hdrEnabled\":true,\"contrast\":0.91,\"bloomStrength\":47}"));
        s.paramsTick = GetTickCount(); // strictly inside the 250 ms window
        InterlockedIncrement(&ipc->configSeq);
        ReloadParamsForState(&s);
        CHECK_NEAR(s.params.contrast, 0.91, 1e-12);
        CHECK(s.params.bloomStrength == 47);
        CHECK(s.lastConfigSeq == InterlockedCompareExchange(&ipc->configSeq, 0, 0));
    }

    DeleteFileW(cfgPath.c_str());
    DeleteFileW(wpPath.c_str());
    DeleteFileW(profPath.c_str());
    RemoveDirectoryW(dir.c_str());
}

// ============================================================ main
// ============================================================ 6. shared live IPC
static void TestLiveIpcLayout() {
    static_assert(sizeof(RtxHdrIpcCtrl) == 136, "RtxHdrIpcCtrl POD size");
    static_assert(offsetof(RtxHdrIpcCtrl, magic) == 0, "magic");
    static_assert(offsetof(RtxHdrIpcCtrl, version) == 4, "version");
    static_assert(offsetof(RtxHdrIpcCtrl, proxyPid) == 8, "proxyPid");
    static_assert(offsetof(RtxHdrIpcCtrl, compareActive) == 12, "compareActive");
    static_assert(offsetof(RtxHdrIpcCtrl, compareOwnerPid) == 16, "compareOwnerPid");
    static_assert(offsetof(RtxHdrIpcCtrl, captureReqSeq) == 20, "captureReqSeq");
    static_assert(offsetof(RtxHdrIpcCtrl, captureAckSeq) == 24, "captureAckSeq");
    static_assert(offsetof(RtxHdrIpcCtrl, captureW) == 28, "captureW");
    static_assert(offsetof(RtxHdrIpcCtrl, captureH) == 32, "captureH");
    static_assert(offsetof(RtxHdrIpcCtrl, captureMonitorKey) == 36, "captureMonitorKey");
    static_assert(offsetof(RtxHdrIpcCtrl, captureWpId) == 68, "captureWpId");
    static_assert(offsetof(RtxHdrIpcCtrl, configSeq) == 132, "configSeq");
    volatile uint32_t magic = kRtxHdrIpcMagic;
    volatile uint32_t version = kRtxHdrIpcVersion;
    CHECK(magic == 0x52545849u);
    CHECK(version == 2u);
    CHECK(SanitizePreviewMonitorKey("Monitor0") == "Monitor0");
    CHECK(SanitizePreviewMonitorKey("Monitor-1_A") == "Monitor-1_A");
    CHECK(SanitizePreviewMonitorKey("bad/..\\key!") == "badkey");
    CHECK(SanitizePreviewMonitorKey(std::string(64, 'M')).size() == 24);
    CHECK(LivePreviewBmpPath(L"C:\\data", "Monitor7") == L"C:\\data\\live-preview-Monitor7.bmp");
    CHECK(LivePreviewBmpPath(L"C:\\data", "") == L"C:\\data\\live-preview.bmp");
    CHECK(LivePreviewBmpPath(L"C:\\data", "!!!") == L"C:\\data\\live-preview.bmp");

    LiveIpcHandle ipc = OpenOrCreateLiveIpc();
    CHECK(ipc.valid());
    if (ipc.valid()) {
        CHECK(ipc.get()->magic == kRtxHdrIpcMagic);
        CHECK(ipc.get()->version == kRtxHdrIpcVersion);
        InterlockedExchange(&ipc.get()->compareActive, 1);
        LiveIpcHandle second = OpenOrCreateLiveIpc();
        CHECK(second.valid());
        if (second.valid()) {
            CHECK(InterlockedCompareExchange(&second.get()->compareActive, 0, 0) == 1);
        }
        InterlockedExchange(&ipc.get()->compareActive, 0);
        CHECK(!IsLiveProcessAlive(0x7FFFFFFF));
        CHECK(IsLiveProcessAlive((LONG)GetCurrentProcessId()));
    }

    // Shared crash_log.h report + log rotation checks in the isolated test DataDir
    {
        const std::wstring dir = DataDir();
        CreateDirectoryW(dir.c_str(), nullptr);
        const std::wstring reportPath = RtxWriteCrashReport(dir, "proxy", "1.2.7", "unit_test_crash", nullptr, false);
        CHECK(!reportPath.empty());
        const std::string body = ReadFileA(reportPath);
        CHECK(body.find("Component : proxy") != std::string::npos);
        CHECK(body.find("Version   : 1.2.7") != std::string::npos);
        CHECK(body.find("Reason    : unit_test_crash") != std::string::npos);
        CHECK(body.find("Stack Backtrace:") != std::string::npos);

        const std::wstring rotPath = dir + L"\\logs\\rot.log";
        RtxAppendLogLine(rotPath, "INFO", "proxy", "hello rotation");
        RtxRotateLogIfNeeded(rotPath, 10);
        CHECK(GetFileAttributesW((rotPath + L".1").c_str()) != INVALID_FILE_ATTRIBUTES);

        DeleteFileW(reportPath.c_str());
        DeleteFileW(rotPath.c_str());
        DeleteFileW((rotPath + L".1").c_str());
        RemoveDirectoryW((dir + L"\\logs").c_str());
    }
}

// Minimal IDXGISwapChain4 stand-in so WrapperProcessFrame can be exercised
// end-to-end on WARP without a real DWM swapchain.
class FakeSwapChain final : public IDXGISwapChain4 {
public:
    FakeSwapChain(ID3D11Device* dev, ID3D11Texture2D* back) : dev_(dev), back_(back) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDXGIObject) ||
            riid == __uuidof(IDXGIDeviceSubObject) || riid == __uuidof(IDXGISwapChain) ||
            riid == __uuidof(IDXGISwapChain1) || riid == __uuidof(IDXGISwapChain2) ||
            riid == __uuidof(IDXGISwapChain3) || riid == __uuidof(IDXGISwapChain4)) {
            AddRef();
            *ppv = static_cast<IDXGISwapChain4*>(this);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }
    ULONG STDMETHODCALLTYPE Release() override { return InterlockedDecrement(&ref_); }
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** d) override {
        return dev_ ? dev_->QueryInterface(riid, d) : E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT*, void*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetBuffer(UINT idx, REFIID riid, void** surf) override {
        if (!surf) return E_POINTER;
        *surf = nullptr;
        if (idx != 0 || !back_) return E_INVALIDARG;
        return back_->QueryInterface(riid, surf);
    }
    HRESULT STDMETHODCALLTYPE Present(UINT, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL, IDXGIOutput*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL*, IDXGIOutput**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT, UINT, UINT, DXGI_FORMAT, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID, void**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Present1(UINT, UINT, const DXGI_PRESENT_PARAMETERS*) override { return E_NOTIMPL; }
    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return FALSE; }
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT, UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT*, UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT*) override { return E_NOTIMPL; }
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return nullptr; }
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F*) override { return E_NOTIMPL; }
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return 0; }
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE, UINT*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT, UINT, UINT, DXGI_FORMAT, UINT,
                                             const UINT*, IUnknown* const*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE, UINT, void*) override { return E_NOTIMPL; }

private:
    ID3D11Device* dev_ = nullptr;
    ID3D11Texture2D* back_ = nullptr;
    ULONG ref_ = 1;
};

static bool ReadBmp24Center(const std::wstring& path, LONG& w, LONG& h,
                            uint8_t& bOut, uint8_t& gOut, uint8_t& rOut) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(file, &sz) || sz.QuadPart < 54 || sz.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(file);
        return false;
    }
    std::string bytes((size_t)sz.QuadPart, '\0');
    DWORD got = 0;
    const bool readOk = ReadFile(file, &bytes[0], (DWORD)bytes.size(), &got, nullptr) != FALSE &&
                        got == bytes.size();
    CloseHandle(file);
    if (!readOk) return false;

    BITMAPFILEHEADER bfh{};
    BITMAPINFOHEADER bih{};
    memcpy(&bfh, bytes.data(), sizeof(bfh));
    memcpy(&bih, bytes.data() + sizeof(bfh), sizeof(bih));
    if (bfh.bfType != 0x4D42 || bih.biBitCount != 24 || bih.biCompression != BI_RGB ||
        bih.biPlanes != 1 || bfh.bfSize != bytes.size()) return false;
    w = bih.biWidth;
    h = bih.biHeight;
    if (w < 1 || h < 1) return false;
    const size_t stride = (((size_t)w * 3 + 3) / 4) * 4;
    if (bytes.size() < sizeof(bfh) + sizeof(bih) + stride * (size_t)h) return false;
    const size_t off = sizeof(bfh) + sizeof(bih) +
                       (size_t)(h - 1 - h / 2) * stride + (size_t)(w / 2) * 3;
    bOut = (uint8_t)bytes[off];
    gOut = (uint8_t)bytes[off + 1];
    rOut = (uint8_t)bytes[off + 2];
    return true;
}

static void TestCaptureShadowBufferToBmp() {
    PipeFixture f;
    CHECK(f.Init(64, 64));
    if (!f.s.ready) return;
    ScState& s = f.s;
    const std::wstring dir = DataDir();
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring unormPath = dir + L"\\test_cap_unorm.bmp";
    const std::wstring srgbPath = dir + L"\\test_cap_srgb.bmp";

    // UNORM shadow buffer: sampled/written 1:1, BMP must hold exact BGR bytes.
    UploadRgba8(s.ctx, s.shadowTex, 64, 64, 210, 90, 45);
    {
        D3D11StateGuard guard(s.ctx);
        CHECK(CaptureShadowBufferToBmp(&s, unormPath, guard));
    }
    CHECK(s.capTex != nullptr && s.capRtv != nullptr && s.capStaging != nullptr);
    CHECK(s.capW == 64 && s.capH == 64 && s.capFmt == DXGI_FORMAT_R8G8B8A8_UNORM);
    LONG bw = 0, bh = 0;
    uint8_t b = 0, g = 0, r = 0;
    CHECK(ReadBmp24Center(unormPath, bw, bh, b, g, r));
    CHECK(bw == 64 && bh == 64);
    CHECK_NEAR(b, 45, 1.0); CHECK_NEAR(g, 90, 1.0); CHECK_NEAR(r, 210, 1.0);

    // SRGB shadow buffer: shader decodes sRGB on sample and re-encodes on RTV
    // write, so the 24-bit BMP preserves the original encoded colour.
    ReleaseShadowBuffer(&s);
    s.shadowTex = CreateTex2D(s.dev, 64, 64, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                              D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
    CHECK(s.shadowTex != nullptr);
    if (s.shadowTex) {
        CHECK(SUCCEEDED(s.dev->CreateShaderResourceView(s.shadowTex, nullptr, &s.shadowSrv)));
        s.shadowW = s.shadowH = 64;
        s.shadowFmt = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        UploadRgba8(s.ctx, s.shadowTex, 64, 64, 60, 180, 230);
        {
            D3D11StateGuard guard(s.ctx);
            CHECK(CaptureShadowBufferToBmp(&s, srgbPath, guard));
        }
        CHECK(s.capFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
        bw = bh = 0; b = g = r = 0;
        CHECK(ReadBmp24Center(srgbPath, bw, bh, b, g, r));
        CHECK(bw == 64 && bh == 64);
        CHECK_NEAR(b, 230, 2.0); CHECK_NEAR(g, 180, 2.0); CHECK_NEAR(r, 60, 2.0);
    }

    // ReleaseProcessingResources must release capRtv/capTex/capStaging with no leaks.
    ID3D11Texture2D* texProbe = s.capTex;
    ID3D11Texture2D* stgProbe = s.capStaging;
    CHECK(texProbe != nullptr && stgProbe != nullptr);
    if (texProbe && stgProbe) {
        texProbe->AddRef();
        stgProbe->AddRef();
        ReleaseProcessingResources(&s);
        CHECK(s.capRtv == nullptr && s.capTex == nullptr && s.capStaging == nullptr);
        CHECK(s.capW == 0 && s.capH == 0 && s.capFmt == DXGI_FORMAT_UNKNOWN);
        CHECK(texProbe->AddRef() == 2);
        CHECK(texProbe->Release() == 1);
        CHECK(texProbe->Release() == 0);
        CHECK(stgProbe->AddRef() == 2);
        CHECK(stgProbe->Release() == 1);
        CHECK(stgProbe->Release() == 0);
    }
    DeleteFileW(unormPath.c_str());
    DeleteFileW(srgbPath.c_str());
}

static void TestLiveFramePipeline(Gpu& gpu) {
    const std::wstring cfg = DataDir() + L"\\config.json";
    CreateDirectoryW(DataDir().c_str(), nullptr);
    const std::wstring wp = DataDir() + L"\\wallpapers.json";
    const std::wstring prof = DataDir() + L"\\wallpaper-profiles.json";
    DeleteFileW(cfg.c_str());
    DeleteFileW(wp.c_str());
    DeleteFileW(prof.c_str());

    ID3D11Texture2D* realBack = CreateTex2D(gpu.dev, 64, 64, DXGI_FORMAT_R16G16B16A16_FLOAT,
                                            D3D11_BIND_RENDER_TARGET);
    CHECK(realBack != nullptr);
    if (!realBack) return;
    FakeSwapChain fake(gpu.dev, realBack);
    {
        std::lock_guard<std::mutex> lk(g_statesMtx);
        ScState* s = GetStateLocked(&fake);
        s->shadowTex = CreateTex2D(gpu.dev, 64, 64, DXGI_FORMAT_R8G8B8A8_UNORM,
                                   D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET);
        CHECK(s->shadowTex != nullptr);
        CHECK(SUCCEEDED(gpu.dev->CreateShaderResourceView(s->shadowTex, nullptr, &s->shadowSrv)));
        s->shadowW = s->shadowH = 64;
        s->shadowFmt = DXGI_FORMAT_R8G8B8A8_UNORM;
        s->winHdrEnabled = true;
        s->winSdrWhiteNits = 80.0;
        s->params = Params();
        s->monitorKey = "Monitor0";
        s->wpId = "wp_live_test";
        s->paramsTick = GetTickCount(); // keep the injected monitor/wallpaper ids stable during this test
    }
    RtxHdrIpcCtrl* ipc = ProxyLiveIpc();
    CHECK(ipc != nullptr);
    if (!ipc) { SafeRelease(realBack); WrapperReleaseChain(&fake); return; }

    ScState* s = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_statesMtx);
        s = GetStateLocked(&fake);
    }
    UploadRgba8(s->ctx, s->shadowTex, 64, 64, 128, 128, 128);

    // (a) compareActive = 1 -> psNeutral native SDR passthrough, zero config writes
    InterlockedExchange(&ipc->compareOwnerPid, (LONG)GetCurrentProcessId());
    InterlockedExchange(&ipc->compareActive, 1);
    s->compareCheckTick = 0;
    WrapperProcessFrame(&fake, DXGI_FORMAT_R8G8B8A8_UNORM, "test", nullptr);
    std::vector<float> img;
    CHECK(Readback16f(gpu.dev, gpu.ctx, realBack, img));
    const float neutral = SrgbToLinearF(128.0f / 255.0f);
    if (!img.empty()) {
        CheckPixelNear("compare bypass psNeutral", PixelAt(img, 64, 32, 32),
                       neutral, neutral, neutral, 5e-3f);
    }
    CHECK(GetFileAttributesW(cfg.c_str()) == INVALID_FILE_ATTRIBUTES);

    // (b) stale compareOwnerPid -> proxy auto-clears bypass and restores HDR pipeline
    InterlockedExchange(&ipc->compareOwnerPid, 0x7FFFFFFF);
    s->compareCheckTick = 0;
    WrapperProcessFrame(&fake, DXGI_FORMAT_R8G8B8A8_UNORM, "test", nullptr);
    CHECK(InterlockedCompareExchange(&ipc->compareActive, 0, 0) == 0);
    CHECK(Readback16f(gpu.dev, gpu.ctx, realBack, img));
    if (!img.empty()) {
        const float* px = PixelAt(img, 64, 32, 32);
        CHECK(px[0] > neutral + 0.2f); // analytical HDR fallback, not neutral SDR
    }

    // (c) on-demand clean backbuffer capture via IPC seq
    const std::wstring monPath = LivePreviewBmpPath(DataDir(), "Monitor0");
    const std::wstring genericPath = LivePreviewBmpPath(DataDir(), "");
    DeleteFileW(monPath.c_str());
    DeleteFileW(genericPath.c_str());
    s->monitorKey = "Monitor0";
    s->wpId = "wp_live_test";
    s->paramsTick = GetTickCount();
    UploadRgba8(s->ctx, s->shadowTex, 64, 64, 210, 90, 45);
    strncpy_s(ipc->captureMonitorKey, sizeof(ipc->captureMonitorKey), "Monitor0", _TRUNCATE);
    InterlockedExchange(&ipc->captureAckSeq, 0);
    const LONG req = InterlockedIncrement(&ipc->captureReqSeq);
    WrapperProcessFrame(&fake, DXGI_FORMAT_R8G8B8A8_UNORM, "test", nullptr);
    CHECK(InterlockedCompareExchange(&ipc->captureAckSeq, 0, 0) == req);
    CHECK(InterlockedCompareExchange(&ipc->captureW, 0, 0) == 64);
    CHECK(InterlockedCompareExchange(&ipc->captureH, 0, 0) == 64);
    CHECK(strcmp(ipc->captureWpId, "wp_live_test") == 0);
    LONG bw = 0, bh = 0;
    uint8_t b = 0, g = 0, r = 0;
    CHECK(ReadBmp24Center(monPath, bw, bh, b, g, r));
    CHECK(bw == 64 && bh == 64);
    CHECK_NEAR(b, 45, 1.0); CHECK_NEAR(g, 90, 1.0); CHECK_NEAR(r, 210, 1.0);
    CHECK(ReadBmp24Center(genericPath, bw, bh, b, g, r));
    CHECK_NEAR(r, 210, 1.0);

    // (d) automatic frame-25 capture after wallpaper switch
    UploadRgba8(s->ctx, s->shadowTex, 64, 64, 20, 150, 240);
    s->autoCapFrames = 24;
    s->autoCapWpId = "wp_live_test";
    WrapperProcessFrame(&fake, DXGI_FORMAT_R8G8B8A8_UNORM, "test", nullptr);
    CHECK(s->autoCapFrames == 25);
    CHECK(ReadBmp24Center(monPath, bw, bh, b, g, r));
    CHECK_NEAR(b, 240, 1.0); CHECK_NEAR(g, 150, 1.0); CHECK_NEAR(r, 20, 1.0);
    CHECK(strcmp(ipc->captureWpId, "wp_live_test") == 0);

    InterlockedExchange(&ipc->compareActive, 0);
    InterlockedExchange(&ipc->compareOwnerPid, 0);
    ipc->captureMonitorKey[0] = '\0';
    ipc->captureWpId[0] = '\0';
    DeleteFileW(monPath.c_str());
    DeleteFileW(genericPath.c_str());
    WrapperReleaseChain(&fake);
    SafeRelease(realBack);
}

// ============================================================ main
int main() {
    std::printf("[1/6] hdr_math.h\n");
    TestHdrMath();
    std::printf("[2/6] BuildParamsForMonitor / config parsing\n");
    TestParams();
    std::printf("[3/6] constant-buffer layouts + D3DCompile/reflection (8 shaders)\n");
    TestShaderLayouts();
    std::printf("[4/6] ReloadParamsForState\n");
    TestReloadParams();
    std::printf("[5/6] WARP D3D11 rendering (bloom / curve / local grade / brush / flags / RTV cache)\n");
    TestWarpRendering();
    std::printf("[6/6] shared live IPC layout / compare bypass / backbuffer capture\n");
    TestLiveIpcLayout();
    {
        Gpu gpu;
        if (gpu.Init()) {
            TestCaptureShadowBufferToBmp();
            TestLiveFramePipeline(gpu);
        } else {
            CHECK(false);
        }
    }

    std::printf("\n%d checks, %d failure(s)\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
