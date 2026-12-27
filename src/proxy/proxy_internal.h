// Internal shared declarations for the modular DXGI proxy build.
// Public behavior lives in the original single-file proxy; this header only
// exposes the shared parameter/constant-buffer/state types and cross-module
// function declarations to proxy_config.cpp / proxy_pipeline.cpp /
// proxy_swapchain.cpp / dxgi_proxy.cpp (and to the white-box WARP tests).
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <sal.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>

#include <algorithm>
#include <cerrno>
#include <cfloat>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "hdr_math.h"
#include "live_ipc.h"
#include "ngx_hdr.h"

// ---------------------------------------------------------------- Configuration model
struct HdrRegion {
    float x = 0.0f, y = 0.0f, w = 0.5f, h = 1.0f;
    // v2 layer fields. All *Pct values are in config percent units and are
    // converted to cbuffer units when RegionP is packed.
    int mode = 0;          // 0 = HDR enhance, 1 = SDR exclude, 2 = eye-care dim
    int shape = 0;         // 0 = rounded/rotated rect, 1 = ellipse, 2 = linear gradient, 3 = polygon
    float angle = 0.0f;    // degrees [-180, 180]
    float radius = 0.0f;   // percent [0, 100] (100 = capsule)
    float feather = 0.0f;  // percent [0, 20]
    bool featherInherit = true; // true => inherit top-level legacy regionFeather
    float strength = 100.0f; // percent; range depends on mode (150 / 100 / 80)
    float lumaMin = 0.0f;  // percent [0, 95]
    int hueEnabled = 0;
    float hueCenter = 180.0f; // degrees [0, 360]
    float hueRange = 35.0f;   // degrees [5, 90]
    std::vector<float> pts; // flat x,y pairs in normalized UV, 3..12 points
    // v1.2.1 per-layer local colour grade (all [-50, +50], 0 = neutral)
    float temp = 0.0f;         // local colour temperature
    float contrast = 0.0f;     // local contrast
    float saturation = 0.0f;   // local saturation
    // Phase 1 per-layer mask flags (packed into RegionCB::color[k][3] as bit0=hidden, bit1=inverted)
    bool visible = true;
    bool inverted = false;
};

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
    // v1.2.1 professional grade / selective bloom
    int whiteBalanceTemp = 0;      // -50..+50 (negative = cool blue, positive = warm gold)
    int whiteBalanceTint = 0;      // -50..+50 (negative = green, positive = magenta)
    int curveEnabled = 0;          // 0/1: 5-point HDR luminance curve
    float curvePoints[5] = { 0.0f, 0.25f, 0.50f, 0.75f, 1.0f };
    int bloomStrength = 0;         // 0..100 %, 0 = completely off
    int bloomThreshold = 150;      // 100..300 % of the SDR white level
    int bloomRadius = 50;          // 10..100 %

    // Custom region HDR parameters (shared schema with config.json / wallpaper-profiles.json)
    // v2 layered engine. regionInvert / regionFeather are legacy v1 fields that
    // are only used for config migration and as the default per-layer feather.
    int regionEnabled = 0;
    int regionBaseHdr = 0;         // 0 = native SDR base, 1 = global HDR base
    int regionInvert = 0;          // legacy v1 flag (migration only)
    double regionFeather = 3.0;    // legacy top-level default feather, 0..20 (% of screen height)
    int regionShowBorder = 0;
    int regionBrushEnabled = 0;
    double regionBrushStrength = 100.0; // 0..150 (%)
    double regionBrushLumaMin = 0.0;    // 0..95 (%) 0 = gate off
    double regionBrushExcludeStrength = 100.0; // 0..100 (%) SDR-exclude brush blend strength
    std::string regionMaskFile;    // safe basename under DataDir\masks
    int regionMaskRev = 0;         // bumped by the panel to trigger a mask reload
    std::vector<HdrRegion> regions; // 0..8 layers bottom->top; empty + !regionsExplicit => legacy v1 left-half fallback
    bool regionsExplicit = false;   // true when JSON explicitly supplied a "regions" array (including [])
};

