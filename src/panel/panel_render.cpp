// RTX HDR panel — GDI+ drawing primitives, canvas/curve rendering and panel painting.
#include "panel_internal.h"

// ---------------- Cached GDI back-buffer & GDI+ font suite (Phase 2B) ----------------
// All GDI+ objects are held via raw pointers and released explicitly by
// ReleasePanelRenderCache() before GdiplusShutdown(), never in static dtors.
struct PanelRenderCache {
    HDC memDc = nullptr;
    HBITMAP memBmp = nullptr;
    HGDIOBJ oldBmp = nullptr;
    int capW = 0;
    int capH = 0;

    UINT fontDpi = 0;
    FontFamily* ff = nullptr;
    Font* fHeader = nullptr;
    Font* fSection = nullptr;
    Font* fLabel = nullptr;
    Font* fLabelBold = nullptr;
    Font* fSub = nullptr;
    Font* fBadge = nullptr;
    Font* fValue = nullptr;
    Font* fCanvasSwatch = nullptr;
    Font* fCanvasHint = nullptr;
};

static PanelRenderCache g_renderCache;

static void ReleaseRenderFonts() {
    auto delFont = [](Font*& f) { if (f) { delete f; f = nullptr; } };
    delFont(g_renderCache.fHeader);
    delFont(g_renderCache.fSection);
    delFont(g_renderCache.fLabel);
    delFont(g_renderCache.fLabelBold);
    delFont(g_renderCache.fSub);
    delFont(g_renderCache.fBadge);
    delFont(g_renderCache.fValue);
    delFont(g_renderCache.fCanvasSwatch);
    delFont(g_renderCache.fCanvasHint);
    if (g_renderCache.ff) { delete g_renderCache.ff; g_renderCache.ff = nullptr; }
    g_renderCache.fontDpi = 0;
}

static void ReleaseRenderSurface() {
    if (g_renderCache.memDc && g_renderCache.oldBmp) {
        SelectObject(g_renderCache.memDc, g_renderCache.oldBmp);
    }
    g_renderCache.oldBmp = nullptr;
    if (g_renderCache.memBmp) { DeleteObject(g_renderCache.memBmp); g_renderCache.memBmp = nullptr; }
    if (g_renderCache.memDc) { DeleteDC(g_renderCache.memDc); g_renderCache.memDc = nullptr; }
    g_renderCache.capW = 0;
    g_renderCache.capH = 0;
}

void ReleasePanelRenderCache() {
    ReleaseRenderFonts();
    ReleaseRenderSurface();
}

static bool EnsureRenderFonts() {
    if (g_renderCache.ff && g_renderCache.fontDpi == g_dpi && g_renderCache.fHeader) return true;
    ReleaseRenderFonts();
    g_renderCache.ff = new FontFamily(L"Microsoft YaHei UI");
    g_renderCache.fHeader       = new Font(g_renderCache.ff, S(17.5f), FontStyleBold, UnitPixel);
    g_renderCache.fSection      = new Font(g_renderCache.ff, S(13.0f), FontStyleBold, UnitPixel);
    g_renderCache.fLabel        = new Font(g_renderCache.ff, S(12.5f), FontStyleRegular, UnitPixel);
    g_renderCache.fLabelBold    = new Font(g_renderCache.ff, S(12.5f), FontStyleBold, UnitPixel);
    g_renderCache.fSub          = new Font(g_renderCache.ff, S(11.0f), FontStyleRegular, UnitPixel);
    g_renderCache.fBadge        = new Font(g_renderCache.ff, S(10.5f), FontStyleBold, UnitPixel);
    g_renderCache.fValue        = new Font(g_renderCache.ff, S(11.5f), FontStyleBold, UnitPixel);
    g_renderCache.fCanvasSwatch = new Font(g_renderCache.ff, S(10.5f), FontStyleBold, UnitPixel);
    g_renderCache.fCanvasHint   = new Font(g_renderCache.ff, S(10.0f), FontStyleRegular, UnitPixel);
    g_renderCache.fontDpi = g_dpi;
    return true;
}

// High-water offscreen back-buffer: grows when needed (e.g. 500 -> 860), never
// reallocates during 500 <-> 860 animation, and only shrinks if the requested
// size drops below half of the cached capacity (e.g. moving to a much lower DPI).
static HDC EnsureRenderSurface(HDC refDc, int cw, int ch) {
    if (cw <= 0 || ch <= 0) return nullptr;
    const bool needRebuild = !g_renderCache.memDc || !g_renderCache.memBmp
                          || cw > g_renderCache.capW || ch > g_renderCache.capH
                          || (cw * 2 < g_renderCache.capW) || (ch * 2 < g_renderCache.capH);
    if (!needRebuild) return g_renderCache.memDc;

    ReleaseRenderSurface();
    HDC dc = CreateCompatibleDC(refDc);
    if (!dc) return nullptr;
    HBITMAP bmp = CreateCompatibleBitmap(refDc, cw, ch);
    if (!bmp) {
        DeleteDC(dc);
        return nullptr;
    }
    HGDIOBJ old = SelectObject(dc, bmp);
    g_renderCache.memDc = dc;
    g_renderCache.memBmp = bmp;
    g_renderCache.oldBmp = old;
    g_renderCache.capW = cw;
    g_renderCache.capH = ch;
    return dc;
}

// ---------------- GDI+ Drawing primitives ----------------
void AddRoundedRect(GraphicsPath& path, const RectF& r, float radius) {
    float d = radius * 2.0f;
    if (d > r.Width) d = r.Width;
    if (d > r.Height) d = r.Height;
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

void FillRoundRect(Graphics& g, const RectF& r, float radius, const Color& fill) {
    GraphicsPath path;
    AddRoundedRect(path, r, radius);
    SolidBrush br(fill);
    g.FillPath(&br, &path);
}

void StrokeRoundRect(Graphics& g, const RectF& r, float radius, const Color& stroke, float width) {
    GraphicsPath path;
    AddRoundedRect(path, r, radius);
    Pen pen(stroke, width);
    g.DrawPath(&pen, &path);
}

void DrawTextLeft(Graphics& g, const std::wstring& txt, const Font& font, const Color& col,
                         float lx, float ly, float lw, float lh, bool ellipsis) {
    SolidBrush br(col);
    StringFormat sf;
    sf.SetAlignment(StringAlignmentNear);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    if (ellipsis) sf.SetTrimming(StringTrimmingEllipsisCharacter);
    RectF r(S(lx), S(ly), S(lw), S(lh));
    g.DrawString(txt.c_str(), -1, &font, r, &sf, &br);
}

void DrawTextCenter(Graphics& g, const std::wstring& txt, const Font& font, const Color& col, const RectL& r) {
    SolidBrush br(col);
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    RectF rf = r.Scaled();
    g.DrawString(txt.c_str(), -1, &font, rf, &sf, &br);
}

void DrawToggleSwitch(Graphics& g, const RectL& r, bool on, bool hovered, bool disabled) {
    RectF rf = r.Scaled();
    float rad = rf.Height * 0.5f;
    Color track = disabled ? Color(255, 36, 42, 54)
                : on ? (hovered ? Color(255, 134, 206, 12) : Color(255, 118, 185, 0))
                     : (hovered ? Color(255, 62, 72, 94) : Color(255, 48, 56, 74));
    FillRoundRect(g, rf, rad, track);
    if (!on) StrokeRoundRect(g, rf, rad, Color(255, 72, 82, 106), S(1.0f));

    float knobD = rf.Height - S(6.0f);
    float knobX = on ? (rf.X + rf.Width - knobD - S(3.0f)) : (rf.X + S(3.0f));
    float knobY = rf.Y + S(3.0f);
    SolidBrush knobBr(disabled ? Color(255, 110, 120, 138) : Color(255, 248, 250, 252));
    g.FillEllipse(&knobBr, knobX, knobY, knobD, knobD);
}

void DrawToggleChip(Graphics& g, const RectL& r, const std::wstring& label, const Font& font, bool active, bool hovered) {
    RectF rf = r.Scaled();
    float rad = S(6.0f);
    Color bg = active ? (hovered ? Color(64, 118, 185, 0) : Color(46, 118, 185, 0))
                      : (hovered ? Color(255, 46, 54, 72) : Color(255, 34, 40, 54));
    Color bd = active ? Color(180, 132, 206, 16) : Color(255, 58, 68, 90);
    Color fg = active ? Color(255, 166, 232, 58) : Color(255, 152, 164, 186);
    FillRoundRect(g, rf, rad, bg);
    StrokeRoundRect(g, rf, rad, bd, S(1.0f));
    DrawTextCenter(g, label, font, fg, r);
}

void DrawSlider(Graphics& g, const RectL& r, float frac, bool disabled, bool hovered, bool dragging, bool centerZero) {
    float pad = S(8.0f);
    float tx = S(r.x) + pad;
    float tw = S(r.w) - pad * 2.0f;
    float cy = S(r.y + r.h * 0.5f);
    float th = S(5.0f);

    RectF trackBg(tx, cy - th * 0.5f, tw, th);
    FillRoundRect(g, trackBg, th * 0.5f, disabled ? Color(255, 34, 40, 52) : Color(255, 44, 52, 68));

    Color accent = disabled ? Color(255, 76, 92, 64)
                 : (dragging || hovered) ? Color(255, 142, 214, 18) : Color(255, 118, 185, 0);

    if (centerZero) {
        // Subtle center tick mark
        float midX = tx + tw * 0.5f;
        Pen tickPen(Color(255, 86, 96, 118), S(1.2f));
        g.DrawLine(&tickPen, midX, cy - S(5.5f), midX, cy + S(5.5f));
        float kx = tx + tw * frac;
        float x0 = (std::min)(midX, kx);
        float w0 = std::fabs(kx - midX);
        if (w0 > 1.0f) {
            RectF trackFg(x0, cy - th * 0.5f, w0, th);
            FillRoundRect(g, trackFg, th * 0.5f, accent);
        }
    } else {
        float fillW = (std::max)(th, tw * frac);
        RectF trackFg(tx, cy - th * 0.5f, fillW, th);
        FillRoundRect(g, trackFg, th * 0.5f, accent);
    }

    float kx = tx + tw * frac;
    float kr = (dragging ? S(7.5f) : (hovered && !disabled ? S(7.0f) : S(6.2f)));
    if ((hovered || dragging) && !disabled) {
        SolidBrush glow(Color(55, 118, 185, 0));
        g.FillEllipse(&glow, kx - kr - S(4.0f), cy - kr - S(4.0f), (kr + S(4.0f)) * 2.0f, (kr + S(4.0f)) * 2.0f);
    }
    SolidBrush thumbBr(disabled ? Color(255, 118, 128, 146) : Color(255, 248, 250, 252));
    g.FillEllipse(&thumbBr, kx - kr, cy - kr, kr * 2.0f, kr * 2.0f);
    Pen thumbBorder(disabled ? Color(255, 62, 70, 86) : Color(255, 118, 185, 0), S(1.6f));
    g.DrawEllipse(&thumbBorder, kx - kr, cy - kr, kr * 2.0f, kr * 2.0f);
}

void DrawButton(Graphics& g, const RectL& r, const std::wstring& txt, const Font& font,
                       bool primary, bool hovered, bool disabled) {
    RectF rf = r.Scaled();
    float rad = S(7.5f);
    if (disabled) {
        FillRoundRect(g, rf, rad, Color(255, 26, 30, 40));
        StrokeRoundRect(g, rf, rad, Color(255, 40, 46, 60), S(1.0f));
        DrawTextCenter(g, txt, font, Color(255, 96, 106, 126), r);
    } else if (primary) {
        Color bg = hovered ? Color(255, 134, 206, 12) : Color(255, 118, 185, 0);
        FillRoundRect(g, rf, rad, bg);
        DrawTextCenter(g, txt, font, Color(255, 14, 18, 10), r);
    } else {
        Color bg = hovered ? Color(255, 48, 56, 74) : Color(255, 34, 40, 54);
        Color bd = hovered ? Color(255, 74, 86, 114) : Color(255, 52, 62, 82);
        FillRoundRect(g, rf, rad, bg);
        StrokeRoundRect(g, rf, rad, bd, S(1.0f));
        DrawTextCenter(g, txt, font, Color(255, 224, 232, 245), r);
    }
}

std::wstring BasenameW(const std::string& utf8Path) {
    std::wstring w = Utf8ToWide(utf8Path);
    size_t pos = w.find_last_of(L"\\/");
    return (pos != std::wstring::npos) ? w.substr(pos + 1) : w;
}

void DrawTextRight(Graphics& g, const std::wstring& txt, const Font& font, const Color& col,
                          float lx, float ly, float lw, float lh) {
    SolidBrush br(col);
    StringFormat sf;
    sf.SetAlignment(StringAlignmentFar);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    RectF r(S(lx), S(ly), S(lw), S(lh));
    g.DrawString(txt.c_str(), -1, &font, r, &sf, &br);
}


// ---------------- HdrRegion canvas helpers & direct manipulation ----------------
Color ModeColor(int mode) {
    if (mode == 1) return Color(255, 245, 158, 11); // amber  #F59E0B  SDR exclude
    if (mode == 2) return Color(255, 96, 165, 250); // sky    #60A5FA  eye-care dim
    return Color(255, 118, 185, 0);                 // nvidia #76B900  HDR enhance
}

const wchar_t* ModeNameLong(int mode) {
    return mode == 1 ? L"SDR 排除" : (mode == 2 ? L"护眼压暗" : L"HDR 增强");
}
const wchar_t* ShapeName(int shape) {
    switch (shape) {
    case 1: return L"椭圆";
    case 2: return L"渐变";
    case 3: return L"多边形";
    default: return L"矩形";
    }
}

// ---------------- Canvas drawing helpers (GDI+) ----------------
static void BuildShapePathDev(const HdrRegion& r, GraphicsPath& path) {
    const RectL& cv = g_R.regionCanvas;
    double cnx, cny;
    RegionCenterNorm(r, cnx, cny);
    float cx = S(cv.x + (float)(cnx * cv.w));
    float cy = S(cv.y + (float)(cny * cv.h));
    float wpx = S((float)(r.w * cv.w));
    float hpx = S((float)(r.h * cv.h));
    if (r.shape == 1) {
        path.AddEllipse(-wpx * 0.5f, -hpx * 0.5f, wpx, hpx);
    } else {
        float rad = (float)(r.radius / 100.0) * (std::min)(wpx, hpx) * 0.5f;
        float maxR = (std::min)(wpx, hpx) * 0.5f;
        if (rad > maxR) rad = maxR;
        if (rad < 0.01f) {
            path.AddRectangle(RectF(-wpx * 0.5f, -hpx * 0.5f, wpx, hpx));
            path.CloseFigure();
        } else {
            AddRoundedRect(path, RectF(-wpx * 0.5f, -hpx * 0.5f, wpx, hpx), rad);
        }
    }
    Matrix m;
    m.Rotate((REAL)r.angle, MatrixOrderAppend);
    m.Translate(cx, cy, MatrixOrderAppend);
    path.Transform(&m);
}

static void DrawGradientLayer(Graphics& g, const HdrRegion& r, bool selected, int mode) {
    PointF a = CanvasNormToDev(r.x, r.y);
    PointF b = CanvasNormToDev(r.w, r.h);
    float dx = b.X - a.X, dy = b.Y - a.Y;
    float len = std::sqrt(dx * dx + dy * dy);
    Color mc = ModeColor(mode);
    BYTE mr = mc.GetR(), mg = mc.GetG(), mb = mc.GetB();
    if (len > 1.0f) {
        const BYTE aStart = (BYTE)(selected ? 108 : 70);
        LinearGradientBrush band(a, b,
                                 Color(r.inverted ? (BYTE)0 : aStart, mr, mg, mb),
                                 Color(r.inverted ? aStart : (BYTE)0, mr, mg, mb));
        if (band.GetLastStatus() == Ok) {
            Pen bandPen(&band, S(selected ? 40.0f : 32.0f));
            bandPen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawLine(&bandPen, a, b);
        }
        Pen line(Color((BYTE)(selected ? 235 : 150), mr, mg, mb), S(selected ? 2.0f : 1.4f));
        g.DrawLine(&line, a, b);
        float ux = dx / len, uy = dy / len;
        float ah = S(11.0f), aw = S(5.5f);
        PointF tip(b.X + ux * S(2.0f), b.Y + uy * S(2.0f));
        float baseX = b.X - ux * ah, baseY = b.Y - uy * ah;
        PointF tri[3] = {
            tip,
            PointF(baseX - uy * aw, baseY + ux * aw),
            PointF(baseX + uy * aw, baseY - ux * aw)
        };
        SolidBrush ab(Color(255, mr, mg, mb));
        g.FillPolygon(&ab, tri, 3);
    } else {
        SolidBrush dot(Color(255, mr, mg, mb));
        g.FillEllipse(&dot, a.X - S(4), a.Y - S(4), S(8), S(8));
    }
    // Endpoint markers (the active layer gets larger, draggable handles later).
    float rad = S(4.0f);
    SolidBrush d0(selected ? Color(255, 248, 250, 252) : Color(255, 18, 22, 30));
    SolidBrush d1(Color(255, 18, 22, 30));
    Pen ring(mc, S(1.5f));
    g.FillEllipse(&d0, a.X - rad, a.Y - rad, rad * 2, rad * 2);
    g.DrawEllipse(&ring, a.X - rad, a.Y - rad, rad * 2, rad * 2);
    g.FillEllipse(&d1, b.X - rad, b.Y - rad, rad * 2, rad * 2);
    g.DrawEllipse(&ring, b.X - rad, b.Y - rad, rad * 2, rad * 2);
}

// Turn the 512x288 RG8 mask into a premultiplied ARGB bitmap and alpha-blend it over
// the target rect. R-channel paint = NVIDIA green, G-channel paint = amber, eraser = neither.
void PaintMaskPreview(Graphics& g, const RectF& dst, const std::vector<uint8_t>& buf, float opacityMul) {
    if (buf.size() != kMaskPixels || !MaskHasInk(buf) || dst.Width <= 0.0f || dst.Height <= 0.0f) return;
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
            if (!rv && !gv) { row[x] = 0; continue; }
            double rn = rv / 255.0, gn = gv / 255.0;
            double tot = rn + gn;
            double cr = (rn * 0x76 + gn * 0xF5) / tot;
            double cg = (rn * 0xB9 + gn * 0x9E) / tot;
            double cb = (rn * 0x00 + gn * 0x0B) / tot;
            double alpha = (std::max)(rn, gn) * 0.62 * (double)opacityMul;
            if (alpha > 1.0) alpha = 1.0;
            if (alpha < 0.0) alpha = 0.0;
            unsigned int a = (unsigned int)std::lround(alpha * 255.0);
            unsigned int r8 = (unsigned int)std::lround(cr * alpha);
            unsigned int g8 = (unsigned int)std::lround(cg * alpha);
            unsigned int b8 = (unsigned int)std::lround(cb * alpha);
            row[x] = (a << 24) | ((std::min)(r8, 255u) << 16) | ((std::min)(g8, 255u) << 8) | (std::min)(b8, 255u);
        }
    }
    bmp.UnlockBits(&bd);
    g.SetInterpolationMode(InterpolationModeHighQualityBilinear);
    g.DrawImage(&bmp, dst, 0.0f, 0.0f, (REAL)kMaskW, (REAL)kMaskH, UnitPixel);
}

