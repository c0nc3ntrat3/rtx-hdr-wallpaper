// RTX HDR for Wallpaper Engine v1.2.5 — native Win11 WebView2 host entry point.
#include "host_internal.h"

#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
#ifndef DWMSBT_TRANSIENTWINDOW
#define DWMSBT_TRANSIENTWINDOW 3
#endif

static constexpr UINT kTimerPoll = 1;
static constexpr UINT kTimerSplash = 2;
static constexpr UINT kTimerSplashFallback = 3;
static constexpr const wchar_t* kWindowClass = L"RtxHdrPanelWebClass";
static constexpr const wchar_t* kMutexName = L"Local\\RtxHdrPanelWeb_1_2_5";

static bool g_systemDark = false;
static std::string g_lastWpId;
static bool g_lastInstallOk = false;
static ULONGLONG g_splashStartTick = 0;

// Flicker-free Win11 Fluent 2 startup splash (rendered via GDI+ double buffer
// while WebView2 initializes, matching the React app's exact theme and identity).
static void PaintWin11Splash(HWND hwnd, HDC hdc, bool dark) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int cw = rc.right - rc.left;
    const int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) return;

    Bitmap off(cw, ch, PixelFormat32bppPARGB);
    if (off.GetLastStatus() != Ok) return;
    Graphics g(&off);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

    const float scale = (float)g_dpi / 96.0f;
    const Color bgCol = dark ? Color(255, 24, 24, 27) : Color(255, 243, 243, 243);
    g.Clear(bgCol);

    const float cx = (float)cw * 0.5f;
    const float cy = (float)ch * 0.5f - 14.0f * scale;

    // Subtle Fluent ambient radial glow behind brand tile
    {
        const float glowR = 112.0f * scale;
        GraphicsPath gp;
        gp.AddEllipse(cx - glowR, cy - 36.0f * scale - glowR * 0.65f, glowR * 2.0f, glowR * 1.6f);
        PathGradientBrush pgb(&gp);
        pgb.SetCenterColor(dark ? Color(34, 96, 205, 255) : Color(24, 0, 120, 212));
        Color surround(0, 0, 120, 212);
        int cnt = 1;
        pgb.SetSurroundColors(&surround, &cnt);
        g.FillPath(&pgb, &gp);
    }

    // Win11 rounded squircle HDR brand tile (52x52 logical px)
    const float badgeSz = 52.0f * scale;
    const float bx = cx - badgeSz * 0.5f;
    const float by = cy - 58.0f * scale;
    {
        const float r = 13.0f * scale;
        const float d = r * 2.0f;
        GraphicsPath path;
        path.AddArc(bx, by, d, d, 180.0f, 90.0f);
        path.AddArc(bx + badgeSz - d, by, d, d, 270.0f, 90.0f);
        path.AddArc(bx + badgeSz - d, by + badgeSz - d, d, d, 0.0f, 90.0f);
        path.AddArc(bx, by + badgeSz - d, d, d, 90.0f, 90.0f);
        path.CloseFigure();
        LinearGradientBrush lg(PointF(bx, by), PointF(bx + badgeSz, by + badgeSz),
                               Color(255, 118, 185, 0), Color(255, 0, 120, 212));
        g.FillPath(&lg, &path);

        FontFamily ff(L"Segoe UI");
        Font badgeFont(&ff, 16.5f * scale, FontStyleBold, UnitPixel);
        SolidBrush whiteBr(Color(255, 255, 255, 255));
        StringFormat sf;
        sf.SetAlignment(StringAlignmentCenter);
        sf.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(L"HDR", -1, &badgeFont, RectF(bx, by + 1.0f * scale, badgeSz, badgeSz), &sf, &whiteBr);
    }

    // App title & version
    {
        FontFamily ff(L"Segoe UI");
        Font titleFont(&ff, 15.5f * scale, FontStyleBold, UnitPixel);
        Font subFont(&ff, 11.5f * scale, FontStyleRegular, UnitPixel);
        SolidBrush titleBr(dark ? Color(255, 244, 244, 245) : Color(255, 24, 24, 27));
        SolidBrush subBr(dark ? Color(255, 161, 161, 170) : Color(255, 107, 114, 128));
        StringFormat sf;
        sf.SetAlignment(StringAlignmentCenter);
        sf.SetLineAlignment(StringAlignmentNear);
        g.DrawString(L"RTX HDR", -1, &titleFont,
                     RectF(0.0f, by + badgeSz + 12.0f * scale, (float)cw, 24.0f * scale), &sf, &titleBr);
        g.DrawString(L"v1.2.5", -1, &subFont,
                     RectF(0.0f, by + badgeSz + 34.0f * scale, (float)cw, 18.0f * scale), &sf, &subBr);
    }

    // Authentic Win11 Fluent 2 Indeterminate ProgressRing
    const ULONGLONG now = GetTickCount64();
    const double tSec = (now >= g_splashStartTick) ? (double)(now - g_splashStartTick) / 1000.0 : 0.0;
    const float ringSz = 30.0f * scale;
    const float ringX = cx - ringSz * 0.5f;
    const float ringY = by + badgeSz + 64.0f * scale;
    const float strokeW = (std::max)(2.4f, 3.0f * scale);

    {
        Pen trackPen(dark ? Color(28, 255, 255, 255) : Color(22, 0, 0, 0), strokeW);
        g.DrawEllipse(&trackPen, ringX, ringY, ringSz, ringSz);

        // WinUI 3 ProgressRing kinematics: smooth rotation + sinusoidal breathing sweep
        const double kTwoPi = 6.2831853071795864769;
        const double rotDeg = std::fmod(tSec * 290.0, 360.0);
        const double phase = 0.5 - 0.5 * std::cos(tSec * kTwoPi / 1.45);
        const float sweepDeg = (float)(26.0 + phase * 214.0);
        const float startDeg = (float)std::fmod(rotDeg - phase * 90.0 + 360.0, 360.0);

        Pen arcPen(dark ? Color(255, 96, 205, 255) : Color(255, 0, 120, 212), strokeW);
        arcPen.SetStartCap(LineCapRound);
        arcPen.SetEndCap(LineCapRound);
        g.DrawArc(&arcPen, ringX, ringY, ringSz, ringSz, startDeg, sweepDeg);
    }

    // Subtle status label below ring
    {
        FontFamily ff(L"Segoe UI");
        Font hintFont(&ff, 12.0f * scale, FontStyleRegular, UnitPixel);
        SolidBrush hintBr(dark ? Color(255, 156, 163, 175) : Color(255, 107, 114, 128));
        StringFormat sf;
        sf.SetAlignment(StringAlignmentCenter);
        sf.SetLineAlignment(StringAlignmentNear);
        g.DrawString(L"正在加载工作台…", -1, &hintFont,
                     RectF(0.0f, ringY + ringSz + 14.0f * scale, (float)cw, 22.0f * scale), &sf, &hintBr);
    }

    Graphics dst(hdc);
    dst.DrawImage(&off, 0, 0);
}

