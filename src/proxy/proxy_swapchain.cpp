// Swap-chain wrapping (ScWrapper), per-swapchain state registry, shadow buffer
// and cached real-back-buffer RTVs.
#include "proxy_internal.h"

class ScWrapper : public IDXGISwapChain4 {
public:
    ScWrapper(IDXGISwapChain* real, DXGI_FORMAT origFmt, bool hdrUpgraded, HWND hwnd = nullptr)
        : real_(real), origFmt_(origFmt), hdrUpgraded_(hdrUpgraded), hwnd_(hwnd) {
        real_->QueryInterface(__uuidof(IDXGISwapChain1), (void**)&c1_);
        real_->QueryInterface(__uuidof(IDXGISwapChain2), (void**)&c2_);
        real_->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&c3_);
        real_->QueryInterface(__uuidof(IDXGISwapChain4), (void**)&c4_);
    }

    // ---------------- IUnknown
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
        return real_->QueryInterface(riid, ppv);
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref_); }

    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = InterlockedDecrement(&ref_);
        if (n == 0) {
            if (c4_) c4_->Release();
            if (c3_) c3_->Release();
            if (c2_) c2_->Release();
            if (c1_) c1_->Release();
            if (real_) {
                WrapperReleaseChain(real_);
                real_->Release();
            }
            delete this;
        }
        return n;
    }

    // ---------------- IDXGIObject
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID g, UINT n, const void* d) override { return real_->SetPrivateData(g, n, d); }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID g, const IUnknown* d) override { return real_->SetPrivateDataInterface(g, d); }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID g, UINT* n, void* d) override { return real_->GetPrivateData(g, n, d); }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID riid, void** p) override { return real_->GetParent(riid, p); }

    // ---------------- IDXGIDeviceSubObject
    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** d) override { return real_->GetDevice(riid, d); }

    // ---------------- IDXGISwapChain
    HRESULT STDMETHODCALLTYPE Present(UINT sync, UINT flags) override {
        if (hdrUpgraded_ && !(flags & DXGI_PRESENT_TEST)) {
            WrapperProcessFrame(real_, origFmt_, "Present", hwnd_);
        }
        return real_->Present(sync, flags);
    }

    HRESULT STDMETHODCALLTYPE GetBuffer(UINT idx, REFIID riid, void** surf) override {
        if (hdrUpgraded_) {
            return WrapperGetBuffer(real_, origFmt_, idx, riid, surf);
        }
        return real_->GetBuffer(idx, riid, surf);
    }

    HRESULT STDMETHODCALLTYPE SetFullscreenState(BOOL fs, IDXGIOutput* target) override { return real_->SetFullscreenState(fs, target); }
    HRESULT STDMETHODCALLTYPE GetFullscreenState(BOOL* fs, IDXGIOutput** target) override { return real_->GetFullscreenState(fs, target); }

    HRESULT STDMETHODCALLTYPE GetDesc(DXGI_SWAP_CHAIN_DESC* d) override {
        HRESULT hr = real_->GetDesc(d);
        if (SUCCEEDED(hr) && d && hdrUpgraded_ && origFmt_ != DXGI_FORMAT_UNKNOWN) {
            d->BufferDesc.Format = origFmt_;
        }
        return hr;
    }

    HRESULT STDMETHODCALLTYPE ResizeBuffers(UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT flags) override {
        WrapperBeforeResize(real_);
        if (f != DXGI_FORMAT_UNKNOWN) origFmt_ = f;
        DXGI_FORMAT want = hdrUpgraded_ ? WrapperHdrFormat() : f;
        HRESULT hr = real_->ResizeBuffers(n, w, h, want, flags);
        if (SUCCEEDED(hr)) WrapperAfterResize(real_, origFmt_, hdrUpgraded_);
        return hr;
    }

    HRESULT STDMETHODCALLTYPE ResizeTarget(const DXGI_MODE_DESC* t) override { return real_->ResizeTarget(t); }
    HRESULT STDMETHODCALLTYPE GetContainingOutput(IDXGIOutput** o) override { return real_->GetContainingOutput(o); }
    HRESULT STDMETHODCALLTYPE GetFrameStatistics(DXGI_FRAME_STATISTICS* s) override { return real_->GetFrameStatistics(s); }
    HRESULT STDMETHODCALLTYPE GetLastPresentCount(UINT* c) override { return real_->GetLastPresentCount(c); }

    // ---------------- IDXGISwapChain1
    HRESULT STDMETHODCALLTYPE GetDesc1(DXGI_SWAP_CHAIN_DESC1* d) override {
        if (!c1_) return E_NOINTERFACE;
        HRESULT hr = c1_->GetDesc1(d);
        if (SUCCEEDED(hr) && d && hdrUpgraded_ && origFmt_ != DXGI_FORMAT_UNKNOWN) {
            d->Format = origFmt_;
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE GetFullscreenDesc(DXGI_SWAP_CHAIN_FULLSCREEN_DESC* d) override { return c1_ ? c1_->GetFullscreenDesc(d) : E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE GetHwnd(HWND* h) override { return c1_ ? c1_->GetHwnd(h) : E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE GetCoreWindow(REFIID riid, void** p) override { return c1_ ? c1_->GetCoreWindow(riid, p) : E_NOINTERFACE; }

    HRESULT STDMETHODCALLTYPE Present1(UINT sync, UINT flags, const DXGI_PRESENT_PARAMETERS* pp) override {
        if (hdrUpgraded_ && !(flags & DXGI_PRESENT_TEST)) {
            WrapperProcessFrame(real_, origFmt_, "Present1", hwnd_);
        }
        return c1_ ? c1_->Present1(sync, flags, pp) : real_->Present(sync, flags);
    }

    BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported() override { return c1_ ? c1_->IsTemporaryMonoSupported() : FALSE; }
    HRESULT STDMETHODCALLTYPE GetRestrictToOutput(IDXGIOutput** o) override { return c1_ ? c1_->GetRestrictToOutput(o) : E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE SetBackgroundColor(const DXGI_RGBA* c) override { return c1_ ? c1_->SetBackgroundColor(c) : E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE GetBackgroundColor(DXGI_RGBA* c) override { return c1_ ? c1_->GetBackgroundColor(c) : E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE SetRotation(DXGI_MODE_ROTATION r) override { return c1_ ? c1_->SetRotation(r) : E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE GetRotation(DXGI_MODE_ROTATION* r) override { return c1_ ? c1_->GetRotation(r) : E_NOINTERFACE; }

    // ---------------- IDXGISwapChain2
    HRESULT STDMETHODCALLTYPE SetSourceSize(UINT w, UINT h) override { return c2_ ? c2_->SetSourceSize(w, h) : E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE GetSourceSize(UINT* w, UINT* h) override { return c2_ ? c2_->GetSourceSize(w, h) : E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency(UINT n) override { return c2_ ? c2_->SetMaximumFrameLatency(n) : E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency(UINT* n) override { return c2_ ? c2_->GetMaximumFrameLatency(n) : E_NOINTERFACE; }
    HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject() override { return c2_ ? c2_->GetFrameLatencyWaitableObject() : nullptr; }
    HRESULT STDMETHODCALLTYPE SetMatrixTransform(const DXGI_MATRIX_3X2_F* m) override { return c2_ ? c2_->SetMatrixTransform(m) : E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE GetMatrixTransform(DXGI_MATRIX_3X2_F* m) override { return c2_ ? c2_->GetMatrixTransform(m) : E_NOINTERFACE; }

    // ---------------- IDXGISwapChain3
    UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex() override { return c3_ ? c3_->GetCurrentBackBufferIndex() : 0; }
    HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport(DXGI_COLOR_SPACE_TYPE t, UINT* s) override {
        return c3_ ? c3_->CheckColorSpaceSupport(t, s) : E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE SetColorSpace1(DXGI_COLOR_SPACE_TYPE t) override {
        // Keep scRGB color space when HDR-upgraded so app cannot reset it to SDR
        if (hdrUpgraded_) return S_OK;
        return c3_ ? c3_->SetColorSpace1(t) : E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE ResizeBuffers1(UINT n, UINT w, UINT h, DXGI_FORMAT f, UINT flags,
                                             const UINT* nodeMask, IUnknown* const* queues) override {
        if (!c3_) return E_NOINTERFACE;
        WrapperBeforeResize(real_);
        if (f != DXGI_FORMAT_UNKNOWN) origFmt_ = f;
        DXGI_FORMAT want = hdrUpgraded_ ? WrapperHdrFormat() : f;
        HRESULT hr = c3_->ResizeBuffers1(n, w, h, want, flags, nodeMask, queues);
        if (SUCCEEDED(hr)) WrapperAfterResize(real_, origFmt_, hdrUpgraded_);
        return hr;
    }

    // ---------------- IDXGISwapChain4
    HRESULT STDMETHODCALLTYPE SetHDRMetaData(DXGI_HDR_METADATA_TYPE type, UINT size, void* metaData) override {
        return c4_ ? c4_->SetHDRMetaData(type, size, metaData) : E_NOINTERFACE;
    }

private:
    IDXGISwapChain* real_ = nullptr;
    IDXGISwapChain1* c1_ = nullptr;
    IDXGISwapChain2* c2_ = nullptr;
    IDXGISwapChain3* c3_ = nullptr;
    IDXGISwapChain4* c4_ = nullptr;
    DXGI_FORMAT origFmt_ = DXGI_FORMAT_UNKNOWN;
    bool hdrUpgraded_ = false;
    HWND hwnd_ = nullptr;
    ULONG ref_ = 1;
};

// Creates and returns a new ScWrapper (reference count 1) for `real`.
IDXGISwapChain* CreateScWrapper(IDXGISwapChain* real, DXGI_FORMAT origFmt, bool hdrUpgraded, HWND hwnd) {
    if (!real) return nullptr;
    return static_cast<IDXGISwapChain*>(new ScWrapper(real, origFmt, hdrUpgraded, hwnd));
}

std::mutex g_statesMtx;
std::vector<ScState*> g_states;

void ApplyColorSpace(IDXGISwapChain* sc, const char* where) {
    if (!sc) return;
    if (FlagExists(L"dxgi-proxy-nocolorspace")) {
        HdrLog("%s: colorspace skipped (flag)", where);
        return;
    }
    IDXGISwapChain3* sc3 = nullptr;
    if (SUCCEEDED(sc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3)) && sc3) {
        DXGI_COLOR_SPACE_TYPE cs = g_hdr10
            ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020
            : DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
        HRESULT hr = sc3->SetColorSpace1(cs);
        HdrLog("%s: SetColorSpace1(%s) hr=0x%08lX", where, g_hdr10 ? "HDR10" : "scRGB", (unsigned long)hr);
        sc3->Release();
    }
}

DXGI_FORMAT WrapperHdrFormat() {
    return g_hdr10 ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R16G16B16A16_FLOAT;
}

// ---------------------------------------------------------------- Real back-buffer RTV cache
// Returns a borrowed RTV owned by s->cachedRtvs for the given real back buffer.
// A flip-model swap chain rotates between 2-4 back-buffer textures; caching one
// RTV per texture removes the per-frame CreateRenderTargetView call. The raw
// texture pointer is only a weak key (compared by address, never dereferenced);
// each cached RTV itself keeps its back buffer alive until released.
ID3D11RenderTargetView* GetOrCreateRealRtv(ScState* s, ID3D11Texture2D* realBack) {
    if (!s || !s->dev || !realBack) return nullptr;
    for (int i = 0; i < kMaxCachedRtvs; i++) {
        if (s->cachedRtvs[i].rtv && s->cachedRtvs[i].tex == realBack) {
            return s->cachedRtvs[i].rtv;
        }
    }

    int slot = -1;
    for (int i = 0; i < kMaxCachedRtvs; i++) {
        if (!s->cachedRtvs[i].rtv) { slot = i; break; }
    }
    if (slot < 0) {
        // All slots are live (unexpected for DXGI's <= 4 buffers): evict in a
        // round-robin order. Callers always unbind their RTV after each pass.
        slot = (int)(s->cachedRtvNext % (UINT)kMaxCachedRtvs);
        s->cachedRtvNext = (s->cachedRtvNext + 1u) % (UINT)kMaxCachedRtvs;
        if (s->cachedRtvs[slot].rtv) {
            s->cachedRtvs[slot].rtv->Release();
            s->cachedRtvs[slot].rtv = nullptr;
        }
        s->cachedRtvs[slot].tex = nullptr;
    }

    ID3D11RenderTargetView* rtv = nullptr;
    const HRESULT hr = s->dev->CreateRenderTargetView(realBack, nullptr, &rtv);
    if (FAILED(hr) || !rtv) {
        if (rtv) rtv->Release();
        HdrLog("CreateRenderTargetView(realBack) failed hr=0x%08lX", (unsigned long)hr);
        return nullptr;
    }
    s->cachedRtvs[slot].tex = realBack;
    s->cachedRtvs[slot].rtv = rtv;
    return rtv;
}

// Releases every cached real-back RTV. MUST be called before ResizeBuffers /
// ResizeBuffers1 (an outstanding RTV makes DXGI return DXGI_ERROR_INVALID_CALL)
// and whenever the per-swapchain processing resources are torn down.
void ReleaseCachedRealRtvs(ScState* s) {
    if (!s) return;
    for (int i = 0; i < kMaxCachedRtvs; i++) {
        if (s->cachedRtvs[i].rtv) {
            s->cachedRtvs[i].rtv->Release();
            s->cachedRtvs[i].rtv = nullptr;
        }
        s->cachedRtvs[i].tex = nullptr;
    }
    s->cachedRtvNext = 0;
}

void ReleaseShadowBuffer(ScState* s) {
    if (!s) return;
    if (s->shadowSrv) { s->shadowSrv->Release(); s->shadowSrv = nullptr; }
    if (s->shadowTex) { s->shadowTex->Release(); s->shadowTex = nullptr; }
    s->shadowW = s->shadowH = 0;
    s->shadowFmt = DXGI_FORMAT_UNKNOWN;
    s->loggedShadow = false;
}

bool EnsureShadowBuffer(ScState* s, DXGI_FORMAT origFmt) {
    if (!s || !s->dev || !s->sc) return false;

    ID3D11Texture2D* realBack = nullptr;
    HRESULT hr = s->sc->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&realBack);
    if (FAILED(hr) || !realBack) {
        HdrLog("EnsureShadowBuffer: real->GetBuffer(0) failed hr=0x%08lX", (unsigned long)hr);
        return false;
    }
    D3D11_TEXTURE2D_DESC rbd{};
    realBack->GetDesc(&rbd);
    realBack->Release();

    DXGI_FORMAT wantFmt = (origFmt != DXGI_FORMAT_UNKNOWN) ? origFmt : DXGI_FORMAT_R8G8B8A8_UNORM;
    if (s->shadowTex && s->shadowW == rbd.Width && s->shadowH == rbd.Height && s->shadowFmt == wantFmt) {
        return true;
    }

    ReleaseShadowBuffer(s);

    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = rbd.Width;
    sd.Height = rbd.Height;
    sd.MipLevels = 1;
    sd.ArraySize = 1;
    sd.Format = wantFmt;
    sd.SampleDesc = rbd.SampleDesc;
    sd.Usage = D3D11_USAGE_DEFAULT;
    sd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    sd.CPUAccessFlags = 0;
    sd.MiscFlags = 0;
    if ((rbd.MiscFlags & D3D11_RESOURCE_MISC_GDI_COMPATIBLE) &&
        (wantFmt == DXGI_FORMAT_B8G8R8A8_UNORM || wantFmt == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)) {
        sd.MiscFlags |= D3D11_RESOURCE_MISC_GDI_COMPATIBLE;
    }

    hr = s->dev->CreateTexture2D(&sd, nullptr, &s->shadowTex);
    if (FAILED(hr) || !s->shadowTex) {
        HdrLog("EnsureShadowBuffer: CreateTexture2D(%ux%u fmt=%d) failed hr=0x%08lX",
               sd.Width, sd.Height, (int)sd.Format, (unsigned long)hr);
        return false;
    }

    hr = s->dev->CreateShaderResourceView(s->shadowTex, nullptr, &s->shadowSrv);
    if (FAILED(hr) || !s->shadowSrv) {
        HdrLog("EnsureShadowBuffer: CreateSRV failed hr=0x%08lX", (unsigned long)hr);
        ReleaseShadowBuffer(s);
        return false;
    }

    s->shadowW = sd.Width;
    s->shadowH = sd.Height;
    s->shadowFmt = sd.Format;
    if (!s->loggedShadow) {
        HdrLog("shadow backbuffer ready %ux%u fmt=%d (real fmt=%d)",
               s->shadowW, s->shadowH, (int)s->shadowFmt, (int)rbd.Format);
        s->loggedShadow = true;
    }
    return true;
}

ScState* GetStateLocked(IDXGISwapChain* sc) {
    for (auto* s : g_states)
        if (s->sc == sc) return s;

    auto* s = new ScState();
    s->sc = sc;
    if (FAILED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&s->dev)) || !s->dev) {
        HdrLog("GetDevice failed for sc=%p", (void*)sc);
        s->failed = true;
        g_states.push_back(s);
        return s;
    }
    s->dev->GetImmediateContext(&s->ctx);
    g_states.push_back(s);
    return s;
}

void ReleaseState(ScState* s) {
    if (!s) return;
    ReleaseProcessingResources(s);
    ReleaseShadowBuffer(s);
    if (s->ctx) { s->ctx->Release(); s->ctx = nullptr; }
    if (s->dev) { s->dev->Release(); s->dev = nullptr; }
    delete s;
}

HRESULT WrapperGetBuffer(IDXGISwapChain* real, DXGI_FORMAT origFmt, UINT idx, REFIID riid, void** surf) {
    if (!surf) return E_POINTER;
    *surf = nullptr;
    std::lock_guard<std::mutex> lk(g_statesMtx);
    ScState* s = GetStateLocked(real);
    if (!s || s->failed) {
        return real->GetBuffer(idx, riid, surf);
    }
    if (!EnsureShadowBuffer(s, origFmt)) {
        return real->GetBuffer(idx, riid, surf);
    }
    // Always expose shadowTex in WE's original requested SDR format
    return s->shadowTex->QueryInterface(riid, surf);
}

void WrapperBeforeResize(IDXGISwapChain* real) {
    std::lock_guard<std::mutex> lk(g_statesMtx);
    for (auto* s : g_states) {
        if (s->sc == real) {
            // Release every cached RTV (and all other processing resources)
            // before the app calls the real ResizeBuffers/ResizeBuffers1.
            ReleaseCachedRealRtvs(s);
            ReleaseCaptureResources(s);
            ReleaseProcessingResources(s);
            ReleaseShadowBuffer(s);
            HdrLog("before ResizeBuffers: released shadow & processing resources");
            return;
        }
    }
}

void WrapperAfterResize(IDXGISwapChain* real, DXGI_FORMAT origFmt, bool hdrUpgraded) {
    (void)origFmt;
    if (hdrUpgraded) {
        ApplyColorSpace(real, "ResizeBuffers");
    }
}

void WrapperReleaseChain(IDXGISwapChain* real) {
    std::lock_guard<std::mutex> lk(g_statesMtx);
    for (size_t i = 0; i < g_states.size(); i++) {
        if (g_states[i] && g_states[i]->sc == real) {
            ReleaseState(g_states[i]);
            g_states.erase(g_states.begin() + i);
            HdrLog("released chain state (remaining %zu)", g_states.size());
            return;
        }
    }
}