static void DrawHueBar(Graphics& g, const RectL& bar, float frac, bool active, bool hot) {
    RectF r = bar.Scaled();
    GraphicsPath path;
    AddRoundedRect(path, r, r.Height * 0.5f);
    Color cols[7] = {
        Color(255, 255, 0, 0), Color(255, 255, 255, 0), Color(255, 0, 255, 0),
        Color(255, 0, 255, 255), Color(255, 0, 0, 255), Color(255, 255, 0, 255),
        Color(255, 255, 0, 0)
    };
    REAL pos[7] = { 0.0f, 1.0f / 6.0f, 2.0f / 6.0f, 3.0f / 6.0f, 4.0f / 6.0f, 5.0f / 6.0f, 1.0f };
    LinearGradientBrush br(PointF(r.X, r.Y), PointF(r.X + r.Width, r.Y), cols[0], cols[6]);
    br.SetInterpolationColors(cols, pos, 7);
    g.FillPath(&br, &path);
    if (!active) {
        SolidBrush dim(Color(128, 18, 20, 26));
        g.FillPath(&dim, &path);
    }
    StrokeRoundRect(g, bar.Scaled(), r.Height * 0.5f, Color(255, 70, 82, 104), S(1.0f));

    frac = (std::max)(0.0f, (std::min)(1.0f, frac));
    float pad = S(8.0f);
    float mx = r.X + pad + (r.Width - pad * 2.0f) * frac;
    float my = r.Y + r.Height * 0.5f;
    float mr = (hot || active) ? S(7.6f) : S(6.6f);
    SolidBrush outer(Color(255, 12, 15, 22));
    g.FillEllipse(&outer, mx - mr - S(2.0f), my - mr - S(2.0f), (mr + S(2.0f)) * 2.0f, (mr + S(2.0f)) * 2.0f);
    SolidBrush inner(Color(255, 250, 252, 255));
    g.FillEllipse(&inner, mx - mr, my - mr, mr * 2.0f, mr * 2.0f);
    Pen ring(Color(255, 118, 185, 0), S(1.5f));
    g.DrawEllipse(&ring, mx - mr, my - mr, mr * 2.0f, mr * 2.0f);
}

static void DrawRegionCanvas(Graphics& g) {
    EnsureRegions();
    EnsureBrushLoaded();
    EnsureWallpaperBackdrop();
    const RectL& cv = g_R.regionCanvas;
    const RectF cvf = cv.Scaled();
    const float cvRad = S(8.0f);
    FillRoundRect(g, cvf, cvRad, Color(255, 11, 14, 21));

    GraphicsPath clip;
    AddRoundedRect(clip, cvf, cvRad);
    g.SetClip(&clip);

    // 0) Real wallpaper preview or captured desktop backdrop (dimmed gently so overlays pop clearly)
    if (g_showCanvasBg && g_wpBgBmp) {
        g.SetInterpolationMode(InterpolationModeHighQualityBilinear);
        g.DrawImage(g_wpBgBmp, cvf);
        SolidBrush scrim(Color(115, 8, 10, 16));
        g.FillRectangle(&scrim, cvf);
    }

    Pen grid(Color(g_showCanvasBg && g_wpBgBmp ? 48 : 255, 26, 32, 45), S(1.0f));
    for (int i = 1; i < 12; i++) {
        if (i == 4 || i == 8) continue;
        float gx = S(cv.x + cv.w * i / 12.0f);
        g.DrawLine(&grid, gx, S(cv.y), gx, S(cv.y + cv.h));
    }
    for (int i = 1; i < 6; i++) {
        if (i == 2 || i == 4) continue;
        float gy = S(cv.y + cv.h * i / 6.0f);
        g.DrawLine(&grid, S(cv.x), gy, S(cv.x + cv.w), gy);
    }
    // True 1/3 rule-of-thirds guides
    Pen thirds(Color(g_showCanvasBg && g_wpBgBmp ? 90 : 255, 78, 92, 120), S(1.0f));
    thirds.SetDashStyle(DashStyleDash);
    for (int k = 1; k <= 2; k++) {
        float tx = S(cv.x + cv.w * (float)k / 3.0f);
        float ty = S(cv.y + cv.h * (float)k / 3.0f);
        g.DrawLine(&thirds, tx, S(cv.y), tx, S(cv.y + cv.h));
        g.DrawLine(&thirds, S(cv.x), ty, S(cv.x + cv.w), ty);
    }

    if (g_cfg.regionBaseHdr) {
        SolidBrush hb(Color(38, 118, 185, 0));
        g.FillRectangle(&hb, S(cv.x), S(cv.y), S(cv.w), S(cv.h));
    }

    const bool brushTab = IsBrushTool();
    const bool wandTab = IsWandTool();
    const int rn = (std::min)(RegionCount(), (int)g_cfg.regions.size());
    const bool hasBg = (g_showCanvasBg && g_wpBgBmp != nullptr);
    const BYTE fillSel = hasBg ? 46 : 78;
    const BYTE fillUnsel = hasBg ? 26 : 46;

    // 1) translucent fills, bottom -> top (respects per-layer visible, inverted and showOverlay)
    if (g_uiPrefs.showOverlay) {
        for (int i = 0; i < rn; i++) {
            const HdrRegion& r = g_cfg.regions[i];
            if (!r.visible) continue;
            bool sel = (i == g_activeRegion);
            Color mc = ModeColor(r.mode);
            SolidBrush fb(Color(sel ? fillSel : fillUnsel, mc.GetR(), mc.GetG(), mc.GetB()));
            if (r.shape == 0 || r.shape == 1) {
                GraphicsPath p(FillModeAlternate);
                if (r.inverted) p.AddRectangle(cvf);
                BuildShapePathDev(r, p);
                g.FillPath(&fb, &p);
            } else if (r.shape == 3) {
                int n = (std::min)((int)r.pts.size(), kMaxPolyPts);
                if (n >= 3) {
                    PointF pts[kMaxPolyPts];
                    for (int k = 0; k < n; ++k) pts[k] = CanvasNormToDev(r.pts[k].x, r.pts[k].y);
                    GraphicsPath p(FillModeAlternate);
                    if (r.inverted) p.AddRectangle(cvf);
                    p.AddPolygon(pts, n);
                    g.FillPath(&fb, &p);
                }
            }
        }

        // 2) brush-mask heat preview (green = HDR paint, amber = SDR exclude paint)
        PaintMaskPreview(g, cvf, g_brushMask, (brushTab || wandTab) ? 1.0f : (g_cfg.regionBrushEnabled ? 0.82f : 0.45f));
    }

    // 3) outlines + gradient arrows (hidden layers are skipped)
    for (int i = 0; i < rn; i++) {
        const HdrRegion& r = g_cfg.regions[i];
        if (!r.visible) continue;
        bool sel = (i == g_activeRegion);
        if (!g_uiPrefs.showOverlay && !sel) continue;
        Color mc = ModeColor(r.mode);
        if (r.shape == 0 || r.shape == 1) {
            GraphicsPath p; BuildShapePathDev(r, p);
            Pen pen(Color((BYTE)(sel ? 255 : 170), mc.GetR(), mc.GetG(), mc.GetB()), S(sel ? 2.0f : 1.3f));
            if (r.inverted) pen.SetDashStyle(DashStyleDash);
            g.DrawPath(&pen, &p);
        } else if (r.shape == 2) {
            DrawGradientLayer(g, r, sel, r.mode);
        } else if (r.shape == 3) {
            int n = (std::min)((int)r.pts.size(), kMaxPolyPts);
            if (n >= 2) {
                PointF pts[kMaxPolyPts];
                for (int k = 0; k < n; ++k) pts[k] = CanvasNormToDev(r.pts[k].x, r.pts[k].y);
                Pen pen(Color((BYTE)(sel ? 255 : 170), mc.GetR(), mc.GetG(), mc.GetB()), S(sel ? 2.0f : 1.3f));
                if (r.inverted) pen.SetDashStyle(DashStyleDash);
                g.DrawLines(&pen, pts, n);
                g.DrawLine(&pen, pts[n - 1], pts[0]);
            }
        }
    }

    // 4) active-layer handles / rotation knob / gradient ends / polygon vertices
    if (!brushTab && !wandTab && !g_eyedropperActive && g_activeRegion >= 0 && g_activeRegion < rn && g_cfg.regions[g_activeRegion].visible) {
        const HdrRegion& a = g_cfg.regions[g_activeRegion];
        Color mc = ModeColor(a.mode);
        if (a.shape == 0 || a.shape == 1) {
            for (int h = 0; h < 8; ++h) {
                float hx, hy;
                HandlePointLog(a, h, hx, hy);
                float hs = S(8.0f);
                bool hot = (g_canvasHoverCode == h) || (g_drag == CTL_CANVAS && g_canvasHandle == h && (g_canvasMode == CD_RESIZE || g_canvasMode == CD_DRAW));
                SolidBrush fb(hot ? Color(255, 248, 250, 252) : mc);
                g.FillRectangle(&fb, S(hx) - hs * 0.5f, S(hy) - hs * 0.5f, hs, hs);
                Pen hp(Color(255, 10, 13, 18), S(1.2f));
                g.DrawRectangle(&hp, S(hx) - hs * 0.5f, S(hy) - hs * 0.5f, hs, hs);
            }
            float kx, ky, tx, ty;
            HandlePointLog(a, 8, kx, ky);
            HandlePointLog(a, 4, tx, ty);
            Pen stem(Color(170, 225, 235, 247), S(1.0f));
            g.DrawLine(&stem, S(tx), S(ty), S(kx), S(ky));
            bool hotKnob = (g_canvasHoverCode == 8) || (g_drag == CTL_CANVAS && g_canvasHandle == 8 && g_canvasMode == CD_ROTATE);
            float kr = S(4.5f);
            SolidBrush kb(hotKnob ? Color(255, 248, 250, 252) : Color(255, 26, 32, 44));
            g.FillEllipse(&kb, S(kx) - kr, S(ky) - kr, kr * 2.0f, kr * 2.0f);
            Pen kp(mc, S(1.8f));
            g.DrawEllipse(&kp, S(kx) - kr, S(ky) - kr, kr * 2.0f, kr * 2.0f);
        } else if (a.shape == 2) {
            float ax, ay, bx, by;
            GradientPointLog(a, false, ax, ay);
            GradientPointLog(a, true, bx, by);
            bool hot0 = (g_canvasHoverCode == 20) || (g_drag == CTL_CANVAS && g_canvasMode == CD_GRAD_P0);
            bool hot1 = (g_canvasHoverCode == 21) || (g_drag == CTL_CANVAS && g_canvasMode == CD_GRAD_P1);
            float rad = S(7.0f);
            SolidBrush f0(hot0 ? Color(255, 248, 250, 252) : Color(255, 30, 38, 54));
            Pen p0(mc, S(2.0f));
            g.FillEllipse(&f0, S(ax) - rad, S(ay) - rad, rad * 2.0f, rad * 2.0f);
            g.DrawEllipse(&p0, S(ax) - rad, S(ay) - rad, rad * 2.0f, rad * 2.0f);
            SolidBrush f1(hot1 ? Color(255, 248, 250, 252) : Color(255, 30, 38, 54));
            Pen p1(mc, S(2.0f));
            g.FillEllipse(&f1, S(bx) - rad, S(by) - rad, rad * 2.0f, rad * 2.0f);
            g.DrawEllipse(&p1, S(bx) - rad, S(by) - rad, rad * 2.0f, rad * 2.0f);
        } else if (a.shape == 3) {
            int n = (std::min)((int)a.pts.size(), kMaxPolyPts);
            for (int k = 0; k < n; ++k) {
                float vx, vy;
                PolygonVertexLog(a, k, vx, vy);
                bool hot = (g_canvasHoverCode == 30 + k) || (g_drag == CTL_CANVAS && g_canvasMode == CD_VERTEX && g_canvasHandle == k);
                float rad = S(hot ? 5.4f : 3.8f);
                SolidBrush fb(Color(255, 248, 250, 252));
                Pen vp(Color(255, 10, 13, 18), S(1.2f));
                g.FillEllipse(&fb, S(vx) - rad, S(vy) - rad, rad * 2.0f, rad * 2.0f);
                g.DrawEllipse(&vp, S(vx) - rad, S(vy) - rad, rad * 2.0f, rad * 2.0f);
            }
        }
    }

    // 5) Live circular brush preview ring OR Eyedropper color magnifying swatch on canvas
    if (g_eyedropperActive && g_canvasMouseIn && cv.Contains(g_canvasMouseLx, g_canvasMouseLy) && g_wpBgBmp) {
        double nx = ClampD((g_canvasMouseLx - cv.x) / cv.w, 0.0, 1.0);
        double ny = ClampD((g_canvasMouseLy - cv.y) / cv.h, 0.0, 1.0);
        uint8_t r8 = 0, g8 = 0, b8 = 0;
        if (SampleBitmapAvgRgb(g_wpBgBmp, nx, ny, r8, g8, b8)) {
            double hue = RgbToHueDeg(r8, g8, b8);
            float mx = S(g_canvasMouseLx), my = S(g_canvasMouseLy);
            float ringR = S(10.0f);
            Pen outer(Color(220, 0, 0, 0), S(3.2f));
            g.DrawEllipse(&outer, mx - ringR, my - ringR, ringR * 2.0f, ringR * 2.0f);
            Pen inner(Color(255, r8, g8, b8), S(2.4f));
            g.DrawEllipse(&inner, mx - ringR, my - ringR, ringR * 2.0f, ringR * 2.0f);

            float bx = g_canvasMouseLx + 14.0f, by = g_canvasMouseLy - 24.0f;
            if (bx + 92.0f > cv.x + cv.w - 4.0f) bx = g_canvasMouseLx - 104.0f;
            if (by < cv.y + 4.0f) by = g_canvasMouseLy + 14.0f;
            RectL swR = { bx, by, 92.0f, 22.0f };
            FillRoundRect(g, swR.Scaled(), S(6.0f), Color(225, 14, 18, 26));
            StrokeRoundRect(g, swR.Scaled(), S(6.0f), Color(200, 118, 185, 0), S(1.0f));
            SolidBrush sbr(Color(255, r8, g8, b8));
            g.FillEllipse(&sbr, S(bx + 6.0f), S(by + 5.0f), S(12.0f), S(12.0f));
            EnsureRenderFonts();
            wchar_t hbuf[32];
            swprintf_s(hbuf, L"色相 %d°", (int)std::lround(hue));
            DrawTextLeft(g, hbuf, *g_renderCache.fCanvasSwatch, Color(255, 238, 244, 252), bx + 22.0f, by, 68.0f, 22.0f);
        }
    } else if (brushTab && g_canvasMouseIn && cv.Contains(g_canvasMouseLx, g_canvasMouseLy)) {
        float rad = S((float)g_brushRadius * cv.h / (float)kMaskH);
        float mx = S(g_canvasMouseLx), my = S(g_canvasMouseLy);
        Color ringCol = (g_brushMode == 2) ? Color(255, 240, 244, 252)
                      : (g_brushMode == 1 ? Color(255, 245, 158, 11) : Color(255, 118, 185, 0));
        Pen outer(Color(200, 0, 0, 0), S(2.4f));
        g.DrawEllipse(&outer, mx - rad, my - rad, rad * 2.0f, rad * 2.0f);
        Pen inner(ringCol, S(1.5f));
        g.DrawEllipse(&inner, mx - rad, my - rad, rad * 2.0f, rad * 2.0f);
    }

    // 6) Subtle contextual corner hint pill inside canvas (auto-sized to text)
    {
        EnsureRenderFonts();
        const Font& fHint = *g_renderCache.fCanvasHint;
        const wchar_t* tip = L"左键拖拽移动 / 手柄缩放 · 空白处拖拽重画";
        if (g_eyedropperActive) {
            tip = L"吸管取色：点击壁纸拾取目标色相 · 右键或 ESC 取消";
        } else if (wandTab) {
            tip = L"魔棒：单击壁纸按颜色一键选区 · Ctrl+Z 撤销";
        } else if (brushTab) {
            tip = (g_regionTool == TOOL_BRUSH_ERASE)
                ? L"橡皮擦：左键拖动擦除笔迹 · 滚轮调大小 · Ctrl+Z 撤销"
                : L"左键直接涂抹 · 右键擦除 · 滚轮调大小 · Ctrl+Z 撤销";
        } else if (g_activeRegion >= 0 && g_activeRegion < rn) {
            int sh = g_cfg.regions[g_activeRegion].shape;
            if (sh == 2) tip = L"拖拽起/止圆点调渐变方向（白点=100% · 黑点=0%）";
            else if (sh == 3) tip = L"拖拽顶点调整 · 双击边加点 · 右键删点";
        }
        RectF meas;
        g.MeasureString(tip, -1, &fHint, RectF(0, 0, S(460.0f), S(30.0f)), &meas);
        float pw = (std::min)(cv.w - 16.0f, U((int)std::ceil(meas.Width)) + 16.0f);
        RectL pillR = { cv.x + 8.0f, cv.y + cv.h - 24.0f, pw, 18.0f };
        FillRoundRect(g, pillR.Scaled(), S(9.0f), Color(175, 12, 16, 24));
        DrawTextLeft(g, tip, fHint, Color(215, 206, 218, 236), pillR.x + 8.0f, pillR.y, pillR.w - 12.0f, pillR.h, true);
    }

    g.ResetClip();
    StrokeRoundRect(g, cvf, cvRad, Color(255, 50, 58, 78), S(1.0f));
}

