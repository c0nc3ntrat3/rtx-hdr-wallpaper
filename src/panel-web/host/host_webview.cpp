// RTX HDR for Wallpaper Engine v1.2.5 — WebView2 controller and virtual resource host.
#include "host_internal.h"

#include <webview2.h>
#include <WebView2EnvironmentOptions.h>
#include <wrl/client.h>
#include <objidl.h>
#include <shlwapi.h>

using Microsoft::WRL::ComPtr;

#pragma comment(lib, "shlwapi.lib")

static const wchar_t* kVirtualOrigin = L"https://rtxhdr.local/";
static ComPtr<ICoreWebView2Environment> g_env;
static ComPtr<ICoreWebView2Controller> g_controller;
static ComPtr<ICoreWebView2> g_webview;
static EventRegistrationToken g_resToken = {};
static EventRegistrationToken g_msgToken = {};
static EventRegistrationToken g_procFailToken = {};

void PostJsonToWeb(const std::string& json) {
    if (!g_webview) return;
    std::wstring w = Utf8ToWide(json);
    if (!w.empty()) g_webview->PostWebMessageAsString(w.c_str());
}

static std::wstring HrText(HRESULT hr) {
    wchar_t buf[64];
    swprintf(buf, 64, L"0x%08X", (unsigned)hr);
    return buf;
}

// ---------------- Embedded HTML bundle ----------------
static std::string LoadEmbeddedHtml() {
    HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(kResUiHtml), RT_RCDATA);
    if (!res) return "";
    HGLOBAL hg = LoadResource(mod, res);
    DWORD sz = SizeofResource(mod, res);
    void* ptr = hg ? LockResource(hg) : nullptr;
    if (!ptr || sz == 0) return "";
    return std::string((const char*)ptr, (size_t)sz);
}

// ---------------- Preview / mask / LUT virtual endpoints ----------------
static IStream* MakeMemoryStream(const uint8_t* data, size_t len) {
    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream))) return nullptr;
    ULONG written = 0;
    if (len > 0) stream->Write(data, (ULONG)len, &written);
    LARGE_INTEGER zero = {};
    stream->Seek(zero, STREAM_SEEK_SET, nullptr);
    return stream;
}

static CLSID PngEncoderClsid() {
    CLSID clsid = {};
    UINT count = 0, size = 0;
    if (GetImageEncodersSize(&count, &size) != Ok || size == 0) return clsid;
    std::vector<uint8_t> buf(size);
    ImageCodecInfo* info = (ImageCodecInfo*)buf.data();
    if (GetImageEncoders(count, size, info) != Ok) return clsid;
    for (UINT i = 0; i < count; ++i) {
        if (std::wcscmp(info[i].MimeType, L"image/png") == 0) return info[i].Clsid;
    }
    return clsid;
}

static bool g_webviewDark = true;
static bool g_webviewRevealed = false;

bool HostWebviewIsRevealed() { return g_webviewRevealed; }

void HostWebviewReveal() {
    if (g_webviewRevealed) return;
    g_webviewRevealed = true;
    if (g_controller) {
        HostWebviewResize();
        g_controller->put_IsVisible(TRUE);
    }
    HostStartSplashFade();
}

void HostWebviewSetTheme(bool dark) {
    g_webviewDark = dark;
    if (!g_controller) return;
    ComPtr<ICoreWebView2Controller2> ctrl2;
    if (SUCCEEDED(g_controller.As(&ctrl2)) && ctrl2) {
        COREWEBVIEW2_COLOR bg = dark
            ? COREWEBVIEW2_COLOR{ 255, 24, 24, 27 }
            : COREWEBVIEW2_COLOR{ 255, 243, 243, 243 };
        ctrl2->put_DefaultBackgroundColor(bg);
    }
}

