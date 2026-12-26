// RTX HDR WebView2 host — shims for the reused src/panel modules.
// All configuration, profile, monitor, mask IO and canvas/overlay logic lives in
// the reused panel_config.cpp / panel_display.cpp / panel_canvas.cpp /
// panel_overlay.cpp; this file only supplies the small set of UI globals and
// notification hooks those modules expect from the old GDI panel_main.cpp.
#include "host_internal.h"

// Native host window handle and bridge notification state.
HWND g_hwnd = nullptr;
std::wstring g_toastText;
DWORD g_toastExpire = 0;
static bool g_hostSystemDark = false;
static int g_hostPreviewRev = 0;

// UI globals referenced by the reused panel modules.
int g_activeTab = 0;
int g_postSubTab = 0;
int g_inspSubTab = 0;
int g_curveDragPoint = -1;
UINT g_dpi = 96;
bool g_animActive = false;
float g_animStartW = 500.0f;
float g_animTargetW = 500.0f;
float g_animCurW = 500.0f;
float g_animStartH = 600.0f;
float g_animTargetH = 600.0f;
float g_animCurH = 600.0f;
float g_clientLogW = 0.0f;
float g_clientLogH = 0.0f;
DWORD g_animStartTick = 0;
int g_animAnchorCenterX = 0;
int g_animTop = 0;
RECT g_animWork = {};
int g_regionView = RVIEW_MASK_LIST;
int g_maskTarget = MTARGET_LAYER;
int g_createMenuMode = CMENU_NONE;
float g_inspScrollY = 0.0f;
float g_inspMaxScrollY = 0.0f;
bool g_secEffectOpen = true;
bool g_secShapeOpen = true;
bool g_secRangeOpen = false;
bool g_secColorOpen = false;
DWORD g_layerLastClickTick = 0;
int g_layerLastClickId = -1;
HICON g_appIcon = nullptr;
Layout g_L;
LayoutV2 g_R;
ControlId g_hover = CTL_NONE;
ControlId g_drag = CTL_NONE;
bool g_trackingMouse = false;
DWORD g_lastDragSave = 0;
float g_monShift = 0.0f;
RectL g_monPills[8];
int g_monPillCount = 0;
RectL g_monCopyRect = {};

bool HostGetSystemDark() { return g_hostSystemDark; }
void HostSetSystemDark(bool dark) { g_hostSystemDark = dark; }
int HostGetPreviewRev() { return g_hostPreviewRev; }
void HostBumpPreviewRev() {
    g_hostPreviewRev = (g_hostPreviewRev >= 2000000000) ? 1 : g_hostPreviewRev + 1;
}

// Route toast messages from any reused panel module to the WebView2 frontend.
void ShowToast(HWND hwnd, const std::wstring& msg) {
    (void)hwnd;
    g_toastText = msg;
    g_toastExpire = GetTickCount() + 4000;
    std::string payload = "{\"type\":\"toast\",\"message\":\"";
    payload += JsonEscape(WideToUtf8(msg));
    payload += "\"}";
    PostJsonToWeb(payload);
}

static void OnOverlayClosed(bool applied, const std::wstring& msg) {
    std::string payload = "{\"type\":\"overlayClosed\",\"applied\":";
    payload += applied ? "true" : "false";
    payload += ",\"message\":\"";
    payload += JsonEscape(WideToUtf8(msg));
    payload += "\"}";
    PostJsonToWeb(payload);
    PostJsonToWeb(BuildStateJson(HostGetSystemDark(), HostGetPreviewRev()));
}

void HostInitShims() {
    SetOverlayClosedHook(OnOverlayClosed);
}

// Minimal system UI glue expected by panel_canvas.cpp / panel_overlay.cpp.
void EnterMaskEditView(int target) {
    g_regionView = RVIEW_MASK_EDIT;
    g_maskTarget = target;
}

void FillRoundRect(Graphics& g, const RectF& r, float radius, const Color& fill) {
    GraphicsPath path;
    float d = (std::min)(radius * 2.0f, (std::min)(r.Width, r.Height));
    if (d <= 0.5f) {
        SolidBrush br(fill);
        g.FillRectangle(&br, r);
        return;
    }
    path.AddArc(r.X, r.Y, d, d, 180.0f, 90.0f);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270.0f, 90.0f);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0.0f, 90.0f);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
    SolidBrush br(fill);
    g.FillPath(&br, &path);
}

