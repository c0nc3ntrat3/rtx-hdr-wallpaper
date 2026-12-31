// RTX HDR panel — canvas geometry, direct manipulation, brush, magic wand and eyedropper.
#include "panel_internal.h"

int g_activeRegion = 0;
int g_regionTool = TOOL_SELECT;
int g_inspTab = 0;
int g_brushMode = 0;
int g_brushRadius = 24;
int g_brushFeather = 55;
bool g_showCanvasBg = true;
float g_canvasMouseLx = 0.0f;
float g_canvasMouseLy = 0.0f;
bool g_canvasMouseIn = false;
bool g_eyedropperActive = false;
int g_wandTarget = 0;
int g_wandTolerance = 22;
bool g_wandContiguous = true;
int g_wandFeather = 2;
std::vector<std::vector<uint8_t>> g_canvasMaskUndo;

// ---------------- Brush stamping (pure logic, shared by panel canvas and overlay) ----------------
void StampMaskCircle(std::vector<uint8_t>& buf, float cx, float cy, int mode, float radius, float featherFrac) {
    if (buf.size() != kMaskPixels || radius < 0.5f) return;
    featherFrac = ClampF(featherFrac, 0.0f, 1.0f);
    float r2 = radius * radius;
    float inner = radius * (1.0f - featherFrac);
    float inner2 = inner * inner;
    int x0 = (std::max)(0, (int)std::floor(cx - radius - 1.0f));
    int x1 = (std::min)(kMaskW - 1, (int)std::ceil(cx + radius + 1.0f));
    int y0 = (std::max)(0, (int)std::floor(cy - radius - 1.0f));
    int y1 = (std::min)(kMaskH - 1, (int)std::ceil(cy + radius + 1.0f));
    for (int y = y0; y <= y1; ++y) {
        float dy = (float)y + 0.5f - cy;
        for (int x = x0; x <= x1; ++x) {
            float dx = (float)x + 0.5f - cx;
            float d2 = dx * dx + dy * dy;
            if (d2 > r2) continue;
            float a = 1.0f;
            if (d2 > inner2 && featherFrac > 0.001f) {
                float t = (radius - std::sqrt(d2)) / (radius - inner);
                if (t < 0.0f) t = 0.0f;
                if (t > 1.0f) t = 1.0f;
                a = t * t * (3.0f - 2.0f * t);
            }
            size_t idx = ((size_t)y * (size_t)kMaskW + (size_t)x) * 2;
            if (mode == 0) {
                buf[idx] = (uint8_t)std::lround((float)buf[idx] + (255.0f - (float)buf[idx]) * a);
            } else if (mode == 1) {
                buf[idx + 1] = (uint8_t)std::lround((float)buf[idx + 1] + (255.0f - (float)buf[idx + 1]) * a);
            } else {
                buf[idx] = (uint8_t)std::lround((float)buf[idx] * (1.0f - a));
                buf[idx + 1] = (uint8_t)std::lround((float)buf[idx + 1] * (1.0f - a));
            }
        }
    }
}

void StampMaskSegment(std::vector<uint8_t>& buf, float x0, float y0, float x1, float y1,
                      int mode, float radius, float featherFrac) {
    float dx = x1 - x0, dy = y1 - y0;
    float dist = std::sqrt(dx * dx + dy * dy);
    float step = (std::max)(0.75f, radius * 0.22f);
    int n = (std::max)(1, (int)std::ceil(dist / step));
    for (int i = 0; i <= n; ++i) {
        float t = (float)i / (float)n;
        StampMaskCircle(buf, x0 + dx * t, y0 + dy * t, mode, radius, featherFrac);
    }
}

// ---------------- Smart Eyedropper & Magic Wand algorithms (v1.2.1 Stage B) ----------------
double RgbToHueDeg(uint8_t r8, uint8_t g8, uint8_t b8, double* satOut) {
    double r = r8 / 255.0, g = g8 / 255.0, b = b8 / 255.0;
    double mx = (std::max)(r, (std::max)(g, b));
    double mn = (std::min)(r, (std::min)(g, b));
    double d = mx - mn;
    if (satOut) *satOut = (mx > 1e-6) ? (d / mx) : 0.0;
    if (d < 1e-6) return 0.0;
    double h = 0.0;
    if (mx == r) h = 60.0 * std::fmod((g - b) / d + 6.0, 6.0);
    else if (mx == g) h = 60.0 * ((b - r) / d + 2.0);
    else h = 60.0 * ((r - g) / d + 4.0);
    if (h < 0.0) h += 360.0;
    if (h >= 360.0) h -= 360.0;
    return h;
}

bool SampleBitmapAvgRgb(Bitmap* bmp, double nx, double ny, uint8_t& rOut, uint8_t& gOut, uint8_t& bOut) {
    if (!bmp) return false;
    int bw = (int)bmp->GetWidth();
    int bh = (int)bmp->GetHeight();
    if (bw <= 0 || bh <= 0) return false;
    int cx = ClampI((int)std::lround(nx * (double)(bw - 1)), 0, bw - 1);
    int cy = ClampI((int)std::lround(ny * (double)(bh - 1)), 0, bh - 1);
    int sr = 0, sg = 0, sb = 0, cnt = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        int y = ClampI(cy + dy, 0, bh - 1);
        for (int dx = -1; dx <= 1; ++dx) {
            int x = ClampI(cx + dx, 0, bw - 1);
            Color px;
            if (bmp->GetPixel(x, y, &px) == Ok) {
                sr += px.GetR();
                sg += px.GetG();
                sb += px.GetB();
                cnt++;
            }
        }
    }
    if (cnt <= 0) return false;
    rOut = (uint8_t)(sr / cnt);
    gOut = (uint8_t)(sg / cnt);
    bOut = (uint8_t)(sb / cnt);
    return true;
}

void PushCanvasMaskUndo() {
    if (g_brushMask.size() != kMaskPixels) return;
    if (g_canvasMaskUndo.size() >= 16) g_canvasMaskUndo.erase(g_canvasMaskUndo.begin());
    g_canvasMaskUndo.push_back(g_brushMask);
}