static bool ReadSystemDark() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &key) == ERROR_SUCCESS) {
        DWORD v = 1, sz = sizeof(v);
        if (RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr,
                             (LPBYTE)&v, &sz) == ERROR_SUCCESS) {
            RegCloseKey(key);
            return v == 0;
        }
        RegCloseKey(key);
    }
    return false;
}

static bool EffectiveDark() {
    if (g_uiPrefs.theme == "dark") return true;
    if (g_uiPrefs.theme == "light") return false;
    return g_systemDark;
}

void HostSetWindowTheme(bool dark) {
    HostWebviewSetTheme(dark);
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    BOOL useDark = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(g_hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &useDark, sizeof(useDark));
    DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(g_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    DWORD backdrop = DWMSBT_TRANSIENTWINDOW;
    DwmSetWindowAttribute(g_hwnd, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
    COLORREF caption = dark ? RGB(24, 24, 27) : RGB(243, 243, 243);
    COLORREF text = dark ? RGB(244, 244, 245) : RGB(24, 24, 27);
    DwmSetWindowAttribute(g_hwnd, DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    DwmSetWindowAttribute(g_hwnd, DWMWA_TEXT_COLOR, &text, sizeof(text));
}

static void AdjustRectForCurrentDpi(RECT& rc, DWORD style, DWORD exStyle) {
    typedef BOOL(WINAPI* PFN_AdjustDpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        if (auto fn = (PFN_AdjustDpi)GetProcAddress(u32, "AdjustWindowRectExForDpi")) {
            fn(&rc, style, FALSE, exStyle, g_dpi);
            return;
        }
    }
    AdjustWindowRectEx(&rc, style, FALSE, exStyle);
}

void HostSetGhostAlpha(bool active, int alpha) {
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    LONG_PTR ex = GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE);
    if (active) {
        if (!(ex & WS_EX_LAYERED)) {
            SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED);
        }
        const BYTE a = (BYTE)ClampI(alpha, 32, 255);
        SetLayeredWindowAttributes(g_hwnd, 0, a, LWA_ALPHA);
    } else if (ex & WS_EX_LAYERED) {
        SetLayeredWindowAttributes(g_hwnd, 0, 255, LWA_ALPHA);
        SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, ex & ~WS_EX_LAYERED);
        RedrawWindow(g_hwnd, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
    }
}

static void SaveWindowGeometry() {
    if (!g_hwnd || !IsWindow(g_hwnd) || IsIconic(g_hwnd) || IsZoomed(g_hwnd)) return;
    RECT cr{};
    GetClientRect(g_hwnd, &cr);
    const int w = (int)std::lround((double)(cr.right - cr.left) * (96.0 / (double)g_dpi));
    const int h = (int)std::lround((double)(cr.bottom - cr.top) * (96.0 / (double)g_dpi));
    if (w <= 0 || h <= 0) return;
    if (g_uiPrefs.mode == "studio") { g_uiPrefs.studioW = w; g_uiPrefs.studioH = h; }
    else { g_uiPrefs.compactW = w; g_uiPrefs.compactH = h; }
    SanitizePanelUiPrefs(g_uiPrefs);
    SavePanelUiPrefs(); // panel-ui.json only; never touches config.json
}

void HostApplyWindowMode(const std::string& mode) {
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    if (IsZoomed(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
    SanitizePanelUiPrefs(g_uiPrefs);
    const int logW = (mode == "studio") ? g_uiPrefs.studioW : g_uiPrefs.compactW;
    const int logH = (mode == "studio") ? g_uiPrefs.studioH : g_uiPrefs.compactH;
    const DWORD style = (DWORD)GetWindowLongPtrW(g_hwnd, GWL_STYLE);
    const DWORD exStyle = (DWORD)GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE);
    RECT wr = { 0, 0, (int)std::lround(logW * (g_dpi / 96.0f)),
                     (int)std::lround(logH * (g_dpi / 96.0f)) };
    AdjustRectForCurrentDpi(wr, style, exStyle);
    int newW = wr.right - wr.left;
    int newH = wr.bottom - wr.top;
    RECT old{};
    GetWindowRect(g_hwnd, &old);
    const int cx = (old.left + old.right) / 2;
    const int cy = (old.top + old.bottom) / 2;
    int nx = cx - newW / 2;
    int ny = cy - newH / 2;
    HMONITOR hmon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (hmon && GetMonitorInfoW(hmon, &mi)) {
        const int workW = mi.rcWork.right - mi.rcWork.left;
        const int workH = mi.rcWork.bottom - mi.rcWork.top;
        if (newW > workW) newW = workW;
        if (newH > workH) newH = workH;
        if (nx < mi.rcWork.left) nx = mi.rcWork.left;
        if (ny < mi.rcWork.top) ny = mi.rcWork.top;
        if (nx + newW > mi.rcWork.right) nx = mi.rcWork.right - newW;
        if (ny + newH > mi.rcWork.bottom) ny = mi.rcWork.bottom - newH;
    }
    SetWindowPos(g_hwnd, nullptr, nx, ny, newW, newH,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    HostWebviewResize();
}

static LRESULT CALLBACK HostWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hwnd;
        g_splashStartTick = GetTickCount64();
        HostSetWindowTheme(EffectiveDark());
        SetTimer(hwnd, kTimerPoll, 1500, nullptr);
        SetTimer(hwnd, kTimerSplash, 16, nullptr);
        SetTimer(hwnd, kTimerSplashFallback, 3500, nullptr);
        return 0;

    case WM_APP + 1:
        HostWebviewInit();
        return 0;

    case WM_ERASEBKGND:
        if (!HostWebviewIsRevealed()) return 1;
        {
            HDC hdc = (HDC)wp;
            RECT rc{};
            GetClientRect(hwnd, &rc);
            HBRUSH br = CreateSolidBrush(EffectiveDark() ? RGB(24, 24, 27) : RGB(243, 243, 243));
            FillRect(hdc, &rc, br);
            DeleteObject(br);
            return 1;
        }

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        if (!HostWebviewIsRevealed()) {
            PaintWin11Splash(hwnd, hdc, EffectiveDark());
        }
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_GETMINMAXINFO: {
        MINMAXINFO* mm = (MINMAXINFO*)lp;
        const bool studio = g_uiPrefs.mode == "studio";
        const float scale = g_dpi / 96.0f;
        RECT wr = { 0, 0, (int)std::lround((studio ? 880 : 360) * scale),
                          (int)std::lround((studio ? 620 : 460) * scale) };
        AdjustRectForCurrentDpi(wr, (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE),
                                (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
        mm->ptMinTrackSize.x = wr.right - wr.left;
        mm->ptMinTrackSize.y = wr.bottom - wr.top;
        return 0;
    }

    case WM_SIZE:
        HostWebviewResize();
        return 0;

    case WM_DPICHANGED: {
        g_dpi = (UINT)std::lround((float)LOWORD(wp));
        if (lp) {
            const RECT* sug = (const RECT*)lp;
            SetWindowPos(hwnd, nullptr, sug->left, sug->top,
                         sug->right - sug->left, sug->bottom - sug->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        }
        HostWebviewResize();
        return 0;
    }

    case WM_SETTINGCHANGE:
        if (lp && std::wcscmp((LPCWSTR)lp, L"ImmersiveColorSet") == 0) {
            g_systemDark = ReadSystemDark();
            HostSetSystemDark(g_systemDark);
            HostSetWindowTheme(EffectiveDark());
            std::string payload = "{\"type\":\"themeChanged\",\"systemDark\":";
            payload += g_systemDark ? "true" : "false";
            payload += ",\"theme\":\"" + JsonEscape(g_uiPrefs.theme) + "\"}";
            PostJsonToWeb(payload);
        }
        return 0;

    case WM_ENTERSIZEMOVE:
        return 0;

    case WM_EXITSIZEMOVE:
        SaveWindowGeometry();
        HostWebviewResize();
        return 0;

    case WM_TIMER:
        if (wp == kTimerSplash) {
            if (!HostWebviewIsRevealed()) InvalidateRect(hwnd, nullptr, FALSE);
            else KillTimer(hwnd, kTimerSplash);
        } else if (wp == kTimerSplashFallback) {
            KillTimer(hwnd, kTimerSplashFallback);
            HostWebviewReveal();
        } else if (wp == kTimerPoll) {
            RefreshWallpaperAndInstall(true);
            if (g_wpId != g_lastWpId || g_installOk != g_lastInstallOk) {
                g_lastWpId = g_wpId;
                g_lastInstallOk = g_installOk;
                ReleaseWallpaperBackdrop();
                g_wpBgIsLivePreview = false;
                g_wpBgIsDesktopCapture = false;
                HostRequestBackbufferCapture(true);
                HostBumpPreviewRev();
                PostJsonToWeb(BuildStateJson(HostGetSystemDark(), HostGetPreviewRev()));
            }
        }
        return 0;

    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) {
            HostSetCompareBypass(false);
            PostJsonToWeb("{\"type\":\"compareChanged\",\"active\":false,\"compareActive\":false}");
        }
        return 0;

    case WM_CLOSE:
        HostSetCompareBypass(false);
        SaveWindowGeometry();
        KillTimer(hwnd, kTimerPoll);
        KillTimer(hwnd, kTimerSplash);
        KillTimer(hwnd, kTimerSplashFallback);
        HostWebviewShutdown();
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
        HostSetCompareBypass(false);
        g_hwnd = nullptr;
        ReleaseWallpaperBackdrop();
        ReleasePanelRenderCache();
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    typedef BOOL(WINAPI* PFN_SetDpiCtx)(DPI_AWARENESS_CONTEXT);
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        if (auto fn = (PFN_SetDpiCtx)GetProcAddress(u32, "SetProcessDpiAwarenessContext")) {
            fn(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        } else {
            SetProcessDPIAware();
        }
    }

    HANDLE mutex = CreateMutexW(nullptr, FALSE, kMutexName);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(kWindowClass, nullptr);
        if (existing && IsWindow(existing)) {
            ShowWindow(existing, SW_RESTORE);
            SetForegroundWindow(existing);
        }
        CloseHandle(mutex);
        return 0;
    }

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    GdiplusStartupInput gsi;
    ULONG_PTR gdipToken = 0;
    GdiplusStartup(&gdipToken, &gsi, nullptr);

    g_systemDark = ReadSystemDark();
    HostSetSystemDark(g_systemDark);
    QueryDisplay();
    RefreshWallpaperAndInstall(false);
    LoadConfigForCurrentWallpaper();
    LoadPanelUiPrefs();
    SanitizePanelUiPrefs(g_uiPrefs);
    HostInitShims();
    HostSetWindowTheme(EffectiveDark());
    g_lastWpId = g_wpId;
    g_lastInstallOk = g_installOk;

    HDC sdc = GetDC(nullptr);
    if (sdc) { g_dpi = (UINT)GetDeviceCaps(sdc, LOGPIXELSX); ReleaseDC(nullptr, sdc); }
    if (g_dpi < 96) g_dpi = 96;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = HostWndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kWindowClass;
    wc.hIcon = CreateAppIcon();
    RegisterClassExW(&wc);

    const int logW = (g_uiPrefs.mode == "studio") ? g_uiPrefs.studioW : g_uiPrefs.compactW;
    const int logH = (g_uiPrefs.mode == "studio") ? g_uiPrefs.studioH : g_uiPrefs.compactH;
    const float scale = g_dpi / 96.0f;
    RECT wr = { 0, 0, (int)std::lround(logW * scale), (int)std::lround(logH * scale) };
    const DWORD style = WS_OVERLAPPEDWINDOW;
    const DWORD exStyle = 0;
    AdjustRectForCurrentDpi(wr, style, exStyle);
    const int winW = wr.right - wr.left;
    const int winH = wr.bottom - wr.top;
    const int x = (GetSystemMetrics(SM_CXSCREEN) - winW) / 2;
    const int y = (GetSystemMetrics(SM_CYSCREEN) - winH) / 2;

    HWND win = CreateWindowExW(exStyle, kWindowClass, L"RTX HDR · 壁纸增强 1.2.5",
                               style, x, y, winW, winH, nullptr, nullptr, inst, nullptr);
    if (!win) {
        GdiplusShutdown(gdipToken);
        CoUninitialize();
        if (mutex) CloseHandle(mutex);
        return 1;
    }
    ShowWindow(win, SW_SHOW);
    UpdateWindow(win);
    PostMessageW(win, WM_APP + 1, 0, 0);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_appIcon) { DestroyIcon(g_appIcon); g_appIcon = nullptr; }
    GdiplusShutdown(gdipToken);
    CoUninitialize();
    if (mutex) CloseHandle(mutex);
    return 0;
}
