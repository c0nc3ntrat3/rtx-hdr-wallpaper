// RTX HDR panel — fullscreen layered overlay for screen drawing, wand, eyedropper and brush.
#include "panel_internal.h"

// ---------------- Fullscreen interactive screen draw / brush overlay (UpdateLayeredWindow) ----------------
// A per-pixel-alpha layered popup covering the primary monitor's physical rcMonitor rect.
// Tool adapts to the active layer: rectangle / ellipse marquee, gradient drag, polygon points, or soft brush.
static const wchar_t* kOverlayClass = L"RtxHdrRegionOverlay";
static bool g_overlayClassRegistered = false;
static HWND g_overlay = nullptr;
static HWND g_overlayPanel = nullptr;
static RECT g_overlayMon = {};
static int g_overlayW = 0, g_overlayH = 0;
static UINT g_overlayDpi = 96;
static HDC g_overlayMemDc = nullptr;
static HBITMAP g_overlayBmp = nullptr;
static HGDIOBJ g_overlayOldBmp = nullptr;
static void* g_overlayBits = nullptr;
static Bitmap* g_overlayDesktopBmp = nullptr; // captured primary desktop for OT_WAND / OT_EYEDROPPER

static int g_overlayTool = OT_RECT;
static bool g_overlayDrag = false;       // rect / ellipse / gradient marquee
static int g_overlayDragButton = 0;
static bool g_overlayPainting = false;   // brush stroke in progress
static int g_overlayPaintButton = 0;     // 1 = left paint, 2 = right temporary eraser
static POINT g_overlayStart = {};
static POINT g_overlayCur = {};
static POINT g_overlayMouse = {};
static bool g_overlayMouseValid = false;
static std::vector<POINT> g_overlayPts;            // polygon points (client physical px)
static std::vector<uint8_t> g_overlayBrush;        // overlay working copy of the RG8 mask
static std::vector<std::vector<uint8_t>> g_overlayBrushUndo; // up to 16 stroke undo snapshots
static int g_overlayBrushMode = 0;
static float g_overlayBrushRadius = 24.0f;         // in mask pixels
static float g_overlayBrushFeather = 0.55f;        // 0..1
static float g_overlayBrushLastX = 0.0f, g_overlayBrushLastY = 0.0f; // mask coords
static RECT g_overlayDoneRect = {};                // top-right brush "完成" button hit rect
static RECT g_overlayBarBtns[7] = {};              // brush top bar: 0=HDR,1=SDR,2=Erase,3=Undo,4=Clear,5=Done,6=Cancel
static RECT g_overlayPolyBtns[3] = {};             // poly top bar: 0=UndoPt,1=Close,2=Cancel
static RECT g_overlayToolbarBox = {};              // bounding box of top bar (blocks accidental painting)
static bool g_overlayPending = false;
static DWORD g_overlayLastPaint = 0;
static bool g_overlaySuppressCaptureChange = false;
static std::wstring g_overlayError;
static DWORD g_overlayErrorUntil = 0;
static void (*g_overlayClosedHook)(bool, const std::wstring&) = nullptr;

void SetOverlayClosedHook(void (*fn)(bool, const std::wstring&)) {
    g_overlayClosedHook = fn;
}

static float OverlaySc() { return (float)g_overlayDpi / 96.0f; }

static POINT OverlayPtFromLParam(LPARAM lp) {
    int x = (short)LOWORD(lp);
    int y = (short)HIWORD(lp);
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > g_overlayW - 1) x = g_overlayW - 1;
    if (y > g_overlayH - 1) y = g_overlayH - 1;
    POINT p = { x, y };
    return p;
}

static bool OverlayPtInRect(const RECT& r, POINT p) {
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}

static void ReleaseOverlaySurface() {
    if (g_overlayMemDc && g_overlayOldBmp) SelectObject(g_overlayMemDc, g_overlayOldBmp);
    g_overlayOldBmp = nullptr;
    if (g_overlayBmp) { DeleteObject(g_overlayBmp); g_overlayBmp = nullptr; }
    if (g_overlayMemDc) { DeleteDC(g_overlayMemDc); g_overlayMemDc = nullptr; }
    g_overlayBits = nullptr;
}

static void UnregisterOverlayClass() {
    if (g_overlayClassRegistered) {
        UnregisterClassW(kOverlayClass, GetModuleHandleW(nullptr));
        g_overlayClassRegistered = false;
    }
}

static RECT OverlaySelRect() {
    RECT r;
    r.left = (std::min)(g_overlayStart.x, g_overlayCur.x);
    r.top = (std::min)(g_overlayStart.y, g_overlayCur.y);
    r.right = (std::max)(g_overlayStart.x, g_overlayCur.x);
    r.bottom = (std::max)(g_overlayStart.y, g_overlayCur.y);
    return r;
}

static void OverlayRequestPaint(bool force);
static void PaintOverlayNow();

static void OverlayReleaseCapture() {
    g_overlaySuppressCaptureChange = true;
    if (g_overlay && GetCapture() == g_overlay) ReleaseCapture();
    g_overlaySuppressCaptureChange = false;
}

void CloseOverlay(bool applied, const std::wstring& msg, bool restorePanel) {
    HWND ov = g_overlay;
    HWND panel = g_overlayPanel;
    if (!ov && !g_overlayMemDc && !g_overlayBmp) {
        g_overlay = nullptr;
        g_overlayPanel = nullptr;
        return;
    }
    g_overlay = nullptr;
    g_overlayPanel = nullptr;
    if (ov) {
        g_overlaySuppressCaptureChange = true;
        if (GetCapture() == ov) ReleaseCapture();
        g_overlaySuppressCaptureChange = false;
        KillTimer(ov, 2);
        DestroyWindow(ov);
    }
    g_overlayPending = false;
    g_overlayDrag = false;
    g_overlayDragButton = 0;
    g_overlayPainting = false;
    g_overlayPaintButton = 0;
    g_overlayPts.clear();
    g_overlayBrush.clear();
    g_overlayBrushUndo.clear();
    g_overlayError.clear();
    g_overlayErrorUntil = 0;
    g_overlayDoneRect = RECT{ 0, 0, 0, 0 };
    g_overlayToolbarBox = RECT{ 0, 0, 0, 0 };
    memset(g_overlayBarBtns, 0, sizeof(g_overlayBarBtns));
    memset(g_overlayPolyBtns, 0, sizeof(g_overlayPolyBtns));
    g_overlayLastPaint = 0;
    if (g_overlayDesktopBmp) { delete g_overlayDesktopBmp; g_overlayDesktopBmp = nullptr; }
    ReleaseOverlaySurface();
    UnregisterOverlayClass();
    if (restorePanel && panel && IsWindow(panel)) {
        ShowWindow(panel, SW_SHOW);
        SetForegroundWindow(panel);
        EnsureBrushLoaded();
        InvalidateRect(panel, nullptr, FALSE);
        if (applied) ShowToast(panel, msg.empty() ? L"✓ 已应用屏幕绘制" : msg);
    }
    if (g_overlayClosedHook) g_overlayClosedHook(applied, msg);
}

static bool ApplyOverlayRectEllipse() {
    RECT sel = OverlaySelRect();
    int sw = sel.right - sel.left;
    int sh = sel.bottom - sel.top;
    int minpx = (std::max)(6, (int)std::lround(6.0f * OverlaySc()));
    if (sw < minpx || sh < minpx || g_overlayW <= 0 || g_overlayH <= 0) return false;
    if (g_cfg.regions.empty()) g_cfg.regions.push_back(HdrRegion());
    NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
    HdrRegion nr = g_cfg.regions[g_activeRegion];
    nr.shape = (g_overlayTool == OT_ELLIPSE) ? 1 : 0;
    nr.angle = 0.0; // the marquee preview is axis-aligned, so the applied layer matches it
    nr.x = (double)sel.left / (double)g_overlayW;
    nr.y = (double)sel.top / (double)g_overlayH;
    nr.w = (double)sw / (double)g_overlayW;
    nr.h = (double)sh / (double)g_overlayH;
    g_cfg.regions[g_activeRegion] = SanitizeRegion(nr);
    g_cfg.regionEnabled = true;
    SaveCurrentSettings();
    CloseOverlay(true, g_overlayTool == OT_ELLIPSE ? L"✓ 已应用屏幕椭圆选区" : L"✓ 已应用屏幕矩形选区");
    return true;
}