// Perceptual weighted RGB distance (0..~255) + BFS / global selection + separable feather blur.
// Writes smoothly into R (target==0, 点亮 HDR) or G (target==1, 排除 SDR) channel of `mask`.
int ApplyMagicWandOnBitmap(Bitmap* srcBmp, std::vector<uint8_t>& mask,
                                  double nx, double ny, int target, int tolerance,
                                  bool contiguous, int featherPasses) {
    if (!srcBmp || mask.size() != kMaskPixels) return 0;
    UINT sw = srcBmp->GetWidth(), sh = srcBmp->GetHeight();
    if (sw == 0 || sh == 0) return 0;

    // Resample source bitmap to exact mask resolution (512x288) for instant pixel access.
    Bitmap scaled(kMaskW, kMaskH, PixelFormat32bppARGB);
    if (scaled.GetLastStatus() != Ok) return 0;
    {
        Graphics sg(&scaled);
        sg.SetInterpolationMode(InterpolationModeBilinear);
        sg.DrawImage(srcBmp, RectF(0, 0, (REAL)kMaskW, (REAL)kMaskH),
                     0, 0, (REAL)sw, (REAL)sh, UnitPixel);
    }

    Rect rc(0, 0, kMaskW, kMaskH);
    BitmapData bd;
    if (scaled.LockBits(&rc, ImageLockModeRead, PixelFormat32bppARGB, &bd) != Ok) return 0;

    const size_t total = (size_t)kMaskW * (size_t)kMaskH;
    std::vector<uint8_t> rgb(total * 3, 0);
    for (int y = 0; y < kMaskH; ++y) {
        const uint8_t* row = (const uint8_t*)bd.Scan0 + (size_t)y * (size_t)bd.Stride;
        for (int x = 0; x < kMaskW; ++x) {
            size_t idx = ((size_t)y * (size_t)kMaskW + (size_t)x) * 3;
            rgb[idx + 0] = row[x * 4 + 2]; // R
            rgb[idx + 1] = row[x * 4 + 1]; // G
            rgb[idx + 2] = row[x * 4 + 0]; // B
        }
    }
    scaled.UnlockBits(&bd);

    const int sx = ClampI((int)std::lround(nx * (double)(kMaskW - 1)), 0, kMaskW - 1);
    const int sy = ClampI((int)std::lround(ny * (double)(kMaskH - 1)), 0, kMaskH - 1);

    // 3x3 average reference colour at click point for noise robustness
    int rSum = 0, gSum = 0, bSum = 0, rCnt = 0;
    for (int dy = -1; dy <= 1; ++dy) {
        int yy = ClampI(sy + dy, 0, kMaskH - 1);
        for (int dx = -1; dx <= 1; ++dx) {
            int xx = ClampI(sx + dx, 0, kMaskW - 1);
            size_t idx = ((size_t)yy * (size_t)kMaskW + (size_t)xx) * 3;
            rSum += rgb[idx + 0]; gSum += rgb[idx + 1]; bSum += rgb[idx + 2]; rCnt++;
        }
    }
    const double refR = (double)rSum / (double)rCnt;
    const double refG = (double)gSum / (double)rCnt;
    const double refB = (double)bSum / (double)rCnt;

    const double maxDist = ClampI(tolerance, 5, 60) * 2.55;
    const double innerDist = maxDist * 0.72;
    auto evalAlpha = [&](size_t pixIdx) -> uint8_t {
        double dr = (double)rgb[pixIdx * 3 + 0] - refR;
        double dg = (double)rgb[pixIdx * 3 + 1] - refG;
        double db = (double)rgb[pixIdx * 3 + 2] - refB;
        double dist = std::sqrt((2.0 * dr * dr + 4.0 * dg * dg + 3.0 * db * db) / 9.0);
        if (dist > maxDist) return 0;
        if (dist <= innerDist) return 255;
        double t = 1.0 - (dist - innerDist) / (std::max)(1e-6, maxDist - innerDist);
        return (uint8_t)ClampI((int)std::lround(t * 255.0), 0, 255);
    };

    std::vector<uint8_t> sel(total, 0);
    if (contiguous) {
        std::vector<uint8_t> visited(total, 0);
        std::vector<int> q;
        q.reserve(total / 4);
        int startIdx = sy * kMaskW + sx;
        visited[(size_t)startIdx] = 1;
        sel[(size_t)startIdx] = 255;
        q.push_back(startIdx);
        size_t head = 0;
        const int dx4[4] = { -1, 1, 0, 0 };
        const int dy4[4] = { 0, 0, -1, 1 };
        while (head < q.size()) {
            int cur = q[head++];
            int cx = cur % kMaskW;
            int cy = cur / kMaskW;
            for (int d = 0; d < 4; ++d) {
                int nx2 = cx + dx4[d], ny2 = cy + dy4[d];
                if (nx2 < 0 || nx2 >= kMaskW || ny2 < 0 || ny2 >= kMaskH) continue;
                int ni = ny2 * kMaskW + nx2;
                if (visited[(size_t)ni]) continue;
                visited[(size_t)ni] = 1;
                uint8_t a = evalAlpha((size_t)ni);
                if (a > 0) {
                    sel[(size_t)ni] = a;
                    q.push_back(ni);
                }
            }
        }
    } else {
        for (size_t i = 0; i < total; ++i) sel[i] = evalAlpha(i);
    }

    // Separable [1,2,1]/4 feather blur passes for clean anti-aliased edges
    int passes = ClampI(featherPasses, 0, 4);
    if (passes > 0) {
        std::vector<uint8_t> tmp(total, 0);
        for (int p = 0; p < passes; ++p) {
            for (int y = 0; y < kMaskH; ++y) {
                size_t row = (size_t)y * (size_t)kMaskW;
                for (int x = 0; x < kMaskW; ++x) {
                    int xm = (x > 0) ? x - 1 : 0;
                    int xp = (x + 1 < kMaskW) ? x + 1 : kMaskW - 1;
                    tmp[row + (size_t)x] = (uint8_t)((sel[row + (size_t)xm] + 2 * sel[row + (size_t)x] + sel[row + (size_t)xp] + 2) >> 2);
                }
            }
            for (int y = 0; y < kMaskH; ++y) {
                int ym = (y > 0) ? y - 1 : 0;
                int yp = (y + 1 < kMaskH) ? y + 1 : kMaskH - 1;
                size_t r0 = (size_t)ym * (size_t)kMaskW;
                size_t r1 = (size_t)y * (size_t)kMaskW;
                size_t r2 = (size_t)yp * (size_t)kMaskW;
                for (int x = 0; x < kMaskW; ++x) {
                    sel[r1 + (size_t)x] = (uint8_t)((tmp[r0 + (size_t)x] + 2 * tmp[r1 + (size_t)x] + tmp[r2 + (size_t)x] + 2) >> 2);
                }
            }
        }
    }

    int affected = 0;
    for (size_t i = 0; i < total; ++i) {
        uint8_t a = sel[i];
        if (a == 0) continue;
        affected++;
        size_t o = i * 2;
        if (target == 0) {
            if (a > mask[o + 0]) mask[o + 0] = a;
            uint8_t keep = (uint8_t)(255 - a);
            if (mask[o + 1] > keep) mask[o + 1] = keep;
        } else {
            if (a > mask[o + 1]) mask[o + 1] = a;
            uint8_t keep = (uint8_t)(255 - a);
            if (mask[o + 0] > keep) mask[o + 0] = keep;
        }
    }
    return affected;
}

int RegionCount() {
    int n = (int)g_cfg.regions.size();
    if (n < 0) n = 0;
    if (n > kMaxRegions) n = kMaxRegions;
    return n;
}

void ClampActiveRegion() {
    int n = RegionCount();
    if (n <= 0) { g_activeRegion = 0; return; }
    if (g_activeRegion < 0) g_activeRegion = 0;
    if (g_activeRegion >= n) g_activeRegion = n - 1;
}

void EnsureRegions() {
    NormalizeRegions(g_cfg.regions);
    ClampActiveRegion();
}

// ---------------- HdrRegion canvas helpers & direct manipulation ----------------
double DegToRad(double d) { return d * 3.14159265358979323846 / 180.0; }