// RegionP constant buffer: exactly 91 float4 = 1,456 bytes in the HLSL order.
struct alignas(16) RegionCB {
    float meta[4];        // float4 slot 0
    float screen[4];      // slot 1
    float brush[4];       // slot 2
    float rects[8][4];    // slots 3..10
    float style[8][4];    // slots 11..18
    float effect[8][4];   // slots 19..26
    float hue[8][4];      // slots 27..34
    float polyPts[48][4]; // slots 35..82 (96 vertex slots, 2 per float4)
    float color[8][4];    // slots 83..90 (local temp / contrast / saturation, flags in [k][3])
};
static_assert(sizeof(RegionCB) == 1456, "RegionP must be 1456 bytes");
static_assert(sizeof(RegionCB) == 91 * 16, "RegionP must be 91 float4");
static_assert(offsetof(RegionCB, meta) == 0 * 16, "g_regMeta slot");
static_assert(offsetof(RegionCB, screen) == 1 * 16, "g_regScreen slot");
static_assert(offsetof(RegionCB, brush) == 2 * 16, "g_regBrush slot");
static_assert(offsetof(RegionCB, rects) == 3 * 16, "g_regRects base slot");
static_assert(offsetof(RegionCB, style) == 11 * 16, "g_regStyle base slot");
static_assert(offsetof(RegionCB, effect) == 19 * 16, "g_regEffect base slot");
static_assert(offsetof(RegionCB, hue) == 27 * 16, "g_regHue base slot");
static_assert(offsetof(RegionCB, polyPts) == 35 * 16, "g_regPolyPts base slot");
static_assert(offsetof(RegionCB, color) == 83 * 16, "g_regColor base slot");
static_assert(sizeof(RegionCB::rects) == 8 * 16, "8 region rects");
static_assert(sizeof(RegionCB::polyPts) == 48 * 16, "96 packed vertices");
static_assert(sizeof(RegionCB::color) == 8 * 16, "8 local colour slots");

// PostP constant buffer: exactly 4 float4 = 64 bytes in the HLSL order.
struct alignas(16) PostCB {
    float pp0[4]; // sdrWhite, peak, rolloff, shadowLift
    float pp1[4]; // vibrance, skinProtect, lutStrength, lutSize
    float pp2[4]; // wbTemp [-1..1], wbTint [-1..1], curveEnabled [0/1], bloomStrength [0..1]
    float pp3[4]; // bloomThreshold [1..3], bloomRadius [0.1..1], hasBloomTex [0/1], reserved
};
static_assert(sizeof(PostCB) == 64, "PostP must be 64 bytes");
static_assert(sizeof(PostCB) == 4 * 16, "PostP must be 4 float4");
static_assert(offsetof(PostCB, pp0) == 0 * 16, "g_pp0 slot");
static_assert(offsetof(PostCB, pp1) == 1 * 16, "g_pp1 slot");
static_assert(offsetof(PostCB, pp2) == 2 * 16, "g_pp2 slot");
static_assert(offsetof(PostCB, pp3) == 3 * 16, "g_pp3 slot");

// Base constant buffer P (b0) is 16 bytes: white, peak, contrast, saturation.
constexpr UINT kBaseCbBytes = 16;