static std::string EncodePreviewPng() {
    Bitmap* src = nullptr;
    Bitmap* loaded = nullptr;
    if (g_wpBgBmp) {
        src = g_wpBgBmp;
    } else {
        std::wstring livePath = LivePreviewBmpPath(DataDir(), SanitizePreviewMonitorKey(g_activeMonKey));
        if (!FileExistsW(livePath)) livePath = LivePreviewBmpPath(DataDir(), "");
        std::wstring chosen = FileExistsW(livePath) ? livePath : g_wpPreviewPath;
        if (!chosen.empty() && FileExistsW(chosen)) {
            loaded = new Bitmap(chosen.c_str());
        }
        if (loaded && loaded->GetLastStatus() == Ok) {
            src = loaded;
        } else {
            delete loaded;
            loaded = nullptr;
        }
    }
    if (!src) return "";
    const UINT sw = src->GetWidth(), sh = src->GetHeight();
    if (sw == 0 || sh == 0) { delete loaded; return ""; }
    // Cover-crop to 16:9, capped at 1280x720.
    double sx = 0.0, sy = 0.0, cropW = (double)sw, cropH = (double)sh;
    const double srcAsp = (double)sw / (double)sh;
    const double dstAsp = 16.0 / 9.0;
    if (srcAsp > dstAsp) {
        cropW = (double)sh * dstAsp;
        sx = ((double)sw - cropW) * 0.5;
    } else if (srcAsp < dstAsp) {
        cropH = (double)sw / dstAsp;
        sy = ((double)sh - cropH) * 0.5;
    }
    const int outW = (std::min)(1280, (int)std::lround(cropW));
    const int outH = (std::min)(720, (int)std::lround(cropH));
    if (outW <= 0 || outH <= 0) { delete loaded; return ""; }

    Bitmap out(outW, outH, PixelFormat32bppARGB);
    if (out.GetLastStatus() != Ok) { delete loaded; return ""; }
    Graphics g(&out);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    g.DrawImage(src, RectF(0.0f, 0.0f, (REAL)outW, (REAL)outH),
                (REAL)sx, (REAL)sy, (REAL)cropW, (REAL)cropH, UnitPixel);
    delete loaded;

    IStream* stream = MakeMemoryStream(nullptr, 0);
    if (!stream) return "";
    const CLSID clsid = PngEncoderClsid();
    const Status st = out.Save(stream, &clsid, nullptr);
    std::string bytes;
    if (st == Ok) {
        STATSTG stat{};
        if (SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME))) {
            ULONG sz = (ULONG)stat.cbSize.QuadPart;
            bytes.resize(sz);
            LARGE_INTEGER zero = {};
            stream->Seek(zero, STREAM_SEEK_SET, nullptr);
            ULONG got = 0;
            if (FAILED(stream->Read(&bytes[0], sz, &got))) bytes.clear();
            else bytes.resize(got);
        }
    }
    stream->Release();
    return bytes;
}

static std::string ReadLutText() {
    if (g_cfg.lutPath.size() < 5) return "";
    const std::wstring path = Utf8ToWide(g_cfg.lutPath);
    if (path.size() < 5 || _wcsicmp(path.c_str() + path.size() - 5, L".cube") != 0) return "";
    if (!FileExistsW(path)) return "";
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attr)) return "";
    const ULONGLONG size = ((ULONGLONG)attr.nFileSizeHigh << 32) | (ULONGLONG)attr.nFileSizeLow;
    if (size == 0 || size > 8ULL * 1024ULL * 1024ULL) return "";
    return ReadAll(path);
}