// Positive angle = clockwise on screen (y grows downwards).
void RotateVec(float& x, float& y, double angleDeg) {
    float c = (float)std::cos(DegToRad(angleDeg));
    float s = (float)std::sin(DegToRad(angleDeg));
    float nx = x * c - y * s;
    float ny = x * s + y * c;
    x = nx; y = ny;
}
void RotateVecInv(float& x, float& y, double angleDeg) {
    float c = (float)std::cos(DegToRad(angleDeg));
    float s = (float)std::sin(DegToRad(angleDeg));
    float nx = x * c + y * s;
    float ny = -x * s + y * c;
    x = nx; y = ny;
}

void CanvasNormToLog(double nx, double ny, float& lx, float& ly) {
    const RectL& cv = g_R.regionCanvas;
    lx = cv.x + (float)(nx * cv.w);
    ly = cv.y + (float)(ny * cv.h);
}
PointF CanvasNormToDev(double nx, double ny) {
    const RectL& cv = g_R.regionCanvas;
    return PointF(S(cv.x + (float)(nx * cv.w)), S(cv.y + (float)(ny * cv.h)));
}
void RegionCenterNorm(const HdrRegion& r, double& cx, double& cy) {
    if (r.shape == 2) {
        cx = (r.x + r.w) * 0.5;
        cy = (r.y + r.h) * 0.5;
    } else if (r.shape == 3 && !r.pts.empty()) {
        double minx = 1.0, miny = 1.0, maxx = 0.0, maxy = 0.0;
        for (const auto& p : r.pts) {
            minx = (std::min)(minx, p.x);
            miny = (std::min)(miny, p.y);
            maxx = (std::max)(maxx, p.x);
            maxy = (std::max)(maxy, p.y);
        }
        cx = (minx + maxx) * 0.5;
        cy = (miny + maxy) * 0.5;
    } else {
        cx = r.x + r.w * 0.5;
        cy = r.y + r.h * 0.5;
    }
}

// Handle indices: 0 TL, 1 TR, 2 BR, 3 BL, 4 top-mid, 5 right-mid, 6 bottom-mid, 7 left-mid.
// 8 = rotation knob. Bitmask per handle: 1 = left edge, 2 = right edge, 4 = top edge, 8 = bottom edge.
static const int kHandleMasks[8] = { 1 | 4, 2 | 4, 2 | 8, 1 | 8, 4, 2, 8, 1 };

void HandlePointLog(const HdrRegion& r, int idx, float& lx, float& ly) {
    const RectL& cv = g_R.regionCanvas;
    double cnx, cny;
    RegionCenterNorm(r, cnx, cny);
    float cx = cv.x + (float)(cnx * cv.w);
    float cy = cv.y + (float)(cny * cv.h);
    float hw = (float)(r.w * cv.w * 0.5);
    float hh = (float)(r.h * cv.h * 0.5);
    float ox = 0.0f, oy = 0.0f;
    switch (idx) {
    case 0: ox = -hw; oy = -hh; break;
    case 1: ox = hw;  oy = -hh; break;
    case 2: ox = hw;  oy = hh;  break;
    case 3: ox = -hw; oy = hh;  break;
    case 4: ox = 0.0f; oy = -hh; break;
    case 5: ox = hw;  oy = 0.0f; break;
    case 6: ox = 0.0f; oy = hh;  break;
    case 7: ox = -hw; oy = 0.0f; break;
    default: ox = 0.0f; oy = -hh - 22.0f; break; // rotation knob
    }
    RotateVec(ox, oy, r.angle);
    lx = cx + ox;
    ly = cy + oy;
    if (idx == 8) {
        // Keep the rotation knob reachable even when the layer touches a canvas edge.
        lx = (std::max)(cv.x + 12.0f, (std::min)(lx, cv.x + cv.w - 12.0f));
        ly = (std::max)(cv.y + 12.0f, (std::min)(ly, cv.y + cv.h - 12.0f));
    }
}

void GradientPointLog(const HdrRegion& r, bool endPoint, float& lx, float& ly) {
    CanvasNormToLog(endPoint ? r.w : r.x, endPoint ? r.h : r.y, lx, ly);
}
void PolygonVertexLog(const HdrRegion& r, int idx, float& lx, float& ly) {
    if (idx < 0 || idx >= (int)r.pts.size()) { lx = ly = 0.0f; return; }
    CanvasNormToLog(r.pts[idx].x, r.pts[idx].y, lx, ly);
}

// Control hit codes: 0..7 resize handles, 8 rotation knob, 20/21 gradient p0/p1, 30+i polygon vertex i.
int HitCanvasControl(const HdrRegion& r, float lx, float ly) {
    if (r.shape == 0 || r.shape == 1) {
        for (int i = 0; i < 8; ++i) {
            float px, py;
            HandlePointLog(r, i, px, py);
            if (std::fabs(lx - px) <= 7.5f && std::fabs(ly - py) <= 7.5f) return i;
        }
        float rx, ry;
        HandlePointLog(r, 8, rx, ry);
        if (std::fabs(lx - rx) <= 8.0f && std::fabs(ly - ry) <= 8.0f) return 8;
        return -1;
    }
    if (r.shape == 2) {
        float ax, ay, bx, by;
        GradientPointLog(r, false, ax, ay);
        GradientPointLog(r, true, bx, by);
        if (std::sqrt((lx - ax) * (lx - ax) + (ly - ay) * (ly - ay)) <= 9.5f) return 20;
        if (std::sqrt((lx - bx) * (lx - bx) + (ly - by) * (ly - by)) <= 9.5f) return 21;
        return -1;
    }
    if (r.shape == 3) {
        for (int i = 0; i < (int)r.pts.size() && i < kMaxPolyPts; ++i) {
            float px, py;
            PolygonVertexLog(r, i, px, py);
            if (std::sqrt((lx - px) * (lx - px) + (ly - py) * (ly - py)) <= 8.0f) return 30 + i;
        }
    }
    return -1;
}

bool PointInRegionLog(const HdrRegion& r, float lx, float ly) {
    const RectL& cv = g_R.regionCanvas;
    if (r.shape == 0 || r.shape == 1) {
        double cnx, cny;
        RegionCenterNorm(r, cnx, cny);
        double dx = lx - (cv.x + cnx * cv.w);
        double dy = ly - (cv.y + cny * cv.h);
        float fdx = (float)dx, fdy = (float)dy;
        RotateVecInv(fdx, fdy, r.angle);
        float hw = (float)(r.w * cv.w * 0.5);
        float hh = (float)(r.h * cv.h * 0.5);
        if (r.shape == 0) return std::fabs(fdx) <= hw && std::fabs(fdy) <= hh;
        float ex = fdx / (hw > 0.001f ? hw : 0.001f);
        float ey = fdy / (hh > 0.001f ? hh : 0.001f);
        return ex * ex + ey * ey <= 1.0f;
    }
    if (r.shape == 2) {
        double aspect = cv.w / (double)cv.h;
        double px = (lx - cv.x) / (double)cv.w * aspect;
        double py = (ly - cv.y) / (double)cv.h;
        double ax = r.x * aspect, ay = r.y;
        double bx = r.w * aspect, by = r.h;
        double vx = bx - ax, vy = by - ay;
        double len2 = vx * vx + vy * vy;
        double t = len2 > 1e-9 ? ((px - ax) * vx + (py - ay) * vy) / len2 : 0.0;
        t = (std::max)(0.0, (std::min)(1.0, t));
        double qx = ax + vx * t, qy = ay + vy * t;
        double d = std::sqrt((px - qx) * (px - qx) + (py - qy) * (py - qy));
        return d <= 0.075;
    }
    if (r.shape == 3) {
        int n = (std::min)((int)r.pts.size(), kMaxPolyPts);
        if (n < 3) return false;
        double nx = (lx - cv.x) / (double)cv.w;
        double ny = (ly - cv.y) / (double)cv.h;
        bool inside = false;
        for (int i = 0, j = n - 1; i < n; j = i++) {
            double xi = r.pts[i].x, yi = r.pts[i].y;
            double xj = r.pts[j].x, yj = r.pts[j].y;
            if (((yi > ny) != (yj > ny)) && (nx < (xj - xi) * (ny - yi) / (yj - yi) + xi)) inside = !inside;
        }
        return inside;
    }
    return false;
}

