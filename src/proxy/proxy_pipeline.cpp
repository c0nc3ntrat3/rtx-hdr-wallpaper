// D3D11 render pipeline: state guard, shader/resource setup, bloom, post
// processing, region compositing and the per-frame Present hook work.
#include "proxy_internal.h"
#include "proxy_shaders.h"

using rtxhdr::CurveIsIdentity;
using rtxhdr::ClampRoundToInt;

// Process-wide cached live IPC mapping. Opened once on the first Present and
// reused for every subsequent frame (no CreateFileMappingW on the hot path).
RtxHdrIpcCtrl* ProxyLiveIpc() {
    static LiveIpcHandle ipc = []() {
        LiveIpcHandle h = OpenOrCreateLiveIpc();
        if (h.valid()) {
            InterlockedExchange(&h.get()->proxyPid, (LONG)GetCurrentProcessId());
        }
        return h;
    }();
    return ipc.get();
}

// ---------------------------------------------------------------- Full D3D11 State Guard
struct D3D11StateGuard {
    ID3D11DeviceContext* ctx = nullptr;

    ID3D11RenderTargetView* rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
    ID3D11DepthStencilView* dsv = nullptr;
    ID3D11BlendState* bs = nullptr;
    FLOAT blendFactor[4] = {};
    UINT sampleMask = 0xFFFFFFFF;
    ID3D11DepthStencilState* dss = nullptr;
    UINT stencilRef = 0;

    ID3D11RasterizerState* rs = nullptr;
    UINT numVps = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_VIEWPORT vps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
    UINT numScissors = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    D3D11_RECT scissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};

    ID3D11InputLayout* il = nullptr;
    D3D11_PRIMITIVE_TOPOLOGY topo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

    ID3D11VertexShader* vs = nullptr;
    ID3D11PixelShader* ps = nullptr;
    ID3D11ComputeShader* cs = nullptr;
    ID3D11GeometryShader* gs = nullptr;
    ID3D11HullShader* hs = nullptr;
    ID3D11DomainShader* ds = nullptr;

    ID3D11ShaderResourceView* psSrvs[8] = {};
    ID3D11SamplerState* psSmps[4] = {};
    ID3D11Buffer* psCbs[4] = {};

    ID3D11ShaderResourceView* csSrvs[8] = {};
    ID3D11UnorderedAccessView* csUavs[8] = {};
    ID3D11SamplerState* csSmps[4] = {};
    ID3D11Buffer* csCbs[4] = {};

    explicit D3D11StateGuard(ID3D11DeviceContext* c) : ctx(c) {
        if (!ctx) return;
        ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, &dsv);
        ctx->OMGetBlendState(&bs, blendFactor, &sampleMask);
        ctx->OMGetDepthStencilState(&dss, &stencilRef);

        ctx->RSGetState(&rs);
        ctx->RSGetViewports(&numVps, vps);
        ctx->RSGetScissorRects(&numScissors, scissors);

        ctx->IAGetInputLayout(&il);
        ctx->IAGetPrimitiveTopology(&topo);

        ctx->VSGetShader(&vs, nullptr, nullptr);
        ctx->PSGetShader(&ps, nullptr, nullptr);
        ctx->CSGetShader(&cs, nullptr, nullptr);
        ctx->GSGetShader(&gs, nullptr, nullptr);
        ctx->HSGetShader(&hs, nullptr, nullptr);
        ctx->DSGetShader(&ds, nullptr, nullptr);

        ctx->PSGetShaderResources(0, 8, psSrvs);
        ctx->PSGetSamplers(0, 4, psSmps);
        ctx->PSGetConstantBuffers(0, 4, psCbs);

        ctx->CSGetShaderResources(0, 8, csSrvs);
        ctx->CSGetUnorderedAccessViews(0, 8, csUavs);
        ctx->CSGetSamplers(0, 4, csSmps);
        ctx->CSGetConstantBuffers(0, 4, csCbs);
    }

    void SetCleanFullscreenState(UINT w, UINT h) {
        if (!ctx) return;
        // Unbind RTVs/UAVs/SRVs first to prevent D3D11 hazard warnings
        ID3D11RenderTargetView* nullRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
        ID3D11UnorderedAccessView* nullUavs[8] = {};
        ID3D11ShaderResourceView* nullSrvs[8] = {};
        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, nullRtvs, nullptr);
        ctx->CSSetUnorderedAccessViews(0, 8, nullUavs, nullptr);
        ctx->CSSetShaderResources(0, 8, nullSrvs);
        ctx->PSSetShaderResources(0, 8, nullSrvs);

        ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
        ctx->OMSetDepthStencilState(nullptr, 0);
        ctx->RSSetState(nullptr);
        ctx->RSSetScissorRects(0, nullptr);
        D3D11_VIEWPORT vp{0.f, 0.f, (float)w, (float)h, 0.f, 1.f};
        ctx->RSSetViewports(1, &vp);

        ctx->IASetInputLayout(nullptr);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->GSSetShader(nullptr, nullptr, 0);
        ctx->HSSetShader(nullptr, nullptr, 0);
        ctx->DSSetShader(nullptr, nullptr, 0);
        ctx->CSSetShader(nullptr, nullptr, 0);
    }

    ~D3D11StateGuard() {
        if (!ctx) return;
        // Clear hazards before restoring
        ID3D11ShaderResourceView* nullSrvs[8] = {};
        ID3D11UnorderedAccessView* nullUavs[8] = {};
        ctx->PSSetShaderResources(0, 8, nullSrvs);
        ctx->CSSetShaderResources(0, 8, nullSrvs);
        ctx->CSSetUnorderedAccessViews(0, 8, nullUavs, nullptr);

        ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtvs, dsv);
        ctx->OMSetBlendState(bs, blendFactor, sampleMask);
        ctx->OMSetDepthStencilState(dss, stencilRef);

        ctx->RSSetState(rs);
        ctx->RSSetViewports(numVps, vps);
        ctx->RSSetScissorRects(numScissors, scissors);

        ctx->IASetInputLayout(il);
        if (topo != D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED) ctx->IASetPrimitiveTopology(topo);

        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->CSSetShader(cs, nullptr, 0);
        ctx->GSSetShader(gs, nullptr, 0);
        ctx->HSSetShader(hs, nullptr, 0);
        ctx->DSSetShader(ds, nullptr, 0);

        ctx->PSSetShaderResources(0, 8, psSrvs);
        ctx->PSSetSamplers(0, 4, psSmps);
        ctx->PSSetConstantBuffers(0, 4, psCbs);

        ctx->CSSetShaderResources(0, 8, csSrvs);
        ctx->CSSetUnorderedAccessViews(0, 8, csUavs, nullptr);
        ctx->CSSetSamplers(0, 4, csSmps);
        ctx->CSSetConstantBuffers(0, 4, csCbs);

        for (auto* p : rtvs) if (p) p->Release();
        if (dsv) dsv->Release();
        if (bs) bs->Release();
        if (dss) dss->Release();
        if (rs) rs->Release();
        if (il) il->Release();
        if (vs) vs->Release();
        if (ps) ps->Release();
        if (cs) cs->Release();
        if (gs) gs->Release();
        if (hs) hs->Release();
        if (ds) ds->Release();
        for (auto* p : psSrvs) if (p) p->Release();
        for (auto* p : psSmps) if (p) p->Release();
        for (auto* p : psCbs) if (p) p->Release();
        for (auto* p : csSrvs) if (p) p->Release();
        for (auto* p : csUavs) if (p) p->Release();
        for (auto* p : csSmps) if (p) p->Release();
        for (auto* p : csCbs) if (p) p->Release();
    }
};