class WebResourceHandler final : public ICoreWebView2WebResourceRequestedEventHandler {
public:
    STDMETHODIMP Invoke(ICoreWebView2* sender, ICoreWebView2WebResourceRequestedEventArgs* args) override {
        (void)sender;
        ComPtr<ICoreWebView2WebResourceRequest> request;
        if (FAILED(args->get_Request(&request))) return S_OK;
        wchar_t* rawUri = nullptr;
        if (FAILED(request->get_Uri(&rawUri))) return S_OK;
        std::wstring full(rawUri);
        CoTaskMemFree(rawUri);

        const size_t baseLen = std::wcslen(kVirtualOrigin);
        if (full.size() < baseLen || _wcsnicmp(full.c_str(), kVirtualOrigin, baseLen) != 0)
            return S_OK;
        std::wstring path = full.substr(baseLen);
        const size_t q = path.find_first_of(L"?#");
        if (q != std::wstring::npos) path.resize(q);

        const wchar_t* mime = nullptr;
        IStream* body = nullptr;
        std::string owned;
        std::wstring headers;

        if (path.empty() || path == L"index.html") {
            owned = LoadEmbeddedHtml();
            mime = L"text/html; charset=utf-8";
            body = MakeMemoryStream((const uint8_t*)owned.data(), owned.size());
        } else if (path == L"api/preview") {
            owned = EncodePreviewPng();
            mime = L"image/png";
            body = MakeMemoryStream((const uint8_t*)owned.data(), owned.size());
        } else if (path == L"api/mask") {
            EnsureBrushLoaded();
            if (g_brushMask.size() != kMaskRawBytes) g_brushMask.assign(kMaskRawBytes, 0);
            mime = L"application/octet-stream";
            body = MakeMemoryStream(g_brushMask.data(), g_brushMask.size());
        } else if (path == L"api/lut") {
            owned = ReadLutText();
            mime = L"text/plain; charset=utf-8";
            body = MakeMemoryStream((const uint8_t*)owned.data(), owned.size());
        } else {
            ComPtr<ICoreWebView2WebResourceResponse> nf;
            if (SUCCEEDED(g_env->CreateWebResourceResponse(nullptr, 404, L"Not Found",
                                                           L"Access-Control-Allow-Origin: *\r\n", &nf))) {
                args->put_Response(nf.Get());
            }
            return S_OK;
        }

        const bool isNotFound = (path != L"api/mask" && owned.empty());
        headers = std::wstring(L"Content-Type: ") + mime +
                  L"\r\nCache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\n";
        ComPtr<ICoreWebView2WebResourceResponse> resp;
        if (body && SUCCEEDED(g_env->CreateWebResourceResponse(body, isNotFound ? 404 : 200,
                                                               isNotFound ? L"Not Found" : L"OK",
                                                               headers.c_str(), &resp))) {
            args->put_Response(resp.Get());
        }
        if (body) body->Release();
        return S_OK;
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ICoreWebView2WebResourceRequestedEventHandler)) {
            *ppv = static_cast<ICoreWebView2WebResourceRequestedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG n = --ref_;
        if (n == 0) delete this;
        return n;
    }
private:
    ULONG ref_ = 1;
};

class WebMessageHandler final : public ICoreWebView2WebMessageReceivedEventHandler {
public:
    STDMETHODIMP Invoke(ICoreWebView2* sender, ICoreWebView2WebMessageReceivedEventArgs* args) override {
        (void)sender;
        PWSTR raw = nullptr;
        if (FAILED(args->TryGetWebMessageAsString(&raw))) return S_OK;
        std::string msg = WideToUtf8(std::wstring(raw));
        CoTaskMemFree(raw);
        std::string reply = HandleBridgeMessage(msg, g_hwnd);
        if (!reply.empty()) PostJsonToWeb(reply);
        if (!g_webviewRevealed && msg.find("\"uiPainted\"") != std::string::npos) {
            HostWebviewReveal();
        }
        return S_OK;
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ICoreWebView2WebMessageReceivedEventHandler)) {
            *ppv = static_cast<ICoreWebView2WebMessageReceivedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG n = --ref_;
        if (n == 0) delete this;
        return n;
    }
private:
    ULONG ref_ = 1;
};

class ProcessFailedHandler final : public ICoreWebView2ProcessFailedEventHandler {
public:
    STDMETHODIMP Invoke(ICoreWebView2* sender, ICoreWebView2ProcessFailedEventArgs* args) override {
        (void)sender;
        COREWEBVIEW2_PROCESS_FAILED_KIND kind = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
        if (args) args->get_ProcessFailedKind(&kind);
        char reason[128];
        std::snprintf(reason, sizeof(reason), "webview2_process_failed kind=%d", (int)kind);
        HostLog("ERROR", "%s", reason);
        RtxWriteCrashReport(DataDir(), "webview", kPanelVersion, reason, nullptr, false);
        return S_OK;
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ICoreWebView2ProcessFailedEventHandler)) {
            *ppv = static_cast<ICoreWebView2ProcessFailedEventHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG n = --ref_;
        if (n == 0) delete this;
        return n;
    }