int HitPolygonEdgeLog(const HdrRegion& r, float lx, float ly) {
    int n = (std::min)((int)r.pts.size(), kMaxPolyPts);
    if (n < 3) return -1;
    const RectL& cv = g_R.regionCanvas;
    int best = -1;
    float bestD = 6.5f;
    for (int i = 0; i < n; ++i) {
        int j = (i + 1) % n;
        float ax = cv.x + (float)(r.pts[i].x * cv.w), ay = cv.y + (float)(r.pts[i].y * cv.h);
        float bx = cv.x + (float)(r.pts[j].x * cv.w), by = cv.y + (float)(r.pts[j].y * cv.h);
        float vx = bx - ax, vy = by - ay;
        float len2 = vx * vx + vy * vy;
        float t = len2 > 1e-6f ? ((lx - ax) * vx + (ly - ay) * vy) / len2 : 0.0f;
        t = (std::max)(0.0f, (std::min)(1.0f, t));
        float qx = ax + vx * t, qy = ay + vy * t;
        float d = std::sqrt((lx - qx) * (lx - qx) + (ly - qy) * (ly - qy));
        if (d < bestD) { bestD = d; best = i; }
    }
    return best;
}

LPCWSTR CanvasCursorId(float lx, float ly) {
    if (g_eyedropperActive || IsWandTool() || IsBrushTool()) return IDC_CROSS;
    if (g_cfg.regions.empty()) return IDC_CROSS;
    ClampActiveRegion();
    int code = HitCanvasControl(g_cfg.regions[g_activeRegion], lx, ly);
    if (code >= 0 && code < 8) {
        switch (code) {
        case 0: case 2: return IDC_SIZENWSE;
        case 1: case 3: return IDC_SIZENESW;
        case 4: case 6: return IDC_SIZENS;
        default: return IDC_SIZEWE;
        }
    }
    if (code == 8) return IDC_HAND;
    if (code >= 20) return IDC_HAND;
    for (int i = (int)g_cfg.regions.size() - 1; i >= 0; --i) {
        if (PointInRegionLog(g_cfg.regions[i], lx, ly)) return IDC_SIZEALL;
    }
    return IDC_CROSS;
}

int CanvasHoverCode(float lx, float ly) {
    if (g_eyedropperActive || IsWandTool() || IsBrushTool() || g_cfg.regions.empty()) return -1;
    ClampActiveRegion();
    return HitCanvasControl(g_cfg.regions[g_activeRegion], lx, ly);
}


// ---------------- Canvas editor state / mouse interaction ----------------
int g_canvasMode = CD_NONE;
int g_canvasHandle = -1;       // handle / vertex / gradient-end index
int g_canvasHoverCode = -1;    // code returned by HitCanvasControl()
float g_canvasStartNx = 0.0f;
float g_canvasStartNy = 0.0f;
float g_canvasStartLx = 0.0f;
float g_canvasStartLy = 0.0f;
HdrRegion g_canvasOrig;
DWORD g_canvasLastSave = 0;
bool g_canvasMoved = false;
DWORD g_canvasLastClickTick = 0;
float g_canvasLastClickLx = 0.0f;
float g_canvasLastClickLy = 0.0f;
// Brush-on-canvas stroke (inspector tab 4)
int g_canvasBrushMode = 0;
float g_canvasBrushLastX = 0.0f;
float g_canvasBrushLastY = 0.0f;