// ---------------------------------------------------------------- Per-swapchain state
// Real-back-buffer RTV cache: weak texture keys (pointer compare only), owned
// RTVs. Each RTV keeps its underlying back buffer alive, so every entry MUST be
// released before ResizeBuffers / ResizeBuffers1 and when processing resources
// or the swapchain state are destroyed.
constexpr int kMaxCachedRtvs = 4;
struct CachedRtv {
    ID3D11Texture2D* tex = nullptr;
    ID3D11RenderTargetView* rtv = nullptr;
};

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
    ID3D11PixelShader* psBloomExtract = nullptr;
    ID3D11PixelShader* psBloomBlurH = nullptr;
    ID3D11PixelShader* psBloomBlurV = nullptr;
    ID3D11Buffer* cb = nullptr;
    ID3D11Buffer* postCb = nullptr;
    ID3D11Buffer* regionCb = nullptr; // 1456-byte DYNAMIC constant buffer (RegionP, b2)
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

    // Freehand brush mask (.rhm -> 512x288 R8G8_UNORM, t3). Owned per swapchain
    // and only touched on the Present thread under g_statesMtx.
    ID3D11Texture2D* brushTex = nullptr;
    ID3D11ShaderResourceView* brushSrv = nullptr;
    std::string maskKeyFile;   // last regionMaskFile we attempted to load
    int maskKeyRev = 0;        // last regionMaskRev we attempted to load
    bool maskKeyValid = false;

    // v1.2.1 5-point HDR luminance curve LUT (t4). Re-baked only when the five
    // control points change. Owned per swapchain.
    ID3D11Texture1D* curveTex = nullptr;
    ID3D11ShaderResourceView* curveSrv = nullptr;
    float curveKey[5] = {};
    bool curveKeyValid = false;

    // v1.2.1 selective bloom quarter-resolution ping-pong pair (t5).
    // Lazily allocated only while postEnabled && bloomStrength > 0.
    ID3D11Texture2D* bloomTexA = nullptr;
    ID3D11Texture2D* bloomTexB = nullptr;
    ID3D11ShaderResourceView* bloomSrvA = nullptr;
    ID3D11ShaderResourceView* bloomSrvB = nullptr;
    ID3D11RenderTargetView* bloomRtvA = nullptr;
    ID3D11RenderTargetView* bloomRtvB = nullptr;
    UINT bloomW = 0, bloomH = 0;
    bool bloomUsed = false;    // bloom passes ran successfully for this frame

    // Clean shadow-backbuffer preview capture (live-preview-<monKey>.bmp).
    ID3D11Texture2D* capTex = nullptr;
    ID3D11RenderTargetView* capRtv = nullptr;
    ID3D11Texture2D* capStaging = nullptr;
    UINT capW = 0, capH = 0;
    DXGI_FORMAT capFmt = DXGI_FORMAT_UNKNOWN;
    LONG lastCaptureSeq = 0;
    std::string autoCapWpId;
    UINT autoCapFrames = 0;
    DWORD compareCheckTick = 0; // throttle stale compareOwnerPid liveness checks

    // Real back-buffer RTV cache (up to 4 flip-model buffers). Weak texture
    // keys + owned RTVs; cleared by ReleaseCachedRealRtvs().
    CachedRtv cachedRtvs[kMaxCachedRtvs] = {};
    UINT cachedRtvNext = 0;

    // v1.2.1 per-swapchain configuration (monitor-specific Params) and the
    // throttled hot-reload bookkeeping for this chain.
    Params params;
    std::string monitorKey;    // "MonitorN" resolved from WE monitormap ("" if unknown)
    std::string wpId;          // wallpaper id selected for this chain's monitor
    bool paramsValid = false;
    DWORD paramsTick = 0;
    LONG lastConfigSeq = 0;
    DWORD lastParamsLogTick = 0;
    ULONGLONG stampCfg = 0, stampWp = 0, stampProf = 0, stampWe = 0;
    // Hot-reload throttling: CCD monitor-path lookup is refreshed at most once
    // per 2000 ms (or immediately when WE's config.json changes). weJson caches
    // the last WE config.json bytes and is re-read only when weStamp changes or
    // the resolved monitor path changes.
    bool monPathValid = false;
    DWORD monPathTick = 0;
    std::string monPath;
    bool weJsonValid = false;
    std::string weJson;

    UINT w = 0, h = 0;
    DXGI_FORMAT realFmt = DXGI_FORMAT_UNKNOWN;
    bool ready = false;
    bool failed = false;
    bool loggedShadow = false;
    long long frames = 0;

    // Per-swapchain monitor state (refreshed once per second for the window's monitor)
    HWND hwnd = nullptr;
    bool dispValid = false;
    DWORD dispTick = 0;
    bool winHdrEnabled = false;
    double winSdrWhiteNits = 80.0;
};

