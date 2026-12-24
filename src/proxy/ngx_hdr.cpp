#include "ngx_hdr.h"
#include <string>
#include <cstdio>
#include <cstdarg>
#include <mutex>

#include "nvsdk_ngx.h"
#include "nvsdk_ngx_params.h"
#include "nvsdk_ngx_defs.h"
#include "nvsdk_ngx_defs_truehdr.h"
#include "nvsdk_ngx_helpers.h"
#include "nvsdk_ngx_helpers_truehdr.h"

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")

struct NgxHdrContext {
    NVSDK_NGX_Parameter* params = nullptr;
    NVSDK_NGX_Handle* handle = nullptr;
    ID3D11Device* dev = nullptr;
    UINT w = 0, h = 0;
    bool inited = false;
};

static std::mutex g_ngxMtx;
static FILE* g_ngxLog = nullptr;
static ID3D11Device* g_ngxDevice = nullptr;
static NVSDK_NGX_Parameter* g_ngxParams = nullptr;
static int g_ngxRefCount = 0;
static bool g_ngxOk = false;
static bool g_available = false;

static void NgxLog(const char* fmt, ...) {
    if (!g_ngxLog) {
        wchar_t exe[MAX_PATH] = {0};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring p = exe;
        size_t slash = p.find_last_of(L'\\');
        p = (slash != std::wstring::npos ? p.substr(0, slash) : L".") + L"\\ngx_hdr.log";
        g_ngxLog = _wfopen(p.c_str(), L"w");
    }
    if (!g_ngxLog) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(g_ngxLog, fmt, ap);
    va_end(ap);
    fputc('\n', g_ngxLog);
    fflush(g_ngxLog);
}

bool NgxHdrAvailable() {
    std::lock_guard<std::mutex> lk(g_ngxMtx);
    return g_available;
}

static void ShutdownNgxDeviceLocked() {
    if (g_ngxDevice) {
        NVSDK_NGX_D3D11_Shutdown1(g_ngxDevice);
        g_ngxDevice->Release();
        g_ngxDevice = nullptr;
        g_ngxParams = nullptr;
        g_ngxOk = false;
        g_ngxRefCount = 0;
        NgxLog("shutdown NGX device");
    }
}

static bool EnsureNgxDeviceLocked(ID3D11Device* dev, NVSDK_NGX_Parameter** outParams) {
    if (g_ngxDevice == dev && g_ngxOk && g_ngxParams) {
        *outParams = g_ngxParams;
        return true;
    }
    if (g_ngxDevice && g_ngxDevice != dev) {
        ShutdownNgxDeviceLocked();
    }

    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = exe;
    size_t slash = dir.find_last_of(L'\\');
    if (slash != std::wstring::npos) dir = dir.substr(0, slash);

    NVSDK_NGX_Result r = NVSDK_NGX_D3D11_Init(0ull, dir.c_str(), dev);
    NgxLog("NVSDK_NGX_D3D11_Init(dev=%p) -> 0x%08X", (void*)dev, r);
    if (NVSDK_NGX_FAILED(r)) return false;

    NVSDK_NGX_Parameter* params = nullptr;
    r = NVSDK_NGX_D3D11_GetCapabilityParameters(&params);
    NgxLog("GetCapabilityParameters -> 0x%08X params=%p", r, (void*)params);
    if (NVSDK_NGX_FAILED(r) || !params) {
        NVSDK_NGX_D3D11_Shutdown1(dev);
        return false;
    }

    int avail = 0, need = 0;
    params->Get(NVSDK_NGX_Parameter_TrueHDR_Available, &avail);
    params->Get(NVSDK_NGX_Parameter_TrueHDR_NeedsUpdatedDriver, &need);
    NgxLog("TrueHDR.Available=%d NeedsUpdatedDriver=%d", avail, need);
    if (!avail) {
        NVSDK_NGX_D3D11_Shutdown1(dev);
        return false;
    }

    dev->AddRef();
    g_ngxDevice = dev;
    g_ngxParams = params;
    g_ngxOk = true;
    g_ngxRefCount = 0;
    g_available = true;
    *outParams = params;
    return true;
}

NgxHdrContext* NgxHdrCreate(ID3D11Device* dev, UINT width, UINT height) {
    if (!dev || width == 0 || height == 0) return nullptr;
    std::lock_guard<std::mutex> lk(g_ngxMtx);

    NVSDK_NGX_Parameter* params = nullptr;
    if (!EnsureNgxDeviceLocked(dev, &params)) {
        return nullptr;
    }

    NgxHdrContext* ctx = new NgxHdrContext();
    ctx->params = params;
    ctx->w = width;
    ctx->h = height;

    NVSDK_NGX_Feature_Create_Params cp{};
    cp.InWidth = width;
    cp.InHeight = height;
    cp.InTargetWidth = width;
    cp.InTargetHeight = height;

    ID3D11DeviceContext* dc = nullptr;
    dev->GetImmediateContext(&dc);
    if (!dc) {
        delete ctx;
        return nullptr;
    }

    NVSDK_NGX_Result r = NGX_D3D11_CREATE_TRUEHDR_EXT(dc, &ctx->handle, params, &cp);
    dc->Release();
    NgxLog("CREATE_TRUEHDR %ux%u -> 0x%08X handle=%p", width, height, r, (void*)ctx->handle);
    if (NVSDK_NGX_FAILED(r) || !ctx->handle) {
        delete ctx;
        return nullptr;
    }

    ctx->dev = dev;
    dev->AddRef();
    ctx->inited = true;
    g_ngxRefCount++;
    return ctx;
}

void NgxHdrDestroy(NgxHdrContext* ctx) {
    if (!ctx) return;
    std::lock_guard<std::mutex> lk(g_ngxMtx);

    if (ctx->handle) {
        NVSDK_NGX_D3D11_ReleaseFeature(ctx->handle);
        ctx->handle = nullptr;
    }
    if (ctx->dev) {
        if (ctx->dev == g_ngxDevice) {
            if (g_ngxRefCount > 0) g_ngxRefCount--;
            if (g_ngxRefCount == 0) {
                ShutdownNgxDeviceLocked();
            }
        }
        ctx->dev->Release();
        ctx->dev = nullptr;
    }
    delete ctx;
}

bool NgxHdrEvaluate(NgxHdrContext* ctx, ID3D11DeviceContext* dc,
                    ID3D11Texture2D* in, ID3D11Texture2D* out,
                    UINT contrast, UINT saturation, UINT middleGray, UINT maxLuminance) {
    if (!ctx || !ctx->inited || !dc || !in || !out) return false;

    NVSDK_NGX_D3D11_TRUEHDR_Eval_Params ep{};
    ep.pInput = in;
    ep.pOutput = out;
    ep.InputSubrectTL = {0, 0};
    ep.InputSubrectBR = {ctx->w, ctx->h};
    ep.OutputSubrectTL = {0, 0};
    ep.OutputSubrectBR = {ctx->w, ctx->h};
    ep.Contrast = contrast;
    ep.Saturation = saturation;
    ep.MiddleGray = middleGray;
    ep.MaxLuminance = maxLuminance;

    NVSDK_NGX_Result r = NGX_D3D11_EVALUATE_TRUEHDR_EXT(dc, ctx->handle, ctx->params, &ep);
    static int logged = 0;
    if (logged < 5 || NVSDK_NGX_FAILED(r)) {
        if (logged < 20) {
            NgxLog("EVALUATE -> 0x%08X (c=%u s=%u mg=%u ml=%u)", r, contrast, saturation, middleGray, maxLuminance);
            logged++;
        }
    }
    return !NVSDK_NGX_FAILED(r);
}