void CanvasMouseDown(HWND hwnd, float lx, float ly, bool right) {
    EnsureRegions();
    const RectL& cv = g_R.regionCanvas;
    const float nx = (std::max)(0.0f, (std::min)(1.0f, (lx - cv.x) / cv.w));
    const float ny = (std::max)(0.0f, (std::min)(1.0f, (ly - cv.y) / cv.h));

    if (g_eyedropperActive) {
        if (right || g_cfg.regions.empty()) {
            g_eyedropperActive = false;
            if (hwnd) ShowToast(hwnd, L"已退出吸管取色");
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        EnsureWallpaperBackdrop();
        if (!g_wpBgBmp) {
            if (hwnd) ShowToast(hwnd, L"当前画布无壁纸底图，请先点「抓取桌面底图」或「全屏对着桌面画」");
            return;
        }
        uint8_t r8 = 0, g8 = 0, b8 = 0;
        if (SampleBitmapAvgRgb(g_wpBgBmp, nx, ny, r8, g8, b8)) {
            double sat = 0.0;
            double hue = RgbToHueDeg(r8, g8, b8, &sat);
            HdrRegion& a = g_cfg.regions[g_activeRegion];
            a.hueCenter = std::round(hue);
            a.hueEnabled = true;
            g_cfg.regionEnabled = true;
            g_eyedropperActive = false;
            SaveCurrentSettings();
            wchar_t msg[96];
            if (sat < 0.10) swprintf_s(msg, L"✓ 已吸取色相 %d°（偏低饱和灰白，可适当调大容差）", (int)std::lround(hue));
            else swprintf_s(msg, L"✓ 已吸取色相 %d° 并开启色相锁定", (int)std::lround(hue));
            if (hwnd) ShowToast(hwnd, msg);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return;
    }

    if (IsWandTool()) {
        if (right) return;
        EnsureWallpaperBackdrop();
        if (!g_wpBgBmp) {
            if (hwnd) ShowToast(hwnd, L"请先点「抓取桌面底图」或使用「全屏魔棒点选」");
            return;
        }
        EnsureBrushLoaded();
        EnsureMaskFileNameW();
        PushCanvasMaskUndo();
        int cnt = ApplyMagicWandOnBitmap(g_wpBgBmp, g_brushMask, nx, ny,
                                         g_wandTarget, g_wandTolerance, g_wandContiguous, g_wandFeather);
        if (cnt > 0) {
            g_cfg.regionEnabled = true;
            bool ok = CommitBrushMask();
            int pct = ClampI((int)std::lround(100.0 * (double)cnt / (double)(kMaskW * kMaskH)), 1, 100);
            wchar_t msg[128];
            swprintf_s(msg, L"✓ 魔棒已%s %d%% 画面（Ctrl+Z 可撤销）",
                       g_wandTarget == 0 ? L"点亮" : L"排除", pct);
            if (hwnd) ShowToast(hwnd, ok ? msg : L"写入蒙版失败");
        } else {
            if (!g_canvasMaskUndo.empty()) g_canvasMaskUndo.pop_back();
            if (hwnd) ShowToast(hwnd, L"未匹配到区域，请适当调大容差");
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    if (IsBrushTool()) {
        // Brush tool: left paints with active brush tool mode, right is a quick eraser.
        EnsureBrushLoaded();
        EnsureMaskFileNameW(); // allocate the default basename on first use (file written on mouse-up)
        PushCanvasMaskUndo();
        g_canvasMode = CD_BRUSH;
        g_canvasHandle = -1;
        g_canvasBrushMode = right ? 2 : g_brushMode;
        g_canvasBrushLastX = nx * kMaskW;
        g_canvasBrushLastY = ny * kMaskH;
        StampMaskCircle(g_brushMask, g_canvasBrushLastX, g_canvasBrushLastY, g_canvasBrushMode,
                        (float)g_brushRadius, (float)g_brushFeather / 100.0f);
        g_canvasMoved = true;
        g_canvasLastSave = 0;
        g_canvasOrig = g_cfg.regions.empty() ? HdrRegion() : g_cfg.regions[g_activeRegion];
        g_drag = CTL_CANVAS;
        SetCapture(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    if (g_cfg.regions.empty()) {
        if (!right && hwnd) ShowToast(hwnd, L"暂无蒙版，请先点击右侧「+ 创建新蒙版」");
        return;
    }

    DWORD now = GetTickCount();
    bool dbl = (g_canvasLastClickTick != 0 &&
                now - g_canvasLastClickTick <= (DWORD)GetDoubleClickTime() &&
                std::fabs(lx - g_canvasLastClickLx) <= 5.0f && std::fabs(ly - g_canvasLastClickLy) <= 5.0f);
    g_canvasLastClickTick = now;
    g_canvasLastClickLx = lx;
    g_canvasLastClickLy = ly;

    HdrRegion& activeRegion = g_cfg.regions[g_activeRegion];
    if (!right && dbl && activeRegion.shape == 3) {
        int edge = HitPolygonEdgeLog(activeRegion, lx, ly);
        if (edge >= 0 && (int)activeRegion.pts.size() < kMaxPolyPts) {
            int n = (int)activeRegion.pts.size();
            int j = (edge + 1) % n;
            PtNorm mid((activeRegion.pts[edge].x + activeRegion.pts[j].x) * 0.5,
                       (activeRegion.pts[edge].y + activeRegion.pts[j].y) * 0.5);
            activeRegion.pts.insert(activeRegion.pts.begin() + edge + 1, mid);
            activeRegion = SanitizeRegion(activeRegion);
            g_canvasLastClickTick = 0;
            g_canvasHoverCode = -1;
            SaveCurrentSettings();
            if (hwnd) ShowToast(hwnd, L"✓ 已在多边形边上添加顶点");
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
    }

    if (right) {
        if (activeRegion.shape == 3) {
            int code = HitCanvasControl(activeRegion, lx, ly);
            if (code >= 30) {
                int vi = code - 30;
                if (vi >= 0 && vi < (int)activeRegion.pts.size()) {
                    if ((int)activeRegion.pts.size() > 3) {
                        activeRegion.pts.erase(activeRegion.pts.begin() + vi);
                        activeRegion = SanitizeRegion(activeRegion);
                        g_canvasHoverCode = -1;
                        SaveCurrentSettings();
                        if (hwnd) ShowToast(hwnd, L"✓ 已删除多边形顶点");
                    } else if (hwnd) {
                        ShowToast(hwnd, L"多边形至少需要 3 个顶点");
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
        }
        return;
    }

    int code = activeRegion.visible ? HitCanvasControl(activeRegion, lx, ly) : -1;
    g_canvasOrig = activeRegion;
    g_canvasHoverCode = code;
    if (code >= 0) {
        if (code < 8) { g_canvasMode = CD_RESIZE; g_canvasHandle = code; }
        else if (code == 8) { g_canvasMode = CD_ROTATE; g_canvasHandle = 8; }
        else if (code == 20) { g_canvasMode = CD_GRAD_P0; g_canvasHandle = 0; }
        else if (code == 21) { g_canvasMode = CD_GRAD_P1; g_canvasHandle = 1; }
        else { g_canvasMode = CD_VERTEX; g_canvasHandle = code - 30; }
    } else {
        int hitIdx = -1;
        for (int i = (int)g_cfg.regions.size() - 1; i >= 0; --i) {
            if (!g_cfg.regions[i].visible) continue;
            if (PointInRegionLog(g_cfg.regions[i], lx, ly)) { hitIdx = i; break; }
        }
        if (hitIdx >= 0) {
            g_activeRegion = hitIdx;
            g_canvasOrig = g_cfg.regions[hitIdx];
            g_canvasMode = CD_MOVE;
            g_canvasHandle = -1;
        } else if (activeRegion.visible && (activeRegion.shape == 0 || activeRegion.shape == 1)) {
            g_canvasMode = CD_DRAW;
            g_canvasHandle = -1;
        } else if (activeRegion.visible && activeRegion.shape == 2) {
            g_canvasMode = CD_DRAW_GRAD;
            g_canvasHandle = -1;
        } else {
            g_canvasHandle = -1;
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
    }
    g_canvasStartNx = nx;
    g_canvasStartNy = ny;
    g_canvasStartLx = lx;
    g_canvasStartLy = ly;
    g_canvasMoved = false;
    g_canvasLastSave = 0;
    g_drag = CTL_CANVAS;
    SetCapture(hwnd);
    InvalidateRect(hwnd, nullptr, FALSE);
}

void CanvasMouseMove(float lx, float ly) {
    if (g_canvasMode == CD_NONE) return;
    const RectL& cv = g_R.regionCanvas;
    const float nx = (std::max)(0.0f, (std::min)(1.0f, (lx - cv.x) / cv.w));
    const float ny = (std::max)(0.0f, (std::min)(1.0f, (ly - cv.y) / cv.h));

    if (g_canvasMode == CD_BRUSH) {
        float mx = nx * kMaskW;
        float my = ny * kMaskH;
        StampMaskSegment(g_brushMask, g_canvasBrushLastX, g_canvasBrushLastY, mx, my, g_canvasBrushMode,
                         (float)g_brushRadius, (float)g_brushFeather / 100.0f);
        g_canvasBrushLastX = mx;
        g_canvasBrushLastY = my;
        g_canvasMoved = true;
        return;
    }

    if (g_cfg.regions.empty()) return;
    ClampActiveRegion();
    if (std::fabs(lx - g_canvasStartLx) > 2.0f || std::fabs(ly - g_canvasStartLy) > 2.0f) g_canvasMoved = true;
    if (!g_canvasMoved) return;

    const HdrRegion& o = g_canvasOrig;
    const double dx = (double)nx - (double)g_canvasStartNx;
    const double dy = (double)ny - (double)g_canvasStartNy;
    HdrRegion nr = o;
    switch (g_canvasMode) {
    case CD_MOVE: {
        if (o.shape == 0 || o.shape == 1) {
            double x = (std::max)(0.0, (std::min)(o.x + dx, 1.0 - o.w));
            double y = (std::max)(0.0, (std::min)(o.y + dy, 1.0 - o.h));
            nr.x = x;
            nr.y = y;
        } else if (o.shape == 2) {
            double dxMin = -(std::min)(o.x, o.w), dxMax = 1.0 - (std::max)(o.x, o.w);
            double dyMin = -(std::min)(o.y, o.h), dyMax = 1.0 - (std::max)(o.y, o.h);
            double cdx = ClampD(dx, dxMin, dxMax), cdy = ClampD(dy, dyMin, dyMax);
            nr.x = o.x + cdx;
            nr.w = o.w + cdx;
            nr.y = o.y + cdy;
            nr.h = o.h + cdy;
        } else if (o.shape == 3 && !o.pts.empty()) {
            double minx = 1.0, miny = 1.0, maxx = 0.0, maxy = 0.0;
            for (const auto& p : o.pts) {
                minx = (std::min)(minx, p.x);
                miny = (std::min)(miny, p.y);
                maxx = (std::max)(maxx, p.x);
                maxy = (std::max)(maxy, p.y);
            }
            double cdx = ClampD(dx, -minx, 1.0 - maxx);
            double cdy = ClampD(dy, -miny, 1.0 - maxy);
            for (auto& p : nr.pts) { p.x += cdx; p.y += cdy; }
        }
        break;
    }
    case CD_RESIZE: {
        if (g_canvasHandle < 0 || g_canvasHandle >= 8) break;
        double cnx, cny;
        RegionCenterNorm(o, cnx, cny);
        float cx = cv.x + (float)(cnx * cv.w);
        float cy = cv.y + (float)(cny * cv.h);
        float plx = lx - cx, ply = ly - cy;
        RotateVecInv(plx, ply, o.angle);
        float hw = (float)(o.w * cv.w * 0.5);
        float hh = (float)(o.h * cv.h * 0.5);
        float minW = (float)kMinRegionSize * cv.w;
        float minH = (float)kMinRegionSize * cv.h;
        float L = -hw, R = hw, T = -hh, B = hh;
        int m = kHandleMasks[g_canvasHandle];
        if (m & 1) L = (std::min)(plx, R - minW);
        if (m & 2) R = (std::max)(plx, L + minW);
        if (m & 4) T = (std::min)(ply, B - minH);
        if (m & 8) B = (std::max)(ply, T + minH);
        float lcx = (L + R) * 0.5f, lcy = (T + B) * 0.5f;
        RotateVec(lcx, lcy, o.angle);
        float ncx = cx + lcx, ncy = cy + lcy;
        float nhw = (R - L) * 0.5f, nhh = (B - T) * 0.5f;
        nr.x = (ncx - nhw - cv.x) / cv.w;
        nr.y = (ncy - nhh - cv.y) / cv.h;
        nr.w = 2.0 * nhw / cv.w;
        nr.h = 2.0 * nhh / cv.h;
        nr.angle = o.angle;
        break;
    }
    case CD_ROTATE: {
        double cnx, cny;
        RegionCenterNorm(o, cnx, cny);
        float cx = cv.x + (float)(cnx * cv.w);
        float cy = cv.y + (float)(cny * cv.h);
        double a = std::atan2((double)(ly - cy), (double)(lx - cx)) * 180.0 / 3.14159265358979323846 + 90.0;
        while (a > 180.0) a -= 360.0;
        while (a < -180.0) a += 360.0;
        nr.angle = a;
        break;
    }
    case CD_GRAD_P0:
        nr.x = nx;
        nr.y = ny;
        break;
    case CD_GRAD_P1:
        nr.w = nx;
        nr.h = ny;
        break;
    case CD_VERTEX:
        if (g_canvasHandle >= 0 && g_canvasHandle < (int)nr.pts.size()) {
            nr.pts[g_canvasHandle].x = nx;
            nr.pts[g_canvasHandle].y = ny;
        }
        break;
    case CD_DRAW: {
        double w = (std::max)(kMinRegionSize, (double)std::fabs(dx));
        double h = (std::max)(kMinRegionSize, (double)std::fabs(dy));
        double x = (nx >= g_canvasStartNx) ? (double)g_canvasStartNx : (double)g_canvasStartNx - w;
        double y = (ny >= g_canvasStartNy) ? (double)g_canvasStartNy : (double)g_canvasStartNy - h;
        x = ClampD(x, 0.0, 1.0 - w);
        y = ClampD(y, 0.0, 1.0 - h);
        nr.x = x;
        nr.y = y;
        nr.w = w;
        nr.h = h;
        nr.angle = 0.0;
        break;
    }
    case CD_DRAW_GRAD:
        nr.x = g_canvasStartNx;
        nr.y = g_canvasStartNy;
        nr.w = nx;
        nr.h = ny;
        break;
    default:
        return;
    }

    g_cfg.regions[g_activeRegion] = SanitizeRegion(nr);
    g_cfg.regionEnabled = true;

    // Throttled hot-save while dragging (25 ms); mouse-up always saves immediately.
    DWORD now = GetTickCount();
    if (g_canvasLastSave == 0 || (DWORD)(now - g_canvasLastSave) >= 25) {
        g_canvasLastSave = now;
        SaveCurrentSettings();
    }
}

void CanvasMouseUp(HWND hwnd) {
    if (g_drag != CTL_CANVAS) return;
    ReleaseCapture();
    int mode = g_canvasMode;
    bool moved = g_canvasMoved;
    g_canvasMode = CD_NONE;
    g_canvasHandle = -1;
    g_canvasMoved = false;
    g_canvasHoverCode = -1;
    g_drag = CTL_NONE;

    if (mode == CD_BRUSH) {
        g_cfg.regionEnabled = true;
        bool ok = CommitBrushMask();
        if (hwnd) ShowToast(hwnd, ok ? L"✓ 画笔蒙版已保存并生效" : L"写入画笔蒙版失败");
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    if ((mode == CD_DRAW || mode == CD_DRAW_GRAD) && !moved &&
        g_activeRegion >= 0 && g_activeRegion < (int)g_cfg.regions.size()) {
        // Plain click on empty canvas must not destroy the current region.
        g_cfg.regions[g_activeRegion] = g_canvasOrig;
    }
    if (moved) {
        g_cfg.regionEnabled = true;
        SaveCurrentSettings();
        if (hwnd) ShowToast(hwnd, L"✓ 选区已更新并实时生效");
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

// ---------------- Layer operations and shape helpers (pure logic) ----------------
bool AddRegionLayer() {
    EnsureRegions();
    if ((int)g_cfg.regions.size() >= kMaxRegions) return false;
    // Stagger newly added layers so consecutive additions never hide on top of each other.
    int idx = (int)g_cfg.regions.size();
    double ox = 0.14 + (idx % 4) * 0.08;
    double oy = 0.14 + ((idx / 2) % 3) * 0.08;
    HdrRegion r;
    r.x = ClampD(ox, 0.05, 0.50);
    r.y = ClampD(oy, 0.05, 0.50);
    r.w = 0.42;
    r.h = 0.42;
    r.feather = kDefaultFeather;
    g_cfg.regions.push_back(SanitizeRegion(r));
    g_activeRegion = (int)g_cfg.regions.size() - 1;
    g_cfg.regionEnabled = true;
    return true;
}

bool DuplicateActiveRegion() {
    EnsureRegions();
    if (g_cfg.regions.empty() || (int)g_cfg.regions.size() >= kMaxRegions) return false;
    HdrRegion copy = g_cfg.regions[g_activeRegion];
    if (copy.shape == 0 || copy.shape == 1) {
        copy.x = ClampD(copy.x + 0.04, 0.0, 1.0 - copy.w);
        copy.y = ClampD(copy.y + 0.04, 0.0, 1.0 - copy.h);
    } else if (copy.shape == 2) {
        double dx = (std::min)(0.04, 1.0 - (std::max)(copy.x, copy.w));
        double dy = (std::min)(0.04, 1.0 - (std::max)(copy.y, copy.h));
        copy.x += dx; copy.w += dx; copy.y += dy; copy.h += dy;
    } else if (copy.shape == 3) {
        for (auto& p : copy.pts) {
            p.x = ClampD(p.x + 0.03, 0.0, 1.0);
            p.y = ClampD(p.y + 0.03, 0.0, 1.0);
        }
    }
    g_cfg.regions.push_back(SanitizeRegion(copy));
    g_activeRegion = (int)g_cfg.regions.size() - 1;
    g_cfg.regionEnabled = true;
    return true;
}

bool DeleteRegionAt(int idx) {
    EnsureRegions();
    if (idx < 0 || idx >= (int)g_cfg.regions.size()) return false;
    g_cfg.regions.erase(g_cfg.regions.begin() + idx);
    if (g_cfg.regions.empty()) {
        g_activeRegion = 0;
    } else if (g_activeRegion >= (int)g_cfg.regions.size()) {
        g_activeRegion = (int)g_cfg.regions.size() - 1;
    }
    ClampActiveRegion();
    return true;
}

bool DeleteActiveRegion() {
    return DeleteRegionAt(g_activeRegion);
}

// dir > 0: move active layer one step towards the top (later in the array, drawn above).
bool MoveActiveLayer(int dir) {
    EnsureRegions();
    int n = (int)g_cfg.regions.size();
    if (n <= 1) return false;
    if (dir > 0) {
        if (g_activeRegion + 1 >= n) return false;
        std::swap(g_cfg.regions[g_activeRegion], g_cfg.regions[g_activeRegion + 1]);
        g_activeRegion++;
        return true;
    }
    if (dir < 0) {
        if (g_activeRegion <= 0) return false;
        std::swap(g_cfg.regions[g_activeRegion], g_cfg.regions[g_activeRegion - 1]);
        g_activeRegion--;
        return true;
    }
    return false;
}

void ClearAllMasks() {
    g_cfg.regions.clear();
    g_activeRegion = 0;
    g_canvasMaskUndo.clear();
    g_brushMask.assign(kMaskPixels, 0);
    if (g_cfg.regionBrushEnabled || !g_cfg.regionMaskFile.empty()) {
        ClearBrushMask();
    }
    g_cfg.regionBrushEnabled = false;
    g_cfg.regionEnabled = false;
    EnsureRegions();
}

void ResetRegionLayers() {
    ClearAllMasks();
}

void SetActiveLayerMode(int mode) {
    EnsureRegions();
    if (g_cfg.regions.empty()) return;
    HdrRegion& r = g_cfg.regions[g_activeRegion];
    r.mode = ClampI(mode, 0, 2);
    r.strength = ClampD(r.strength, 0.0, MaxRegionStrength(r.mode));
}

static void PointsBBox(const std::vector<PtNorm>& pts, double& x, double& y, double& w, double& h) {
    if (pts.empty()) { x = 0.25; y = 0.25; w = 0.5; h = 0.5; return; }
    double minx = 1.0, miny = 1.0, maxx = 0.0, maxy = 0.0;
    for (const auto& p : pts) {
        minx = (std::min)(minx, p.x);
        miny = (std::min)(miny, p.y);
        maxx = (std::max)(maxx, p.x);
        maxy = (std::max)(maxy, p.y);
    }
    x = minx; y = miny; w = maxx - minx; h = maxy - miny;
}

static void FitBoxIntoUnit(double& x, double& y, double& w, double& h) {
    w = ClampD(w, kMinRegionSize, 1.0);
    h = ClampD(h, kMinRegionSize, 1.0);
    double cx = x + w * 0.5, cy = y + h * 0.5;
    x = ClampD(cx - w * 0.5, 0.0, 1.0 - w);
    y = ClampD(cy - h * 0.5, 0.0, 1.0 - h);
}

void SetActiveRegionShape(int newShape) {
    EnsureRegions();
    if (g_cfg.regions.empty()) return;
    newShape = ClampI(newShape, 0, 3);
    HdrRegion& r = g_cfg.regions[g_activeRegion];
    int old = r.shape;
    if (old == newShape) return;

    // Gradients hold p0/p1 in x,y,w,h; the other shapes hold a bounding box.
    if (old == 2) {
        double bx = (std::min)(r.x, r.w), by = (std::min)(r.y, r.h);
        double bw = std::fabs(r.w - r.x), bh = std::fabs(r.h - r.y);
        FitBoxIntoUnit(bx, by, bw, bh);
        r.x = bx; r.y = by; r.w = bw; r.h = bh;
    } else if (old == 3) {
        double bx, by, bw, bh;
        PointsBBox(r.pts, bx, by, bw, bh);
        FitBoxIntoUnit(bx, by, bw, bh);
        r.x = bx; r.y = by; r.w = bw; r.h = bh;
    }

    if (newShape == 2) {
        double x0 = r.x, x1 = r.x + r.w, cy = r.y + r.h * 0.5;
        r.x = x0; r.y = cy; r.w = x1; r.h = cy;
        r.shape = 2;
    } else if (newShape == 3) {
        if (old != 3) {
            r.pts.clear();
            r.pts.push_back(PtNorm(r.x, r.y));
            r.pts.push_back(PtNorm(r.x + r.w, r.y));
            r.pts.push_back(PtNorm(r.x + r.w, r.y + r.h));
            r.pts.push_back(PtNorm(r.x, r.y + r.h));
        }
        r.shape = 3;
    } else {
        r.shape = newShape;
    }
    r = SanitizeRegion(r);
    EnsureRegions();
}

void SetActiveGradientDir(int dir) {
    EnsureRegions();
    if (g_cfg.regions.empty()) return;
    HdrRegion& r = g_cfg.regions[g_activeRegion];
    if (r.shape != 2) return;
    switch (dir) {
    case 0: r.x = 0.5; r.y = 0.0; r.w = 0.5; r.h = 1.0; break; // top -> bottom
    case 1: r.x = 0.5; r.y = 1.0; r.w = 0.5; r.h = 0.0; break; // bottom -> top
    case 2: r.x = 0.0; r.y = 0.5; r.w = 1.0; r.h = 0.5; break; // left -> right
    default: r.x = 0.0; r.y = 0.0; r.w = 1.0; r.h = 1.0; break; // diagonal 45 deg
    }
    r = SanitizeRegion(r);
}

void InvertActiveGradient() {
    EnsureRegions();
    if (g_cfg.regions.empty()) return;
    HdrRegion& r = g_cfg.regions[g_activeRegion];
    if (r.shape != 2) return;
    double ox = r.x, oy = r.y, ow = r.w, oh = r.h;
    r.x = ow; r.y = oh; r.w = ox; r.h = oy;
    r = SanitizeRegion(r);
}

// kind: 0 triangle, 1 diamond, 2 hexagon; generated inside the current bounding box.
void SetActivePolygonPreset(int kind) {
    EnsureRegions();
    if (g_cfg.regions.empty()) return;
    HdrRegion& r = g_cfg.regions[g_activeRegion];
    double bx, by, bw, bh;
    if (r.shape == 3 && !r.pts.empty()) {
        PointsBBox(r.pts, bx, by, bw, bh);
    } else if (r.shape == 2) {
        bx = (std::min)(r.x, r.w); by = (std::min)(r.y, r.h);
        bw = std::fabs(r.w - r.x); bh = std::fabs(r.h - r.y);
    } else {
        bx = r.x; by = r.y; bw = r.w; bh = r.h;
    }
    if (bw < 0.05 || bh < 0.05) { bx = 0.15; by = 0.12; bw = 0.70; bh = 0.76; }
    bx = ClampD(bx, 0.0, 1.0);
    by = ClampD(by, 0.0, 1.0);
    bw = ClampD(bw, 0.02, 1.0 - bx);
    bh = ClampD(bh, 0.02, 1.0 - by);
    int n = kind == 0 ? 3 : (kind == 1 ? 4 : 6);
    double cx = bx + bw * 0.5, cy = by + bh * 0.5;
    double rx = bw * 0.5, ry = bh * 0.5;
    r.pts.clear();
    for (int i = 0; i < n; ++i) {
        double ang = -90.0 + 360.0 * i / n;
        double rad = DegToRad(ang);
        r.pts.push_back(PtNorm(ClampD(cx + rx * std::cos(rad), 0.0, 1.0),
                               ClampD(cy + ry * std::sin(rad), 0.0, 1.0)));
    }
    r.shape = 3;
    r = SanitizeRegion(r);
    EnsureRegions();
}

bool IsRangeOnlyMask(const HdrRegion& r) {
    return r.shape == 0 && r.x <= 0.005 && r.y <= 0.005 && r.w >= 0.995 && r.h >= 0.995
        && (r.hueEnabled || r.lumaMin > 0.5);
}

std::wstring MaskKindDisplayName(const HdrRegion& r) {
    if (IsRangeOnlyMask(r)) {
        if (r.hueEnabled && r.lumaMin > 0.5) return L"颜色 + 亮度范围";
        if (r.hueEnabled) return L"颜色范围";
        return L"亮度范围";
    }
    switch (r.shape) {
    case 1: return L"径向渐变";
    case 2: return L"线性渐变";
    case 3: return L"多边形";
    default: return L"矩形";
    }
}

bool CreateTypedMaskLayer(int kind) {
    g_createMenuMode = CMENU_NONE;
    g_eyedropperActive = false;
    if (kind == MASK_CREATE_BRUSH) {
        EnsureBrushLoaded();
        g_brushMode = 0;
        g_regionTool = TOOL_BRUSH_HDR;
        g_inspTab = 3;
        EnterMaskEditView(MTARGET_BRUSH);
        return true;
    }
    if (kind == MASK_CREATE_WAND) {
        EnsureBrushLoaded();
        EnsureWallpaperBackdrop();
        g_regionTool = TOOL_WAND;
        g_inspTab = 3;
        EnterMaskEditView(MTARGET_WAND);
        return true;
    }

    EnsureRegions();
    if ((int)g_cfg.regions.size() >= kMaxRegions) return false;

    const int idx = (int)g_cfg.regions.size();
    HdrRegion r;
    r.mode = g_cfg.regionBaseHdr ? 1 : 0;
    r.visible = true;
    r.inverted = false;
    r.strength = 100.0;
    r.feather = kDefaultFeather;

    switch (kind) {
    case MASK_CREATE_GRADIENT:
        r.shape = 2;
        r.x = 0.5; r.y = 0.0; r.w = 0.5; r.h = 0.65;
        r.feather = 4.0;
        break;
    case MASK_CREATE_RADIAL:
        r.shape = 1;
        r.x = ClampD(0.18 + (idx % 3) * 0.07, 0.05, 0.45);
        r.y = ClampD(0.15 + ((idx / 2) % 3) * 0.07, 0.05, 0.42);
        r.w = 0.48;
        r.h = 0.52;
        r.feather = 8.0;
        break;
    case MASK_CREATE_POLYGON: {
        r.shape = 3;
        const double cx = ClampD(0.45 + (idx % 3) * 0.06, 0.25, 0.72);
        const double cy = ClampD(0.45 + ((idx / 2) % 2) * 0.06, 0.25, 0.72);
        const double rx = 0.22, ry = 0.26;
        for (int i = 0; i < 6; ++i) {
            const double rad = DegToRad(-90.0 + 60.0 * i);
            r.pts.push_back(PtNorm(ClampD(cx + rx * std::cos(rad), 0.02, 0.98),
                                   ClampD(cy + ry * std::sin(rad), 0.02, 0.98)));
        }
        break;
    }
    case MASK_CREATE_COLOR_RANGE:
        r.shape = 0;
        r.x = 0.0; r.y = 0.0; r.w = 1.0; r.h = 1.0;
        r.feather = 0.0;
        r.hueEnabled = true;
        r.hueCenter = 200.0;
        r.hueRange = 35.0;
        break;
    case MASK_CREATE_LUMA_RANGE:
        r.shape = 0;
        r.x = 0.0; r.y = 0.0; r.w = 1.0; r.h = 1.0;
        r.feather = 0.0;
        r.lumaMin = 40.0;
        break;
    case MASK_CREATE_RECT:
    default:
        r.shape = 0;
        r.x = ClampD(0.14 + (idx % 4) * 0.08, 0.05, 0.50);
        r.y = ClampD(0.14 + ((idx / 2) % 3) * 0.08, 0.05, 0.50);
        r.w = 0.42;
        r.h = 0.42;
        break;
    }

    g_cfg.regions.push_back(SanitizeRegion(r));
    g_activeRegion = (int)g_cfg.regions.size() - 1;
    g_cfg.regionEnabled = true;
    g_regionTool = TOOL_SELECT;
    g_inspTab = 0;
    EnterMaskEditView(MTARGET_LAYER);

    // Tailor initial collapsible sections to the newly created mask type.
    g_secEffectOpen = true;
    if (kind == MASK_CREATE_COLOR_RANGE || kind == MASK_CREATE_LUMA_RANGE) {
        g_secShapeOpen = false;
        g_secRangeOpen = true;
        g_secColorOpen = false;
        if (kind == MASK_CREATE_COLOR_RANGE) {
            EnsureWallpaperBackdrop();
            if (g_wpBgBmp && g_showCanvasBg) g_eyedropperActive = true;
        }
    } else {
        g_secShapeOpen = true;
        g_secRangeOpen = false;
        g_secColorOpen = false;
    }
    return true;
}

void ResetActiveMaskLayer() {
    EnsureRegions();
    if (g_cfg.regions.empty()) return;
    HdrRegion& r = g_cfg.regions[g_activeRegion];
    const int keepShape = r.shape;
    const double kx = r.x, ky = r.y, kw = r.w, kh = r.h;
    const std::vector<PtNorm> kpts = r.pts;
    r = HdrRegion();
    r.shape = keepShape;
    r.x = kx; r.y = ky; r.w = kw; r.h = kh;
    r.pts = kpts;
    r.visible = true;
    r.inverted = false;
    r = SanitizeRegion(r);
}