// v1.2.1 interactive 5-point HDR curve editor: grid, dashed identity reference,
// smooth monotone cubic spline and five draggable control points.
static void DrawCurveEditor(Graphics& g, const RectL& r) {
    RectF rf = r.Scaled();
    FillRoundRect(g, rf, S(8.0f), Color(255, 16, 19, 27));
    Pen grid(Color(255, 34, 41, 56), S(1.0f));
    for (int i = 1; i < 4; ++i) {
        const float gx = S(r.x + r.w * (float)i / 4.0f);
        const float gy = S(r.y + r.h * (float)i / 4.0f);
        g.DrawLine(&grid, gx, S(r.y), gx, S(r.y + r.h));
        g.DrawLine(&grid, S(r.x), gy, S(r.x + r.w), gy);
    }
    Pen frame(Color(255, 52, 62, 84), S(1.0f));
    g.DrawRectangle(&frame, rf.X, rf.Y, rf.Width, rf.Height);
    Pen diag(Color(170, 104, 118, 148), S(1.0f));
    diag.SetDashStyle(DashStyleDash);
    g.DrawLine(&diag, S(r.x), S(r.y + r.h), S(r.x + r.w), S(r.y));

    bool ptsOk = true;
    for (int i = 0; i < 5; ++i) if (!std::isfinite(g_cfg.curvePoints[i])) ptsOk = false;
    const double* cp = ptsOk ? g_cfg.curvePoints : kCurvePreset[0];
    const int seg = 96;
    PointF pts[97];
    for (int i = 0; i <= seg; ++i) {
        const double t = (double)i / (double)seg;
        const double y = EvalCurve(cp, t);
        pts[i] = PointF(S(r.x) + S(r.w) * (float)t, S(r.y) + S(r.h) * (1.0f - (float)y));
    }
    const bool active = g_cfg.curveEnabled;
    Pen curve(active ? Color(255, 150, 222, 44) : Color(255, 120, 140, 120), S(2.2f));
    g.DrawLines(&curve, pts, seg + 1);

    int hot = (g_drag == CTL_CURVE_GRAPH) ? g_curveDragPoint : -1;
    if (hot < 0 && (g_hover == CTL_CURVE_GRAPH || g_drag == CTL_CURVE_GRAPH)) {
        const float mx = g_canvasMouseLx - Tab01OffsetX();
        const float my = g_canvasMouseLy;
        for (int i = 0; i < 5; ++i) {
            const float px = r.x + r.w * (float)i / 4.0f;
            const float py = r.y + r.h * (1.0f - (float)cp[i]);
            const float dx = mx - px, dy = my - py;
            if (dx * dx + dy * dy <= 10.0f * 10.0f) { hot = i; break; }
        }
    }
    for (int i = 0; i < 5; ++i) {
        const float px = S(r.x + r.w * (float)i / 4.0f);
        const float py = S(r.y + r.h * (1.0f - (float)cp[i]));
        const float rad = (i == hot) ? S(6.5f) : S(5.0f);
        SolidBrush fill(i == hot ? Color(255, 248, 250, 252)
                                 : (active ? Color(255, 134, 212, 24) : Color(255, 200, 210, 226)));
        g.FillEllipse(&fill, px - rad, py - rad, rad * 2.0f, rad * 2.0f);
        Pen border(Color(255, 10, 13, 18), S(1.5f));
        g.DrawEllipse(&border, px - rad, py - rad, rad * 2.0f, rad * 2.0f);
    }
}

// ---------------- Lightroom-style vector helpers (eye, B&W mask thumb, collapsible headers, scrollbar, popover) ----------------
static void DrawEyeIcon(Graphics& g, const RectL& r, bool visible, bool hovered) {
    const RectF rf = r.Scaled();
    if (hovered) FillRoundRect(g, rf, S(5.5f), Color(255, 48, 56, 74));
    const float cx = rf.X + rf.Width * 0.5f;
    const float cy = rf.Y + rf.Height * 0.5f;
    const float rx = S(6.5f);
    const float ry = S(4.0f);
    const Color fg = visible ? (hovered ? Color(255, 245, 248, 255) : Color(255, 198, 210, 228))
                             : (hovered ? Color(255, 176, 186, 204) : Color(255, 102, 112, 134));
    Pen eyePen(fg, S(1.4f));
    GraphicsPath topArc, botArc;
    topArc.AddBezier(cx - rx, cy, cx - rx * 0.45f, cy - ry * 1.45f, cx + rx * 0.45f, cy - ry * 1.45f, cx + rx, cy);
    botArc.AddBezier(cx - rx, cy, cx - rx * 0.45f, cy + ry * 1.45f, cx + rx * 0.45f, cy + ry * 1.45f, cx + rx, cy);
    g.DrawPath(&eyePen, &topArc);
    g.DrawPath(&eyePen, &botArc);
    if (visible) {
        SolidBrush pupil(fg);
        const float pr = S(2.1f);
        g.FillEllipse(&pupil, cx - pr, cy - pr, pr * 2.0f, pr * 2.0f);
    } else {
        Pen slash(Color(255, 228, 102, 102), S(1.5f));
        g.DrawLine(&slash, cx - S(6.0f), cy + S(5.2f), cx + S(6.0f), cy - S(5.2f));
    }
}

static void DrawMaskThumb(Graphics& g, const RectL& r, const HdrRegion& reg, bool selected) {
    const RectF rf = r.Scaled();
    const float rad = S(4.0f);
    const Color bgCol = reg.inverted ? Color(255, 224, 232, 242) : Color(255, 11, 14, 20);
    const Color fgCol = reg.inverted ? Color(255, 14, 18, 26) : Color(255, 232, 238, 248);
    FillRoundRect(g, rf, rad, bgCol);

    GraphicsPath clip;
    AddRoundedRect(clip, rf, rad);
    g.SetClip(&clip, CombineModeIntersect);

    if (IsRangeOnlyMask(reg)) {
        if (reg.hueEnabled) {
            Color cols[7] = {
                Color(200, 255, 70, 70), Color(200, 255, 230, 60), Color(200, 70, 230, 90),
                Color(200, 60, 220, 240), Color(200, 80, 120, 255), Color(200, 230, 80, 230),
                Color(200, 255, 70, 70)
            };
            REAL pos[7] = { 0.0f, 1.0f / 6.0f, 2.0f / 6.0f, 3.0f / 6.0f, 4.0f / 6.0f, 5.0f / 6.0f, 1.0f };
            LinearGradientBrush lg(PointF(rf.X, rf.Y), PointF(rf.X + rf.Width, rf.Y), cols[0], cols[6]);
            lg.SetInterpolationColors(cols, pos, 7);
            g.FillRectangle(&lg, rf.X, rf.Y + rf.Height * 0.34f, rf.Width, rf.Height * 0.32f);
        } else {
            LinearGradientBrush lg(PointF(rf.X, rf.Y + rf.Height), PointF(rf.X + rf.Width, rf.Y),
                                   Color(255, 24, 28, 38), Color(255, 244, 248, 255));
            g.FillRectangle(&lg, rf);
        }
    } else if (reg.shape == 0 || reg.shape == 1) {
        const float cx = rf.X + (float)((reg.x + reg.w * 0.5) * rf.Width);
        const float cy = rf.Y + (float)((reg.y + reg.h * 0.5) * rf.Height);
        const float wpx = (std::max)(S(3.0f), (float)(reg.w * rf.Width));
        const float hpx = (std::max)(S(3.0f), (float)(reg.h * rf.Height));
        GraphicsPath p;
        if (reg.shape == 1) p.AddEllipse(-wpx * 0.5f, -hpx * 0.5f, wpx, hpx);
        else p.AddRectangle(RectF(-wpx * 0.5f, -hpx * 0.5f, wpx, hpx));
        Matrix m;
        m.Rotate((REAL)reg.angle, MatrixOrderAppend);
        m.Translate(cx, cy, MatrixOrderAppend);
        p.Transform(&m);
        SolidBrush sb(fgCol);
        g.FillPath(&sb, &p);
    } else if (reg.shape == 2) {
        PointF a(rf.X + (float)(reg.x * rf.Width), rf.Y + (float)(reg.y * rf.Height));
        PointF b(rf.X + (float)(reg.w * rf.Width), rf.Y + (float)(reg.h * rf.Height));
        if (std::fabs(b.X - a.X) + std::fabs(b.Y - a.Y) < 1.0f) { b.X = a.X; b.Y = a.Y + rf.Height * 0.6f; }
        LinearGradientBrush lg(a, b,
                               reg.inverted ? Color(0, 232, 238, 248) : Color(255, 232, 238, 248),
                               reg.inverted ? Color(255, 232, 238, 248) : Color(0, 232, 238, 248));
        if (lg.GetLastStatus() == Ok) g.FillRectangle(&lg, rf);
    } else if (reg.shape == 3 && reg.pts.size() >= 3) {
        const int n = (std::min)((int)reg.pts.size(), kMaxPolyPts);
        PointF pts[kMaxPolyPts];
        for (int k = 0; k < n; ++k) {
            pts[k] = PointF(rf.X + (float)(reg.pts[k].x * rf.Width), rf.Y + (float)(reg.pts[k].y * rf.Height));
        }
        SolidBrush sb(fgCol);
        g.FillPolygon(&sb, pts, n);
    }

    if (!reg.visible) {
        SolidBrush veil(Color(150, 12, 14, 20));
        g.FillRectangle(&veil, rf);
    }
    g.ResetClip();
    const Color mc = ModeColor(reg.mode);
    StrokeRoundRect(g, rf, rad,
                    selected ? Color(235, mc.GetR(), mc.GetG(), mc.GetB()) : Color(255, 62, 72, 94),
                    S(selected ? 1.4f : 1.0f));
}

static void DrawCollapsibleHeader(Graphics& g, const RectL& r, const std::wstring& title,
                                  const Font& font, bool open, bool activeDot, bool hovered) {
    const RectF rf = r.Scaled();
    FillRoundRect(g, rf, S(6.0f), hovered ? Color(255, 42, 49, 66) : Color(255, 32, 37, 50));
    StrokeRoundRect(g, rf, S(6.0f), Color(255, 48, 56, 74), S(1.0f));

    // Crisp vector triangle chevron
    const float cx = rf.X + S(12.0f);
    const float cy = rf.Y + rf.Height * 0.5f;
    PointF tri[3];
    if (open) {
        tri[0] = PointF(cx - S(3.5f), cy - S(2.0f));
        tri[1] = PointF(cx + S(3.5f), cy - S(2.0f));
        tri[2] = PointF(cx, cy + S(2.8f));
    } else {
        tri[0] = PointF(cx - S(2.0f), cy - S(3.5f));
        tri[1] = PointF(cx + S(2.8f), cy);
        tri[2] = PointF(cx - S(2.0f), cy + S(3.5f));
    }
    SolidBrush tb(Color(255, 168, 180, 202));
    g.FillPolygon(&tb, tri, 3);

    DrawTextLeft(g, title, font, Color(255, 224, 232, 246), r.x + 22.0f, r.y, r.w - 38.0f, r.h, true);
    if (activeDot) {
        SolidBrush dot(Color(255, 134, 212, 24));
        g.FillEllipse(&dot, rf.X + rf.Width - S(14.0f), cy - S(3.0f), S(6.0f), S(6.0f));
    }
}

static void DrawScrollBar(Graphics& g, const RectL& track, float scrollY, float maxScrollY, float viewH) {
    if (maxScrollY <= 1.0f || track.h <= 8.0f) return;
    const RectF tr = track.Scaled();
    FillRoundRect(g, tr, tr.Width * 0.5f, Color(70, 255, 255, 255));
    const float ratio = ClampF(viewH / (viewH + maxScrollY), 0.14f, 0.92f);
    const float thumbH = (std::max)(S(22.0f), tr.Height * ratio);
    const float frac = ClampF(scrollY / maxScrollY, 0.0f, 1.0f);
    const float thumbY = tr.Y + (tr.Height - thumbH) * frac;
    FillRoundRect(g, RectF(tr.X, thumbY, tr.Width, thumbH), tr.Width * 0.5f, Color(165, 148, 164, 192));
}

static void DrawCreateMenuIcon(Graphics& g, float lx, float ly, int kind) {
    const float x = S(lx), y = S(ly), sz = S(14.0f);
    Pen pen(Color(255, 210, 220, 238), S(1.3f));
    if (kind == MASK_CREATE_BRUSH) {
        g.DrawLine(&pen, x + sz * 0.2f, y + sz * 0.85f, x + sz * 0.85f, y + sz * 0.15f);
        SolidBrush tip(Color(255, 134, 212, 24));
        g.FillEllipse(&tip, x + sz * 0.08f, y + sz * 0.68f, S(4.2f), S(4.2f));
    } else if (kind == MASK_CREATE_WAND) {
        g.DrawLine(&pen, x + sz * 0.15f, y + sz * 0.85f, x + sz * 0.72f, y + sz * 0.28f);
        Pen spark(Color(255, 56, 218, 242), S(1.3f));
        const float cx = x + sz * 0.78f, cy = y + sz * 0.22f, r = S(3.0f);
        g.DrawLine(&spark, cx - r, cy, cx + r, cy);
        g.DrawLine(&spark, cx, cy - r, cx, cy + r);
    } else if (kind == MASK_CREATE_GRADIENT) {
        LinearGradientBrush lg(PointF(x, y), PointF(x, y + sz), Color(230, 220, 230, 248), Color(20, 220, 230, 248));
        g.FillRectangle(&lg, x + S(1.0f), y + S(1.0f), sz - S(2.0f), sz - S(2.0f));
        g.DrawRectangle(&pen, x + S(1.0f), y + S(1.0f), sz - S(2.0f), sz - S(2.0f));
    } else if (kind == MASK_CREATE_RADIAL) {
        g.DrawEllipse(&pen, x + S(1.0f), y + S(1.0f), sz - S(2.0f), sz - S(2.0f));
        SolidBrush dot(Color(220, 220, 230, 248));
        g.FillEllipse(&dot, x + sz * 0.34f, y + sz * 0.34f, sz * 0.32f, sz * 0.32f);
    } else if (kind == MASK_CREATE_RECT) {
        StrokeRoundRect(g, RectF(x + S(1.0f), y + S(2.0f), sz - S(2.0f), sz - S(4.0f)), S(2.5f), Color(255, 210, 220, 238), S(1.3f));
    } else if (kind == MASK_CREATE_POLYGON) {
        PointF pts[4] = {
            PointF(x + sz * 0.5f, y + S(1.0f)),
            PointF(x + sz - S(1.0f), y + sz * 0.5f),
            PointF(x + sz * 0.5f, y + sz - S(1.0f)),
            PointF(x + S(1.0f), y + sz * 0.5f)
        };
        g.DrawPolygon(&pen, pts, 4);
    } else if (kind == MASK_CREATE_COLOR_RANGE) {
        Pen c1(Color(255, 246, 120, 120), S(1.6f));
        Pen c2(Color(255, 118, 205, 60), S(1.6f));
        Pen c3(Color(255, 96, 175, 250), S(1.6f));
        RectF er(x + S(1.0f), y + S(1.0f), sz - S(2.0f), sz - S(2.0f));
        g.DrawArc(&c1, er, 0, 120);
        g.DrawArc(&c2, er, 120, 120);
        g.DrawArc(&c3, er, 240, 120);
    } else {
        g.DrawEllipse(&pen, x + sz * 0.24f, y + sz * 0.24f, sz * 0.52f, sz * 0.52f);
        Pen ray(Color(255, 248, 200, 74), S(1.2f));
        g.DrawLine(&ray, x + sz * 0.5f, y, x + sz * 0.5f, y + S(2.5f));
        g.DrawLine(&ray, x + sz * 0.5f, y + sz - S(2.5f), x + sz * 0.5f, y + sz);
        g.DrawLine(&ray, x, y + sz * 0.5f, x + S(2.5f), y + sz * 0.5f);
        g.DrawLine(&ray, x + sz - S(2.5f), y + sz * 0.5f, x + sz, y + sz * 0.5f);
    }
}