void ReleaseBloom(ScState* s) {
    if (!s) return;
    if (s->bloomSrvA) { s->bloomSrvA->Release(); s->bloomSrvA = nullptr; }
    if (s->bloomSrvB) { s->bloomSrvB->Release(); s->bloomSrvB = nullptr; }
    if (s->bloomRtvA) { s->bloomRtvA->Release(); s->bloomRtvA = nullptr; }
    if (s->bloomRtvB) { s->bloomRtvB->Release(); s->bloomRtvB = nullptr; }
    if (s->bloomTexA) { s->bloomTexA->Release(); s->bloomTexA = nullptr; }
    if (s->bloomTexB) { s->bloomTexB->Release(); s->bloomTexB = nullptr; }
    s->bloomW = s->bloomH = 0;
    s->bloomUsed = false;
}

void ReleaseCaptureResources(ScState* s) {
    if (!s) return;
    if (s->capRtv) { s->capRtv->Release(); s->capRtv = nullptr; }
    if (s->capTex) { s->capTex->Release(); s->capTex = nullptr; }
    if (s->capStaging) { s->capStaging->Release(); s->capStaging = nullptr; }
    s->capW = s->capH = 0;
    s->capFmt = DXGI_FORMAT_UNKNOWN;
}

void ReleaseProcessingResources(ScState* s) {
    if (!s) return;
    // Cached real-back-buffer RTVs keep their back buffers alive; drop them
    // first so callers can safely ResizeBuffers right after this call.
    ReleaseCachedRealRtvs(s);
    ReleaseCaptureResources(s);
    NgxHdrDestroy(s->ngx); s->ngx = nullptr;
    ReleaseLut3D(s);
    ReleaseBrushMask(s);
    ReleaseCurveLut(s);
    ReleaseBloom(s);
    s->maskKeyValid = false;
    s->maskKeyRev = 0;
    s->maskKeyFile.clear();
    if (s->outSrv) { s->outSrv->Release(); s->outSrv = nullptr; }
    if (s->rtvIn) { s->rtvIn->Release(); s->rtvIn = nullptr; }
    if (s->inTex) { s->inTex->Release(); s->inTex = nullptr; }
    if (s->outTex) { s->outTex->Release(); s->outTex = nullptr; }
    if (s->regionCb) { s->regionCb->Release(); s->regionCb = nullptr; }
    if (s->postCb) { s->postCb->Release(); s->postCb = nullptr; }
    if (s->cb) { s->cb->Release(); s->cb = nullptr; }
    if (s->rsNoCull) { s->rsNoCull->Release(); s->rsNoCull = nullptr; }
    if (s->smp) { s->smp->Release(); s->smp = nullptr; }
    if (s->psBloomExtract) { s->psBloomExtract->Release(); s->psBloomExtract = nullptr; }
    if (s->psBloomBlurH) { s->psBloomBlurH->Release(); s->psBloomBlurH = nullptr; }
    if (s->psBloomBlurV) { s->psBloomBlurV->Release(); s->psBloomBlurV = nullptr; }
    if (s->psPost) { s->psPost->Release(); s->psPost = nullptr; }
    if (s->psHdrFallback) { s->psHdrFallback->Release(); s->psHdrFallback = nullptr; }
    if (s->psNeutral) { s->psNeutral->Release(); s->psNeutral = nullptr; }
    if (s->psCopy) { s->psCopy->Release(); s->psCopy = nullptr; }
    if (s->vs) { s->vs->Release(); s->vs = nullptr; }
    s->w = s->h = 0;
    s->realFmt = DXGI_FORMAT_UNKNOWN;
    s->ready = false;
    s->failed = false;
}