// ---------------------------------------------------------------- Process-wide state
extern bool g_enabled;
extern bool g_hdr10;
extern std::mutex g_statesMtx;
extern std::vector<ScState*> g_states;

// ---------------------------------------------------------------- dxgi_proxy.cpp
std::wstring DataDir();
// Compile-time printf-format checking (SAL): every HdrLog call is validated
// against the annotated format string.
void HdrLog(_In_z_ _Printf_format_string_ const char* fmt, ...);
bool FlagExists(const wchar_t* name);
void QueryWindowsDisplayState(HWND hwnd, bool& hdrOn, double& sdrWhite, bool logChanges);

// ---------------------------------------------------------------- proxy_config.cpp
HdrRegion SanitizeHdrRegion(const HdrRegion& in);
void ApplyParamsFromJson(const std::string& json, Params& p, bool includeGlobalMaster);
Params BuildParamsForMonitor(const std::string& cfgJson, const std::string& monitorKey,
                             const std::string& profJson, const std::string& wpId, int wpKnown);
int LookupWallpaper(const std::string& id);
std::string CurrentWallpaperId(const wchar_t* weDir, HWND hwnd = nullptr);
void ReloadParamsForState(ScState* s);
bool IsSafeMaskFileName(const std::string& name);
void EnsureLut3D(ScState* s, const std::string& utf8Path);
void ReleaseLut3D(ScState* s);
void EnsureBrushMask(ScState* s);
void ReleaseBrushMask(ScState* s);
void EnsureCurveLut(ScState* s);
void ReleaseCurveLut(ScState* s);

// ---------------------------------------------------------------- proxy_pipeline.cpp
struct D3D11StateGuard;
RtxHdrIpcCtrl* ProxyLiveIpc();
bool EnsureProcessingResources(ScState* s, UINT w, UINT h, DXGI_FORMAT realFmt);
void ReleaseProcessingResources(ScState* s);
bool CaptureShadowBufferToBmp(ScState* s, const std::wstring& dstPath, D3D11StateGuard& guard);
void ReleaseCaptureResources(ScState* s);
bool EnsureBloom(ScState* s);
void ReleaseBloom(ScState* s);
bool RunBloomPasses(ScState* s, D3D11StateGuard& guard, bool postActive);
void FillBaseCb(ScState* s);
void FillPostCb(ScState* s);
void FillRegionCb(ScState* s, bool postActive);
bool RunPostProcessToRealBack(ScState* s, ID3D11Texture2D* realBack, D3D11StateGuard& guard, bool postActive);
void RunShaderToRealBack(ScState* s, ID3D11Texture2D* realBack, ID3D11PixelShader* ps,
                         float white, float peak, float contrast, float saturation,
                         D3D11StateGuard& guard);
void WrapperProcessFrame(IDXGISwapChain* real, DXGI_FORMAT origFmt, const char* where, HWND hwnd);

// ---------------------------------------------------------------- proxy_swapchain.cpp
IDXGISwapChain* CreateScWrapper(IDXGISwapChain* real, DXGI_FORMAT origFmt, bool hdrUpgraded, HWND hwnd);
DXGI_FORMAT WrapperHdrFormat();
HRESULT WrapperGetBuffer(IDXGISwapChain* real, DXGI_FORMAT origFmt, UINT idx, REFIID riid, void** surf);
void WrapperBeforeResize(IDXGISwapChain* real);
void WrapperAfterResize(IDXGISwapChain* real, DXGI_FORMAT origFmt, bool hdrUpgraded);
void WrapperReleaseChain(IDXGISwapChain* real);
ScState* GetStateLocked(IDXGISwapChain* sc);
void ReleaseState(ScState* s);
bool EnsureShadowBuffer(ScState* s, DXGI_FORMAT origFmt);
void ReleaseShadowBuffer(ScState* s);
ID3D11RenderTargetView* GetOrCreateRealRtv(ScState* s, ID3D11Texture2D* realBack);
void ReleaseCachedRealRtvs(ScState* s);
void ApplyColorSpace(IDXGISwapChain* sc, const char* where);