private:
    ULONG ref_ = 1;
};

class ControllerCompletedHandler final : public ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
public:
    explicit ControllerCompletedHandler(std::wstring url) : url_(std::move(url)) {}
    STDMETHODIMP Invoke(HRESULT result, ICoreWebView2Controller* controller) override {
        if (SUCCEEDED(result) && controller) {
            g_controller = controller;
            if (SUCCEEDED(g_controller->get_CoreWebView2(&g_webview)) && g_webview) {
                HostWebviewSetTheme(g_webviewDark);
                ComPtr<ICoreWebView2Settings> settings;
                if (SUCCEEDED(g_webview->get_Settings(&settings)) && settings) {
                    const bool isDev = (url_.rfind(L"http://", 0) == 0);
                    settings->put_AreDefaultContextMenusEnabled(isDev ? TRUE : FALSE);
                    settings->put_AreDevToolsEnabled(isDev ? TRUE : FALSE);
                    settings->put_IsZoomControlEnabled(FALSE);
                    settings->put_IsStatusBarEnabled(FALSE);
                }
                // Serve the embedded bundle and virtual API endpoints exclusively through
                // WebResourceRequested. Do NOT map the host name to a folder: folder mapping
                // intercepts requests before WebResourceRequested and returns 404 for virtual APIs.
                g_webview->AddWebResourceRequestedFilter(L"https://rtxhdr.local/*",
                                                         COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
                ComPtr<WebResourceHandler> resHandler;
                resHandler.Attach(new WebResourceHandler());
                g_webview->add_WebResourceRequested(resHandler.Get(), &g_resToken);
                ComPtr<WebMessageHandler> msgHandler;
                msgHandler.Attach(new WebMessageHandler());
                g_webview->add_WebMessageReceived(msgHandler.Get(), &g_msgToken);
                ComPtr<ProcessFailedHandler> pfHandler;
                pfHandler.Attach(new ProcessFailedHandler());
                g_webview->add_ProcessFailed(pfHandler.Get(), &g_procFailToken);
                RECT rc{};
                if (g_hwnd && IsWindow(g_hwnd)) GetClientRect(g_hwnd, &rc);
                g_controller->put_Bounds(rc);
                g_controller->put_IsVisible(TRUE);
                HostLog("INFO", "WebView2 ready, navigating UI bundle");
                g_webview->Navigate(url_.c_str());
            }
        } else {
            HostLog("ERROR", "CreateCoreWebView2Controller completed with hr=0x%08lX", (unsigned long)result);
            MessageBoxW(g_hwnd,
                        (L"无法初始化 WebView2 控制器（" + HrText(result) +
                         L"），请确认 WebView2 Runtime 正常且数据目录可写。\n\n详细日志已保存到：" +
                         HostLogsDir() + L"\\panel.log").c_str(),
                        L"RTX HDR 1.2.7", MB_OK | MB_ICONERROR);
        }
        return S_OK;
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler)) {
            *ppv = static_cast<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG n = --ref_;
        if (n == 0) delete this;
        return n;
    }
private:
    ULONG ref_ = 1;
    std::wstring url_;
};