bool EnsureProcessingResources(ScState* s, UINT w, UINT h, DXGI_FORMAT realFmt) {
    if (s->ready && s->w == w && s->h == h && s->realFmt == realFmt) return true;
    if (s->failed) return false;
    if (s->ready) ReleaseProcessingResources(s);

    if (realFmt != DXGI_FORMAT_R16G16B16A16_FLOAT && realFmt != DXGI_FORMAT_R10G10B10A2_UNORM) {
        HdrLog("skip non-HDR real swapchain fmt=%d %ux%u", (int)realFmt, w, h);
        s->failed = true;
        return false;
    }

    s->w = w;
    s->h = h;
    s->realFmt = realFmt;

    const std::string shaderSrc = GetShadersHlsl();
    auto compile = [&](const char* entry, const char* target, ID3DBlob** blob) -> bool {
        ID3DBlob* err = nullptr;
        HRESULT hr = D3DCompile(shaderSrc.data(), shaderSrc.size(), "rtxhdr", nullptr, nullptr, entry, target, 0, 0, blob, &err);
        if (FAILED(hr) || !*blob) {
            HdrLog("shader %s compile failed: %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
            if (err) err->Release();
            return false;
        }
        if (err) err->Release();
        return true;
    };

    ID3DBlob* b = nullptr;
    if (!compile("VSMain", "vs_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->vs);
    b->Release();

    if (!compile("PSCopy", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psCopy);
    b->Release();

    if (!compile("PSNeutral", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psNeutral);
    b->Release();

    if (!compile("PSHdrFallback", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psHdrFallback);
    b->Release();

    if (!compile("PSPostProcess", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psPost);
    b->Release();

    if (!compile("PSBloomExtract", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psBloomExtract);
    b->Release();

    if (!compile("PSBloomBlurH", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psBloomBlurH);
    b->Release();

    if (!compile("PSBloomBlurV", "ps_5_0", &b)) { s->failed = true; return false; }
    s->dev->CreatePixelShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &s->psBloomBlurV);
    b->Release();

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = 16;
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    s->dev->CreateBuffer(&cbd, nullptr, &s->cb);

    D3D11_BUFFER_DESC pcbd = cbd;
    pcbd.ByteWidth = sizeof(PostCB); // PostP: 4 float4 = 64 bytes
    s->dev->CreateBuffer(&pcbd, nullptr, &s->postCb);

    D3D11_BUFFER_DESC rcbd = cbd;
    rcbd.ByteWidth = sizeof(RegionCB); // RegionP: 91 float4 = 1456 bytes (16-byte aligned)
    if (FAILED(s->dev->CreateBuffer(&rcbd, nullptr, &s->regionCb))) s->regionCb = nullptr;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    s->dev->CreateSamplerState(&sd, &s->smp);

    D3D11_RASTERIZER_DESC rsd{};
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    rsd.FrontCounterClockwise = FALSE;
    rsd.DepthClipEnable = FALSE;
    rsd.ScissorEnable = FALSE;
    s->dev->CreateRasterizerState(&rsd, &s->rsNoCull);

    // NGX TrueHDR input (R8G8B8A8_UNORM) & output (R16G16B16A16_FLOAT with UAV)
    D3D11_TEXTURE2D_DESC id{};
    id.Width = w;
    id.Height = h;
    id.MipLevels = 1;
    id.ArraySize = 1;
    id.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    id.SampleDesc = {1, 0};
    id.Usage = D3D11_USAGE_DEFAULT;
    id.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS;
    s->dev->CreateTexture2D(&id, nullptr, &s->inTex);
    if (s->inTex) s->dev->CreateRenderTargetView(s->inTex, nullptr, &s->rtvIn);

    D3D11_TEXTURE2D_DESC od = id;
    od.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    s->dev->CreateTexture2D(&od, nullptr, &s->outTex);
    if (s->outTex) s->dev->CreateShaderResourceView(s->outTex, nullptr, &s->outSrv);

    if (s->inTex && s->outTex && s->rtvIn) {
        s->ngx = NgxHdrCreate(s->dev, w, h);
    }
    HdrLog("resources ready %ux%u realFmt=%d ngx=%p", w, h, (int)realFmt, (void*)s->ngx);

    s->ready = s->vs && s->psCopy && s->psNeutral && s->psHdrFallback && s->psPost &&
               s->psBloomExtract && s->psBloomBlurH && s->psBloomBlurV &&
               s->cb && s->postCb && s->regionCb && s->smp;
    return s->ready;
}

// Fit the shadow backbuffer into at most 960x540 while preserving aspect ratio,
// keeping even dimensions >= 16 (needed by the 24-bit BMP row padding).
static void ComputeCaptureSize(UINT shadowW, UINT shadowH, UINT& outW, UINT& outH) {
    double scale = (std::min)(960.0 / (double)shadowW, 540.0 / (double)shadowH);
    if (scale > 1.0) scale = 1.0;
    UINT w = (std::max)(16u, (UINT)(shadowW * scale + 0.5));
    UINT h = (std::max)(16u, (UINT)(shadowH * scale + 0.5));
    w &= ~1u;
    h &= ~1u;
    outW = w;
    outH = h;
}

// Render the clean (pre-HDR) shadow backbuffer into a 24-bit BGR Windows BMP
// and atomically replace dstPath via a temporary file + MoveFileExW.
bool CaptureShadowBufferToBmp(ScState* s, const std::wstring& dstPath, D3D11StateGuard& guard) {
    if (!s || !s->dev || !s->ctx || !s->shadowSrv || !s->vs || !s->psCopy || !s->smp ||
        s->shadowW < 16 || s->shadowH < 16 || dstPath.empty()) {
        return false;
    }
    UINT w = 0, h = 0;
    ComputeCaptureSize(s->shadowW, s->shadowH, w, h);
    const bool srgb = (s->shadowFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                       s->shadowFmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
    const DXGI_FORMAT fmt = srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;

    if (s->capW != w || s->capH != h || s->capFmt != fmt ||
        !s->capTex || !s->capRtv || !s->capStaging) {
        ReleaseCaptureResources(s);
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = fmt;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET;
        if (FAILED(s->dev->CreateTexture2D(&td, nullptr, &s->capTex)) || !s->capTex) {
            ReleaseCaptureResources(s);
            return false;
        }
        if (FAILED(s->dev->CreateRenderTargetView(s->capTex, nullptr, &s->capRtv)) || !s->capRtv) {
            ReleaseCaptureResources(s);
            return false;
        }
        D3D11_TEXTURE2D_DESC sd = td;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.BindFlags = 0;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(s->dev->CreateTexture2D(&sd, nullptr, &s->capStaging)) || !s->capStaging) {
            ReleaseCaptureResources(s);
            return false;
        }
        s->capW = w;
        s->capH = h;
        s->capFmt = fmt;
    }

    guard.SetCleanFullscreenState(w, h);
    if (s->rsNoCull) s->ctx->RSSetState(s->rsNoCull);
    s->ctx->OMSetRenderTargets(1, &s->capRtv, nullptr);
    s->ctx->VSSetShader(s->vs, nullptr, 0);
    s->ctx->PSSetShader(s->psCopy, nullptr, 0);
    s->ctx->PSSetShaderResources(0, 1, &s->shadowSrv);
    s->ctx->PSSetSamplers(0, 1, &s->smp);
    s->ctx->Draw(3, 0);
    ID3D11ShaderResourceView* nullSrv = nullptr;
    s->ctx->PSSetShaderResources(0, 1, &nullSrv);
    ID3D11RenderTargetView* nullRtv = nullptr;
    s->ctx->OMSetRenderTargets(1, &nullRtv, nullptr);

    s->ctx->CopyResource(s->capStaging, s->capTex);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(s->ctx->Map(s->capStaging, 0, D3D11_MAP_READ, 0, &mapped)) || !mapped.pData) {
        return false;
    }

    const DWORD stride = ((w * 3u + 3u) / 4u) * 4u;
    const DWORD imageBytes = stride * h;
    std::vector<uint8_t> row(stride, 0);

    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42; // 'BM'
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + imageBytes;
    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = (LONG)w;
    bih.biHeight = (LONG)h; // positive = bottom-up rows
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = imageBytes;

    const std::wstring tmp = dstPath + L".tmp";
    HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool ok = (file != INVALID_HANDLE_VALUE);
    if (ok) {
        DWORD written = 0;
        ok = WriteFile(file, &bfh, sizeof(bfh), &written, nullptr) != FALSE && written == sizeof(bfh) &&
             WriteFile(file, &bih, sizeof(bih), &written, nullptr) != FALSE &&
             written == sizeof(bih);
        // Bottom-up DIB order: write source rows from h-1 down to 0.
        for (UINT y = h; ok && y > 0; --y) {
            const uint8_t* src = (const uint8_t*)mapped.pData + (size_t)(y - 1) * mapped.RowPitch;
            for (UINT x = 0; x < w; ++x) {
                row[x * 3 + 0] = src[x * 4 + 2]; // B
                row[x * 3 + 1] = src[x * 4 + 1]; // G
                row[x * 3 + 2] = src[x * 4 + 0]; // R
            }
            ok = WriteFile(file, row.data(), stride, &written, nullptr) != FALSE &&
                 written == stride;
        }
        CloseHandle(file);
    }
    s->ctx->Unmap(s->capStaging, 0);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), dstPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

static float HalfToFloat(unsigned short h) {
    unsigned int sign = (h & 0x8000u) ? 0x80000000u : 0u;
    unsigned int exp = (h >> 10) & 0x1Fu;
    unsigned int mant = h & 0x03FFu;
    unsigned int bits = 0;
    if (exp == 0) {
        if (mant == 0) bits = sign;
        else {
            float f = (float)mant / 1024.0f * (1.0f / 16384.0f);
            return sign ? -f : f;
        }
    } else if (exp == 0x1Fu) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp - 15u + 127u) << 23) | (mant << 13);
    }
    float out = 0.0f;
    memcpy(&out, &bits, sizeof(out));
    return out;
}

static void SampleTextureStats(ID3D11Device* dev, ID3D11DeviceContext* ctx, ID3D11Texture2D* tex,
                               double* avgOut, double* maxOut) {
    *avgOut = -1.0; *maxOut = -1.0;
    if (!dev || !ctx || !tex) return;
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    if (td.Width < 16 || td.Height < 16) return;

    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = 1; sd.Height = 1; sd.MipLevels = 1; sd.ArraySize = 1;
    sd.Format = td.Format; sd.SampleDesc = {1, 0};
    sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* stg = nullptr;
    if (FAILED(dev->CreateTexture2D(&sd, nullptr, &stg)) || !stg) return;

    double sum = 0.0, mx = 0.0;
    int count = 0;
    for (int gy = 1; gy <= 8; gy++) {
        UINT y = (td.Height * (UINT)gy) / 9;
        for (int gx = 1; gx <= 8; gx++) {
            UINT x = (td.Width * (UINT)gx) / 9;
            D3D11_BOX box{x, y, 0, x + 1, y + 1, 1};
            ctx->CopySubresourceRegion(stg, 0, 0, 0, 0, tex, 0, &box);
            D3D11_MAPPED_SUBRESOURCE m{};
            if (SUCCEEDED(ctx->Map(stg, 0, D3D11_MAP_READ, 0, &m))) {
                double r = 0, g = 0, b = 0;
                if (td.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
                    const unsigned short* p = (const unsigned short*)m.pData;
                    r = HalfToFloat(p[0]); g = HalfToFloat(p[1]); b = HalfToFloat(p[2]);
                } else {
                    const unsigned char* p = (const unsigned char*)m.pData;
                    r = p[0] / 255.0; g = p[1] / 255.0; b = p[2] / 255.0;
                }
                ctx->Unmap(stg, 0);
                double lum = (r + g + b) / 3.0;
                sum += lum;
                double pmx = r > g ? (r > b ? r : b) : (g > b ? g : b);
                if (pmx > mx) mx = pmx;
                count++;
            }
        }
    }
    stg->Release();
    if (count > 0) {
        *avgOut = sum / count;
        *maxOut = mx;
    }
}

static bool WriteDynamicBuffer(ID3D11DeviceContext* ctx, ID3D11Buffer* buf, const void* src, size_t bytes) {
    if (!ctx || !buf || !src) return false;
    D3D11_MAPPED_SUBRESOURCE map{};
    if (FAILED(ctx->Map(buf, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)) || !map.pData) return false;
    memcpy(map.pData, src, bytes);
    ctx->Unmap(buf, 0);
    return true;
}

void FillPostCb(ScState* s) {
    if (!s || !s->postCb || !s->ctx) return;
    const Params& p = s->params;
    auto cl = [](double v, double lo, double hi) { return (float)(std::max)(lo, (std::min)(hi, v)); };
    const bool curveOn = p.curveEnabled != 0 && !CurveIsIdentity(p.curvePoints) && s->curveSrv != nullptr;
    PostCB cb{};
    cb.pp0[0] = (float)(s->winSdrWhiteNits / 80.0);
    cb.pp0[1] = (float)(p.peak / 80.0);
    cb.pp0[2] = (float)(p.highlightRolloff / 100.0);
    cb.pp0[3] = (float)(p.shadowLift / 100.0);
    cb.pp1[0] = (float)(p.vibrance / 100.0);
    cb.pp1[1] = p.skinProtect ? 1.0f : 0.0f;
    cb.pp1[2] = (float)(p.lutStrength / 100.0);
    cb.pp1[3] = (s->lutSrv && s->lutSize > 1) ? (float)s->lutSize : 0.0f;
    cb.pp2[0] = cl(p.whiteBalanceTemp / 50.0, -1.0, 1.0);
    cb.pp2[1] = cl(p.whiteBalanceTint / 50.0, -1.0, 1.0);
    cb.pp2[2] = curveOn ? 1.0f : 0.0f;
    cb.pp2[3] = cl(p.bloomStrength / 100.0, 0.0, 1.0);
    cb.pp3[0] = cl(p.bloomThreshold / 100.0, 1.0, 3.0);
    cb.pp3[1] = cl(p.bloomRadius / 100.0, 0.1, 1.0);
    cb.pp3[2] = (s->bloomUsed && s->bloomSrvA) ? 1.0f : 0.0f;
    cb.pp3[3] = 0.0f;
    WriteDynamicBuffer(s->ctx, s->postCb, &cb, sizeof(cb));
}

// b0 values for the post pass (PSPostProcess only declares P for interface
// compatibility; it always binds all three constant buffers).
void FillBaseCb(ScState* s) {
    if (!s || !s->cb || !s->ctx) return;
    const Params& p = s->params;
    float data[4] = {
        (float)(s->winSdrWhiteNits / 80.0),
        (float)(p.peak / 80.0),
        (float)p.contrast,
        (float)p.saturation
    };
    WriteDynamicBuffer(s->ctx, s->cb, data, sizeof(data));
}

// Pack RegionP (1456 bytes = 91 float4), slots exactly as declared in HLSL:
//   0 g_regMeta, 1 g_regScreen, 2 g_regBrush, 3..10 g_regRects[8],
//   11..18 g_regStyle[8], 19..26 g_regEffect[8], 27..34 g_regHue[8],
//   35..82 g_regPolyPts[48], 83..90 g_regColor[8].
void FillRegionCb(ScState* s, bool postActive) {
    if (!s || !s->regionCb || !s->ctx) return;
    const Params& p = s->params;
    RegionCB cb{}; // zero-initializes every slot (unused layers / vertices stay zero)
    std::vector<HdrRegion> regs = p.regions;
    if (regs.empty() && !p.regionsExplicit) regs.push_back(HdrRegion{}); // legacy v1 fallback when "regions" key is absent
    if (regs.size() > 8) regs.resize(8);

    double topFeather = p.regionFeather;
    if (!std::isfinite(topFeather)) topFeather = 3.0;
    topFeather = (std::max)(0.0, (std::min)(20.0, topFeather));
    const bool regionOn = (p.regionEnabled != 0) && s->w > 0 && s->h > 0;
    const float aspect = (s->h > 0) ? (float)s->w / (float)s->h : 1.0f;
    const float kPi = 3.14159265358979323846f;

    cb.meta[0] = regionOn ? 1.0f : 0.0f;                    // regionEnabled
    cb.meta[1] = (float)regs.size();                        // count (0..8)
    cb.meta[2] = p.regionBaseHdr ? 1.0f : 0.0f;             // baseHdr
    cb.meta[3] = p.regionShowBorder ? 1.0f : 0.0f;          // showBorder

    cb.screen[0] = aspect;
    cb.screen[1] = (s->h > 0) ? 1.0f / (float)s->h : 0.0f;  // invHeight (pixel height units)
    cb.screen[2] = postActive ? 1.0f : 0.0f;                // postActive
    cb.screen[3] = p.regionBrushEnabled ? 1.0f : 0.0f;      // brushEnabled

    double bs = std::isfinite(p.regionBrushStrength) ? p.regionBrushStrength : 100.0;
    bs = (std::max)(0.0, (std::min)(1.5, bs / 100.0));
    double bl = std::isfinite(p.regionBrushLumaMin) ? p.regionBrushLumaMin : 0.0;
    bl = (std::max)(0.0, (std::min)(0.95, bl / 100.0));
    double be = std::isfinite(p.regionBrushExcludeStrength) ? p.regionBrushExcludeStrength : 100.0;
    be = (std::max)(0.0, (std::min)(1.0, be / 100.0));
    cb.brush[0] = (float)bs;                                // brushStrength (0..1.5)
    cb.brush[1] = (float)bl;                                // brushLumaMin (0..0.95)
    cb.brush[2] = (s->brushSrv != nullptr) ? 1.0f : 0.0f;   // hasBrushTex
    cb.brush[3] = (float)be;                                // exclude brush strength (0..1)

    for (size_t i = 0; i < regs.size(); i++) {
        HdrRegion r = SanitizeHdrRegion(regs[i]);
        if (r.featherInherit) r.feather = (float)topFeather; // missing layer feather => legacy top-level
        cb.rects[i][0] = r.x; cb.rects[i][1] = r.y; cb.rects[i][2] = r.w; cb.rects[i][3] = r.h;
        cb.style[i][0] = (float)r.mode;
        cb.style[i][1] = (float)r.shape;
        cb.style[i][2] = r.angle * kPi / 180.0f;            // degrees -> radians
        cb.style[i][3] = r.radius / 100.0f;                 // percent -> 0..1
        cb.effect[i][0] = r.feather / 100.0f;               // 0..0.20
        cb.effect[i][1] = r.strength / 100.0f;              // mode-dependent 0..1.5/1.0/0.8
        cb.effect[i][2] = r.lumaMin / 100.0f;               // 0..0.95
        cb.effect[i][3] = r.hueEnabled ? 1.0f : 0.0f;
        int polyCount = 0;
        const int vertexOffset = (int)i * 12;               // vertex slot offset (0,12,...,84)
        if (r.shape == 3) {
            polyCount = (std::min)(12, (int)r.pts.size() / 2);
            for (int j = 0; j < polyCount; j++) {
                const int slot = vertexOffset + j;
                cb.polyPts[slot >> 1][(slot & 1) ? 2 : 0] = r.pts[(size_t)j * 2 + 0];
                cb.polyPts[slot >> 1][(slot & 1) ? 3 : 1] = r.pts[(size_t)j * 2 + 1];
            }
        }
        cb.hue[i][0] = r.hueCenter;
        cb.hue[i][1] = r.hueRange;
        cb.hue[i][2] = (float)vertexOffset;                 // polyOffset in vertex slots
        cb.hue[i][3] = (float)polyCount;
        cb.color[i][0] = r.temp / 50.0f;                    // local temp [-1..1]
        cb.color[i][1] = r.contrast / 50.0f;                // local contrast [-1..1]
        cb.color[i][2] = r.saturation / 50.0f;              // local saturation [-1..1]
        cb.color[i][3] = (r.visible ? 0.0f : 1.0f) + (r.inverted ? 2.0f : 0.0f); // bit0=hidden, bit1=inverted
    }
    if (!WriteDynamicBuffer(s->ctx, s->regionCb, &cb, sizeof(cb))) {
        static int warned = 0;
        if (warned++ < 5) HdrLog("regionCb Map(WRITE_DISCARD) failed");
    }
}

// Lazily allocate the quarter-resolution bloom ping-pong pair
// (R16G16B16A16_FLOAT). Only called when postEnabled && bloomStrength > 0.5.
bool EnsureBloom(ScState* s) {
    if (!s || !s->dev || !s->ctx) return false;
    const UINT wantW = (std::max)(s->w / 4u, 16u);
    const UINT wantH = (std::max)(s->h / 4u, 16u);
    if (s->bloomTexA && s->bloomTexB && s->bloomSrvA && s->bloomSrvB && s->bloomRtvA && s->bloomRtvB &&
        s->bloomW == wantW && s->bloomH == wantH) return true;
    ReleaseBloom(s);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = wantW;
    td.Height = wantH;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc = {1, 0};
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    HRESULT hr = s->dev->CreateTexture2D(&td, nullptr, &s->bloomTexA);
    if (SUCCEEDED(hr) && s->bloomTexA) hr = s->dev->CreateTexture2D(&td, nullptr, &s->bloomTexB);
    if (SUCCEEDED(hr) && s->bloomTexB) hr = s->dev->CreateShaderResourceView(s->bloomTexA, nullptr, &s->bloomSrvA);
    if (SUCCEEDED(hr) && s->bloomSrvA) hr = s->dev->CreateShaderResourceView(s->bloomTexB, nullptr, &s->bloomSrvB);
    if (SUCCEEDED(hr) && s->bloomSrvB) hr = s->dev->CreateRenderTargetView(s->bloomTexA, nullptr, &s->bloomRtvA);
    if (SUCCEEDED(hr) && s->bloomRtvA) hr = s->dev->CreateRenderTargetView(s->bloomTexB, nullptr, &s->bloomRtvB);
    if (FAILED(hr) || !s->bloomRtvB) {
        HdrLog("bloom resources failed hr=0x%08lX (%ux%u)", (unsigned long)hr, wantW, wantH);
        ReleaseBloom(s);
        return false;
    }
    s->bloomW = wantW;
    s->bloomH = wantH;
    return true;
}

// Three lightweight fullscreen pixel-shader passes:
//   outTex -> bloomTexA (PSBloomExtract, soft-knee bright pass)
//   bloomTexA -> bloomTexB (PSBloomBlurH, 9-tap horizontal Gaussian)
//   bloomTexB -> bloomTexA (PSBloomBlurV, 9-tap vertical Gaussian)
bool RunBloomPasses(ScState* s, D3D11StateGuard& guard, bool postActive) {
    if (!s || !s->ctx || !s->outSrv || !s->smp || !s->vs || !s->cb || !s->postCb || !s->regionCb) return false;
    if (!s->psBloomExtract || !s->psBloomBlurH || !s->psBloomBlurV) return false;
    if (!EnsureBloom(s)) return false;

    FillBaseCb(s);
    FillPostCb(s);
    FillRegionCb(s, postActive);

    guard.SetCleanFullscreenState(s->w, s->h);
    if (s->rsNoCull) s->ctx->RSSetState(s->rsNoCull);
    D3D11_VIEWPORT vp{ 0.f, 0.f, (float)s->bloomW, (float)s->bloomH, 0.f, 1.f };
    s->ctx->RSSetViewports(1, &vp);
    s->ctx->VSSetShader(s->vs, nullptr, 0);
    s->ctx->PSSetSamplers(0, 1, &s->smp);
    ID3D11Buffer* cbs[3] = { s->cb, s->postCb, s->regionCb };
    s->ctx->PSSetConstantBuffers(0, 3, cbs);

    auto pass = [&](ID3D11PixelShader* ps, ID3D11RenderTargetView* rtv, ID3D11ShaderResourceView* in) -> bool {
        if (!ps || !rtv || !in) return false;
        s->ctx->OMSetRenderTargets(1, &rtv, nullptr);
        s->ctx->PSSetShader(ps, nullptr, 0);
        s->ctx->PSSetShaderResources(0, 1, &in);
        s->ctx->Draw(3, 0);
        ID3D11ShaderResourceView* nullSrv = nullptr;
        ID3D11RenderTargetView* nullRtv = nullptr;
        s->ctx->PSSetShaderResources(0, 1, &nullSrv);
        s->ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
        return true;
    };
    const bool ok = pass(s->psBloomExtract, s->bloomRtvA, s->outSrv) &&
                    pass(s->psBloomBlurH, s->bloomRtvB, s->bloomSrvA) &&
                    pass(s->psBloomBlurV, s->bloomRtvA, s->bloomSrvB);
    ID3D11ShaderResourceView* nullSrvs[6] = {};
    s->ctx->PSSetShaderResources(0, 6, nullSrvs);
    ID3D11Buffer* nullCbs[3] = {};
    s->ctx->PSSetConstantBuffers(0, 3, nullCbs);
    s->ctx->OMSetRenderTargets(0, nullptr, nullptr);
    return ok;
}

bool RunPostProcessToRealBack(ScState* s, ID3D11Texture2D* realBack, D3D11StateGuard& guard, bool postActive) {
    if (!s->outSrv || !s->psPost || !s->cb || !s->postCb || !s->regionCb || !s->shadowSrv || !s->smp || !realBack) return false;
    // Per-swapchain RTV cache: flip-model back buffers are reused across frames,
    // so the RTV is created once per buffer instead of every frame. The pointer
    // is owned by ScState::cachedRtvs (never Release() it here).
    ID3D11RenderTargetView* rtv = GetOrCreateRealRtv(s, realBack);
    if (!rtv) {
        HdrLog("CreateRTV(realBack post) failed");
        return false;
    }

    FillBaseCb(s);
    FillPostCb(s);
    FillRegionCb(s, postActive);

    guard.SetCleanFullscreenState(s->w, s->h);
    if (s->rsNoCull) s->ctx->RSSetState(s->rsNoCull);
    s->ctx->OMSetRenderTargets(1, &rtv, nullptr);
    s->ctx->VSSetShader(s->vs, nullptr, 0);
    s->ctx->PSSetShader(s->psPost, nullptr, 0);
    // t0 = TrueHDR FP16 output, t1 = optional 3D LUT, t2 = original SDR shadow
    // buffer, t3 = optional RG8 brush mask, t4 = optional 1D curve LUT,
    // t5 = optional blurred bloom texture.
    ID3D11ShaderResourceView* srvs[6] = { s->outSrv, s->lutSrv, s->shadowSrv, s->brushSrv,
                                          s->curveSrv, s->bloomUsed ? s->bloomSrvA : nullptr };
    s->ctx->PSSetShaderResources(0, 6, srvs);
    s->ctx->PSSetSamplers(0, 1, &s->smp);
    // b0 = P, b1 = PostP (64 bytes), b2 = RegionP (1456 bytes)
    ID3D11Buffer* psCbs[3] = { s->cb, s->postCb, s->regionCb };
    s->ctx->PSSetConstantBuffers(0, 3, psCbs);
    s->ctx->Draw(3, 0);

    // Unbind t0..t5 and b0..b2 immediately after Draw to avoid D3D11 hazard warnings.
    ID3D11ShaderResourceView* nullSrvs[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
    s->ctx->PSSetShaderResources(0, 6, nullSrvs);
    ID3D11Buffer* nullCbs[3] = { nullptr, nullptr, nullptr };
    s->ctx->PSSetConstantBuffers(0, 3, nullCbs);
    s->ctx->OMSetRenderTargets(0, nullptr, nullptr);
    return true;
}

void RunShaderToRealBack(ScState* s, ID3D11Texture2D* realBack, ID3D11PixelShader* ps,
                         float white, float peak, float contrast, float saturation,
                         D3D11StateGuard& guard) {
    if (!s->shadowSrv || !s->psPost || !s->cb || !s->postCb || !s->regionCb || !s->smp || !realBack || !ps) return;
    ID3D11RenderTargetView* rtv = GetOrCreateRealRtv(s, realBack);
    if (!rtv) {
        HdrLog("CreateRTV(realBack) failed");
        return;
    }

    float data[4] = {white, peak, contrast, saturation};
    WriteDynamicBuffer(s->ctx, s->cb, data, sizeof(data));
    // PSHdrFallback reads PostP (b1: g_ppSdrWhite / g_ppPeak for native-SDR
    // passthrough, strength boost and border scaling) and RegionP (b2).
    // Always bind valid buffers, even when regions are disabled (g_regMeta.x = 0),
    // so the shader can never observe stale application data left in b1/b2.
    FillPostCb(s);
    FillRegionCb(s, false);

    guard.SetCleanFullscreenState(s->w, s->h);
    if (s->rsNoCull) s->ctx->RSSetState(s->rsNoCull);
    s->ctx->OMSetRenderTargets(1, &rtv, nullptr);
    s->ctx->VSSetShader(s->vs, nullptr, 0);
    s->ctx->PSSetShader(ps, nullptr, 0);
    // Fallback/neutral/copy only semantically need t0/t2/t3, but all six slots
    // are bound: in the fallback pass t0 and t2 are both the SDR shadow buffer.
    ID3D11ShaderResourceView* srvs[6] = { s->shadowSrv, nullptr, s->shadowSrv, s->brushSrv, nullptr, nullptr };
    s->ctx->PSSetShaderResources(0, 6, srvs);
    s->ctx->PSSetSamplers(0, 1, &s->smp);
    ID3D11Buffer* cbs[3] = { s->cb, s->postCb, s->regionCb };
    s->ctx->PSSetConstantBuffers(0, 3, cbs);
    s->ctx->Draw(3, 0);

    // Unbind t0..t5 and b0..b2 immediately after Draw.
    ID3D11ShaderResourceView* nullSrvs[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
    s->ctx->PSSetShaderResources(0, 6, nullSrvs);
    ID3D11Buffer* nullCbs[3] = { nullptr, nullptr, nullptr };
    s->ctx->PSSetConstantBuffers(0, 3, nullCbs);
    s->ctx->OMSetRenderTargets(0, nullptr, nullptr);
}

void WrapperProcessFrame(IDXGISwapChain* real, DXGI_FORMAT origFmt, const char* where, HWND hwnd) {
    (void)where;
    if (!g_enabled || FlagExists(L"dxgi-proxy-noexpand")) return;

    std::lock_guard<std::mutex> lk(g_statesMtx);
    ScState* s = GetStateLocked(real);
    if (!s) return;
    if (hwnd) s->hwnd = hwnd;
    if (s->failed || !s->ctx) return;

    // If Wallpaper Engine has not called GetBuffer yet, nothing has been drawn into shadowTex
    if (!s->shadowTex) return;

    ID3D11Texture2D* realBack = nullptr;
    if (FAILED(real->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&realBack)) || !realBack) {
        return;
    }

    D3D11_TEXTURE2D_DESC rbd{};
    realBack->GetDesc(&rbd);

    if (rbd.Width != s->shadowW || rbd.Height != s->shadowH) {
        EnsureShadowBuffer(s, origFmt);
    }
    if (!EnsureProcessingResources(s, rbd.Width, rbd.Height, rbd.Format)) {
        realBack->Release();
        return;
    }

    ReloadParamsForState(s);
    if (s->params.postEnabled) EnsureCurveLut(s);
    s->bloomUsed = false;
    // Present-thread mask reload: when regionMaskFile or regionMaskRev changes,
    // EnsureBrushMask drops the old RG8 texture/SRV and loads the new .rhm.
    EnsureBrushMask(s);

    // Per-swapchain monitor state: Wallpaper Engine can drive a separate wallpaper per
    // monitor, so Windows HDR/SDR state must come from the monitor that hosts THIS
    // swapchain's window rather than always from the primary monitor.
    DWORD nowTick = GetTickCount();
    if (!s->dispValid || nowTick - s->dispTick >= 1000) {
        s->dispValid = true;
        s->dispTick = nowTick;
        bool hdrOn = s->winHdrEnabled;
        double sdrWhite = s->winSdrWhiteNits;
        QueryWindowsDisplayState(s->hwnd, hdrOn, sdrWhite, true);
        s->winHdrEnabled = hdrOn;
        s->winSdrWhiteNits = sdrWhite;
    }
    // Save & restore full D3D11 immediate context state around all proxy & NGX work
    D3D11StateGuard guard(s->ctx);

    RtxHdrIpcCtrl* ipc = ProxyLiveIpc();
    bool compareBypass = false;
    if (ipc) {
        if (InterlockedCompareExchange(&ipc->compareActive, 0, 0) != 0) {
            const LONG ownerPid = InterlockedCompareExchange(&ipc->compareOwnerPid, 0, 0);
            if (ownerPid > 0) {
                const DWORD checkTick = GetTickCount();
                if (s->compareCheckTick == 0 || checkTick - s->compareCheckTick >= 1000) {
                    s->compareCheckTick = checkTick;
                    if (!IsLiveProcessAlive(ownerPid)) {
                        InterlockedExchange(&ipc->compareActive, 0);
                        InterlockedExchange(&ipc->compareOwnerPid, 0);
                    }
                }
            }
        }
        // Zero-latency original-image bypass: force native SDR passthrough via
        // psNeutral, without touching any config file.
        compareBypass = (InterlockedCompareExchange(&ipc->compareActive, 0, 0) != 0);
    }

    const Params& P = s->params;
    const bool hdrActive = !compareBypass && s->winHdrEnabled &&
                           (P.hdrEnabled != 0) && (P.wpHdrEnabled != 0);

    if (hdrActive && s->ngx && rbd.Format == DXGI_FORMAT_R16G16B16A16_FLOAT) {
        // Copy or convert shadowTex -> inTex (R8G8B8A8_UNORM)
        if (s->shadowFmt == DXGI_FORMAT_R8G8B8A8_UNORM && s->shadowW == s->w && s->shadowH == s->h) {
            s->ctx->CopyResource(s->inTex, s->shadowTex);
        } else {
            guard.SetCleanFullscreenState(s->w, s->h);
            if (s->rsNoCull) s->ctx->RSSetState(s->rsNoCull);
            s->ctx->OMSetRenderTargets(1, &s->rtvIn, nullptr);
            s->ctx->VSSetShader(s->vs, nullptr, 0);
            s->ctx->PSSetShader(s->psCopy, nullptr, 0);
            s->ctx->PSSetShaderResources(0, 1, &s->shadowSrv);
            s->ctx->PSSetSamplers(0, 1, &s->smp);
            s->ctx->Draw(3, 0);
            ID3D11ShaderResourceView* nullSrv = nullptr;
            s->ctx->PSSetShaderResources(0, 1, &nullSrv);
            s->ctx->OMSetRenderTargets(0, nullptr, nullptr);
        }

        // Unbind RTVs/SRVs before NGX compute dispatch
        ID3D11RenderTargetView* nullRtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
        ID3D11ShaderResourceView* nullSrvs[8] = {};
        s->ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, nullRtvs, nullptr);
        s->ctx->PSSetShaderResources(0, 8, nullSrvs);

        // Round + clamp in the double domain before casting to UINT: a
        // hand-edited/out-of-range config (negative or huge values) must not
        // trigger a floating-point -> unsigned conversion UB.
        const UINT c = (UINT)ClampRoundToInt(P.contrast * 200.0, 0, 200);
        const UINT sat = (UINT)ClampRoundToInt(P.saturation * 200.0, 0, 200);
        const UINT mg = (UINT)ClampRoundToInt(P.middleGray, 10, 100);
        const UINT ml = (UINT)ClampRoundToInt(P.peak, 400, 2000);

        bool ok = NgxHdrEvaluate(s->ngx, s->ctx, s->inTex, s->outTex, c, sat, mg, ml);
        if (ok) {
            bool postActive = false;
            if (P.postEnabled) {
                EnsureLut3D(s, P.lutPath);
                bool hasLut = (s->lutSrv != nullptr && s->lutSize > 1 && P.lutStrength > 0.5);
                postActive = (P.highlightRolloff > 0.5) ||
                             (fabs(P.shadowLift) > 0.5) ||
                             (fabs(P.vibrance) > 0.5) ||
                             hasLut ||
                             P.whiteBalanceTemp != 0 ||
                             P.whiteBalanceTint != 0 ||
                             (P.curveEnabled != 0 && !CurveIsIdentity(P.curvePoints)) ||
                             P.bloomStrength > 0;
            }
            const bool useRegion = (P.regionEnabled != 0);
            // Selective bloom: three quarter-res passes before the final
            // composite. Skipped entirely when strength is zero / post is off.
            if (postActive && P.bloomStrength > 0.5) {
                if (RunBloomPasses(s, guard, postActive)) s->bloomUsed = true;
                else HdrLog("bloom passes failed; continuing without bloom");
            }
            if (!postActive && !useRegion) {
                // Zero-overhead path: straight GPU copy of TrueHDR output.
                s->ctx->CopyResource(realBack, s->outTex);
            } else if (!RunPostProcessToRealBack(s, realBack, guard, postActive)) {
                // Degraded but still valid HDR output if the composite pass cannot be created.
                HdrLog("post/region composite failed (post=%d region=%d), using direct copy", postActive ? 1 : 0, useRegion ? 1 : 0);
                s->ctx->CopyResource(realBack, s->outTex);
            }
        } else {
            const float white = (float)(s->winSdrWhiteNits / 80.0);
            const float peak = (float)(P.peak / 80.0);
            RunShaderToRealBack(s, realBack, s->psNeutral, white, peak, 0.5f, 0.5f, guard);
        }

        s->frames++;
        if (s->frames == 60) {
            double sAvg = 0, sMax = 0, oAvg = 0, oMax = 0;
            SampleTextureStats(s->dev, s->ctx, s->shadowTex, &sAvg, &sMax);
            SampleTextureStats(s->dev, s->ctx, s->outTex, &oAvg, &oMax);
            HdrLog("verify frame=60 shadow(avg=%.4f max=%.4f) -> hdrOut(avg=%.4f max=%.4f ~%.0f nits)",
                   sAvg, sMax, oAvg, oMax, oMax * 80.0);
        }
        if (s->frames == 1 || s->frames == 60 || s->frames % 600 == 0) {
            HdrLog("model frames=%lld ok=%d c=%u s=%u mg=%u ml=%u (shadow=%ux%u fmt=%d)",
                   s->frames, ok ? 1 : 0, c, sat, mg, ml, s->shadowW, s->shadowH, (int)s->shadowFmt);
            if (s->frames == 1) {
                HdrLog("region cfg v2 enabled=%d baseHdr=%d border=%d layers=%zu featherDefault=%.2f brush=%d/%d lumaMin=%.1f exclude=%.0f mask=[%s] rev=%d hasTex=%d monitor=%s",
                       P.regionEnabled, P.regionBaseHdr, P.regionShowBorder,
                       P.regions.size(), P.regionFeather, P.regionBrushEnabled,
                       P.regionMaskFile.empty() ? 0 : 1, P.regionBrushLumaMin, P.regionBrushExcludeStrength,
                       P.regionMaskFile.c_str(), P.regionMaskRev, s->brushSrv ? 1 : 0,
                       s->monitorKey.c_str());
            }
        }
    } else if (!hdrActive) {
        // Master switch OFF: true neutral sRGB -> linear scRGB scaled by Windows SDR white level
        const float white = (float)(s->winSdrWhiteNits / 80.0);
        RunShaderToRealBack(s, realBack, s->psNeutral, white, 100.0f, 0.5f, 0.5f, guard);
        s->frames++;
        if (s->frames == 60) {
            double sAvg = 0, sMax = 0, bAvg = 0, bMax = 0;
            SampleTextureStats(s->dev, s->ctx, s->shadowTex, &sAvg, &sMax);
            SampleTextureStats(s->dev, s->ctx, realBack, &bAvg, &bMax);
            HdrLog("verify neutral frame=60 shadow(avg=%.4f max=%.4f) -> realBack(avg=%.4f max=%.4f ~%.0f nits)",
                   sAvg, sMax, bAvg, bMax, bMax * 80.0);
        }
        if (s->frames == 1 || s->frames % 600 == 0) {
            HdrLog("neutral SDR frames=%lld (sdrWhite=%.1f nits monitor=%s)", s->frames, s->winSdrWhiteNits, s->monitorKey.c_str());
        }
    } else {
        // HDR enabled but NGX unavailable: analytical HLSL fallback
        const float white = (float)((P.middleGray / 0.18) / 80.0);
        const float peak = (float)(P.peak / 80.0);
        RunShaderToRealBack(s, realBack, s->psHdrFallback, white, peak,
                            (float)P.contrast, (float)P.saturation, guard);
        s->frames++;
        if (s->frames == 1 || s->frames % 600 == 0) {
            HdrLog("fallback HDR frames=%lld (white=%.2f peak=%.2f)", s->frames, white, peak);
        }
    }

    // Clean shadow-backbuffer capture (replaces desktop BitBlt screenshots).
    // Runs inside the state guard so D3D11 state is fully restored afterwards.
    if (ipc && s->shadowSrv && s->vs && s->psCopy && s->smp) {
        const LONG reqSeq = InterlockedCompareExchange(&ipc->captureReqSeq, 0, 0);
        const bool monMatch = ipc->captureMonitorKey[0] == '\0' || s->monitorKey.empty() ||
                              _stricmp(ipc->captureMonitorKey, s->monitorKey.c_str()) == 0;
        const bool broadcast = (ipc->captureMonitorKey[0] == '\0');
        static LONG g_broadcastCaptureSeq = 0;
        const bool onDemand = (reqSeq != s->lastCaptureSeq) && monMatch &&
                              (!broadcast || reqSeq != InterlockedCompareExchange(&g_broadcastCaptureSeq, 0, 0));

        if (s->wpId != s->autoCapWpId) {
            s->autoCapFrames = 0;
            s->autoCapWpId = s->wpId;
        }
        if (s->autoCapFrames < 1000000u) s->autoCapFrames++;
        const std::string monKey = SanitizePreviewMonitorKey(s->monitorKey);
        const std::wstring monPath = LivePreviewBmpPath(DataDir(), monKey);
        const std::wstring genericPath = LivePreviewBmpPath(DataDir(), "");

        // Frame ~25 avoids the initial black frame; capture once per wallpaper so
        // the panel still has a clean frame even if WE pauses rendering later.
        const bool autoCapture = (!onDemand && s->autoCapFrames == 25);
        if (onDemand || autoCapture) {
            const std::wstring target = (autoCapture || !monKey.empty()) ? monPath : genericPath;
            if (CaptureShadowBufferToBmp(s, target, guard)) {
                InterlockedExchange(&ipc->captureW, (LONG)s->capW);
                InterlockedExchange(&ipc->captureH, (LONG)s->capH);
                strncpy_s(ipc->captureWpId, sizeof(ipc->captureWpId),
                          s->wpId.c_str(), _TRUNCATE);
                // Keep the generic fallback in sync without running a second GPU readback.
                if (target != genericPath) {
                    const std::wstring genericTmp = genericPath + L".tmp";
                    if (CopyFileW(target.c_str(), genericTmp.c_str(), FALSE)) {
                        if (!MoveFileExW(genericTmp.c_str(), genericPath.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                            DeleteFileW(genericTmp.c_str());
                        }
                    }
                }
                s->lastCaptureSeq = reqSeq;
                if (broadcast) InterlockedExchange(&g_broadcastCaptureSeq, reqSeq);
                if (onDemand) InterlockedExchange(&ipc->captureAckSeq, reqSeq);
            }
        }
    }

    realBack->Release();
}