// Renders the complete client area into hdc using the cached back-buffer and
// DPI-cached font suite (rebuilt only on size growth or DPI changes).
void RenderPanelToDC(HDC hdc, int cw, int ch) {
    HDC memDc = EnsureRenderSurface(hdc, cw, ch);
    if (!memDc) return;
    EnsureRenderFonts();

    {
        Graphics g(memDc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

        SolidBrush bgBr(Color(255, 18, 20, 26));
        g.FillRectangle(&bgBr, 0, 0, cw, ch);

        const Font& fHeader    = *g_renderCache.fHeader;
        const Font& fSection   = *g_renderCache.fSection;
        const Font& fLabel     = *g_renderCache.fLabel;
        const Font& fLabelBold = *g_renderCache.fLabelBold;
        const Font& fSub       = *g_renderCache.fSub;
        const Font& fBadge     = *g_renderCache.fBadge;
        const Font& fValue     = *g_renderCache.fValue;

        const float winW = (float)CurrentLogicalW();

        // ---------------- Adaptive Header ----------------
        DrawTextLeft(g, L"RTX HDR", fHeader, Color(255, 244, 247, 252), 22, 12, 108, 28);

        RectL badgeR = {112, 16, 66, 20};
        FillRoundRect(g, badgeR.Scaled(), S(10.0f), Color(42, 118, 185, 0));
        StrokeRoundRect(g, badgeR.Scaled(), S(10.0f), Color(120, 118, 185, 0), S(1.0f));
        DrawTextCenter(g, L"TrueHDR", fBadge, Color(255, 158, 226, 44), badgeR);

        RectL statusR = {winW - 134.0f, 14, 114, 24};
        FillRoundRect(g, statusR.Scaled(), S(12.0f),
                      g_installOk ? Color(34, 64, 200, 110) : Color(40, 235, 160, 40));
        StrokeRoundRect(g, statusR.Scaled(), S(12.0f),
                        g_installOk ? Color(100, 64, 200, 110) : Color(120, 235, 160, 40), S(1.0f));
        SolidBrush dotBr(g_installOk ? Color(255, 76, 217, 120) : Color(255, 245, 178, 52));
        g.FillEllipse(&dotBr, S(statusR.x + 12.0f), S(22.5f), S(7), S(7));
        DrawTextLeft(g, g_installOk ? L"组件运行正常" : L"缺少代理组件", fSub,
                     g_installOk ? Color(255, 162, 236, 188) : Color(255, 250, 206, 120),
                     statusR.x + 24.0f, 14, 86, 24);

        wchar_t hwSub[160];
        if (g_activeTab == 2 && !g_wpTitle.empty()) {
            swprintf_s(hwSub, L"SDR 白点 %.0f nits  ·  峰值 %.0f nits  ·  当前壁纸：%s", g_sdrWhite, g_maxLum, g_wpTitle.c_str());
        } else {
            swprintf_s(hwSub, L"SDR 白点 %.0f nits  ·  显示器峰值 %.0f nits", g_sdrWhite, g_maxLum);
        }
        DrawTextLeft(g, hwSub, fSub, Color(255, 134, 146, 168), 22, 44, winW - 44.0f, 20, true);

        // ---------------- v1.2.1 Multi-monitor switching strip ----------------
        // Shown only with >= 2 active displays; single-screen layouts stay untouched.
        ComputeMonitorStrip();
        if (g_monPillCount > 0) {
            for (int i = 0; i < g_monPillCount && i < (int)g_monitors.size(); i++) {
                const MonitorEntry& m = g_monitors[(size_t)i];
                const bool sel = (!g_activeMonKey.empty() && m.key == g_activeMonKey);
                const bool hov = (g_hover == (ControlId)(CTL_MONITOR_0 + i));
                RectL pr = g_monPills[i];
                if (sel) {
                    FillRoundRect(g, pr.Scaled(), S(9.0f), Color(255, 40, 54, 36));
                    StrokeRoundRect(g, pr.Scaled(), S(9.0f), Color(200, 118, 185, 0), S(1.2f));
                } else {
                    FillRoundRect(g, pr.Scaled(), S(9.0f), hov ? Color(255, 38, 44, 60) : Color(255, 25, 29, 40));
                    StrokeRoundRect(g, pr.Scaled(), S(9.0f), Color(255, 48, 56, 76), S(1.0f));
                }
                wchar_t lbl[128];
                if (m.hdrOn) {
                    swprintf_s(lbl, L"%s %d×%d · HDR %.0f", m.primary ? L"主屏" : L"副屏", m.w, m.h, m.sdrWhite);
                } else {
                    swprintf_s(lbl, L"%s %d×%d · SDR %.0f", m.primary ? L"主屏" : L"副屏", m.w, m.h, m.sdrWhite);
                }
                DrawTextLeft(g, lbl, fSub,
                             sel ? Color(255, 226, 244, 196) : Color(255, 176, 188, 210),
                             pr.x + 10.0f, pr.y, pr.w - 18.0f, pr.h, true);
            }
            DrawButton(g, g_monCopyRect, L"复制到其他屏", fSub, false, g_hover == CTL_MON_COPY);
            g.TranslateTransform(0.0f, S(g_monShift));
        }

        // ---------------- Adaptive Segmented Tab Bar ----------------
        RectL tBar = DynTabBarRect();
        FillRoundRect(g, tBar.Scaled(), S(9.0f), Color(255, 24, 28, 38));
        StrokeRoundRect(g, tBar.Scaled(), S(9.0f), Color(255, 42, 48, 64), S(1.0f));

        {
            const wchar_t* tabNames[3] = { L"HDR 基础", L"画面后处理", L"区域 HDR" };
            const ControlId tabIds[3] = { CTL_TAB_HDR, CTL_TAB_POST, CTL_TAB_REGION };
            for (int i = 0; i < 3; i++) {
                RectL tr = DynTabItemRect(i);
                if (g_activeTab == i) {
                    FillRoundRect(g, tr.Scaled(), S(7.0f), Color(255, 42, 49, 66));
                    StrokeRoundRect(g, tr.Scaled(), S(7.0f), Color(255, 62, 72, 96), S(1.0f));
                    DrawTextCenter(g, tabNames[i], fLabelBold, Color(255, 244, 247, 252), tr);
                } else {
                    if (g_hover == tabIds[i]) FillRoundRect(g, tr.Scaled(), S(7.0f), Color(255, 32, 37, 50));
                    DrawTextCenter(g, tabNames[i], fLabel, Color(255, 152, 164, 186), tr);
                }
            }
            SolidBrush actDot(Color(255, 134, 212, 24));
            if (g_cfg.postEnabled) {
                RectL tr1 = DynTabItemRect(1);
                g.FillEllipse(&actDot, S(tr1.x + tr1.w - 16.0f), S(86.0f), S(6.0f), S(6.0f));
            }
            if (g_cfg.regionEnabled) {
                RectL tr2 = DynTabItemRect(2);
                g.FillEllipse(&actDot, S(tr2.x + tr2.w - 16.0f), S(86.0f), S(6.0f), S(6.0f));
            }
        }

        auto drawCard = [&](const RectL& r, const std::wstring& title) {
            FillRoundRect(g, r.Scaled(), S(12.0f), Color(255, 27, 31, 42));
            StrokeRoundRect(g, r.Scaled(), S(12.0f), Color(255, 42, 48, 64), S(1.0f));
            if (!title.empty()) {
                DrawTextLeft(g, title, fSection, Color(255, 232, 238, 248), r.x + 16, r.y + 12, 220, 22);
            }
        };

        wchar_t valBuf[64];

        if (g_activeTab != 2) ComputeTab01Layout();

        if (g_activeTab == 0) {
            // ---------------- TAB 0: HDR 基础 (Responsive 1-col / 2-col) ----------------
            {
                const RectL& e = g_L.cardEnhance;
                const float ix = e.x + 16.0f;
                const float rx = e.x + e.w - 16.0f;
                drawCard(e, L"显示增强");

                DrawTextLeft(g, L"RTX HDR 实时增强", fLabelBold, Color(255, 242, 246, 252),
                             ix, e.y + 38.0f, (std::max)(120.0f, g_L.toggleHdr.x - ix - 10.0f), 22.0f, true);
                DrawTextLeft(g, L"自动将动态壁纸扩展至真 HDR（250ms 内热生效）", fSub, Color(255, 132, 144, 166),
                             ix, e.y + 59.0f, (std::max)(160.0f, g_L.toggleHdr.x - ix - 10.0f), 18.0f, true);
                DrawToggleSwitch(g, g_L.toggleHdr, g_cfg.hdrEnabled, g_hover == CTL_TOGGLE_HDR);

                Pen divPen(Color(255, 39, 45, 60), S(1.0f));
                g.DrawLine(&divPen, S(ix), S(e.y + 84.0f), S(rx), S(e.y + 84.0f));

                DrawTextLeft(g, L"画质风格", fLabel, Color(255, 206, 215, 232),
                             ix, e.y + 96.0f, 74.0f, 26.0f);
                if (g_cfg.preset < 0) {
                    RectL custBadge = { ix + 68.0f, e.y + 100.0f, 48.0f, 18.0f };
                    FillRoundRect(g, custBadge.Scaled(), S(9.0f), Color(255, 40, 48, 66));
                    DrawTextCenter(g, L"自定义", fSub, Color(255, 166, 180, 204), custBadge);
                }

                FillRoundRect(g, g_L.presetSeg.Scaled(), S(8.0f), Color(255, 19, 22, 30));
                StrokeRoundRect(g, g_L.presetSeg.Scaled(), S(8.0f), Color(255, 42, 49, 66), S(1.0f));
                const wchar_t* presetNames[3] = {L"柔和", L"自然", L"鲜明"};
                RectL presetRects[3] = {g_L.preset0, g_L.preset1, g_L.preset2};
                ControlId presetIds[3] = {CTL_PRESET_0, CTL_PRESET_1, CTL_PRESET_2};
                for (int i = 0; i < 3; i++) {
                    bool sel = (g_cfg.preset == i);
                    bool hov = (g_hover == presetIds[i]);
                    if (sel) {
                        FillRoundRect(g, presetRects[i].Scaled(), S(6.5f), Color(255, 118, 185, 0));
                        DrawTextCenter(g, presetNames[i], fValue, Color(255, 14, 18, 10), presetRects[i]);
                    } else {
                        if (hov) FillRoundRect(g, presetRects[i].Scaled(), S(6.5f), Color(255, 36, 42, 58));
                        DrawTextCenter(g, presetNames[i], fLabel, Color(255, 178, 188, 208), presetRects[i]);
                    }
                }

                int cVal = (int)std::round(g_cfg.contrast * 200.0);
                swprintf_s(valBuf, L"%d", cVal);
                const float cLblY = g_L.sliderContrast.y - 21.0f;
                DrawTextLeft(g, L"对比度", fLabel, Color(255, 196, 206, 224), ix, cLblY, 120.0f, 20.0f);
                RectL cPill = { rx - 48.0f, cLblY, 48.0f, 20.0f };
                FillRoundRect(g, cPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), cPill);
                DrawSlider(g, g_L.sliderContrast, (float)g_cfg.contrast, false,
                           g_hover == CTL_SLIDER_CONTRAST, g_drag == CTL_SLIDER_CONTRAST);

                int sVal = (int)std::round(g_cfg.saturation * 200.0);
                swprintf_s(valBuf, L"%d", sVal);
                const float sLblY = g_L.sliderSat.y - 21.0f;
                DrawTextLeft(g, L"饱和度", fLabel, Color(255, 196, 206, 224), ix, sLblY, 120.0f, 20.0f);
                RectL sPill = { rx - 48.0f, sLblY, 48.0f, 20.0f };
                FillRoundRect(g, sPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), sPill);
                DrawSlider(g, g_L.sliderSat, (float)g_cfg.saturation, false,
                           g_hover == CTL_SLIDER_SAT, g_drag == CTL_SLIDER_SAT);
            }

            // Card 2: 亮度与显示器
            {
                const RectL& l = g_L.cardLum;
                const float ix = l.x + 16.0f;
                const float rx = l.x + l.w - 16.0f;
                drawCard(l, L"亮度与显示器");

                DrawTextLeft(g, L"中间灰亮度", fLabel, Color(255, 196, 206, 224), ix, g_L.autoMg.y + 1.0f, 140.0f, 20.0f);
                DrawToggleChip(g, g_L.autoMg, L"自动", fSub, g_cfg.middleGrayAuto != 0, g_hover == CTL_AUTO_MG);
                swprintf_s(valBuf, L"%d nits", g_cfg.middleGrayNits);
                RectL mgPill = { rx - 74.0f, g_L.autoMg.y, 74.0f, 22.0f };
                FillRoundRect(g, mgPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), mgPill);
                DrawSlider(g, g_L.sliderMg, (g_cfg.middleGrayNits - 10.0f) / 90.0f,
                           g_cfg.middleGrayAuto != 0, g_hover == CTL_SLIDER_MG, g_drag == CTL_SLIDER_MG);

                DrawTextLeft(g, L"峰值亮度", fLabel, Color(255, 196, 206, 224), ix, g_L.autoPeak.y + 1.0f, 140.0f, 20.0f);
                DrawToggleChip(g, g_L.autoPeak, L"自动", fSub, g_cfg.peakAuto != 0, g_hover == CTL_AUTO_PEAK);
                swprintf_s(valBuf, L"%d nits", g_cfg.peakNits);
                RectL pkPill = { rx - 74.0f, g_L.autoPeak.y, 74.0f, 22.0f };
                FillRoundRect(g, pkPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), pkPill);
                DrawSlider(g, g_L.sliderPeak, (g_cfg.peakNits - 400.0f) / 1600.0f,
                           g_cfg.peakAuto != 0, g_hover == CTL_SLIDER_PEAK, g_drag == CTL_SLIDER_PEAK);
            }

            // Card 3: 当前壁纸 + 独立配置 (+ live 16:9 preview in wide mode)
            {
                const RectL& w = g_L.cardWp;
                const float ix = w.x + 16.0f;
                drawCard(w, L"当前壁纸");

                if (g_wpHasProfile) {
                    RectL profBadge = { w.x + 84.0f, w.y + 13.0f, 62.0f, 20.0f };
                    FillRoundRect(g, profBadge.Scaled(), S(10.0f), Color(46, 118, 185, 0));
                    StrokeRoundRect(g, profBadge.Scaled(), S(10.0f), Color(130, 118, 185, 0), S(1.0f));
                    DrawTextCenter(g, L"独立配置", fBadge, Color(255, 166, 232, 58), profBadge);
                }

                DrawButton(g, g_L.btnRefreshWp, L"刷新", fSub, false, g_hover == CTL_BTN_REFRESH_WP);

                if (g_L.wpPreview.h > 0.0f) {
                    EnsureWallpaperBackdrop();
                    const RectF pf = g_L.wpPreview.Scaled();
                    FillRoundRect(g, pf, S(8.0f), Color(255, 13, 16, 23));
                    if (g_wpBgBmp && g_wpBgBmp->GetWidth() > 0 && g_wpBgBmp->GetHeight() > 0) {
                        GraphicsPath clip;
                        AddRoundedRect(clip, pf, S(8.0f));
                        g.SetClip(&clip);
                        const float srcW = (float)g_wpBgBmp->GetWidth();
                        const float srcH = (float)g_wpBgBmp->GetHeight();
                        const float scale = (std::max)(pf.Width / srcW, pf.Height / srcH);
                        const float drawW = srcW * scale;
                        const float drawH = srcH * scale;
                        const RectF dst(pf.X + (pf.Width - drawW) * 0.5f,
                                        pf.Y + (pf.Height - drawH) * 0.5f,
                                        drawW, drawH);
                        g.SetInterpolationMode(InterpolationModeHighQualityBilinear);
                        g.DrawImage(g_wpBgBmp, dst);
                        // Subtle bottom gradient vignette so the status pill stays readable
                        LinearGradientBrush vig(PointF(pf.X, pf.Y + pf.Height * 0.62f),
                                                PointF(pf.X, pf.Y + pf.Height),
                                                Color(0, 10, 12, 18), Color(170, 10, 12, 18));
                        g.FillRectangle(&vig, pf.X, pf.Y + pf.Height * 0.62f, pf.Width, pf.Height * 0.38f);
                        g.ResetClip();
                    } else {
                        DrawTextCenter(g, g_wpId.empty() ? L"未检测到正在运行的壁纸" : L"壁纸实时预览未就绪（可点击右上角刷新）",
                                       fSub, Color(255, 118, 130, 152), g_L.wpPreview);
                    }
                    StrokeRoundRect(g, pf, S(8.0f), Color(255, 50, 58, 78), S(1.0f));

                    // Subtle status badge inside bottom-left of wallpaper preview
                    const bool activeHdr = (!g_wpId.empty() && g_cfg.hdrEnabled && g_wpHdrOn);
                    RectL pill = { g_L.wpPreview.x + 10.0f, g_L.wpPreview.y + g_L.wpPreview.h - 28.0f,
                                   activeHdr ? 94.0f : 78.0f, 20.0f };
                    FillRoundRect(g, pill.Scaled(), S(10.0f),
                                  activeHdr ? Color(195, 22, 34, 18) : Color(190, 22, 26, 36));
                    StrokeRoundRect(g, pill.Scaled(), S(10.0f),
                                    activeHdr ? Color(180, 118, 185, 0) : Color(160, 74, 86, 110), S(1.0f));
                    DrawTextCenter(g, activeHdr ? L"RTX HDR 生效中" : L"原生 SDR", fBadge,
                                   activeHdr ? Color(255, 168, 234, 60) : Color(255, 178, 190, 212), pill);
                }

                const float infoTop = (g_L.wpPreview.h > 0.0f)
                                    ? (g_L.wpPreview.y + g_L.wpPreview.h + 12.0f)
                                    : (w.y + 40.0f);
                const float infoW = (std::max)(120.0f, g_L.toggleWpHdr.x - ix - 10.0f);
                if (g_wpId.empty()) {
                    DrawTextLeft(g, L"未检测到正在运行的 Wallpaper Engine 壁纸", fLabel, Color(255, 140, 150, 170),
                                 ix, infoTop + 8.0f, infoW, 24.0f, true);
                    DrawToggleSwitch(g, g_L.toggleWpHdr, false, false, true);
                } else {
                    std::wstring title = g_wpTitle.empty() ? (L"壁纸 #" + Utf8ToWide(g_wpId)) : g_wpTitle;
                    DrawTextLeft(g, title, fLabelBold, Color(255, 242, 246, 252), ix, infoTop, infoW, 22.0f, true);
                    std::wstring wpSub = L"ID: " + Utf8ToWide(g_wpId) + (g_wpHdrOn ? L"  ·  已启用 HDR" : L"  ·  已切换至原生 SDR");
                    DrawTextLeft(g, wpSub, fSub,
                                 g_wpHdrOn ? Color(255, 152, 218, 62) : Color(255, 146, 158, 178),
                                 ix, infoTop + 22.0f, infoW, 18.0f, true);
                    DrawToggleSwitch(g, g_L.toggleWpHdr, g_wpHdrOn, g_hover == CTL_TOGGLE_WP_HDR);
                }

                DrawButton(g, g_L.btnSaveProf,
                           g_wpHasProfile ? L"更新此壁纸独立配置" : L"存为当前壁纸独立配置",
                           fSub, false, g_hover == CTL_BTN_SAVE_PROFILE, g_wpId.empty());
                DrawButton(g, g_L.btnClearProf, L"恢复全局默认",
                           fSub, false, g_hover == CTL_BTN_CLEAR_PROFILE, !g_wpHasProfile);
            }
        } else if (g_activeTab == 1) {
            // ---------------- TAB 1: 画面后处理 (Responsive 1-col sub-tabs / 2-col side-by-side) ----------------
            {
                const RectL& m = g_L.cardPostMaster;
                const float ix = m.x + 16.0f;
                drawCard(m, L"后处理管线");
                DrawButton(g, g_L.btnResetPost, L"重置默认", fSub, false, g_hover == CTL_BTN_RESET_POST);

                if (!g_L.wideMode) {
                    FillRoundRect(g, g_L.postSubSeg.Scaled(), S(7.0f), Color(255, 19, 22, 30));
                    StrokeRoundRect(g, g_L.postSubSeg.Scaled(), S(7.0f), Color(255, 42, 49, 66), S(1.0f));
                    const wchar_t* subNames[2] = { L"基础调色", L"专业光影" };
                    const RectL subRects[2] = { g_L.postSubBasic, g_L.postSubPro };
                    const ControlId subIds[2] = { CTL_POST_SUB_BASIC, CTL_POST_SUB_PRO };
                    for (int i = 0; i < 2; i++) {
                        if (g_postSubTab == i) {
                            FillRoundRect(g, subRects[i].Scaled(), S(5.5f), Color(255, 48, 58, 78));
                            StrokeRoundRect(g, subRects[i].Scaled(), S(5.5f), Color(255, 80, 96, 126), S(1.0f));
                            DrawTextCenter(g, subNames[i], fValue, Color(255, 244, 247, 252), subRects[i]);
                        } else {
                            if (g_hover == subIds[i]) FillRoundRect(g, subRects[i].Scaled(), S(5.5f), Color(255, 32, 38, 52));
                            DrawTextCenter(g, subNames[i], fSub, Color(255, 160, 172, 194), subRects[i]);
                        }
                    }
                    if (ProLookNonDefault(g_cfg)) {
                        SolidBrush pd(Color(255, 134, 212, 24));
                        g.FillEllipse(&pd, S(g_L.postSubPro.x + g_L.postSubPro.w - 10.0f), S(g_L.postSubPro.y + 2.0f), S(6.0f), S(6.0f));
                    }
                    DrawTextLeft(g, L"启用后处理着色器", fLabelBold, Color(255, 242, 246, 252),
                                 ix, m.y + 44.0f, (std::max)(140.0f, g_L.togglePost.x - ix - 10.0f), 22.0f, true);
                    DrawTextLeft(g, L"在 TrueHDR 输出后实时叠加调色（关闭时零额外开销）", fSub, Color(255, 132, 144, 166),
                                 ix, m.y + 65.0f, (std::max)(180.0f, g_L.togglePost.x - ix - 10.0f), 18.0f, true);
                } else {
                    RectL stBadge = { m.x + 98.0f, m.y + 13.0f, 54.0f, 20.0f };
                    FillRoundRect(g, stBadge.Scaled(), S(10.0f),
                                  g_cfg.postEnabled ? Color(46, 118, 185, 0) : Color(255, 36, 42, 56));
                    StrokeRoundRect(g, stBadge.Scaled(), S(10.0f),
                                    g_cfg.postEnabled ? Color(130, 118, 185, 0) : Color(255, 58, 68, 90), S(1.0f));
                    DrawTextCenter(g, g_cfg.postEnabled ? L"已启用" : L"已关闭", fBadge,
                                   g_cfg.postEnabled ? Color(255, 166, 232, 58) : Color(255, 148, 160, 182), stBadge);
                    DrawTextLeft(g, L"对整张合成后的壁纸画面实时叠加调色（关闭时零额外开销 · 宽屏双栏同时展开基础调色与专业光影）",
                                 fSub, Color(255, 132, 144, 166),
                                 ix, m.y + 42.0f, (std::max)(200.0f, g_L.btnResetPost.x - ix - 16.0f), 20.0f, true);
                }
                DrawToggleSwitch(g, g_L.togglePost, g_cfg.postEnabled, g_hover == CTL_TOGGLE_POST);
            }

            bool dimPost = !g_cfg.postEnabled;

            if (g_L.wideMode || g_postSubTab == 0) {
                // Card 2: 光影与色彩微调
                const RectL& cg = g_L.cardPostGrade;
                const float ix = cg.x + 16.0f;
                const float rx = cg.x + cg.w - 16.0f;
                drawCard(cg, L"光影与色彩微调");
                DrawTextRight(g, g_wpHasProfile ? L"当前作用于：壁纸独立配置" : (g_multiMon ? L"当前作用于：当前显示器配置" : L"当前作用于：全局默认"),
                              fSub, Color(255, 134, 146, 168), cg.x + 150.0f, cg.y + 12.0f, cg.w - 166.0f, 22.0f);

                // Highlight Roll-off
                const float roY = g_L.sliderRolloff.y - 26.0f;
                DrawTextLeft(g, L"高光柔和压缩", fLabel, Color(255, 210, 218, 234), ix, roY, 96.0f, 20.0f);
                DrawTextLeft(g, L"压低刺眼纯白背景，保留高光层次", fSub, Color(255, 126, 138, 160),
                             ix + 90.0f, roY, (std::max)(80.0f, rx - 66.0f - (ix + 90.0f)), 20.0f, true);
                swprintf_s(valBuf, L"%d%%", g_cfg.highlightRolloff);
                RectL roPill = { rx - 58.0f, roY - 1.0f, 58.0f, 22.0f };
                FillRoundRect(g, roPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), roPill);
                DrawSlider(g, g_L.sliderRolloff, g_cfg.highlightRolloff / 100.0f, dimPost,
                           g_hover == CTL_SLIDER_ROLLOFF, g_drag == CTL_SLIDER_ROLLOFF);

                // Shadow Lift / Black Level
                const float shY = g_L.sliderShadow.y - 26.0f;
                DrawTextLeft(g, L"阴影提亮 / 黑位", fLabel, Color(255, 210, 218, 234), ix, shY, 108.0f, 20.0f);
                DrawTextLeft(g, L"右移提亮暗部，左移加深黑位", fSub, Color(255, 126, 138, 160),
                             ix + 104.0f, shY, (std::max)(80.0f, rx - 66.0f - (ix + 104.0f)), 20.0f, true);
                if (g_cfg.shadowLift > 0) swprintf_s(valBuf, L"+%d", g_cfg.shadowLift);
                else swprintf_s(valBuf, L"%d", g_cfg.shadowLift);
                RectL shPill = { rx - 58.0f, shY - 1.0f, 58.0f, 22.0f };
                FillRoundRect(g, shPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), shPill);
                DrawSlider(g, g_L.sliderShadow, (g_cfg.shadowLift + 50.0f) / 100.0f, dimPost,
                           g_hover == CTL_SLIDER_SHADOW, g_drag == CTL_SLIDER_SHADOW, true);

                // Vibrance + Skin Protection
                const float vbY = g_L.sliderVibrance.y - 27.0f;
                DrawTextLeft(g, L"自然饱和度", fLabel, Color(255, 210, 218, 234), ix, vbY, 84.0f, 20.0f);
                DrawToggleChip(g, g_L.toggleSkin, L"肤色保护", fSub, g_cfg.skinProtect, g_hover == CTL_TOGGLE_SKIN);
                if (g_cfg.vibrance > 0) swprintf_s(valBuf, L"+%d", g_cfg.vibrance);
                else swprintf_s(valBuf, L"%d", g_cfg.vibrance);
                RectL vbPill = { rx - 58.0f, vbY - 1.0f, 58.0f, 22.0f };
                FillRoundRect(g, vbPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), vbPill);
                DrawSlider(g, g_L.sliderVibrance, (g_cfg.vibrance + 100.0f) / 200.0f, dimPost,
                           g_hover == CTL_SLIDER_VIBRANCE, g_drag == CTL_SLIDER_VIBRANCE, true);

                // Card 3: 3D LUT (.cube)
                const RectL& cl = g_L.cardPostLut;
                const float lix = cl.x + 16.0f;
                const float lrx = cl.x + cl.w - 16.0f;
                drawCard(cl, L"3D LUT 调色（.cube）");
                DrawTextRight(g, L"HDR 高光安全映射", fSub, Color(255, 134, 146, 168),
                              cl.x + 170.0f, cl.y + 12.0f, cl.w - 186.0f, 22.0f);

                FillRoundRect(g, g_L.lutBox.Scaled(), S(8.0f), Color(255, 19, 22, 30));
                StrokeRoundRect(g, g_L.lutBox.Scaled(), S(8.0f), Color(255, 42, 49, 66), S(1.0f));
                bool hasLut = !g_cfg.lutPath.empty();
                std::wstring lutLabel = hasLut ? BasenameW(g_cfg.lutPath) : L"未加载 .cube 调色文件";
                DrawTextLeft(g, lutLabel, fLabel,
                             hasLut ? Color(255, 230, 238, 248) : Color(255, 120, 130, 152),
                             g_L.lutBox.x + 12.0f, g_L.lutBox.y,
                             (std::max)(80.0f, g_L.btnPickLut.x - (g_L.lutBox.x + 12.0f) - 8.0f), g_L.lutBox.h, true);
                DrawButton(g, g_L.btnPickLut, L"选择 .cube", fSub, false, g_hover == CTL_BTN_PICK_LUT);
                DrawButton(g, g_L.btnClearLut, L"清除", fSub, false, g_hover == CTL_BTN_CLEAR_LUT, !hasLut);

                const float lsY = g_L.sliderLutStr.y - 26.0f;
                DrawTextLeft(g, L"LUT 混合强度", fLabel, Color(255, 210, 218, 234), lix, lsY, 120.0f, 20.0f);
                swprintf_s(valBuf, L"%d%%", g_cfg.lutStrength);
                RectL lsPill = { lrx - 58.0f, lsY - 1.0f, 58.0f, 22.0f };
                FillRoundRect(g, lsPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), lsPill);
                DrawSlider(g, g_L.sliderLutStr, g_cfg.lutStrength / 100.0f, dimPost || !hasLut,
                           g_hover == CTL_SLIDER_LUT_STR, g_drag == CTL_SLIDER_LUT_STR);
            }

            if (g_L.wideMode || g_postSubTab == 1) {
                // ---------------- 专业光影: 5-point curve + white balance + selective bloom ----------------
                const RectL& cc = g_L.cardPostCurve;
                drawCard(cc, L"5 点 HDR 光影曲线");
                DrawTextRight(g, L"启用曲线", fSub, Color(255, 190, 202, 222),
                              g_L.curveToggle.x - 74.0f, g_L.curveToggle.y + 1.0f, 66.0f, 20.0f);
                DrawToggleSwitch(g, g_L.curveToggle, g_cfg.curveEnabled, g_hover == CTL_CURVE_TOGGLE);
                for (int i = 0; i < 4; i++) {
                    bool sel = g_cfg.curveEnabled;
                    if (sel) {
                        for (int k = 0; k < 5; k++) {
                            if (std::fabs(g_cfg.curvePoints[k] - kCurvePreset[i][k]) > 0.0005) { sel = false; break; }
                        }
                    }
                    const RectL cr = g_L.curveChip[i];
                    if (sel) {
                        FillRoundRect(g, cr.Scaled(), S(6.5f), Color(255, 118, 185, 0));
                        DrawTextCenter(g, kCurvePresetName[i], fSub, Color(255, 14, 18, 10), cr);
                    } else {
                        if (g_hover == (ControlId)(CTL_CURVE_PRESET_0 + i)) FillRoundRect(g, cr.Scaled(), S(6.5f), Color(255, 36, 42, 58));
                        DrawTextCenter(g, kCurvePresetName[i], fSub, Color(255, 178, 188, 208), cr);
                    }
                }
                DrawCurveEditor(g, g_L.curveGraph);
                {
                    const wchar_t* ptNames[5] = { L"黑位", L"阴影", L"中间调", L"高光", L"峰值" };
                    for (int i = 0; i < 5; i++) {
                        RectL lr = { g_L.curveGraph.x + g_L.curveGraph.w * (float)i / 4.0f - 24.0f,
                                     g_L.curveGraph.y + g_L.curveGraph.h + 3.0f, 48.0f, 16.0f };
                        DrawTextCenter(g, ptNames[i], fBadge, Color(255, 132, 146, 168), lr);
                    }
                }

                // Card B: white balance (centre-zero sliders)
                const RectL& wb = g_L.cardPostWb;
                const float wix = wb.x + 16.0f;
                const float wrx = wb.x + wb.w - 16.0f;
                drawCard(wb, L"白平衡");
                DrawTextRight(g, L"能量守恒 · 保持灰阶亮度", fSub, Color(255, 126, 138, 160),
                              wb.x + 120.0f, wb.y + 12.0f, wb.w - 136.0f, 20.0f);

                const float wb1Y = g_L.sliderWbTemp.y - 18.0f;
                if (g_cfg.whiteBalanceTemp > 0) swprintf_s(valBuf, L"+%d", g_cfg.whiteBalanceTemp);
                else swprintf_s(valBuf, L"%d", g_cfg.whiteBalanceTemp);
                DrawTextLeft(g, L"色温", fLabel, Color(255, 210, 218, 234), wix, wb1Y, 52.0f, 18.0f);
                DrawTextLeft(g, L"负=冷蓝 · 正=暖金", fSub, Color(255, 126, 138, 160),
                             wix + 50.0f, wb1Y, (std::max)(80.0f, wrx - 66.0f - (wix + 50.0f)), 18.0f, true);
                RectL wbPill = { wrx - 58.0f, wb1Y - 1.0f, 58.0f, 20.0f };
                FillRoundRect(g, wbPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), wbPill);
                DrawSlider(g, g_L.sliderWbTemp, (g_cfg.whiteBalanceTemp + 50.0f) / 100.0f, dimPost,
                           g_hover == CTL_SLIDER_WB_TEMP, g_drag == CTL_SLIDER_WB_TEMP, true);

                const float wb2Y = g_L.sliderWbTint.y - 18.0f;
                if (g_cfg.whiteBalanceTint > 0) swprintf_s(valBuf, L"+%d", g_cfg.whiteBalanceTint);
                else swprintf_s(valBuf, L"%d", g_cfg.whiteBalanceTint);
                DrawTextLeft(g, L"色调", fLabel, Color(255, 210, 218, 234), wix, wb2Y, 52.0f, 18.0f);
                DrawTextLeft(g, L"负=偏绿 · 正=偏品红", fSub, Color(255, 126, 138, 160),
                             wix + 50.0f, wb2Y, (std::max)(80.0f, wrx - 66.0f - (wix + 50.0f)), 18.0f, true);
                RectL wtPill = { wrx - 58.0f, wb2Y - 1.0f, 58.0f, 20.0f };
                FillRoundRect(g, wtPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), wtPill);
                DrawSlider(g, g_L.sliderWbTint, (g_cfg.whiteBalanceTint + 50.0f) / 100.0f, dimPost,
                           g_hover == CTL_SLIDER_WB_TINT, g_drag == CTL_SLIDER_WB_TINT, true);

                // Card C: selective HDR bloom
                const RectL& bl = g_L.cardPostBloom;
                const float bix = bl.x + 16.0f;
                const float brx = bl.x + bl.w - 16.0f;
                drawCard(bl, L"高光泛光 (Bloom)");
                DrawTextRight(g, L"仅让超过阈值的高光柔和溢出", fSub, Color(255, 126, 138, 160),
                              bl.x + 150.0f, bl.y + 12.0f, bl.w - 166.0f, 20.0f);

                const float bsY = g_L.sliderBloomStrength.y - 16.0f;
                DrawTextLeft(g, L"泛光强度", fSub, Color(255, 206, 215, 232), bix, bsY, 120.0f, 16.0f);
                swprintf_s(valBuf, L"%d%%", g_cfg.bloomStrength);
                RectL bsPill = { brx - 60.0f, bsY - 2.0f, 60.0f, 18.0f };
                FillRoundRect(g, bsPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), bsPill);
                DrawSlider(g, g_L.sliderBloomStrength, g_cfg.bloomStrength / 100.0f, dimPost,
                           g_hover == CTL_SLIDER_BLOOM_STRENGTH, g_drag == CTL_SLIDER_BLOOM_STRENGTH);

                const float btY = g_L.sliderBloomThreshold.y - 16.0f;
                DrawTextLeft(g, L"起效阈值", fSub, Color(255, 206, 215, 232), bix, btY, 120.0f, 16.0f);
                swprintf_s(valBuf, L"%.2f×", g_cfg.bloomThreshold / 100.0);
                RectL btPill = { brx - 60.0f, btY - 2.0f, 60.0f, 18.0f };
                FillRoundRect(g, btPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), btPill);
                DrawSlider(g, g_L.sliderBloomThreshold, (g_cfg.bloomThreshold - 100.0f) / 200.0f, dimPost,
                           g_hover == CTL_SLIDER_BLOOM_THRESHOLD, g_drag == CTL_SLIDER_BLOOM_THRESHOLD);

                const float brY = g_L.sliderBloomRadius.y - 16.0f;
                DrawTextLeft(g, L"光晕半径", fSub, Color(255, 206, 215, 232), bix, brY, 120.0f, 16.0f);
                swprintf_s(valBuf, L"%d%%", g_cfg.bloomRadius);
                RectL brPill = { brx - 60.0f, brY - 2.0f, 60.0f, 18.0f };
                FillRoundRect(g, brPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                DrawTextCenter(g, valBuf, fValue, Color(255, 228, 236, 248), brPill);
                DrawSlider(g, g_L.sliderBloomRadius, (g_cfg.bloomRadius - 10.0f) / 90.0f, dimPost,
                           g_hover == CTL_SLIDER_BLOOM_RADIUS, g_drag == CTL_SLIDER_BLOOM_RADIUS);
            }
        }

        if (g_activeTab == 2) {
            EnsureRegions();
            EnsureBrushLoaded();
            if (g_regionView == RVIEW_MASK_EDIT && g_maskTarget == MTARGET_LAYER && g_cfg.regions.empty()) {
                ReturnToMaskListView();
            }
            ComputeStudioLayout();
            const int rn = RegionCount();
            const HdrRegion fallbackReg;
            const HdrRegion& ar = (rn > 0 && g_activeRegion >= 0 && g_activeRegion < rn)
                                ? g_cfg.regions[g_activeRegion] : fallbackReg;
            wchar_t buf[160];

            // ===== Left Column: Pure Giant 16:9 Live Canvas Workspace =====
            drawCard(g_R.cardCanvas, L"");
            {
                const RectL& hdr = g_R.canvasHeader;
                std::wstring ctxTitle;
                if (g_regionView == RVIEW_MASK_LIST) {
                    if (rn == 0 && !MaskHasInk(g_brushMask)) {
                        ctxTitle = L"蒙版总览  ·  暂无蒙版";
                    } else {
                        swprintf_s(buf, L"蒙版总览  ·  共 %d 个几何/范围蒙版", rn);
                        ctxTitle = buf;
                    }
                } else if (g_maskTarget == MTARGET_BRUSH) {
                    const wchar_t* bname = (g_regionTool == TOOL_BRUSH_ERASE) ? L"橡皮擦"
                                         : (g_regionTool == TOOL_BRUSH_SDR ? L"排除笔" : L"点亮笔");
                    ctxTitle = std::wstring(L"正在编辑：画笔蒙版  ·  ") + bname;
                } else if (g_maskTarget == MTARGET_WAND) {
                    ctxTitle = L"正在编辑：魔棒智能选区";
                } else {
                    swprintf_s(buf, L"正在编辑：蒙版 %d  ·  %s", g_activeRegion + 1, MaskKindDisplayName(ar).c_str());
                    ctxTitle = buf;
                }
                DrawTextLeft(g, ctxTitle, fLabelBold, Color(255, 224, 232, 246),
                             hdr.x, hdr.y, hdr.w - 130.0f, hdr.h, true);

                // Subtle right-aligned status pill on canvas header
                if (g_regionView == RVIEW_MASK_EDIT && g_maskTarget == MTARGET_LAYER && rn > 0) {
                    if (!ar.visible) {
                        RectL pill = { hdr.x + hdr.w - 64.0f, hdr.y + 3.0f, 64.0f, 18.0f };
                        FillRoundRect(g, pill.Scaled(), S(9.0f), Color(48, 220, 88, 88));
                        DrawTextCenter(g, L"已隐藏", fBadge, Color(255, 248, 172, 172), pill);
                    } else if (ar.inverted) {
                        RectL pill = { hdr.x + hdr.w - 64.0f, hdr.y + 3.0f, 64.0f, 18.0f };
                        FillRoundRect(g, pill.Scaled(), S(9.0f), Color(48, 56, 218, 242));
                        DrawTextCenter(g, L"已反相", fBadge, Color(255, 130, 238, 252), pill);
                    }
                } else if (g_regionView == RVIEW_MASK_LIST) {
                    DrawTextRight(g, L"快捷键 K / M / W", fBadge, Color(255, 118, 130, 152),
                                  hdr.x + hdr.w - 130.0f, hdr.y, 130.0f, hdr.h);
                }
            }

            DrawRegionCanvas(g);
            const wchar_t* screenBtnLabel = g_eyedropperActive ? L"全屏吸管"
                                          : (IsWandTool() ? L"全屏魔棒"
                                          : (IsBrushTool() ? L"全屏涂抹" : L"全屏绘制"));
            DrawButton(g, g_R.btnScreenDraw, screenBtnLabel, fSub, true, g_hover == CTL_BTN_SCREEN_DRAW);
            DrawButton(g, g_R.btnGrabDesktop, L"抓桌面", fSub, false, g_hover == CTL_BTN_GRAB_DESKTOP);
            DrawToggleChip(g, g_R.chipShowBg, L"显示底图", fSub, g_showCanvasBg, g_hover == CTL_CHIP_SHOW_BG);
            DrawToggleChip(g, g_R.chipShowOverlay, L"显示叠加", fSub, g_uiPrefs.showOverlay, g_hover == CTL_CHIP_SHOW_OVERLAY);
            DrawToggleChip(g, g_R.chipBorder, L"壁纸框线", fSub, g_cfg.regionShowBorder, g_hover == CTL_REG_BORDER);
            {
                const bool hasAny = (rn > 0 || MaskHasInk(g_brushMask) || g_cfg.regionBrushEnabled);
                const bool hov = (hasAny && g_hover == CTL_BTN_RESET_REGION);
                const RectF rf = g_R.btnResetRegion.Scaled();
                if (!hasAny) {
                    FillRoundRect(g, rf, S(7.5f), Color(255, 26, 30, 40));
                    StrokeRoundRect(g, rf, S(7.5f), Color(255, 40, 46, 60), S(1.0f));
                    DrawTextCenter(g, L"清空蒙版", fSub, Color(255, 96, 106, 126), g_R.btnResetRegion);
                } else {
                    FillRoundRect(g, rf, S(7.5f), hov ? Color(210, 210, 62, 62) : Color(48, 220, 68, 68));
                    StrokeRoundRect(g, rf, S(7.5f), hov ? Color(255, 240, 96, 96) : Color(130, 220, 78, 78), S(1.0f));
                    DrawTextCenter(g, L"清空蒙版", fSub, hov ? Color(255, 255, 255, 255) : Color(255, 248, 176, 176), g_R.btnResetRegion);
                }
            }

            // ===== Right Card 1: Compact Master Switch & Default Background =====
            drawCard(g_R.cardMaster, L"");
            const float mIx = g_R.cardMaster.x + 14.0f;
            const float mIw = g_R.cardMaster.w - 28.0f;
            DrawTextLeft(g, L"启用自定义区域 HDR", fLabelBold, Color(255, 242, 246, 252),
                         mIx, g_R.cardMaster.y + 10.0f, mIw - 54.0f, 24.0f, true);
            DrawToggleSwitch(g, g_R.toggleRegion, g_cfg.regionEnabled, g_hover == CTL_TOGGLE_REGION);

            DrawTextLeft(g, L"未选中区域的默认画面", fBadge, Color(255, 138, 150, 172),
                         mIx, g_R.cardMaster.y + 39.0f, mIw, 16.0f, true);
            FillRoundRect(g, g_R.baseSeg.Scaled(), S(7.5f), Color(255, 19, 22, 30));
            StrokeRoundRect(g, g_R.baseSeg.Scaled(), S(7.5f), Color(255, 42, 49, 66), S(1.0f));
            {
                const bool sdrSel = !g_cfg.regionBaseHdr;
                if (sdrSel) {
                    FillRoundRect(g, g_R.baseSdr.Scaled(), S(6.0f), Color(255, 48, 58, 78));
                    StrokeRoundRect(g, g_R.baseSdr.Scaled(), S(6.0f), Color(255, 80, 96, 126), S(1.0f));
                    DrawTextCenter(g, L"保持原生 SDR", fValue, Color(255, 244, 247, 252), g_R.baseSdr);
                } else {
                    if (g_hover == CTL_REG_BASE_SDR) FillRoundRect(g, g_R.baseSdr.Scaled(), S(6.0f), Color(255, 32, 38, 52));
                    DrawTextCenter(g, L"保持原生 SDR", fSub, Color(255, 152, 164, 186), g_R.baseSdr);
                }
                if (!sdrSel) {
                    FillRoundRect(g, g_R.baseHdr.Scaled(), S(6.0f), Color(255, 118, 185, 0));
                    DrawTextCenter(g, L"全屏开启 HDR", fValue, Color(255, 14, 18, 10), g_R.baseHdr);
                } else {
                    if (g_hover == CTL_REG_BASE_HDR) FillRoundRect(g, g_R.baseHdr.Scaled(), S(6.0f), Color(255, 32, 38, 52));
                    DrawTextCenter(g, L"全屏开启 HDR", fSub, Color(255, 152, 164, 186), g_R.baseHdr);
                }
            }

            // ===== Right Card 2: Two-Level Hierarchical Mask Panel =====
            drawCard(g_R.cardInspector, L"");
            const float ix = g_R.cardInspector.x + 14.0f;
            const float iw = g_R.cardInspector.w - 28.0f;
            Pen rDiv(Color(255, 39, 45, 60), S(1.0f));

            if (g_regionView == RVIEW_MASK_LIST) {
                // ---------------- LEVEL 1: MASK LAYER LIST ----------------
                DrawTextLeft(g, L"蒙版", fSection, Color(255, 236, 242, 252),
                             ix, g_R.cardInspector.y + 10.0f, 120.0f, 22.0f);
                swprintf_s(buf, L"%d / %d", rn, kMaxRegions);
                DrawTextRight(g, buf, fBadge, Color(255, 134, 146, 168),
                              ix + iw - 60.0f, g_R.cardInspector.y + 11.0f, 60.0f, 20.0f);

                // Lightroom-style "+ 创建新蒙版" primary button
                {
                    const RectL& cb = g_R.btnCreateMask;
                    const RectF cbf = cb.Scaled();
                    const bool open = (g_createMenuMode == CMENU_NEW_MASK);
                    const bool hov = (g_hover == CTL_BTN_CREATE_MASK);
                    FillRoundRect(g, cbf, S(8.5f),
                                  open ? Color(255, 44, 58, 38) : (hov ? Color(255, 42, 50, 68) : Color(255, 34, 40, 54)));
                    StrokeRoundRect(g, cbf, S(8.5f),
                                    open ? Color(220, 118, 185, 0) : (hov ? Color(255, 92, 112, 146) : Color(255, 58, 68, 90)),
                                    S(1.1f));
                    // Circular '+' icon badge on left
                    const float plusD = S(19.0f);
                    const float px = cbf.X + S(10.0f);
                    const float py = cbf.Y + (cbf.Height - plusD) * 0.5f;
                    SolidBrush plusBg(Color(255, 118, 185, 0));
                    g.FillEllipse(&plusBg, px, py, plusD, plusD);
                    Pen plusPen(Color(255, 14, 18, 10), S(2.0f));
                    const float pcx = px + plusD * 0.5f, pcy = py + plusD * 0.5f, pr = S(4.2f);
                    g.DrawLine(&plusPen, pcx - pr, pcy, pcx + pr, pcy);
                    g.DrawLine(&plusPen, pcx, pcy - pr, pcx, pcy + pr);
                    DrawTextLeft(g, L"创建新蒙版", fLabelBold, Color(255, 240, 244, 252),
                                 cb.x + 38.0f, cb.y, cb.w - 64.0f, cb.h);
                    DrawTextRight(g, open ? L"▴" : L"▾", fLabel, Color(255, 168, 180, 202),
                                  cb.x + cb.w - 28.0f, cb.y, 18.0f, cb.h);
                }

                // Scrollable hierarchical mask tree
                {
                    RectF vp = g_R.scrollViewport.Scaled();
                    g.SetClip(vp);

                    if (rn == 0) {
                        const RectL& eb = g_R.emptyMaskBox;
                        FillRoundRect(g, eb.Scaled(), S(8.0f), Color(255, 20, 24, 33));
                        Pen dashPen(Color(255, 52, 62, 84), S(1.0f));
                        dashPen.SetDashStyle(DashStyleDash);
                        GraphicsPath ep;
                        AddRoundedRect(ep, eb.Scaled(), S(8.0f));
                        g.DrawPath(&dashPen, &ep);
                        DrawTextCenter(g, L"暂无几何 / 范围蒙版", fSub, Color(255, 168, 178, 200),
                                       RectL{ eb.x, eb.y + 10.0f, eb.w, 20.0f });
                        DrawTextCenter(g, L"点击上方「+ 创建新蒙版」添加", fBadge, Color(255, 118, 130, 152),
                                       RectL{ eb.x, eb.y + 31.0f, eb.w, 18.0f });
                    }

                    for (int i = 0; i < rn; ++i) {
                        const RectL& rr = g_R.layerRow[i];
                        if (rr.y + rr.h < g_R.scrollViewport.y - 4.0f || rr.y > g_R.scrollViewport.y + g_R.scrollViewport.h + 4.0f) continue;
                        const HdrRegion& r = g_cfg.regions[i];
                        const bool sel = (i == g_activeRegion);
                        const bool hov = (g_hover == (ControlId)(CTL_LAYER_0 + i)
                                       || g_hover == (ControlId)(CTL_LAYER_EDIT_0 + i)
                                       || g_hover == (ControlId)(CTL_LAYER_EYE_0 + i)
                                       || g_hover == (ControlId)(CTL_LAYER_DEL_0 + i));
                        const Color mc = ModeColor(r.mode);
                        if (sel) {
                            FillRoundRect(g, rr.Scaled(), S(8.0f), Color(255, 34, 42, 56));
                            StrokeRoundRect(g, rr.Scaled(), S(8.0f), Color(220, mc.GetR(), mc.GetG(), mc.GetB()), S(1.3f));
                        } else {
                            FillRoundRect(g, rr.Scaled(), S(8.0f), hov ? Color(255, 36, 42, 56) : Color(255, 21, 25, 34));
                            StrokeRoundRect(g, rr.Scaled(), S(8.0f), Color(255, 44, 52, 68), S(1.0f));
                        }

                        // Left live B&W mask thumbnail
                        DrawMaskThumb(g, g_R.layerThumb[i], r, sel);

                        // Middle 2-line parent/child hierarchy text
                        const float textX = rr.x + 56.0f;
                        const float textW = (std::max)(40.0f, g_R.layerEye[i].x - textX - 4.0f);
                        swprintf_s(buf, L"蒙版 %d%s", i + 1, r.inverted ? L" · 反相" : L"");
                        DrawTextLeft(g, buf, sel ? fLabelBold : fLabel,
                                     r.visible ? Color(255, 240, 244, 252) : Color(255, 130, 140, 160),
                                     textX, rr.y + 6.0f, textW, 20.0f, true);

                        std::wstring sub;
                        const std::wstring kindName = MaskKindDisplayName(r);
                        if (r.mode == 0) {
                            swprintf_s(buf, L"↳ %s · HDR %d%%", kindName.c_str(), (int)std::lround(r.strength));
                        } else if (r.mode == 1) {
                            swprintf_s(buf, L"↳ %s · 排除 %d%%", kindName.c_str(), (int)std::lround(r.strength));
                        } else {
                            swprintf_s(buf, L"↳ %s · 压暗 %d%%", kindName.c_str(), (int)std::lround(r.strength));
                        }
                        sub = buf;
                        DrawTextLeft(g, sub, fBadge,
                                     r.visible ? Color(255, 152, 166, 190) : Color(255, 102, 112, 132),
                                     textX, rr.y + 27.0f, textW, 18.0f, true);

                        // Eye toggle + Drill-down "编辑 ›" pill + Per-row "×" delete button
                        DrawEyeIcon(g, g_R.layerEye[i], r.visible, g_hover == (ControlId)(CTL_LAYER_EYE_0 + i));
                        const bool edHov = (g_hover == (ControlId)(CTL_LAYER_EDIT_0 + i));
                        FillRoundRect(g, g_R.layerEdit[i].Scaled(), S(6.0f),
                                      edHov ? Color(255, 58, 70, 92) : Color(255, 34, 40, 54));
                        StrokeRoundRect(g, g_R.layerEdit[i].Scaled(), S(6.0f),
                                        edHov ? Color(255, 118, 185, 0) : Color(255, 54, 64, 86), S(1.0f));
                        DrawTextCenter(g, L"编辑 ›", fBadge,
                                       edHov ? Color(255, 248, 250, 255) : Color(255, 196, 208, 228), g_R.layerEdit[i]);

                        const bool delHov = (g_hover == (ControlId)(CTL_LAYER_DEL_0 + i));
                        FillRoundRect(g, g_R.layerDel[i].Scaled(), S(5.5f),
                                      delHov ? Color(220, 216, 66, 66) : Color(255, 34, 40, 54));
                        StrokeRoundRect(g, g_R.layerDel[i].Scaled(), S(5.5f),
                                        delHov ? Color(255, 245, 102, 102) : Color(255, 54, 64, 86), S(1.0f));
                        DrawTextCenter(g, L"×", fValue,
                                       delHov ? Color(255, 255, 255, 255) : Color(255, 186, 196, 216), g_R.layerDel[i]);
                    }

                    // Subtle section divider before Brush/Wand raster mask item
                    DrawTextLeft(g, L"手绘 / 魔棒蒙版", fBadge, Color(255, 120, 132, 156),
                                 g_R.brushDivider.x + 2.0f, g_R.brushDivider.y, g_R.brushDivider.w, g_R.brushDivider.h);

                    // Brush / Magic Wand mask card
                    {
                        const RectL& br = g_R.brushRow;
                        const bool bhov = (g_hover == CTL_BRUSH_ROW || g_hover == CTL_BRUSH_EDIT
                                        || g_hover == CTL_BRUSH_EYE || g_hover == CTL_BRUSH_DEL);
                        const bool hasInk = MaskHasInk(g_brushMask);
                        FillRoundRect(g, br.Scaled(), S(8.0f), bhov ? Color(255, 36, 42, 56) : Color(255, 21, 25, 34));
                        StrokeRoundRect(g, br.Scaled(), S(8.0f),
                                        g_cfg.regionBrushEnabled ? Color(170, 118, 185, 0) : Color(255, 44, 52, 68), S(1.0f));

                        // Miniature brush mask preview thumb
                        const RectF btf = g_R.brushThumb.Scaled();
                        FillRoundRect(g, btf, S(4.0f), Color(255, 11, 14, 20));
                        if (hasInk) {
                            GraphicsPath bclip;
                            AddRoundedRect(bclip, btf, S(4.0f));
                            g.SetClip(&bclip, CombineModeIntersect);
                            PaintMaskPreview(g, btf, g_brushMask, g_cfg.regionBrushEnabled ? 1.0f : 0.45f);
                            g.SetClip(vp);
                        } else {
                            DrawCreateMenuIcon(g, g_R.brushThumb.x + 14.0f, g_R.brushThumb.y + 6.0f, MASK_CREATE_BRUSH);
                        }
                        StrokeRoundRect(g, btf, S(4.0f), Color(255, 62, 72, 94), S(1.0f));

                        const float textX = br.x + 56.0f;
                        const float textW = (std::max)(40.0f, g_R.brushEye.x - textX - 4.0f);
                        DrawTextLeft(g, L"画笔 / 魔棒蒙版", fLabel,
                                     g_cfg.regionBrushEnabled ? Color(255, 240, 244, 252) : Color(255, 146, 158, 180),
                                     textX, br.y + 6.0f, textW, 20.0f, true);
                        if (hasInk) {
                            swprintf_s(buf, L"↳ 点亮 %d%% · 排除 %d%%", g_cfg.regionBrushStrength, g_cfg.regionBrushExcludeStrength);
                        } else {
                            swprintf_s(buf, L"↳ 尚未涂抹或魔棒点选");
                        }
                        DrawTextLeft(g, buf, fBadge, Color(255, 138, 152, 176), textX, br.y + 27.0f, textW, 18.0f, true);

                        DrawEyeIcon(g, g_R.brushEye, g_cfg.regionBrushEnabled, g_hover == CTL_BRUSH_EYE);
                        const bool edHov = (g_hover == CTL_BRUSH_EDIT);
                        FillRoundRect(g, g_R.brushEdit.Scaled(), S(6.0f),
                                      edHov ? Color(255, 58, 70, 92) : Color(255, 34, 40, 54));
                        StrokeRoundRect(g, g_R.brushEdit.Scaled(), S(6.0f),
                                        edHov ? Color(255, 118, 185, 0) : Color(255, 54, 64, 86), S(1.0f));
                        DrawTextCenter(g, L"编辑 ›", fBadge,
                                       edHov ? Color(255, 248, 250, 255) : Color(255, 196, 208, 228), g_R.brushEdit);

                        const bool bDelDis = (!hasInk && !g_cfg.regionBrushEnabled);
                        const bool bDelHov = (!bDelDis && g_hover == CTL_BRUSH_DEL);
                        FillRoundRect(g, g_R.brushDel.Scaled(), S(5.5f),
                                      bDelDis ? Color(255, 24, 28, 38)
                                              : (bDelHov ? Color(220, 216, 66, 66) : Color(255, 34, 40, 54)));
                        StrokeRoundRect(g, g_R.brushDel.Scaled(), S(5.5f),
                                        bDelDis ? Color(255, 38, 44, 58)
                                                : (bDelHov ? Color(255, 245, 102, 102) : Color(255, 54, 64, 86)), S(1.0f));
                        DrawTextCenter(g, L"×", fValue,
                                       bDelDis ? Color(255, 86, 94, 112)
                                               : (bDelHov ? Color(255, 255, 255, 255) : Color(255, 186, 196, 216)), g_R.brushDel);
                    }

                    g.ResetClip();
                    DrawScrollBar(g, g_R.scrollTrack, g_inspScrollY, g_inspMaxScrollY, g_R.scrollViewport.h);
                }

                // Sticky Bottom Layer Actions (Duplicate / Up / Down / Delete)
                g.DrawLine(&rDiv, S(ix), S(g_R.btnDupLayer.y - 6.0f), S(ix + iw), S(g_R.btnDupLayer.y - 6.0f));
                DrawButton(g, g_R.btnDupLayer,  L"复制",   fSub, false, g_hover == CTL_BTN_DUP_LAYER,  rn == 0 || rn >= kMaxRegions);
                DrawButton(g, g_R.btnLayerUp,   L"上移 ↑", fSub, false, g_hover == CTL_BTN_LAYER_UP,   rn <= 1 || g_activeRegion >= rn - 1);
                DrawButton(g, g_R.btnLayerDown, L"下移 ↓", fSub, false, g_hover == CTL_BTN_LAYER_DOWN, rn <= 1 || g_activeRegion <= 0);
                {
                    const bool delDis = (rn <= 0);
                    const bool delHov = (!delDis && g_hover == CTL_BTN_DEL_LAYER);
                    const RectF drf = g_R.btnDelLayer.Scaled();
                    if (delDis) {
                        FillRoundRect(g, drf, S(7.5f), Color(255, 26, 30, 40));
                        StrokeRoundRect(g, drf, S(7.5f), Color(255, 40, 46, 60), S(1.0f));
                        DrawTextCenter(g, L"删除", fSub, Color(255, 96, 106, 126), g_R.btnDelLayer);
                    } else {
                        FillRoundRect(g, drf, S(7.5f), delHov ? Color(210, 210, 62, 62) : Color(55, 220, 68, 68));
                        StrokeRoundRect(g, drf, S(7.5f), delHov ? Color(255, 240, 96, 96) : Color(140, 220, 78, 78), S(1.0f));
                        DrawTextCenter(g, L"删除", fSub, delHov ? Color(255, 255, 255, 255) : Color(255, 248, 168, 168), g_R.btnDelLayer);
                    }
                }
            } else {
                // ---------------- LEVEL 2: MASK EDIT DRILL-DOWN ----------------
                DrawButton(g, g_R.btnBackMasks, L"← 蒙版", fSub, false, g_hover == CTL_BTN_BACK_MASKS);

                if (g_maskTarget == MTARGET_LAYER) {
                    swprintf_s(buf, L"蒙版 %d", g_activeRegion + 1);
                    DrawTextLeft(g, buf, fSection, Color(255, 240, 244, 252),
                                 g_R.editTitleRect.x, g_R.editTitleRect.y, g_R.editTitleRect.w, g_R.editTitleRect.h, true);

                    // Lightroom-style "☑ 反相" checkbox + "复位" button
                    {
                        const RectL& cr = g_R.chkInvert;
                        const bool hov = (g_hover == CTL_TOGGLE_INVERT);
                        if (hov) FillRoundRect(g, cr.Scaled(), S(5.5f), Color(255, 38, 46, 62));
                        RectL box = { cr.x + 2.0f, cr.y + 5.0f, 14.0f, 14.0f };
                        FillRoundRect(g, box.Scaled(), S(3.5f),
                                      ar.inverted ? Color(255, 118, 185, 0) : Color(255, 20, 24, 34));
                        StrokeRoundRect(g, box.Scaled(), S(3.5f),
                                        ar.inverted ? Color(255, 148, 222, 32) : Color(255, 86, 98, 122), S(1.1f));
                        if (ar.inverted) {
                            Pen ck(Color(255, 14, 18, 10), S(1.8f));
                            g.DrawLine(&ck, S(box.x + 3.0f), S(box.y + 7.2f), S(box.x + 6.0f), S(box.y + 10.2f));
                            g.DrawLine(&ck, S(box.x + 6.0f), S(box.y + 10.2f), S(box.x + 11.2f), S(box.y + 4.0f));
                        }
                        DrawTextLeft(g, L"反相", fSub,
                                     ar.inverted ? Color(255, 238, 244, 252) : Color(255, 178, 190, 210),
                                     cr.x + 20.0f, cr.y, cr.w - 20.0f, cr.h);
                    }
                    DrawButton(g, g_R.btnResetLayer, L"复位", fSub, false, g_hover == CTL_BTN_RESET_LAYER);

                    // Compact shape switcher dropdown + eye toggle
                    {
                        const RectL& sm = g_R.btnShapeMenu;
                        const bool open = (g_createMenuMode == CMENU_CHANGE_SHAPE);
                        const bool hov = (g_hover == CTL_BTN_SHAPE_MENU);
                        FillRoundRect(g, sm.Scaled(), S(6.5f),
                                      open ? Color(255, 42, 52, 68) : (hov ? Color(255, 38, 45, 60) : Color(255, 22, 26, 36)));
                        StrokeRoundRect(g, sm.Scaled(), S(6.5f),
                                        open ? Color(200, 118, 185, 0) : Color(255, 52, 62, 82), S(1.0f));
                        swprintf_s(buf, L"形状：%s", MaskKindDisplayName(ar).c_str());
                        DrawTextLeft(g, buf, fSub, Color(255, 220, 228, 242), sm.x + 10.0f, sm.y, sm.w - 28.0f, sm.h, true);
                        DrawTextRight(g, open ? L"▴" : L"▾", fSub, Color(255, 158, 170, 192), sm.x + sm.w - 22.0f, sm.y, 14.0f, sm.h);
                    }
                    DrawEyeIcon(g, g_R.btnEditEye, ar.visible, g_hover == CTL_EDIT_EYE);
                } else if (g_maskTarget == MTARGET_BRUSH) {
                    const bool isErase = (g_regionTool == TOOL_BRUSH_ERASE);
                    const bool isSdr   = (g_regionTool == TOOL_BRUSH_SDR);
                    DrawTextLeft(g, L"画笔蒙版", fSection, Color(255, 240, 244, 252),
                                 g_R.editTitleRect.x, g_R.editTitleRect.y, g_R.editTitleRect.w, g_R.editTitleRect.h, true);
                    if (!isErase) {
                        DrawButton(g, g_R.btnClearChannel, isSdr ? L"清空排除" : L"清空点亮", fBadge, false,
                                   g_hover == CTL_BTN_CLEAR_BRUSH_CHANNEL);
                    }
                    DrawButton(g, g_R.btnClearAll, isErase ? L"清空全部笔迹" : L"清空全部", fBadge, false,
                               g_hover == CTL_BTN_CLEAR_BRUSH_ALL);

                    // 3-way brush sub-tool segmented bar
                    FillRoundRect(g, g_R.brushModeSeg.Scaled(), S(7.5f), Color(255, 19, 22, 30));
                    StrokeRoundRect(g, g_R.brushModeSeg.Scaled(), S(7.5f), Color(255, 42, 49, 66), S(1.0f));
                    const wchar_t* bNames[3] = { L"点亮笔", L"排除笔", L"橡皮" };
                    for (int i = 0; i < 3; ++i) {
                        const bool sel = (g_brushMode == i);
                        const bool hov = (g_hover == (ControlId)(CTL_BRUSH_MODE_0 + i));
                        if (sel) {
                            Color ac = (i == 1) ? Color(255, 245, 158, 11)
                                     : (i == 2 ? Color(255, 212, 220, 236) : Color(255, 118, 185, 0));
                            FillRoundRect(g, g_R.brushModeOpt[i].Scaled(), S(6.0f), ac);
                            DrawTextCenter(g, bNames[i], fValue, Color(255, 14, 18, 10), g_R.brushModeOpt[i]);
                        } else {
                            if (hov) FillRoundRect(g, g_R.brushModeOpt[i].Scaled(), S(6.0f), Color(255, 36, 42, 58));
                            DrawTextCenter(g, bNames[i], fSub, Color(255, 178, 188, 208), g_R.brushModeOpt[i]);
                        }
                    }
                } else { // MTARGET_WAND
                    DrawTextLeft(g, L"魔棒选区", fSection, Color(255, 240, 244, 252),
                                 g_R.editTitleRect.x, g_R.editTitleRect.y, g_R.editTitleRect.w, g_R.editTitleRect.h, true);
                    DrawButton(g, g_R.btnWandUndo, L"撤销", fBadge, false, g_hover == CTL_BTN_WAND_UNDO, g_canvasMaskUndo.empty());
                    DrawButton(g, g_R.btnClearAll, L"清空", fBadge, false, g_hover == CTL_BTN_CLEAR_BRUSH_ALL);
                    DrawButton(g, g_R.btnSwitchBrushWand, L"画笔精修 ›", fSub, false, g_hover == CTL_BTN_SWITCH_TO_BRUSH);
                    DrawTextRight(g, L"启用蒙版", fSub, Color(255, 182, 194, 214),
                                  g_R.brushSwitch.x - 66.0f, g_R.brushSwitch.y, 60.0f, g_R.brushSwitch.h);
                    DrawToggleSwitch(g, g_R.brushSwitch, g_cfg.regionBrushEnabled, g_hover == CTL_TOGGLE_BRUSH_ENABLED);
                }

                g.DrawLine(&rDiv, S(ix), S(g_R.scrollViewport.y - 2.0f), S(ix + iw), S(g_R.scrollViewport.y - 2.0f));

                // Scrollable Level 2 Body (clipped cleanly inside scrollViewport)
                {
                    RectF vp = g_R.scrollViewport.Scaled();
                    g.SetClip(vp);

                    if (g_maskTarget == MTARGET_LAYER) {
                        // ---- Section 1: 效果与羽化 ----
                        DrawCollapsibleHeader(g, g_R.secEffectHdr, L"效果与羽化", fLabelBold,
                                              g_secEffectOpen, false, g_hover == CTL_SEC_EFFECT);
                        if (g_secEffectOpen) {
                            FillRoundRect(g, g_R.modeSeg.Scaled(), S(7.5f), Color(255, 19, 22, 30));
                            StrokeRoundRect(g, g_R.modeSeg.Scaled(), S(7.5f), Color(255, 42, 49, 66), S(1.0f));
                            const wchar_t* modeNames[3] = { L"HDR 增强", L"SDR 排除", L"护眼压暗" };
                            for (int i = 0; i < 3; ++i) {
                                const bool sel = (ar.mode == i);
                                const bool hov = (g_hover == (ControlId)(CTL_MODE_0 + i));
                                if (sel) {
                                    FillRoundRect(g, g_R.modeOpt[i].Scaled(), S(6.0f), ModeColor(i));
                                    DrawTextCenter(g, modeNames[i], fValue, Color(255, 14, 18, 10), g_R.modeOpt[i]);
                                } else {
                                    if (hov) FillRoundRect(g, g_R.modeOpt[i].Scaled(), S(6.0f), Color(255, 36, 42, 58));
                                    DrawTextCenter(g, modeNames[i], fSub, Color(255, 178, 188, 208), g_R.modeOpt[i]);
                                }
                            }
                            const wchar_t* sLabel = ar.mode == 0 ? L"HDR 强度" : (ar.mode == 1 ? L"排除强度" : L"压暗幅度");
                            DrawTextLeft(g, sLabel, fLabel, Color(255, 206, 215, 232), g_R.strengthLabel.x, g_R.strengthLabel.y, g_R.strengthLabel.w, g_R.strengthLabel.h);
                            swprintf_s(buf, L"%d%%", (int)std::lround(ar.strength));
                            FillRoundRect(g, g_R.strengthPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                            DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.strengthPill);
                            DrawSlider(g, g_R.sliderStrength, (float)(ar.strength / MaxRegionStrength(ar.mode)), false,
                                       g_hover == CTL_SLIDER_STRENGTH, g_drag == CTL_SLIDER_STRENGTH);

                            DrawTextLeft(g, L"边缘柔和羽化", fLabel, Color(255, 206, 215, 232), g_R.featherLabel.x, g_R.featherLabel.y, g_R.featherLabel.w, g_R.featherLabel.h);
                            swprintf_s(buf, L"%d%%", (int)std::lround(ar.feather));
                            FillRoundRect(g, g_R.featherPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                            DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.featherPill);
                            DrawSlider(g, g_R.sliderFeather, (float)(ar.feather / 20.0), false,
                                       g_hover == CTL_SLIDER_FEATHER, g_drag == CTL_SLIDER_FEATHER);
                        }

                        // ---- Section 2: 形状微调 ----
                        DrawCollapsibleHeader(g, g_R.secShapeHdr, L"形状微调", fLabelBold,
                                              g_secShapeOpen, false, g_hover == CTL_SEC_SHAPE);
                        if (g_secShapeOpen) {
                            if (ar.shape == 0) {
                                DrawTextLeft(g, L"圆角", fSub, Color(255, 206, 215, 232), g_R.radiusLabel.x, g_R.radiusLabel.y, g_R.radiusLabel.w, g_R.radiusLabel.h);
                                swprintf_s(buf, L"%d%%", (int)std::lround(ar.radius));
                                FillRoundRect(g, g_R.radiusPill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.radiusPill);
                                DrawSlider(g, g_R.sliderRadius, (float)(ar.radius / 100.0), false,
                                           g_hover == CTL_SLIDER_RADIUS, g_drag == CTL_SLIDER_RADIUS);

                                DrawTextLeft(g, L"旋转角度", fSub, Color(255, 206, 215, 232), g_R.rotateLabel.x, g_R.rotateLabel.y, g_R.rotateLabel.w, g_R.rotateLabel.h);
                                swprintf_s(buf, L"%d°", (int)std::lround(ar.angle));
                                FillRoundRect(g, g_R.rotatePill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.rotatePill);
                                DrawSlider(g, g_R.sliderAngle, (float)((ar.angle + 180.0) / 360.0), false,
                                           g_hover == CTL_SLIDER_ANGLE, g_drag == CTL_SLIDER_ANGLE, true);
                            } else if (ar.shape == 1) {
                                DrawTextLeft(g, L"旋转角度", fSub, Color(255, 206, 215, 232), g_R.rotateLabel.x, g_R.rotateLabel.y, g_R.rotateLabel.w, g_R.rotateLabel.h);
                                swprintf_s(buf, L"%d°", (int)std::lround(ar.angle));
                                FillRoundRect(g, g_R.rotatePill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.rotatePill);
                                DrawSlider(g, g_R.sliderAngle, (float)((ar.angle + 180.0) / 360.0), false,
                                           g_hover == CTL_SLIDER_ANGLE, g_drag == CTL_SLIDER_ANGLE, true);
                            } else if (ar.shape == 2) {
                                const wchar_t* dirNames[4] = { L"上→下", L"下→上", L"左→右", L"斜45°" };
                                for (int i = 0; i < 4; ++i) DrawButton(g, g_R.gradDir[i], dirNames[i], fSub, false, g_hover == (ControlId)(CTL_GRAD_UP + i));
                                DrawButton(g, g_R.gradInvert, L"反转渐变方向（起点 ↔ 终点）", fSub, false, g_hover == CTL_GRAD_INVERT);
                            } else {
                                const wchar_t* polyNames[3] = { L"三角形", L"菱形", L"六边形" };
                                for (int i = 0; i < 3; ++i) DrawButton(g, g_R.polyQuick[i], polyNames[i], fSub, false, g_hover == (ControlId)(CTL_POLY_TRI + i));
                                DrawButton(g, g_R.btnPolyPick, L"全屏打点绘制", fSub, false, g_hover == CTL_BTN_POLY_PICK);
                                swprintf_s(buf, L"%d/12 顶点", (int)ar.pts.size());
                                DrawTextRight(g, buf, fSub, Color(255, 176, 188, 210), g_R.polyInfo.x, g_R.polyInfo.y, g_R.polyInfo.w, g_R.polyInfo.h);
                            }
                        }

                        // ---- Section 3: 范围限定 ----
                        const bool rangeActive = (ar.lumaMin > 0.5 || ar.hueEnabled);
                        DrawCollapsibleHeader(g, g_R.secRangeHdr, L"范围限定（高光 / 颜色）", fLabelBold,
                                              g_secRangeOpen, rangeActive, g_hover == CTL_SEC_RANGE);
                        if (g_secRangeOpen) {
                            DrawTextLeft(g, L"仅亮部生效 (高光门槛)", fSub, Color(255, 206, 215, 232), g_R.lumaLabel.x, g_R.lumaLabel.y, g_R.lumaLabel.w, g_R.lumaLabel.h);
                            if (ar.lumaMin <= 0.005) swprintf_s(buf, L"关闭");
                            else swprintf_s(buf, L"%d%%", (int)std::lround(ar.lumaMin));
                            FillRoundRect(g, g_R.lumaPill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                            DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.lumaPill);
                            DrawSlider(g, g_R.sliderLuma, (float)(ar.lumaMin / 95.0), false,
                                       g_hover == CTL_SLIDER_LUMA, g_drag == CTL_SLIDER_LUMA);

                            DrawToggleSwitch(g, g_R.hueSwitch, ar.hueEnabled, g_hover == CTL_TOGGLE_HUE);
                            DrawTextLeft(g, L"颜色范围锁定", fSub, Color(255, 206, 215, 232), g_R.hueLabel.x, g_R.hueLabel.y, g_R.hueLabel.w, g_R.hueLabel.h);
                            DrawToggleChip(g, g_R.btnEyedropper, L"吸管", fSub, g_eyedropperActive, g_hover == CTL_BTN_EYEDROPPER);
                            swprintf_s(buf, L"%d°", (int)std::lround(ar.hueCenter));
                            FillRoundRect(g, g_R.huePill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                            DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.huePill);
                            DrawHueBar(g, g_R.rainbowBar, (float)(ar.hueCenter / 360.0), ar.hueEnabled,
                                       g_hover == CTL_SLIDER_HUE_CENTER || g_drag == CTL_SLIDER_HUE_CENTER);

                            DrawTextLeft(g, L"颜色容差范围", fSub, ar.hueEnabled ? Color(255, 206, 215, 232) : Color(255, 110, 120, 140),
                                         g_R.hueRangeLabel.x, g_R.hueRangeLabel.y, g_R.hueRangeLabel.w, g_R.hueRangeLabel.h);
                            swprintf_s(buf, L"±%d°", (int)std::lround(ar.hueRange));
                            FillRoundRect(g, g_R.hueRangePill.Scaled(), S(5.5f), Color(255, 20, 24, 34));
                            DrawTextCenter(g, buf, fValue, ar.hueEnabled ? Color(255, 228, 236, 248) : Color(255, 110, 120, 140), g_R.hueRangePill);
                            DrawSlider(g, g_R.sliderHueRange, (float)((ar.hueRange - 5.0) / 85.0), !ar.hueEnabled,
                                       g_hover == CTL_SLIDER_HUE_RANGE, g_drag == CTL_SLIDER_HUE_RANGE);
                        }

                        // ---- Section 4: 局部调色 ----
                        const bool colorActive = (ar.temp != 0 || ar.contrast != 0 || ar.saturation != 0);
                        DrawCollapsibleHeader(g, g_R.secColorHdr, L"局部调色", fLabelBold,
                                              g_secColorOpen, colorActive, g_hover == CTL_SEC_COLOR);
                        if (g_secColorOpen) {
                            DrawTextLeft(g, L"仅作用于本蒙版区域（全 0 自动跳过）", fBadge, Color(255, 126, 138, 160),
                                         ix, g_R.secColorHdr.y + 32.0f, iw - 6.0f, 18.0f, true);
                            auto drawSignedRow = [&](const wchar_t* title, const wchar_t* hint, int value, const RectL& sl, ControlId id) {
                                if (value > 0) swprintf_s(buf, L"+%d", value);
                                else swprintf_s(buf, L"%d", value);
                                DrawTextLeft(g, title, fLabel, Color(255, 206, 215, 232), sl.x, sl.y - 22.0f, 88.0f, 18.0f);
                                DrawTextLeft(g, hint, fBadge, Color(255, 126, 138, 160), sl.x + 86.0f, sl.y - 22.0f, sl.w - 144.0f, 18.0f, true);
                                RectL pillR = { sl.x + sl.w - 52.0f, sl.y - 23.0f, 52.0f, 20.0f };
                                FillRoundRect(g, pillR.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                                DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), pillR);
                                DrawSlider(g, sl, (value + 50.0f) / 100.0f, false, g_hover == id, g_drag == id, true);
                            };
                            drawSignedRow(L"局部色温", L"冷蓝 ↔ 暖金", ar.temp, g_R.sliderLcTemp, CTL_SLIDER_REG_TEMP);
                            drawSignedRow(L"局部对比度", L"压缩 ↔ 拉大", ar.contrast, g_R.sliderLcContrast, CTL_SLIDER_REG_CONTRAST);
                            drawSignedRow(L"局部饱和度", L"黑白 ↔ 艳丽", ar.saturation, g_R.sliderLcSaturation, CTL_SLIDER_REG_SATURATION);
                            DrawButton(g, g_R.btnResetLc, L"重置本层局部调色", fSub, false, g_hover == CTL_BTN_RESET_REG_COLOR);
                        }
                    } else if (g_maskTarget == MTARGET_BRUSH) {
                        const bool isErase = (g_regionTool == TOOL_BRUSH_ERASE);
                        const bool isSdr   = (g_regionTool == TOOL_BRUSH_SDR);
                        if (!isErase) {
                            DrawTextLeft(g, L"启用画笔蒙版图层", fLabelBold, Color(255, 232, 238, 248),
                                         g_R.brushToggleHit.x, g_R.brushToggleHit.y, g_R.brushToggleHit.w - 54.0f, g_R.brushToggleHit.h);
                            DrawToggleSwitch(g, g_R.brushSwitch, g_cfg.regionBrushEnabled, g_hover == CTL_TOGGLE_BRUSH_ENABLED);
                        } else {
                            DrawTextLeft(g, L"橡皮擦会同时擦除点亮笔迹与排除笔迹", fSub, Color(255, 146, 158, 180),
                                         ix, g_R.brushSizeLabel.y - 24.0f, iw - 6.0f, 18.0f, true);
                        }

                        DrawTextLeft(g, isErase ? L"橡皮大小" : L"笔刷大小", fLabel, Color(255, 204, 214, 230),
                                     g_R.brushSizeLabel.x, g_R.brushSizeLabel.y, g_R.brushSizeLabel.w, g_R.brushSizeLabel.h);
                        swprintf_s(buf, L"%d px", g_brushRadius);
                        FillRoundRect(g, g_R.brushSizePill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                        DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.brushSizePill);
                        DrawSlider(g, g_R.sliderBrushSize, (g_brushRadius - 4) / 116.0f, false,
                                   g_hover == CTL_SLIDER_BRUSH_SIZE, g_drag == CTL_SLIDER_BRUSH_SIZE);

                        DrawTextLeft(g, isErase ? L"边缘柔和度" : L"笔刷柔和度", fLabel, Color(255, 204, 214, 230),
                                     g_R.brushFeatherLabel.x, g_R.brushFeatherLabel.y, g_R.brushFeatherLabel.w, g_R.brushFeatherLabel.h);
                        swprintf_s(buf, L"%d%%", g_brushFeather);
                        FillRoundRect(g, g_R.brushFeatherPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                        DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.brushFeatherPill);
                        DrawSlider(g, g_R.sliderBrushFeather, g_brushFeather / 100.0f, false,
                                   g_hover == CTL_SLIDER_BRUSH_FEATHER, g_drag == CTL_SLIDER_BRUSH_FEATHER);

                        if (g_regionTool == TOOL_BRUSH_HDR) {
                            DrawTextLeft(g, L"点亮笔 HDR 强度 (0–150%)", fLabel, Color(255, 204, 214, 230),
                                         g_R.brushStrengthLabel.x, g_R.brushStrengthLabel.y, g_R.brushStrengthLabel.w, g_R.brushStrengthLabel.h, true);
                            swprintf_s(buf, L"%d%%", g_cfg.regionBrushStrength);
                            FillRoundRect(g, g_R.brushStrengthPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                            DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.brushStrengthPill);
                            DrawSlider(g, g_R.sliderBrushStrength, g_cfg.regionBrushStrength / 150.0f, false,
                                       g_hover == CTL_SLIDER_BRUSH_STRENGTH, g_drag == CTL_SLIDER_BRUSH_STRENGTH);

                            DrawTextLeft(g, L"仅亮部生效 (高光门槛)", fLabel, Color(255, 204, 214, 230),
                                         g_R.brushLumaLabel.x, g_R.brushLumaLabel.y, g_R.brushLumaLabel.w, g_R.brushLumaLabel.h, true);
                            if (g_cfg.regionBrushLumaMin <= 0) swprintf_s(buf, L"关闭");
                            else swprintf_s(buf, L"%d%%", g_cfg.regionBrushLumaMin);
                            FillRoundRect(g, g_R.brushLumaPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                            DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.brushLumaPill);
                            DrawSlider(g, g_R.sliderBrushLuma, g_cfg.regionBrushLumaMin / 95.0f, false,
                                       g_hover == CTL_SLIDER_BRUSH_LUMA, g_drag == CTL_SLIDER_BRUSH_LUMA);
                        } else if (isSdr) {
                            DrawTextLeft(g, L"排除笔强度 (0–100%)", fLabel, Color(255, 204, 214, 230),
                                         g_R.brushStrengthLabel.x, g_R.brushStrengthLabel.y, g_R.brushStrengthLabel.w, g_R.brushStrengthLabel.h, true);
                            swprintf_s(buf, L"%d%%", g_cfg.regionBrushExcludeStrength);
                            FillRoundRect(g, g_R.brushStrengthPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                            DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), g_R.brushStrengthPill);
                            DrawSlider(g, g_R.sliderBrushStrength, g_cfg.regionBrushExcludeStrength / 100.0f, false,
                                       g_hover == CTL_SLIDER_BRUSH_EXCLUDE, g_drag == CTL_SLIDER_BRUSH_EXCLUDE);
                        }

                        DrawButton(g, g_R.btnBrushFullscreen, isErase ? L"进入全屏擦除" : L"进入全屏直接对着壁纸涂抹",
                                   fLabelBold, true, g_hover == CTL_BTN_FULLSCREEN_BRUSH);

                        const RectL& tipBox = g_R.brushTipBox;
                        FillRoundRect(g, tipBox.Scaled(), S(8.0f), Color(255, 20, 24, 34));
                        if (isSdr) {
                            DrawTextLeft(g, L"· 左侧画布左键涂抹排除笔迹，右键擦除", fSub, Color(255, 146, 158, 180), tipBox.x + 10.0f, tipBox.y + 8.0f, tipBox.w - 20.0f, 18.0f, true);
                            DrawTextLeft(g, L"· 拖动「排除笔强度」实时改变 SDR 混合", fSub, Color(255, 146, 158, 180), tipBox.x + 10.0f, tipBox.y + 28.0f, tipBox.w - 20.0f, 18.0f, true);
                            DrawTextLeft(g, L"· 滚轮调大小 · Ctrl+Z 撤销上一步", fSub, Color(255, 146, 158, 180), tipBox.x + 10.0f, tipBox.y + 48.0f, tipBox.w - 20.0f, 18.0f, true);
                        } else if (isErase) {
                            DrawTextLeft(g, L"· 左侧画布左键拖动擦除笔迹", fSub, Color(255, 146, 158, 180), tipBox.x + 10.0f, tipBox.y + 8.0f, tipBox.w - 20.0f, 18.0f, true);
                            DrawTextLeft(g, L"· 鼠标滚轮可随时调整橡皮大小", fSub, Color(255, 146, 158, 180), tipBox.x + 10.0f, tipBox.y + 28.0f, tipBox.w - 20.0f, 18.0f, true);
                            DrawTextLeft(g, L"· 擦除后自动保存，Ctrl+Z 可撤销", fSub, Color(255, 146, 158, 180), tipBox.x + 10.0f, tipBox.y + 48.0f, tipBox.w - 20.0f, 18.0f, true);
                        } else {
                            DrawTextLeft(g, L"· 左侧画布左键涂抹，右键快速擦除", fSub, Color(255, 146, 158, 180), tipBox.x + 10.0f, tipBox.y + 8.0f, tipBox.w - 20.0f, 18.0f, true);
                            DrawTextLeft(g, L"· 鼠标滚轮可随时调整笔刷大小", fSub, Color(255, 146, 158, 180), tipBox.x + 10.0f, tipBox.y + 28.0f, tipBox.w - 20.0f, 18.0f, true);
                            DrawTextLeft(g, L"· 涂抹后自动启用并实时生效", fSub, Color(255, 146, 158, 180), tipBox.x + 10.0f, tipBox.y + 48.0f, tipBox.w - 20.0f, 18.0f, true);
                        }
                    } else { // MTARGET_WAND
                        DrawTextLeft(g, L"填充目标", fSub, Color(255, 156, 168, 190), g_R.wandTargetSeg.x, g_R.wandTargetSeg.y - 18.0f, 160.0f, 17.0f);
                        FillRoundRect(g, g_R.wandTargetSeg.Scaled(), S(7.5f), Color(255, 19, 22, 30));
                        StrokeRoundRect(g, g_R.wandTargetSeg.Scaled(), S(7.5f), Color(255, 42, 49, 66), S(1.0f));
                        if (g_wandTarget == 0) {
                            FillRoundRect(g, g_R.wandTargetHdr.Scaled(), S(6.0f), Color(255, 118, 185, 0));
                            DrawTextCenter(g, L"点亮 HDR", fValue, Color(255, 14, 18, 10), g_R.wandTargetHdr);
                            if (g_hover == CTL_WAND_TARGET_SDR) FillRoundRect(g, g_R.wandTargetSdr.Scaled(), S(6.0f), Color(255, 36, 42, 58));
                            DrawTextCenter(g, L"排除 SDR", fSub, Color(255, 178, 188, 208), g_R.wandTargetSdr);
                        } else {
                            if (g_hover == CTL_WAND_TARGET_HDR) FillRoundRect(g, g_R.wandTargetHdr.Scaled(), S(6.0f), Color(255, 36, 42, 58));
                            DrawTextCenter(g, L"点亮 HDR", fSub, Color(255, 178, 188, 208), g_R.wandTargetHdr);
                            FillRoundRect(g, g_R.wandTargetSdr.Scaled(), S(6.0f), Color(255, 245, 158, 11));
                            DrawTextCenter(g, L"排除 SDR", fValue, Color(255, 14, 18, 10), g_R.wandTargetSdr);
                        }

                        DrawTextLeft(g, L"匹配范围", fSub, Color(255, 156, 168, 190), g_R.wandScopeSeg.x, g_R.wandScopeSeg.y - 18.0f, 160.0f, 17.0f);
                        FillRoundRect(g, g_R.wandScopeSeg.Scaled(), S(7.5f), Color(255, 19, 22, 30));
                        StrokeRoundRect(g, g_R.wandScopeSeg.Scaled(), S(7.5f), Color(255, 42, 49, 66), S(1.0f));
                        if (g_wandContiguous) {
                            FillRoundRect(g, g_R.wandScopeContig.Scaled(), S(6.0f), Color(255, 34, 211, 238));
                            DrawTextCenter(g, L"仅相邻连通", fValue, Color(255, 14, 18, 10), g_R.wandScopeContig);
                            if (g_hover == CTL_WAND_GLOBAL) FillRoundRect(g, g_R.wandScopeGlobal.Scaled(), S(6.0f), Color(255, 36, 42, 58));
                            DrawTextCenter(g, L"全图同色", fSub, Color(255, 178, 188, 208), g_R.wandScopeGlobal);
                        } else {
                            if (g_hover == CTL_WAND_CONTIGUOUS) FillRoundRect(g, g_R.wandScopeContig.Scaled(), S(6.0f), Color(255, 36, 42, 58));
                            DrawTextCenter(g, L"仅相邻连通", fSub, Color(255, 178, 188, 208), g_R.wandScopeContig);
                            FillRoundRect(g, g_R.wandScopeGlobal.Scaled(), S(6.0f), Color(255, 34, 211, 238));
                            DrawTextCenter(g, L"全图同色", fValue, Color(255, 14, 18, 10), g_R.wandScopeGlobal);
                        }

                        DrawTextLeft(g, L"颜色容差 (5–60)", fLabel, Color(255, 204, 214, 230),
                                     g_R.sliderWandTol.x, g_R.sliderWandTol.y - 22.0f, g_R.sliderWandTol.w - 60.0f, 18.0f);
                        swprintf_s(buf, L"%d", g_wandTolerance);
                        RectL tolPill = { g_R.sliderWandTol.x + g_R.sliderWandTol.w - 52.0f, g_R.sliderWandTol.y - 23.0f, 52.0f, 20.0f };
                        FillRoundRect(g, tolPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                        DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), tolPill);
                        DrawSlider(g, g_R.sliderWandTol, (g_wandTolerance - 5) / 55.0f, false,
                                   g_hover == CTL_SLIDER_WAND_TOL, g_drag == CTL_SLIDER_WAND_TOL);

                        DrawTextLeft(g, L"边缘柔化 (0–4 px)", fLabel, Color(255, 204, 214, 230),
                                     g_R.sliderWandFeather.x, g_R.sliderWandFeather.y - 22.0f, g_R.sliderWandFeather.w - 60.0f, 18.0f);
                        if (g_wandFeather <= 0) swprintf_s(buf, L"关闭");
                        else swprintf_s(buf, L"%d px", g_wandFeather);
                        RectL wfPill = { g_R.sliderWandFeather.x + g_R.sliderWandFeather.w - 52.0f, g_R.sliderWandFeather.y - 23.0f, 52.0f, 20.0f };
                        FillRoundRect(g, wfPill.Scaled(), S(6.0f), Color(255, 20, 24, 34));
                        DrawTextCenter(g, buf, fValue, Color(255, 228, 236, 248), wfPill);
                        DrawSlider(g, g_R.sliderWandFeather, g_wandFeather / 4.0f, false,
                                   g_hover == CTL_SLIDER_WAND_FEATHER, g_drag == CTL_SLIDER_WAND_FEATHER);

                        DrawButton(g, g_R.btnWandFullscreen, L"进入全屏对着桌面魔棒点选",
                                   fLabelBold, true, g_hover == CTL_BTN_WAND_FULLSCREEN);

                        const RectL& wTip = g_R.wandTipBox;
                        FillRoundRect(g, wTip.Scaled(), S(8.0f), Color(255, 20, 24, 34));
                        DrawTextLeft(g, L"· 单击左侧壁纸底图，一键按颜色选区", fSub, Color(255, 146, 158, 180), wTip.x + 10.0f, wTip.y + 8.0f, wTip.w - 20.0f, 18.0f, true);
                        DrawTextLeft(g, L"· 选区自动写入画笔蒙版，可叠加多次点选", fSub, Color(255, 146, 158, 180), wTip.x + 10.0f, wTip.y + 28.0f, wTip.w - 20.0f, 18.0f, true);
                        DrawTextLeft(g, L"· 按 Ctrl+Z 或点上方「撤销」回退上一步", fSub, Color(255, 146, 158, 180), wTip.x + 10.0f, wTip.y + 48.0f, wTip.w - 20.0f, 18.0f, true);
                        DrawTextLeft(g, L"· 点上方「画笔精修」可随时切回笔刷修边", fSub, Color(255, 146, 158, 180), wTip.x + 10.0f, wTip.y + 68.0f, wTip.w - 20.0f, 18.0f, true);
                    }

                    g.ResetClip();
                    DrawScrollBar(g, g_R.scrollTrack, g_inspScrollY, g_inspMaxScrollY, g_R.scrollViewport.h);
                }
            }

            // ===== Floating Lightroom-Style Popover Menus (always rendered on top) =====
            if (g_createMenuMode != CMENU_NONE) {
                const RectF pb = g_R.popoverBox.Scaled();
                for (int sh = 4; sh >= 1; --sh) {
                    const float o = S((float)sh * 2.0f);
                    FillRoundRect(g, RectF(pb.X - o * 0.4f, pb.Y + o * 0.6f, pb.Width + o * 0.8f, pb.Height + o * 0.8f),
                                  S(10.0f), Color((BYTE)(26 / sh), 0, 0, 0));
                }
                FillRoundRect(g, pb, S(10.0f), Color(250, 29, 34, 46));
                StrokeRoundRect(g, pb, S(10.0f), Color(255, 72, 84, 112), S(1.1f));

                if (g_createMenuMode == CMENU_NEW_MASK) {
                    static const wchar_t* kItemLabel[8] = {
                        L"画笔", L"魔棒", L"线性渐变", L"径向渐变", L"矩形", L"多边形", L"颜色范围", L"亮度范围"
                    };
                    static const wchar_t* kItemKey[8] = {
                        L"(K)", L"(W)", L"(M)", L"(Shift + M)", L"(R)", L"(P)", L"(Shift + J)", L"(Shift + Q)"
                    };
                    Pen mDiv(Color(255, 50, 58, 78), S(1.0f));
                    for (int i = 0; i < 8; ++i) {
                        const RectL& ir = g_R.createMenuItem[i];
                        if (i == 2 || i == 6) {
                            const float dy = S(ir.y - 5.5f);
                            g.DrawLine(&mDiv, pb.X + S(10.0f), dy, pb.X + pb.Width - S(10.0f), dy);
                        }
                        const bool disabled = (i >= 2 && rn >= kMaxRegions);
                        const bool hov = (!disabled && g_hover == (ControlId)(CTL_CMENU_BRUSH + i));
                        if (hov) FillRoundRect(g, ir.Scaled(), S(6.5f), Color(255, 52, 62, 84));
                        DrawCreateMenuIcon(g, ir.x + 8.0f, ir.y + 7.0f, i);
                        DrawTextLeft(g, kItemLabel[i], fLabel,
                                     disabled ? Color(255, 102, 112, 132) : Color(255, 236, 240, 248),
                                     ir.x + 30.0f, ir.y, ir.w - 110.0f, ir.h);
                        DrawTextRight(g, kItemKey[i], fBadge,
                                      disabled ? Color(255, 80, 88, 106) : Color(255, 134, 148, 174),
                                      ir.x + ir.w - 88.0f, ir.y, 80.0f, ir.h);
                    }
                } else if (g_createMenuMode == CMENU_CHANGE_SHAPE) {
                    static const wchar_t* kShapeLabel[4] = { L"矩形", L"径向渐变（椭圆）", L"线性渐变", L"多边形" };
                    static const int kShapeIcon[4] = { MASK_CREATE_RECT, MASK_CREATE_RADIAL, MASK_CREATE_GRADIENT, MASK_CREATE_POLYGON };
                    for (int i = 0; i < 4; ++i) {
                        const RectL& ir = g_R.shapeMenuItem[i];
                        const bool cur = (ar.shape == i);
                        const bool hov = (g_hover == (ControlId)(CTL_SMENU_RECT + i));
                        if (hov) FillRoundRect(g, ir.Scaled(), S(6.5f), Color(255, 52, 62, 84));
                        else if (cur) FillRoundRect(g, ir.Scaled(), S(6.5f), Color(255, 38, 48, 62));
                        DrawCreateMenuIcon(g, ir.x + 8.0f, ir.y + 7.0f, kShapeIcon[i]);
                        DrawTextLeft(g, kShapeLabel[i], cur ? fLabelBold : fLabel,
                                     cur ? Color(255, 166, 232, 58) : Color(255, 230, 236, 246),
                                     ir.x + 30.0f, ir.y, ir.w - 50.0f, ir.h, true);
                        if (cur) {
                            SolidBrush dot(Color(255, 118, 185, 0));
                            g.FillEllipse(&dot, S(ir.x + ir.w - 14.0f), S(ir.y + ir.h * 0.5f - 3.0f), S(6.0f), S(6.0f));
                        }
                    }
                }
            }
        }

        // ---------------- Adaptive Shared Footer ----------------
        RectL fRep = DynFooterRepairRect();
        RectL fSav = DynFooterSaveRect();
        RectL fCls = DynFooterCloseRect();
        DrawButton(g, fRep, L"修复安装", fLabel, false, g_hover == CTL_BTN_REPAIR);

        if (!g_toastText.empty() && GetTickCount() < g_toastExpire) {
            float tx = fRep.x + fRep.w + 14.0f;
            float tw = (std::max)(80.0f, fSav.x - tx - 14.0f);
            DrawTextLeft(g, g_toastText, fSub, Color(255, 158, 226, 56), tx, fRep.y + 6.0f, tw, 22, true);
        }

        DrawButton(g, fSav, L"保存并应用", fLabelBold, true, g_hover == CTL_BTN_SAVE);
        DrawButton(g, fCls, L"关闭", fLabel, false, g_hover == CTL_BTN_CLOSE);
    }

    BitBlt(hdc, 0, 0, cw, ch, memDc, 0, 0, SRCCOPY);
}

void PaintWindow(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC hdc = BeginPaint(hwnd, &ps);
    RECT rc{};
    GetClientRect(hwnd, &rc);
    int cw = rc.right - rc.left;
    int ch = rc.bottom - rc.top;
    if (cw > 0 && ch > 0) RenderPanelToDC(hdc, cw, ch);
    EndPaint(hwnd, &ps);
}


HICON CreateAppIcon() {
    Bitmap bmp(32, 32, PixelFormat32bppARGB);
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.Clear(Color(0, 0, 0, 0));
    FillRoundRect(g, RectF(1, 1, 30, 30), 7.5f, Color(255, 118, 185, 0));
    FontFamily ff(L"Segoe UI");
    Font f(&ff, 11.5f, FontStyleBold, UnitPixel);
    SolidBrush tb(Color(255, 14, 18, 10));
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    g.DrawString(L"HDR", -1, &f, RectF(0, 1, 32, 30), &sf, &tb);
    HICON hIcon = nullptr;
    bmp.GetHICON(&hIcon);
    return hIcon;
}