void StrokeRoundRect(Graphics& g, const RectF& r, float radius, const Color& stroke, float width) {
    GraphicsPath path;
    float d = (std::min)(radius * 2.0f, (std::min)(r.Width, r.Height));
    if (d <= 0.5f) {
        Pen pen(stroke, width);
        g.DrawRectangle(&pen, r);
        return;
    }
    path.AddArc(r.X, r.Y, d, d, 180.0f, 90.0f);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270.0f, 90.0f);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0.0f, 90.0f);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
    Pen pen(stroke, width);
    g.DrawPath(&pen, &path);
}

// Lightweight overlay preview of the RG8 brush mask (no .rhm file IO here).
void PaintMaskPreview(Graphics& g, const RectF& dst, const std::vector<uint8_t>& buf, float opacityMul) {
    if (buf.size() != kMaskPixels || dst.Width <= 0.0f || dst.Height <= 0.0f) return;
    Bitmap bmp(kMaskW, kMaskH, PixelFormat32bppPARGB);
    if (bmp.GetLastStatus() != Ok) return;
    Rect rc(0, 0, kMaskW, kMaskH);
    BitmapData bd;
    if (bmp.LockBits(&rc, ImageLockModeWrite, PixelFormat32bppPARGB, &bd) != Ok) return;
    for (int y = 0; y < kMaskH; ++y) {
        uint32_t* row = (uint32_t*)((uint8_t*)bd.Scan0 + (size_t)y * (size_t)bd.Stride);
        for (int x = 0; x < kMaskW; ++x) {
            size_t i = ((size_t)y * (size_t)kMaskW + (size_t)x) * 2;
            unsigned int rv = buf[i], gv = buf[i + 1];
            unsigned int a = (std::min)(255u, (std::max)(rv, gv));
            a = (unsigned int)std::lround((double)a * 0.55 * (double)opacityMul);
            a = (std::min)(255u, a);
            unsigned int rr = (unsigned int)std::lround((double)rv * 0.48 * (double)opacityMul);
            unsigned int gg = (unsigned int)std::lround((double)gv * 0.62 * (double)opacityMul);
            row[x] = (a << 24) | ((std::min)(rr, 255u) << 16) | ((std::min)(gg, 255u) << 8);
        }
    }
    bmp.UnlockBits(&bd);
    g.SetInterpolationMode(InterpolationModeHighQualityBilinear);
    g.DrawImage(&bmp, dst, 0.0f, 0.0f, (REAL)kMaskW, (REAL)kMaskH, UnitPixel);
}

// Lightweight native paint wrappers (WebContents owns the client area).
void RenderPanelToDC(HDC hdc, int cw, int ch) {
    if (!hdc || cw <= 0 || ch <= 0) return;
    HBRUSH br = CreateSolidBrush(HostGetSystemDark() ? RGB(17, 21, 28) : RGB(246, 248, 252));
    RECT r = { 0, 0, cw, ch };
    FillRect(hdc, &r, br);
    DeleteObject(br);
}

void PaintWindow(HWND hwnd) {
    HDC hdc = GetDC(hwnd);
    if (!hdc) return;
    RECT rc{};
    GetClientRect(hwnd, &rc);
    RenderPanelToDC(hdc, rc.right, rc.bottom);
    ReleaseDC(hwnd, hdc);
}

HICON CreateAppIcon() {
    Bitmap bmp(32, 32, PixelFormat32bppARGB);
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.Clear(Color(0, 0, 0, 0));
    LinearGradientBrush lg(PointF(0, 0), PointF(32, 32), Color(255, 118, 185, 0), Color(255, 0, 120, 212));
    GraphicsPath path;
    const float r = 7.5f, d = r * 2.0f;
    path.AddArc(1.0f, 1.0f, d, d, 180.0f, 90.0f);
    path.AddArc(31.0f - d, 1.0f, d, d, 270.0f, 90.0f);
    path.AddArc(31.0f - d, 31.0f - d, d, d, 0.0f, 90.0f);
    path.AddArc(1.0f, 31.0f - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
    g.FillPath(&lg, &path);
    FontFamily ff(L"Segoe UI");
    Font f(&ff, 11.0f, FontStyleBold, UnitPixel);
    SolidBrush tb(Color(255, 255, 255, 255));
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    g.DrawString(L"HDR", -1, &f, RectF(0, 1, 32, 30), &sf, &tb);
    HICON hIcon = nullptr;
    bmp.GetHICON(&hIcon);
    return hIcon;
}
void ReleasePanelRenderCache() {}

#ifdef RTX_WEB_BRIDGE_TEST
void PostJsonToWeb(const std::string& json) { (void)json; }
void HostSetWindowTheme(bool systemDark) { (void)systemDark; }
void HostWebviewSetTheme(bool dark) { (void)dark; }
void HostApplyWindowMode(const std::string& mode) { (void)mode; }
void HostSetGhostAlpha(bool active, int alpha) { (void)active; (void)alpha; }
#endif