static bool ApplyOverlayGradient() {
    double dx = (double)g_overlayCur.x - (double)g_overlayStart.x;
    double dy = (double)g_overlayCur.y - (double)g_overlayStart.y;
    if (std::sqrt(dx * dx + dy * dy) < 6.0 * (double)OverlaySc()) return false;
    if (g_overlayW <= 0 || g_overlayH <= 0) return false;
    if (g_cfg.regions.empty()) g_cfg.regions.push_back(HdrRegion());
    NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
    HdrRegion nr = g_cfg.regions[g_activeRegion];
    nr.shape = 2; // p0 = drag start (100% effect), p1 = drag end (0% effect); reversed direction allowed
    nr.x = ClampD((double)g_overlayStart.x / (double)g_overlayW, 0.0, 1.0);
    nr.y = ClampD((double)g_overlayStart.y / (double)g_overlayH, 0.0, 1.0);
    nr.w = ClampD((double)g_overlayCur.x / (double)g_overlayW, 0.0, 1.0);
    nr.h = ClampD((double)g_overlayCur.y / (double)g_overlayH, 0.0, 1.0);
    g_cfg.regions[g_activeRegion] = SanitizeRegion(nr);
    g_cfg.regionEnabled = true;
    SaveCurrentSettings();
    CloseOverlay(true, L"✓ 已应用线性渐变图层");
    return true;
}

static bool CloseOverlayPolygon() {
    if (g_overlayPts.size() < 3) {
        g_overlayError = L"多边形至少需要 3 个点（当前 " + std::to_wstring(g_overlayPts.size()) + L" 个）";
        g_overlayErrorUntil = GetTickCount() + 3000;
        OverlayRequestPaint(true);
        return false;
    }
    if (g_overlayW <= 0 || g_overlayH <= 0) return false;
    if (g_cfg.regions.empty()) g_cfg.regions.push_back(HdrRegion());
    NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
    HdrRegion nr = g_cfg.regions[g_activeRegion];
    nr.shape = 3;
    nr.angle = 0.0;
    nr.pts.clear();
    for (size_t i = 0; i < g_overlayPts.size() && i < (size_t)kMaxPolyPts; ++i) {
        nr.pts.push_back(PtNorm(ClampD((double)g_overlayPts[i].x / (double)g_overlayW, 0.0, 1.0),
                                ClampD((double)g_overlayPts[i].y / (double)g_overlayH, 0.0, 1.0)));
    }
    g_cfg.regions[g_activeRegion] = SanitizeRegion(nr);
    g_cfg.regionEnabled = true;
    SaveCurrentSettings();
    CloseOverlay(true, L"✓ 已应用多边形图层");
    return true;
}

static bool CommitOverlayBrush() {
    if (g_overlayBrush.size() != kMaskPixels) return false;
    if (!WriteMaskAndCommit(g_overlayBrush, true)) {
        g_overlayError = L"写入画笔蒙版失败，请检查磁盘/权限后重试";
        g_overlayErrorUntil = GetTickCount() + 4000;
        OverlayRequestPaint(true);
        return false;
    }
    CloseOverlay(true, L"✓ 已保存画笔蒙版并生效");
    return true;
}

static void OverlayPolygonAdd(POINT p) {
    float sc = OverlaySc();
    if (g_overlayPts.size() >= (size_t)kMaxPolyPts) {
        g_overlayError = L"已达到 12 个顶点：双击 / Enter / 点击起点闭合";
        g_overlayErrorUntil = GetTickCount() + 2500;
        return;
    }
    if (!g_overlayPts.empty()) {
        POINT last = g_overlayPts.back();
        int dupe = (int)std::lround(3.0f * sc);
        if (std::abs(p.x - last.x) <= dupe && std::abs(p.y - last.y) <= dupe) return;
    }
    g_overlayPts.push_back(p);
}

static bool OverlayPolygonNearFirst(POINT p) {
    if (g_overlayPts.size() < 3) return false;
    float th = (std::max)(8.0f, 12.0f * OverlaySc());
    float dx = (float)(p.x - g_overlayPts[0].x);
    float dy = (float)(p.y - g_overlayPts[0].y);
    return std::sqrt(dx * dx + dy * dy) <= th;
}

static void OverlayBrushStampTo(POINT p, bool fromLast) {
    if (g_overlayW <= 0 || g_overlayH <= 0 || g_overlayBrush.size() != kMaskPixels) return;
    float mx = (float)p.x / (float)g_overlayW * (float)kMaskW;
    float my = (float)p.y / (float)g_overlayH * (float)kMaskH;
    int mode = (g_overlayPainting && g_overlayPaintButton == 2) ? 2 : g_overlayBrushMode;
    if (fromLast) {
        StampMaskSegment(g_overlayBrush, g_overlayBrushLastX, g_overlayBrushLastY, mx, my, mode,
                         g_overlayBrushRadius, g_overlayBrushFeather);
    } else {
        StampMaskCircle(g_overlayBrush, mx, my, mode, g_overlayBrushRadius, g_overlayBrushFeather);
    }
    g_overlayBrushLastX = mx;
    g_overlayBrushLastY = my;
}

static void DrawOverlayHintCapsule(Graphics& g, const wchar_t* hint, float sc, int mw) {
    FontFamily ff(L"Microsoft YaHei UI");
    Font fHint(&ff, 14.0f * sc, FontStyleBold, UnitPixel);
    RectF measureLayout(0, 0, 4000.0f * sc, 200.0f * sc);
    RectF measured;
    g.MeasureString(hint, -1, &fHint, measureLayout, &measured);
    float hh = 42.0f * sc;
    float hw = measured.Width + 52.0f * sc;
    float maxW = (float)mw - 16.0f * sc;
    if (hw > maxW) hw = maxW;
    float hx = ((float)mw - hw) * 0.5f;
    if (hx < 8.0f * sc) hx = 8.0f * sc;
    float hy = 26.0f * sc;
    RectF pill(hx, hy, hw, hh);
    FillRoundRect(g, pill, hh * 0.5f, Color(230, 14, 18, 26));
    StrokeRoundRect(g, pill, hh * 0.5f, Color(210, 78, 90, 112), 1.2f * sc);
    SolidBrush gdot(Color(255, 118, 185, 0));
    g.FillEllipse(&gdot, hx + 18.0f * sc, hy + hh * 0.5f - 4.5f * sc, 9.0f * sc, 9.0f * sc);
    SolidBrush hbr(Color(255, 244, 247, 252));
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    RectF tr(hx + 14.0f * sc, hy, hw - 14.0f * sc, hh);
    g.DrawString(hint, -1, &fHint, tr, &sf, &hbr);
}

static void DrawOverlayErrorPill(Graphics& g, const std::wstring& err, float sc, int mw, int mh) {
    FontFamily ff(L"Microsoft YaHei UI");
    Font fErr(&ff, 13.0f * sc, FontStyleBold, UnitPixel);
    RectF measureLayout(0, 0, 4000.0f * sc, 200.0f * sc);
    RectF measured;
    g.MeasureString(err.c_str(), -1, &fErr, measureLayout, &measured);
    float hh = 38.0f * sc;
    float hw = measured.Width + 44.0f * sc;
    if (hw > (float)mw - 16.0f * sc) hw = (float)mw - 16.0f * sc;
    float hx = ((float)mw - hw) * 0.5f;
    if (hx < 8.0f * sc) hx = 8.0f * sc;
    float hy = (float)mh - 88.0f * sc;
    RectF pill(hx, hy, hw, hh);
    FillRoundRect(g, pill, hh * 0.5f, Color(235, 14, 18, 26));
    StrokeRoundRect(g, pill, hh * 0.5f, Color(230, 245, 158, 11), 1.2f * sc);
    SolidBrush tbr(Color(255, 255, 214, 150));
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    g.DrawString(err.c_str(), -1, &fErr, pill, &sf, &tbr);
}