class EnvironmentCompletedHandler final : public ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler {
public:
    explicit EnvironmentCompletedHandler(std::wstring url) : url_(std::move(url)) {}
    STDMETHODIMP Invoke(HRESULT result, ICoreWebView2Environment* env) override {
        if (SUCCEEDED(result) && env) {
            g_env = env;
            ComPtr<ControllerCompletedHandler> ctrlHandler;
            ctrlHandler.Attach(new ControllerCompletedHandler(url_));
            HRESULT hr = g_env->CreateCoreWebView2Controller(g_hwnd, ctrlHandler.Get());
            if (FAILED(hr)) {
                HostLog("ERROR", "CreateCoreWebView2Controller call failed hr=0x%08lX", (unsigned long)hr);
                MessageBoxW(g_hwnd,
                            (L"无法创建 WebView2 窗口控制器（" + HrText(hr) + L"）。").c_str(),
                            L"RTX HDR 1.2.7",
                            MB_OK | MB_ICONERROR);
            }
        } else {
            HostLog("ERROR", "CreateCoreWebView2Environment failed hr=0x%08lX", (unsigned long)result);
            std::wstring msg =
                L"未检测到 Microsoft Edge WebView2 Runtime，或其启动失败（" + HrText(result) +
                L"）。\n\n请安装 \"Evergreen WebView2 Runtime\" 后重新启动本面板。\n"
                L"可从 https://developer.microsoft.com/microsoft-edge/webview2/ 下载。\n\n"
                L"详细日志：" + HostLogsDir() + L"\\panel.log";
            MessageBoxW(g_hwnd, msg.c_str(), L"RTX HDR for Wallpaper Engine 1.2.7",
                        MB_OK | MB_ICONERROR);
        }
        return S_OK;
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler)) {
            *ppv = static_cast<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ++ref_; }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG n = --ref_;
        if (n == 0) delete this;
        return n;
    }
private:
    ULONG ref_ = 1;
    std::wstring url_;
};

static std::wstring ResolveDevUrl() {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring dev;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring a(argv[i]);
            if (a.rfind(L"--dev-url=", 0) == 0) {
                const std::wstring u = a.substr(10);
                if (u.rfind(L"http://localhost:", 0) == 0 || u.rfind(L"http://127.0.0.1:", 0) == 0) {
                    dev = u;
                }
            }
        }
        LocalFree(argv);
    }
    if (!dev.empty()) return dev;
    return std::wstring(kVirtualOrigin) + L"index.html?theme=" + (g_webviewDark ? L"dark" : L"light");
}

HRESULT HostWebviewInit() {
    const std::wstring userData = DataDir() + L"\\webview2";
    if (!CreateDirectoryW(userData.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
        const DWORD err = GetLastError();
        HostLog("ERROR", "CreateDirectoryW webview2 userData failed err=%lu", (unsigned long)err);
        MessageBoxW(g_hwnd,
                    (L"无法创建 WebView2 数据目录：\n" + userData +
                     L"\n错误码 " + HrText(HRESULT_FROM_WIN32(err)) +
                     L"。\n请检查当前程序与目录权限（不要以低完整性级别运行）。").c_str(),
                    L"RTX HDR 1.2.7", MB_OK | MB_ICONERROR);
        return HRESULT_FROM_WIN32(err);
    }
    // Ensure the virtual origin bypasses any system proxy so WebResourceRequested
    // always delivers the embedded bundle and virtual API endpoints.
    ComPtr<ICoreWebView2EnvironmentOptions> opts =
        Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (opts) {
        opts->put_AdditionalBrowserArguments(
            L"--proxy-bypass-list=rtxhdr.local --disable-features=CalculateNativeWinOcclusion");
    }
    ComPtr<EnvironmentCompletedHandler> envHandler;
    envHandler.Attach(new EnvironmentCompletedHandler(ResolveDevUrl()));
    return CreateCoreWebView2EnvironmentWithOptions(nullptr, userData.c_str(), opts.Get(),
                                                    envHandler.Get());
}

void HostWebviewResize() {
    if (!g_controller || !g_hwnd || !IsWindow(g_hwnd)) return;
    RECT rc{};
    GetClientRect(g_hwnd, &rc);
    g_controller->put_Bounds(rc);
}

void HostWebviewShutdown() {
    g_webviewRevealed = false;
    if (g_webview) {
        if (g_resToken.value) g_webview->remove_WebResourceRequested(g_resToken);
        if (g_msgToken.value) g_webview->remove_WebMessageReceived(g_msgToken);
        if (g_procFailToken.value) g_webview->remove_ProcessFailed(g_procFailToken);
        g_resToken = {};
        g_msgToken = {};
        g_procFailToken = {};
    }
    if (g_controller) g_controller->Close();
    g_webview.Reset();
    g_controller.Reset();
    g_env.Reset();
}
