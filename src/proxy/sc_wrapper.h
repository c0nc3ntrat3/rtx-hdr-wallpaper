// Full IDXGISwapChain4 COM wrapper with virtual/shadow back buffer support.
// Wallpaper Engine renders into a shadow texture in its original requested SDR format
// (e.g. R8G8B8A8_UNORM), while the real swap chain presents R16G16B16A16_FLOAT scRGB.
#pragma once
#include <windows.h>
#include <dxgi1_6.h>
#include <d3d11.h>

extern DXGI_FORMAT WrapperHdrFormat();
extern HRESULT WrapperGetBuffer(IDXGISwapChain* real, DXGI_FORMAT origFmt, UINT idx, REFIID riid, void** surf);
extern void WrapperBeforeResize(IDXGISwapChain* real);
extern void WrapperAfterResize(IDXGISwapChain* real, DXGI_FORMAT origFmt, bool hdrUpgraded);
extern void WrapperProcessFrame(IDXGISwapChain* real, DXGI_FORMAT origFmt, const char* where, HWND hwnd);
extern void WrapperReleaseChain(IDXGISwapChain* real);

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