static void PaintOverlayNow() {
    if (!g_overlay || !g_overlayMemDc || !g_overlayBits) return;
    g_overlayLastPaint = GetTickCount();
    const int mw = g_overlayW, mh = g_overlayH;
    const float sc = OverlaySc();
    const int tool = g_overlayTool;

    {
        Graphics g(g_overlayMemDc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        g.SetCompositingMode(CompositingModeSourceCopy);
        g.Clear(Color(0, 0, 0, 0));
        g.SetCompositingMode(CompositingModeSourceOver);

        // Semi-transparent dark mask over the whole primary monitor.
        SolidBrush dim((tool == OT_EYEDROPPER) ? Color(36, 6, 8, 13)
                     : ((tool == OT_WAND) ? Color(86, 6, 8, 13)
                     : ((tool == OT_BRUSH) ? Color(102, 6, 8, 13) : Color(150, 6, 8, 13))));
        g.FillRectangle(&dim, 0, 0, mw, mh);
        g_overlayDoneRect = RECT{ 0, 0, 0, 0 };
        g_overlayToolbarBox = RECT{ 0, 0, 0, 0 };
        memset(g_overlayBarBtns, 0, sizeof(g_overlayBarBtns));
        memset(g_overlayPolyBtns, 0, sizeof(g_overlayPolyBtns));

        if (tool == OT_RECT || tool == OT_ELLIPSE) {
            if (g_overlayDrag) {
                RECT sel = OverlaySelRect();
                int selW = sel.right - sel.left;
                int selH = sel.bottom - sel.top;
                if (selW > 0 && selH > 0) {
                    // Punch a fully transparent hole so the desktop wallpaper shows through clearly.
                    g.SetCompositingMode(CompositingModeSourceCopy);
                    SolidBrush clear(Color(0, 0, 0, 0));
                    if (tool == OT_ELLIPSE) g.FillEllipse(&clear, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                    else g.FillRectangle(&clear, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                    g.SetCompositingMode(CompositingModeSourceOver);

                    Pen halo(Color(170, 0, 0, 0), 5.0f * sc);
                    Pen border(Color(255, 118, 185, 0), 2.4f * sc);
                    if (tool == OT_ELLIPSE) {
                        g.DrawEllipse(&halo, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                        g.DrawEllipse(&border, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                    } else {
                        g.DrawRectangle(&halo, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                        g.DrawRectangle(&border, (REAL)sel.left, (REAL)sel.top, (REAL)selW, (REAL)selH);
                    }

                    wchar_t info[128];
                    int xp = (int)std::lround(100.0 * sel.left / (double)mw);
                    int yp = (int)std::lround(100.0 * sel.top / (double)mh);
                    int wp = (int)std::lround(100.0 * selW / (double)mw);
                    int hpct = (int)std::lround(100.0 * selH / (double)mh);
                    swprintf_s(info, L"X%d%% Y%d%% · %d%%×%d%% · %d×%d px", xp, yp, wp, hpct, selW, selH);

                    FontFamily ff(L"Microsoft YaHei UI");
                    Font fInfo(&ff, 12.5f * sc, FontStyleBold, UnitPixel);
                    RectF measureLayout(0, 0, 4000.0f * sc, 200.0f * sc);
                    RectF measured;
                    g.MeasureString(info, -1, &fInfo, measureLayout, &measured);
                    float bw = measured.Width + 26.0f * sc;
                    float bh = 32.0f * sc;
                    float bx = (float)sel.right + 12.0f * sc;
                    float by = (float)sel.top + 12.0f * sc;
                    if (bx + bw > (float)mw - 8.0f * sc) bx = (float)sel.left - bw - 12.0f * sc;
                    if (bx < 8.0f * sc) bx = 8.0f * sc;
                    if (by + bh > (float)mh - 8.0f * sc) by = (float)mh - bh - 8.0f * sc;
                    if (by < 8.0f * sc) by = 8.0f * sc;
                    RectF pill(bx, by, bw, bh);
                    FillRoundRect(g, pill, 8.0f * sc, Color(235, 14, 18, 26));
                    StrokeRoundRect(g, pill, 8.0f * sc, Color(215, 118, 185, 0), 1.0f * sc);
                    SolidBrush tbr(Color(255, 236, 244, 220));
                    StringFormat sf;
                    sf.SetAlignment(StringAlignmentCenter);
                    sf.SetLineAlignment(StringAlignmentCenter);
                    sf.SetFormatFlags(StringFormatFlagsNoWrap);
                    g.DrawString(info, -1, &fInfo, pill, &sf, &tbr);
                }
            }
        } else if (tool == OT_GRADIENT) {
            if (g_overlayDrag) {
                float x0 = (float)g_overlayStart.x, y0 = (float)g_overlayStart.y;
                float x1 = (float)g_overlayCur.x, y1 = (float)g_overlayCur.y;
                float dx = x1 - x0, dy = y1 - y0;
                float len = std::sqrt(dx * dx + dy * dy);
                if (len > 1.0f) {
                    float ux = dx / len, uy = dy / len;
                    float nx = -uy, ny = ux;
                    float halfW = 58.0f * sc;
                    // transition-band preview: opaque green at the start, fading to transparent at the end
                    PointF band[4] = {
                        PointF(x0 - nx * halfW, y0 - ny * halfW),
                        PointF(x0 + nx * halfW, y0 + ny * halfW),
                        PointF(x1 + nx * halfW, y1 + ny * halfW),
                        PointF(x1 - nx * halfW, y1 - ny * halfW)
                    };
                    LinearGradientBrush lgb(PointF(x0, y0), PointF(x1, y1),
                                            Color(150, 118, 185, 0), Color(0, 118, 185, 0));
                    g.FillPolygon(&lgb, band, 4);
                    SolidBrush cap0(Color(96, 118, 185, 0));
                    g.FillEllipse(&cap0, x0 - halfW, y0 - halfW, halfW * 2.0f, halfW * 2.0f);

                    // direction arrow
                    Pen shadow(Color(200, 0, 0, 0), 7.0f * sc);
                    g.DrawLine(&shadow, x0, y0, x1, y1);
                    Pen line(Color(255, 150, 222, 24), 3.0f * sc);
                    g.DrawLine(&line, x0, y0, x1, y1);
                    float ah = 20.0f * sc, aw = 9.0f * sc;
                    PointF tip(x1 + ux * 2.0f * sc, y1 + uy * 2.0f * sc);
                    float bx = x1 - ux * ah, by = y1 - uy * ah;
                    PointF tri[3] = {
                        tip,
                        PointF(bx - uy * aw, by + ux * aw),
                        PointF(bx + uy * aw, by - ux * aw)
                    };
                    SolidBrush ab(Color(255, 150, 222, 24));
                    g.FillPolygon(&ab, tri, 3);

                    // 50% midpoint tick
                    float mx = x0 + dx * 0.5f, my = y0 + dy * 0.5f;
                    Pen mid(Color(215, 255, 255, 255), 2.0f * sc);
                    mid.SetDashStyle(DashStyleDash);
                    g.DrawLine(&mid, mx - nx * 34.0f * sc, my - ny * 34.0f * sc,
                               mx + nx * 34.0f * sc, my + ny * 34.0f * sc);

                    // draggable endpoint markers
                    SolidBrush endFill(Color(255, 248, 250, 252));
                    Pen endPen(Color(255, 118, 185, 0), 2.5f * sc);
                    g.FillEllipse(&endFill, x0 - 8.0f * sc, y0 - 8.0f * sc, 16.0f * sc, 16.0f * sc);
                    g.DrawEllipse(&endPen, x0 - 8.0f * sc, y0 - 8.0f * sc, 16.0f * sc, 16.0f * sc);
                    SolidBrush endFill1(Color(255, 14, 18, 26));
                    g.FillEllipse(&endFill1, x1 - 7.0f * sc, y1 - 7.0f * sc, 14.0f * sc, 14.0f * sc);
                    g.DrawEllipse(&endPen, x1 - 7.0f * sc, y1 - 7.0f * sc, 14.0f * sc, 14.0f * sc);

                    // "100% -> 0%" direction label near the start
                    FontFamily ff(L"Microsoft YaHei UI");
                    Font fTag(&ff, 11.5f * sc, FontStyleBold, UnitPixel);
                    SolidBrush tb(Color(255, 238, 246, 230));
                    StringFormat sf;
                    sf.SetAlignment(StringAlignmentCenter);
                    sf.SetLineAlignment(StringAlignmentCenter);
                    sf.SetFormatFlags(StringFormatFlagsNoWrap);
                    wchar_t tag[64];
                    swprintf_s(tag, L"渐变：起点 100%% → 终点 0%%");
                    RectF tagR(x0 - 90.0f * sc, y0 - 40.0f * sc, 180.0f * sc, 22.0f * sc);
                    if (tagR.Y < 78.0f * sc) tagR.Y = 78.0f * sc;
                    if (tagR.Y > (float)mh - 30.0f * sc) tagR.Y = (float)mh - 30.0f * sc;
                    g.DrawString(tag, -1, &fTag, tagR, &sf, &tb);
                }
            }
        } else if (tool == OT_POLYGON) {
            int n = (int)g_overlayPts.size();
            if (n > 0) {
                std::vector<PointF> pf((size_t)n);
                for (int i = 0; i < n; ++i) pf[(size_t)i] = PointF((REAL)g_overlayPts[(size_t)i].x, (REAL)g_overlayPts[(size_t)i].y);
                if (n >= 3) {
                    SolidBrush fill(Color(54, 118, 185, 0));
                    g.FillPolygon(&fill, pf.data(), n);
                }
                Pen line(Color(255, 150, 222, 24), 2.6f * sc);
                if (n >= 2) g.DrawLines(&line, pf.data(), n);
                if (n >= 3) {
                    Pen closePen(Color(140, 150, 222, 24), 1.6f * sc);
                    closePen.SetDashStyle(DashStyleDash);
                    g.DrawLine(&closePen, pf[(size_t)n - 1], pf[0]);
                }
                if (g_overlayMouseValid) {
                    PointF mp((REAL)g_overlayMouse.x, (REAL)g_overlayMouse.y);
                    Pen hov(Color(180, 244, 247, 252), 1.5f * sc);
                    hov.SetDashStyle(DashStyleDash);
                    g.DrawLine(&hov, pf[(size_t)n - 1], mp);
                    if (n >= 2) g.DrawLine(&hov, mp, pf[0]);
                }
                for (int i = 0; i < n; ++i) {
                    bool first = (i == 0);
                    float rad = (first && n >= 3) ? 10.0f * sc : 6.0f * sc;
                    SolidBrush vb(first ? Color(255, 150, 222, 24) : Color(255, 248, 250, 252));
                    g.FillEllipse(&vb, pf[(size_t)i].X - rad, pf[(size_t)i].Y - rad, rad * 2.0f, rad * 2.0f);
                    Pen vp(Color(255, 10, 13, 18), 1.5f * sc);
                    g.DrawEllipse(&vp, pf[(size_t)i].X - rad, pf[(size_t)i].Y - rad, rad * 2.0f, rad * 2.0f);
                    if (first && n >= 3) {
                        Pen ring(Color(255, 255, 255, 255), 1.5f * sc);
                        g.DrawEllipse(&ring, pf[0].X - rad - 3.0f * sc, pf[0].Y - rad - 3.0f * sc,
                                      (rad + 3.0f * sc) * 2.0f, (rad + 3.0f * sc) * 2.0f);
                    }
                }
            }
        } else if (tool == OT_BRUSH) {
            // live mask preview (green = HDR paint, amber = SDR exclude paint)
            PaintMaskPreview(g, RectF(0.0f, 0.0f, (REAL)mw, (REAL)mh), g_overlayBrush, 1.0f);
            if (g_overlayMouseValid) {
                float rad = g_overlayBrushRadius * (float)mh / 288.0f;
                float mx = (float)g_overlayMouse.x, my = (float)g_overlayMouse.y;
                bool erasing = (g_overlayPainting && g_overlayPaintButton == 2) || (!g_overlayPainting && g_overlayBrushMode == 2);
                Color ringC = erasing ? Color(255, 244, 247, 252)
                                      : (g_overlayBrushMode == 1 ? Color(255, 245, 158, 11) : Color(255, 118, 185, 0));
                Pen outer(Color(220, 0, 0, 0), 4.0f * sc);
                g.DrawEllipse(&outer, mx - rad - 2.0f * sc, my - rad - 2.0f * sc,
                              (rad + 2.0f * sc) * 2.0f, (rad + 2.0f * sc) * 2.0f);
                Pen inner(ringC, 2.0f * sc);
                g.DrawEllipse(&inner, mx - rad, my - rad, rad * 2.0f, rad * 2.0f);
                if (g_overlayBrushFeather > 0.01f) {
                    float ir = rad * (1.0f - g_overlayBrushFeather);
                    Pen ip(Color(135, 255, 255, 255), 1.0f * sc);
                    ip.SetDashStyle(DashStyleDash);
                    g.DrawEllipse(&ip, mx - ir, my - ir, ir * 2.0f, ir * 2.0f);
                }
            }
            // Floating top toolbar for brush painting: mode switches + undo + clear + done + cancel
            {
                FontFamily ff(L"Microsoft YaHei UI");
                Font fBar(&ff, 12.5f * sc, FontStyleBold, UnitPixel);
                const wchar_t* labels[7] = { L"点亮 HDR", L"排除 SDR", L"橡皮擦", L"撤销", L"清空", L"完成 ✓", L"取消" };
                const float widths[7] = { 84.0f, 84.0f, 68.0f, 56.0f, 56.0f, 82.0f, 56.0f };
                const float gap = 6.0f * sc;
                const float padX = 12.0f * sc;
                const float padY = 8.0f * sc;
                const float btnH = 32.0f * sc;
                float totalW = padX * 2.0f + gap * 6.0f;
                for (int i = 0; i < 7; i++) totalW += widths[i] * sc;
                float barH = btnH + padY * 2.0f;
                float barX = ((float)mw - totalW) * 0.5f;
                if (barX < 8.0f * sc) barX = 8.0f * sc;
                float barY = 22.0f * sc;

                RectF barR(barX, barY, totalW, barH);
                FillRoundRect(g, barR, barH * 0.5f, Color(236, 14, 18, 26));
                StrokeRoundRect(g, barR, barH * 0.5f, Color(210, 74, 86, 110), 1.2f * sc);
                g_overlayToolbarBox = RECT{ (LONG)std::floor(barX), (LONG)std::floor(barY),
                                            (LONG)std::ceil(barX + totalW), (LONG)std::ceil(barY + barH) };

                StringFormat sf;
                sf.SetAlignment(StringAlignmentCenter);
                sf.SetLineAlignment(StringAlignmentCenter);
                sf.SetFormatFlags(StringFormatFlagsNoWrap);

                float cx = barX + padX;
                for (int i = 0; i < 7; i++) {
                    float bw = widths[i] * sc;
                    RectF br(cx, barY + padY, bw, btnH);
                    g_overlayBarBtns[i] = RECT{ (LONG)std::floor(br.X), (LONG)std::floor(br.Y),
                                                (LONG)std::ceil(br.X + br.Width), (LONG)std::ceil(br.Y + br.Height) };
                    bool hov = g_overlayMouseValid && OverlayPtInRect(g_overlayBarBtns[i], g_overlayMouse);
                    bool active = (i < 3 && g_overlayBrushMode == i);
                    bool disabled = (i == 3 && g_overlayBrushUndo.empty());
                    Color bg = Color(255, 34, 40, 54);
                    Color fg = Color(255, 224, 232, 245);
                    if (disabled) {
                        bg = Color(255, 24, 28, 38);
                        fg = Color(255, 96, 106, 126);
                    } else if (i == 5) {
                        bg = hov ? Color(255, 134, 206, 12) : Color(255, 118, 185, 0);
                        fg = Color(255, 14, 18, 10);
                    } else if (active) {
                        bg = (i == 1) ? Color(255, 245, 158, 11)
                           : (i == 2) ? Color(255, 214, 222, 238)
                           : Color(255, 118, 185, 0);
                        fg = Color(255, 14, 18, 10);
                    } else if (hov) {
                        bg = Color(255, 52, 62, 82);
                    }
                    FillRoundRect(g, br, btnH * 0.5f, bg);
                    SolidBrush tbr(fg);
                    g.DrawString(labels[i], -1, &fBar, br, &sf, &tbr);
                    cx += bw + gap;
                }
                g_overlayDoneRect = g_overlayBarBtns[5];

                // Compact hint below the floating bar
                Font fSub(&ff, 11.5f * sc, FontStyleRegular, UnitPixel);
                wchar_t sub[128];
                swprintf_s(sub, L"滚轮调大小（当前 %d px）· 右键快速擦除 · Ctrl+Z 撤销 · Enter 完成 · ESC 取消",
                           (int)std::lround(g_overlayBrushRadius));
                RectF subR(barX, barY + barH + 8.0f * sc, totalW, 22.0f * sc);
                FillRoundRect(g, subR, 11.0f * sc, Color(185, 12, 16, 24));
                SolidBrush sbr(Color(235, 210, 220, 236));
                g.DrawString(sub, -1, &fSub, subR, &sf, &sbr);
            }
        } else if (tool == OT_WAND) {
            // Live mask preview for fullscreen magic wand
            PaintMaskPreview(g, RectF(0.0f, 0.0f, (REAL)mw, (REAL)mh), g_overlayBrush, 1.0f);
            FontFamily ff(L"Microsoft YaHei UI");
            Font fBar(&ff, 12.5f * sc, FontStyleBold, UnitPixel);
            const wchar_t* labels[7] = {
                L"点亮 HDR", L"排除 SDR", g_wandContiguous ? L"仅相邻" : L"全图同色",
                L"撤销", L"清空", L"完成 ✓", L"取消"
            };
            const float widths[7] = { 84.0f, 84.0f, 82.0f, 56.0f, 56.0f, 82.0f, 56.0f };
            const float gap = 6.0f * sc;
            const float padX = 12.0f * sc;
            const float padY = 8.0f * sc;
            const float btnH = 32.0f * sc;
            float totalW = padX * 2.0f + gap * 6.0f;
            for (int i = 0; i < 7; i++) totalW += widths[i] * sc;
            float barH = btnH + padY * 2.0f;
            float barX = ((float)mw - totalW) * 0.5f;
            if (barX < 8.0f * sc) barX = 8.0f * sc;
            float barY = 22.0f * sc;

            RectF barR(barX, barY, totalW, barH);
            FillRoundRect(g, barR, barH * 0.5f, Color(236, 14, 18, 26));
            StrokeRoundRect(g, barR, barH * 0.5f, Color(210, 74, 86, 110), 1.2f * sc);
            g_overlayToolbarBox = RECT{ (LONG)std::floor(barX), (LONG)std::floor(barY),
                                        (LONG)std::ceil(barX + totalW), (LONG)std::ceil(barY + barH) };

            StringFormat sf;
            sf.SetAlignment(StringAlignmentCenter);
            sf.SetLineAlignment(StringAlignmentCenter);
            sf.SetFormatFlags(StringFormatFlagsNoWrap);

            float cx = barX + padX;
            for (int i = 0; i < 7; i++) {
                float bw = widths[i] * sc;
                RectF br(cx, barY + padY, bw, btnH);
                g_overlayBarBtns[i] = RECT{ (LONG)std::floor(br.X), (LONG)std::floor(br.Y),
                                            (LONG)std::ceil(br.X + br.Width), (LONG)std::ceil(br.Y + br.Height) };
                bool hov = g_overlayMouseValid && OverlayPtInRect(g_overlayBarBtns[i], g_overlayMouse);
                bool disabled = (i == 3 && g_overlayBrushUndo.empty());
                Color bg = Color(255, 34, 40, 54);
                Color fg = Color(255, 224, 232, 245);
                if (disabled) {
                    bg = Color(255, 24, 28, 38);
                    fg = Color(255, 96, 106, 126);
                } else if (i == 5) {
                    bg = hov ? Color(255, 134, 206, 12) : Color(255, 118, 185, 0);
                    fg = Color(255, 14, 18, 10);
                } else if (i == 0 && g_wandTarget == 0) {
                    bg = Color(255, 118, 185, 0);
                    fg = Color(255, 14, 18, 10);
                } else if (i == 1 && g_wandTarget == 1) {
                    bg = Color(255, 245, 158, 11);
                    fg = Color(255, 14, 18, 10);
                } else if (i == 2) {
                    bg = hov ? Color(255, 56, 224, 246) : Color(255, 34, 211, 238);
                    fg = Color(255, 14, 18, 10);
                } else if (hov) {
                    bg = Color(255, 52, 62, 82);
                }
                FillRoundRect(g, br, btnH * 0.5f, bg);
                SolidBrush tbr(fg);
                g.DrawString(labels[i], -1, &fBar, br, &sf, &tbr);
                cx += bw + gap;
            }
            g_overlayDoneRect = g_overlayBarBtns[5];

            Font fSub(&ff, 11.5f * sc, FontStyleRegular, UnitPixel);
            wchar_t sub[128];
            swprintf_s(sub, L"单击桌面按颜色选区 · 滚轮调容差（当前 %d）· Ctrl+Z 撤销 · Enter 完成 · ESC 取消", g_wandTolerance);
            RectF subR(barX, barY + barH + 8.0f * sc, totalW, 22.0f * sc);
            FillRoundRect(g, subR, 11.0f * sc, Color(185, 12, 16, 24));
            SolidBrush sbr(Color(235, 210, 220, 236));
            g.DrawString(sub, -1, &fSub, subR, &sf, &sbr);
        } else if (tool == OT_EYEDROPPER) {
            if (g_overlayMouseValid && g_overlayDesktopBmp && mw > 0 && mh > 0) {
                double nx = ClampD((double)g_overlayMouse.x / (double)mw, 0.0, 1.0);
                double ny = ClampD((double)g_overlayMouse.y / (double)mh, 0.0, 1.0);
                uint8_t r8 = 0, g8 = 0, b8 = 0;
                if (SampleBitmapAvgRgb(g_overlayDesktopBmp, nx, ny, r8, g8, b8)) {
                    double hue = RgbToHueDeg(r8, g8, b8);
                    float mx = (float)g_overlayMouse.x, my = (float)g_overlayMouse.y;
                    float ringR = 16.0f * sc;
                    Pen outer(Color(225, 0, 0, 0), 4.5f * sc);
                    g.DrawEllipse(&outer, mx - ringR, my - ringR, ringR * 2.0f, ringR * 2.0f);
                    Pen inner(Color(255, r8, g8, b8), 3.0f * sc);
                    g.DrawEllipse(&inner, mx - ringR, my - ringR, ringR * 2.0f, ringR * 2.0f);

                    float bw = 136.0f * sc, bh = 32.0f * sc;
                    float bx = mx + 22.0f * sc, by = my - 36.0f * sc;
                    if (bx + bw > (float)mw - 8.0f * sc) bx = mx - bw - 22.0f * sc;
                    if (by < 82.0f * sc) by = my + 22.0f * sc;
                    RectF pill(bx, by, bw, bh);
                    FillRoundRect(g, pill, 9.0f * sc, Color(236, 14, 18, 26));
                    StrokeRoundRect(g, pill, 9.0f * sc, Color(220, 118, 185, 0), 1.2f * sc);
                    SolidBrush swBr(Color(255, r8, g8, b8));
                    g.FillEllipse(&swBr, bx + 9.0f * sc, by + 8.0f * sc, 16.0f * sc, 16.0f * sc);
                    FontFamily ff(L"Microsoft YaHei UI");
                    Font fSw(&ff, 12.5f * sc, FontStyleBold, UnitPixel);
                    wchar_t hbuf[48];
                    swprintf_s(hbuf, L"色相 %d°", (int)std::lround(hue));
                    SolidBrush tbr(Color(255, 240, 246, 252));
                    StringFormat sf;
                    sf.SetAlignment(StringAlignmentNear);
                    sf.SetLineAlignment(StringAlignmentCenter);
                    g.DrawString(hbuf, -1, &fSw, RectF(bx + 31.0f * sc, by, bw - 35.0f * sc, bh), &sf, &tbr);
                }
            }
        }

        // Top-centre hint capsule / polygon action bar.
        if (tool == OT_RECT || tool == OT_ELLIPSE) {
            DrawOverlayHintCapsule(g, L"左键拖拽框选区域 · 松手应用 · 右键 / ESC 取消", sc, mw);
        } else if (tool == OT_GRADIENT) {
            DrawOverlayHintCapsule(g, L"左键从起点拖到终点（起点 100% → 终点 0%）· 松手应用 · 右键 / ESC 取消", sc, mw);
        } else if (tool == OT_EYEDROPPER) {
            DrawOverlayHintCapsule(g, L"左键点击桌面任意位置吸取目标色相 · 右键 / ESC 取消", sc, mw);
        } else if (tool == OT_POLYGON) {
            FontFamily ff(L"Microsoft YaHei UI");
            Font fBar(&ff, 12.5f * sc, FontStyleBold, UnitPixel);
            const wchar_t* labels[3] = { L"撤销上一点", L"闭合完成 ✓", L"取消" };
            const float widths[3] = { 96.0f, 98.0f, 62.0f };
            const float gap = 8.0f * sc;
            const float padX = 14.0f * sc;
            const float padY = 8.0f * sc;
            const float btnH = 32.0f * sc;
            float totalW = padX * 2.0f + gap * 2.0f + (widths[0] + widths[1] + widths[2]) * sc;
            float barH = btnH + padY * 2.0f;
            float barX = ((float)mw - totalW) * 0.5f;
            float barY = 22.0f * sc;
            RectF barR(barX, barY, totalW, barH);
            FillRoundRect(g, barR, barH * 0.5f, Color(236, 14, 18, 26));
            StrokeRoundRect(g, barR, barH * 0.5f, Color(210, 74, 86, 110), 1.2f * sc);
            g_overlayToolbarBox = RECT{ (LONG)std::floor(barX), (LONG)std::floor(barY),
                                        (LONG)std::ceil(barX + totalW), (LONG)std::ceil(barY + barH) };
            StringFormat sf;
            sf.SetAlignment(StringAlignmentCenter);
            sf.SetLineAlignment(StringAlignmentCenter);
            sf.SetFormatFlags(StringFormatFlagsNoWrap);
            float cx = barX + padX;
            for (int i = 0; i < 3; i++) {
                float bw = widths[i] * sc;
                RectF br(cx, barY + padY, bw, btnH);
                g_overlayPolyBtns[i] = RECT{ (LONG)std::floor(br.X), (LONG)std::floor(br.Y),
                                             (LONG)std::ceil(br.X + br.Width), (LONG)std::ceil(br.Y + br.Height) };
                bool hov = g_overlayMouseValid && OverlayPtInRect(g_overlayPolyBtns[i], g_overlayMouse);
                bool disabled = (i == 0 && g_overlayPts.empty()) || (i == 1 && g_overlayPts.size() < 3);
                Color bg = disabled ? Color(255, 24, 28, 38)
                         : (i == 1 ? (hov ? Color(255, 134, 206, 12) : Color(255, 118, 185, 0))
                                   : (hov ? Color(255, 52, 62, 82) : Color(255, 34, 40, 54)));
                Color fg = disabled ? Color(255, 96, 106, 126)
                         : (i == 1 ? Color(255, 14, 18, 10) : Color(255, 224, 232, 245));
                FillRoundRect(g, br, btnH * 0.5f, bg);
                SolidBrush tbr(fg);
                g.DrawString(labels[i], -1, &fBar, br, &sf, &tbr);
                cx += bw + gap;
            }
            Font fSub(&ff, 11.5f * sc, FontStyleRegular, UnitPixel);
            wchar_t sub[128];
            swprintf_s(sub, L"左键逐点打点（已选 %d/12 点）· 双击 / 点起点 / Enter 闭合 · 右键撤销", (int)g_overlayPts.size());
            RectF subR(((float)mw - 460.0f * sc) * 0.5f, barY + barH + 8.0f * sc, 460.0f * sc, 22.0f * sc);
            FillRoundRect(g, subR, 11.0f * sc, Color(185, 12, 16, 24));
            SolidBrush sbr(Color(235, 210, 220, 236));
            g.DrawString(sub, -1, &fSub, subR, &sf, &sbr);
        }

        if (!g_overlayError.empty() && GetTickCount() < g_overlayErrorUntil) {
            DrawOverlayErrorPill(g, g_overlayError, sc, mw, mh);
        }
    }

    HDC screenDc = GetDC(nullptr);
    if (!screenDc) return;
    POINT ptDst = { g_overlayMon.left, g_overlayMon.top };
    POINT ptSrc = { 0, 0 };
    SIZE size = { mw, mh };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_overlay, screenDc, &ptDst, &size, g_overlayMemDc, &ptSrc, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, screenDc);
}

static void OverlayRequestPaint(bool force) {
    if (!g_overlay) return;
    DWORD now = GetTickCount();
    if (force || now - g_overlayLastPaint >= 15) {
        if (g_overlayPending) {
            g_overlayPending = false;
            KillTimer(g_overlay, 2);
        }
        PaintOverlayNow();
    } else if (!g_overlayPending) {
        g_overlayPending = true;
        SetTimer(g_overlay, 2, 10, nullptr);
    }
}

static LRESULT CALLBACK RegionOverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            CloseOverlay(false, L"");
            return 0;
        }
        if (wp == VK_RETURN) {
            if (g_overlayTool == OT_BRUSH || g_overlayTool == OT_WAND) CommitOverlayBrush();
            else if (g_overlayTool == OT_POLYGON) CloseOverlayPolygon();
            return 0;
        }
        if (wp == VK_SPACE) {
            if (g_overlayTool == OT_BRUSH || g_overlayTool == OT_WAND) CommitOverlayBrush();
            return 0;
        }
        if (wp == 'Z' && (GetKeyState(VK_CONTROL) & 0x8000)) {
            if ((g_overlayTool == OT_BRUSH || g_overlayTool == OT_WAND) && !g_overlayBrushUndo.empty()) {
                g_overlayBrush = std::move(g_overlayBrushUndo.back());
                g_overlayBrushUndo.pop_back();
                OverlayRequestPaint(true);
            } else if (g_overlayTool == OT_POLYGON && !g_overlayPts.empty()) {
                g_overlayPts.pop_back();
                OverlayRequestPaint(true);
            }
            return 0;
        }
        return 0;

    case WM_TIMER:
        if (wp == 2) {
            KillTimer(hwnd, 2);
            g_overlayPending = false;
            PaintOverlayNow();
        }
        return 0;

    case WM_MOUSEMOVE: {
        POINT p = OverlayPtFromLParam(lp);
        g_overlayMouse = p;
        g_overlayMouseValid = true;
        if (g_overlayTool == OT_BRUSH) {
            if (g_overlayPainting) OverlayBrushStampTo(p, true);
            OverlayRequestPaint(false);
        } else if (g_overlayTool == OT_WAND || g_overlayTool == OT_EYEDROPPER || g_overlayTool == OT_POLYGON) {
            OverlayRequestPaint(false);
        } else if (g_overlayDrag) {
            if (p.x != g_overlayCur.x || p.y != g_overlayCur.y) {
                g_overlayCur = p;
                OverlayRequestPaint(false);
            }
        }
        return 0;
    }

    case WM_LBUTTONDOWN: {
        POINT p = OverlayPtFromLParam(lp);
        g_overlayMouse = p;
        g_overlayMouseValid = true;
        if (g_overlayTool == OT_EYEDROPPER) {
            if (g_overlayDesktopBmp && g_overlayW > 0 && g_overlayH > 0) {
                double nx = ClampD((double)p.x / (double)g_overlayW, 0.0, 1.0);
                double ny = ClampD((double)p.y / (double)g_overlayH, 0.0, 1.0);
                uint8_t r8 = 0, g8 = 0, b8 = 0;
                if (SampleBitmapAvgRgb(g_overlayDesktopBmp, nx, ny, r8, g8, b8)) {
                    EnsureRegions();
                    HdrRegion& ar = g_cfg.regions[g_activeRegion];
                    ar.hueCenter = (double)(int)std::lround(RgbToHueDeg(r8, g8, b8));
                    ar.hueEnabled = true;
                    g_cfg.regionEnabled = true;
                    g_eyedropperActive = false;
                    SaveCurrentSettings();
                    wchar_t toastMsg[96];
                    swprintf_s(toastMsg, L"✓ 已从桌面吸取色相 %d° 并开启色相锁定", (int)std::lround(ar.hueCenter));
                    CloseOverlay(true, toastMsg);
                    return 0;
                }
            }
            CloseOverlay(false, L"");
            return 0;
        }
        if (g_overlayTool == OT_WAND) {
            if (OverlayPtInRect(g_overlayToolbarBox, p)) {
                if (OverlayPtInRect(g_overlayBarBtns[0], p)) { g_wandTarget = 0; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[1], p)) { g_wandTarget = 1; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[2], p)) { g_wandContiguous = !g_wandContiguous; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[3], p) && !g_overlayBrushUndo.empty()) {
                    g_overlayBrush = std::move(g_overlayBrushUndo.back());
                    g_overlayBrushUndo.pop_back();
                    OverlayRequestPaint(true);
                    return 0;
                }
                if (OverlayPtInRect(g_overlayBarBtns[4], p)) {
                    if (g_overlayBrushUndo.size() >= 16) g_overlayBrushUndo.erase(g_overlayBrushUndo.begin());
                    g_overlayBrushUndo.push_back(g_overlayBrush);
                    g_overlayBrush.assign(kMaskPixels, 0);
                    OverlayRequestPaint(true);
                    return 0;
                }
                if (OverlayPtInRect(g_overlayBarBtns[5], p)) { CommitOverlayBrush(); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[6], p)) { CloseOverlay(false, L""); return 0; }
                return 0;
            }
            if (g_overlayDesktopBmp && g_overlayW > 0 && g_overlayH > 0) {
                if (g_overlayBrushUndo.size() >= 16) g_overlayBrushUndo.erase(g_overlayBrushUndo.begin());
                g_overlayBrushUndo.push_back(g_overlayBrush);
                double nx = ClampD((double)p.x / (double)g_overlayW, 0.0, 1.0);
                double ny = ClampD((double)p.y / (double)g_overlayH, 0.0, 1.0);
                int filled = ApplyMagicWandOnBitmap(g_overlayDesktopBmp, g_overlayBrush, nx, ny,
                                                    g_wandTarget, g_wandTolerance, g_wandContiguous, g_wandFeather);
                if (filled <= 0) {
                    g_overlayBrushUndo.pop_back();
                    g_overlayError = L"未匹配到符合容差的像素，可滚轮调大容差";
                    g_overlayErrorUntil = GetTickCount() + 2500;
                }
                OverlayRequestPaint(true);
            }
            return 0;
        }
        if (g_overlayTool == OT_BRUSH) {
            // Check floating top toolbar clicks first so toolbar never paints onto the mask
            if (OverlayPtInRect(g_overlayToolbarBox, p)) {
                if (OverlayPtInRect(g_overlayBarBtns[0], p)) { g_overlayBrushMode = 0; g_brushMode = 0; g_regionTool = TOOL_BRUSH_HDR; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[1], p)) { g_overlayBrushMode = 1; g_brushMode = 1; g_regionTool = TOOL_BRUSH_SDR; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[2], p)) { g_overlayBrushMode = 2; g_brushMode = 2; g_regionTool = TOOL_BRUSH_ERASE; OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[3], p) && !g_overlayBrushUndo.empty()) {
                    g_overlayBrush = std::move(g_overlayBrushUndo.back());
                    g_overlayBrushUndo.pop_back();
                    OverlayRequestPaint(true);
                    return 0;
                }
                if (OverlayPtInRect(g_overlayBarBtns[4], p)) {
                    if (g_overlayBrushUndo.size() >= 16) g_overlayBrushUndo.erase(g_overlayBrushUndo.begin());
                    g_overlayBrushUndo.push_back(g_overlayBrush);
                    g_overlayBrush.assign(kMaskPixels, 0);
                    OverlayRequestPaint(true);
                    return 0;
                }
                if (OverlayPtInRect(g_overlayBarBtns[5], p)) { CommitOverlayBrush(); return 0; }
                if (OverlayPtInRect(g_overlayBarBtns[6], p)) { CloseOverlay(false, L""); return 0; }
                return 0;
            }
            if (g_overlayPainting) return 0;
            if (g_overlayBrushUndo.size() >= 16) g_overlayBrushUndo.erase(g_overlayBrushUndo.begin());
            g_overlayBrushUndo.push_back(g_overlayBrush);
            g_overlayPainting = true;
            g_overlayPaintButton = 1;
            OverlayBrushStampTo(p, false);
            SetCapture(hwnd);
            OverlayRequestPaint(true);
            return 0;
        }
        if (g_overlayTool == OT_POLYGON) {
            if (OverlayPtInRect(g_overlayToolbarBox, p)) {
                if (OverlayPtInRect(g_overlayPolyBtns[0], p) && !g_overlayPts.empty()) { g_overlayPts.pop_back(); OverlayRequestPaint(true); return 0; }
                if (OverlayPtInRect(g_overlayPolyBtns[1], p)) { CloseOverlayPolygon(); return 0; }
                if (OverlayPtInRect(g_overlayPolyBtns[2], p)) { CloseOverlay(false, L""); return 0; }
                return 0;
            }
            if (OverlayPolygonNearFirst(p)) {
                CloseOverlayPolygon();
                return 0;
            }
            OverlayPolygonAdd(p);
            OverlayRequestPaint(true);
            return 0;
        }
        if (!g_overlayDrag) {
            g_overlayDrag = true;
            g_overlayDragButton = 1;
            g_overlayStart = p;
            g_overlayCur = p;
            SetCapture(hwnd);
            OverlayRequestPaint(true);
        }
        return 0;
    }

    case WM_LBUTTONDBLCLK:
        if (g_overlayTool == OT_POLYGON) CloseOverlayPolygon();
        return 0;

    case WM_LBUTTONUP: {
        POINT p = OverlayPtFromLParam(lp);
        g_overlayMouse = p;
        g_overlayMouseValid = true;
        if (g_overlayTool == OT_BRUSH) {
            if (g_overlayPainting && g_overlayPaintButton == 1) {
                OverlayBrushStampTo(p, true);
                OverlayReleaseCapture();
                g_overlayPainting = false;
                g_overlayPaintButton = 0;
                OverlayRequestPaint(false);
            }
            return 0;
        }
        if (g_overlayDrag && g_overlayDragButton == 1) {
            g_overlayCur = p;
            bool ok = (g_overlayTool == OT_GRADIENT) ? ApplyOverlayGradient() : ApplyOverlayRectEllipse();
            if (ok) return 0; // overlay closed + panel restored
            OverlayReleaseCapture();
            g_overlayDrag = false;
            g_overlayDragButton = 0;
            g_overlayStart = p;
            g_overlayCur = p;
            OverlayRequestPaint(true);
        }
        return 0;
    }

    case WM_RBUTTONDOWN: {
        POINT p = OverlayPtFromLParam(lp);
        g_overlayMouse = p;
        g_overlayMouseValid = true;
        if (g_overlayTool == OT_BRUSH) {
            if (OverlayPtInRect(g_overlayToolbarBox, p)) return 0;
            if (g_overlayPainting) return 0;
            if (g_overlayBrushUndo.size() >= 16) g_overlayBrushUndo.erase(g_overlayBrushUndo.begin());
            g_overlayBrushUndo.push_back(g_overlayBrush);
            g_overlayPainting = true;
            g_overlayPaintButton = 2; // right button = temporary eraser
            OverlayBrushStampTo(p, false);
            SetCapture(hwnd);
            OverlayRequestPaint(true);
            return 0;
        }
        if (g_overlayTool == OT_POLYGON) {
            if (!g_overlayPts.empty()) {
                g_overlayPts.pop_back();
                OverlayRequestPaint(true);
            }
            return 0;
        }
        CloseOverlay(false, L"");
        return 0;
    }

    case WM_RBUTTONUP: {
        POINT p = OverlayPtFromLParam(lp);
        if (g_overlayTool == OT_BRUSH && g_overlayPainting && g_overlayPaintButton == 2) {
            OverlayBrushStampTo(p, true);
            OverlayReleaseCapture();
            g_overlayPainting = false;
            g_overlayPaintButton = 0;
            OverlayRequestPaint(false);
        }
        return 0;
    }

    case WM_MOUSEWHEEL:
        if (g_overlayTool == OT_BRUSH) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta != 0) {
                float step = (std::max)(1.0f, g_overlayBrushRadius * 0.12f);
                if (delta > 0) g_overlayBrushRadius = (std::min)(120.0f, g_overlayBrushRadius + step);
                else g_overlayBrushRadius = (std::max)(4.0f, g_overlayBrushRadius - step);
                g_brushRadius = ClampI((int)std::lround(g_overlayBrushRadius), 4, 120);
                OverlayRequestPaint(true);
            }
            return 0;
        }
        if (g_overlayTool == OT_WAND) {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta != 0) {
                g_wandTolerance = ClampI(g_wandTolerance + (delta > 0 ? 3 : -3), 5, 60);
                OverlayRequestPaint(true);
            }
            return 0;
        }
        return 0;

    case WM_CAPTURECHANGED:
        if ((HWND)lp != hwnd && !g_overlaySuppressCaptureChange) {
            g_overlayPainting = false;
            g_overlayPaintButton = 0;
            g_overlayDrag = false;
            g_overlayDragButton = 0;
            OverlayRequestPaint(true);
        }
        return 0;

    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            SetCursor(LoadCursorW(nullptr, IDC_CROSS));
            return TRUE;
        }
        break;

    case WM_ERASEBKGND:
        return 1;

    case WM_CLOSE:
        CloseOverlay(false, L"");
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool StartRegionOverlay(HWND panel, int tool) {
    if (g_overlay) return true;
    tool = ClampI(tool, (int)OT_RECT, (int)OT_EYEDROPPER);
    NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
    if (tool == OT_BRUSH || tool == OT_WAND) {
        EnsureBrushLoaded();
        if (g_brushMask.size() != kMaskPixels) g_brushMask.assign(kMaskPixels, 0);
    }

    // Primary monitor. rcMonitor is in physical pixels: the UI thread is Per-Monitor DPI v2 aware,
    // so layered-window pixels, mouse client coordinates and this rect share one coordinate space.
    HMONITOR hmon = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!hmon || !GetMonitorInfoW(hmon, &mi)) return false;
    g_overlayMon = mi.rcMonitor;
    const int mw = g_overlayMon.right - g_overlayMon.left;
    const int mh = g_overlayMon.bottom - g_overlayMon.top;
    if (mw <= 0 || mh <= 0) return false;

    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!g_overlayClassRegistered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_DBLCLKS; // needed for polygon double-click to close
        wc.lpfnWndProc = RegionOverlayProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.lpszClassName = kOverlayClass;
        if (!RegisterClassExW(&wc)) return false;
        g_overlayClassRegistered = true;
    }

    // Create the 32-bit top-down ARGB DIB surface first; bail out cleanly before hiding the panel.
    HDC screenDc = GetDC(nullptr);
    if (!screenDc) { UnregisterOverlayClass(); return false; }
    HDC memDc = CreateCompatibleDC(screenDc);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = mw;
    bi.bmiHeader.biHeight = -mh; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screenDc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screenDc);
    if (!memDc || !bmp || !bits) {
        if (memDc) DeleteDC(memDc);
        if (bmp) DeleteObject(bmp);
        UnregisterOverlayClass();
        return false;
    }
    HGDIOBJ oldBmp = SelectObject(memDc, bmp);

    HWND ov = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kOverlayClass, L"RTX HDR 屏幕绘制",
                              WS_POPUP, g_overlayMon.left, g_overlayMon.top, mw, mh,
                              nullptr, nullptr, inst, nullptr);
    if (!ov) {
        SelectObject(memDc, oldBmp);
        DeleteObject(bmp);
        DeleteDC(memDc);
        UnregisterOverlayClass();
        return false;
    }

    g_overlay = ov;
    g_overlayPanel = panel;
    g_overlayW = mw;
    g_overlayH = mh;
    g_overlayMemDc = memDc;
    g_overlayBmp = bmp;
    g_overlayOldBmp = oldBmp;
    g_overlayBits = bits;
    g_overlayTool = tool;
    g_overlayDrag = false;
    g_overlayDragButton = 0;
    g_overlayPainting = false;
    g_overlayPaintButton = 0;
    g_overlayStart = POINT{ 0, 0 };
    g_overlayCur = POINT{ 0, 0 };
    g_overlayMouse = POINT{ 0, 0 };
    g_overlayMouseValid = false;
    g_overlayLastPaint = 0;
    g_overlayPending = false;
    g_overlaySuppressCaptureChange = false;
    g_overlayPts.clear();
    g_overlayBrush.clear();
    g_overlayBrushUndo.clear();
    g_overlayDoneRect = RECT{ 0, 0, 0, 0 };
    g_overlayToolbarBox = RECT{ 0, 0, 0, 0 };
    memset(g_overlayBarBtns, 0, sizeof(g_overlayBarBtns));
    memset(g_overlayPolyBtns, 0, sizeof(g_overlayPolyBtns));
    g_overlayError.clear();
    g_overlayErrorUntil = 0;
    if (tool == OT_BRUSH || tool == OT_WAND) {
        g_overlayBrush = g_brushMask;
        g_overlayBrushMode = g_brushMode;
        g_overlayBrushRadius = (float)g_brushRadius;
        g_overlayBrushFeather = (float)g_brushFeather / 100.0f;
        g_overlayBrushLastX = 0.0f;
        g_overlayBrushLastY = 0.0f;
    }

    // Overlay fonts/buttons follow the primary monitor's DPI.
    g_overlayDpi = g_dpi;
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        typedef UINT(WINAPI* PFN_GetDpiForWindow)(HWND);
        auto fn = (PFN_GetDpiForWindow)GetProcAddress(u32, "GetDpiForWindow");
        if (fn) {
            UINT d = fn(ov);
            if (d >= 96) g_overlayDpi = d;
        }
    }

    if (panel) ShowWindow(panel, SW_HIDE); // temporarily hide panel while drawing
    if (tool == OT_WAND || tool == OT_EYEDROPPER) {
        Sleep(80); // let DWM finish hiding the panel before sampling the desktop
        if (g_overlayDesktopBmp) { delete g_overlayDesktopBmp; g_overlayDesktopBmp = nullptr; }
        g_overlayDesktopBmp = CapturePrimaryDesktopToBitmap(640, 360);
        if (!g_overlayDesktopBmp) {
            CloseOverlay(false, L"", true);
            return false;
        }
    }
    ShowWindow(ov, SW_SHOW);
    SetForegroundWindow(ov);
    SetFocus(ov);
    PaintOverlayNow();
    return true;
}

bool IsOverlayActive() { return g_overlay != nullptr; }
