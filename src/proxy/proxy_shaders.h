// HLSL source for the proxy shaders. Split into two string literals because
// MSVC's per-literal length limit is smaller than the full v2 shader source;
// GetShadersHlsl() concatenates them once per resource rebuild.
#pragma once

#include <string>

static const char* const kShadersHlslPartA = R"(
Texture2D src : register(t0);
Texture3D lutTex : register(t1);
Texture2D sdrSrc : register(t2);
Texture2D brushMaskTex : register(t3);
Texture1D curveTex : register(t4);
Texture2D bloomTex : register(t5);
SamplerState smp : register(s0);
cbuffer P : register(b0) {
    float g_white;
    float g_peak;
    float g_contrast;
    float g_saturation;
};
cbuffer PostP : register(b1) {
    float4 g_pp0; // sdrWhite, peak, rolloff, shadowLift
    float4 g_pp1; // vibrance, skinProtect, lutStrength, lutSize
    float4 g_pp2; // wbTemp [-1..1], wbTint [-1..1], curveEnabled [0/1], bloomStrength [0..1]
    float4 g_pp3; // bloomThreshold [1..3], bloomRadius [0.1..1], hasBloomTex [0/1], reserved
};
#define g_ppSdrWhite g_pp0.x
#define g_ppPeak g_pp0.y
#define g_ppRolloff g_pp0.z
#define g_ppShadowLift g_pp0.w
#define g_ppVibrance g_pp1.x
#define g_ppSkinProtect g_pp1.y
#define g_ppLutStrength g_pp1.z
#define g_ppLutSize g_pp1.w
// Layered region HDR v2 engine. RegionP is exactly 91 float4 = 1,456 bytes:
//   slot 0      g_regMeta      x: regionEnabled(0/1), y: count(0..8), z: baseHdr(0/1), w: showBorder(0/1)
//   slot 1      g_regScreen    x: aspect(w/h), y: invHeight(1.0/H px), z: postActive(0/1), w: brushEnabled(0/1)
//   slot 2      g_regBrush     x: brushStrength(0..1.5), y: brushLumaMin(0..0.95), z: hasBrushTex(0/1), w: excludeStrength(0..1)
//   slots 3..10 g_regRects[8]  rect/ellipse:(x,y,w,h); gradient:(p0.x,p0.y,p1.x,p1.y)
//   slots 11..18 g_regStyle[8] x: mode(0/1/2), y: shape(0/1/2/3), z: angleRad, w: cornerRadiusNorm(0..1)
//   slots 19..26 g_regEffect[8] x: feather(0..0.20), y: strength(0..1.5), z: lumaMin(0..0.95), w: hueEnabled(0/1)
//   slots 27..34 g_regHue[8]   x: hueCenterDeg, y: hueRangeDeg, z: polyOffset(vertex slots, 0..96), w: polyCount(0..12)
//   slots 35..82 g_regPolyPts[48] two vertices per float4 (x0,y0,x1,y1), up to 96 vertices
//   slots 83..90 g_regColor[8] x: local temp [-1..1], y: contrast [-1..1], z: saturation [-1..1], w: flags (bit0=hidden, bit1=inverted)
cbuffer RegionP : register(b2) {
    float4 g_regMeta;
    float4 g_regScreen;
    float4 g_regBrush;
    float4 g_regRects[8];
    float4 g_regStyle[8];
    float4 g_regEffect[8];
    float4 g_regHue[8];
    float4 g_regPolyPts[48];
    float4 g_regColor[8];
};
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    // Clockwise fullscreen triangle: (-1,-1) -> (-1,3) -> (3,-1)
    float2 p = float2(vid & 2, (vid << 1) & 2);
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv = float2(p.x, 1.0 - p.y);
    return o;
}

float3 srgbToLinear(float3 c) {
    return (c <= 0.04045) ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

float3 linearToSrgb(float3 c) {
    c = max(c, 0.0);
    return (c <= 0.0031308) ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

// ================= Layered region HDR v2 =================
// All geometry is evaluated in "aspect space": p = (uv.x * aspect, uv.y). Both
// axes are measured in screen heights, so SDF distances, feather widths and the
// pixel-based border are uniform horizontally and vertically on any aspect ratio.

float2 RegionRotateMinus(float2 dp, float angleRad) {
    float s = sin(angleRad), c = cos(angleRad);
    // R(-angle) applied to the query offset: local->screen rotation is R(+angle),
    // i.e. positive angle is visually clockwise with y pointing down.
    return float2(dp.x * c + dp.y * s, -dp.x * s + dp.y * c);
}

// Rounded, rotated rectangle: exact rounded-box SDF in aspect space.
float RegionRoundedBoxSdf(float2 p, float4 rect, float angleRad, float radiusNorm) {
    float aspect = max(g_regScreen.x, 1e-3);
    float2 c = (rect.xy + rect.zw * 0.5) * float2(aspect, 1.0);
    float2 ha = max(rect.zw * 0.5 * float2(aspect, 1.0), 1e-4);
    float2 dp = RegionRotateMinus(p - c, angleRad);
    float rad = saturate(radiusNorm) * min(ha.x, ha.y);
    float2 q = abs(dp) - (ha - rad);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - rad;
}

// Rotated ellipse with a gradient-normalized (approximate distance) SDF.
float RegionEllipseSdf(float2 p, float4 rect, float angleRad) {
    float aspect = max(g_regScreen.x, 1e-3);
    float2 c = (rect.xy + rect.zw * 0.5) * float2(aspect, 1.0);
    float2 ha = max(rect.zw * 0.5 * float2(aspect, 1.0), 1e-4);
    float2 dp = RegionRotateMinus(p - c, angleRad);
    float2 invHa = 1.0 / ha;
    float2 e = dp * invHa;
    float k0 = length(e);
    float k1 = length(e * invHa);
    return (k1 > 1e-6) ? (k0 - 1.0) / k1 : -min(ha.x, ha.y);
}

// g_regPolyPts packs two vertices per float4; polyOffset is a vertex slot index.
float2 RegionPolyVertex(int idx) {
    float4 v = g_regPolyPts[idx >> 1];
    float2 q = ((idx & 1) != 0) ? v.zw : v.xy;
    // Config vertices are normalized UV; like all other geometry, convert them to
    // aspect space so polygon SDF distances, feather and border are uniform.
    return q * float2(max(g_regScreen.x, 1e-3), 1.0);
}

// Exact 2D polygon SDF: works for concave and convex polygons and either winding.
float RegionPolygonSdf(float2 p, int polyOffset, int polyCount) {
    float2 v0 = RegionPolyVertex(polyOffset);
    float2 d0 = p - v0;
    float dist2 = dot(d0, d0);
    float sgn = 1.0;
    int j = polyCount - 1;
    [loop] for (int i = 0; i < polyCount; i++) {
        float2 vi = RegionPolyVertex(polyOffset + i);
        float2 vj = RegionPolyVertex(polyOffset + j);
        float2 e = vj - vi;
        float2 w = p - vi;
        float2 b = w - e * clamp(dot(w, e) / max(dot(e, e), 1e-9), 0.0, 1.0);
        dist2 = min(dist2, dot(b, b));
        bool c1 = p.y >= vi.y;
        bool c2 = p.y < vj.y;
        bool c3 = e.x * w.y > e.y * w.x;
        if ((c1 && c2 && c3) || (!c1 && !c2 && !c3)) sgn = -sgn;
        j = i;
    }
    return sgn * sqrt(max(dist2, 0.0));
}

int RegionLayerMode(int k) {
    return (int)clamp(floor(g_regStyle[k].x + 0.5), 0.0, 2.0);
}

int RegionLayerShape(int k) {
    return (int)clamp(floor(g_regStyle[k].y + 0.5), 0.0, 3.0);
}

float RegionLayerSdf(float2 uv, int k, float aspect) {
    float2 p = uv * float2(aspect, 1.0);
    float4 rect = g_regRects[k];
    float4 style = g_regStyle[k];
    int shape = RegionLayerShape(k);
    float sdf;
    if (shape == 1) {
        sdf = RegionEllipseSdf(p, rect, style.z);
    } else if (shape == 3) {
        int polyOffset = (int)clamp(floor(g_regHue[k].z + 0.5), 0.0, 96.0);
        int polyCount = (int)clamp(floor(g_regHue[k].w + 0.5), 0.0, 12.0);
        if (polyCount >= 3 && polyOffset + polyCount <= 96) {
            sdf = RegionPolygonSdf(p, polyOffset, polyCount);
        } else {
            // Defensive fallback: config sanitization already supplies a 4-point diamond.
            sdf = RegionRoundedBoxSdf(p, rect, 0.0, style.w);
        }
    } else {
        sdf = RegionRoundedBoxSdf(p, rect, style.z, style.w);
    }
    return sdf;
}

// Gradient parameter: p0 = 100% effect, p1 = 0% effect, both in aspect space.
float RegionGradientT(float2 p, float4 rect) {
    float aspect = max(g_regScreen.x, 1e-3);
    float2 p0 = rect.xy * float2(aspect, 1.0);
    float2 p1 = rect.zw * float2(aspect, 1.0);
    float2 v = p1 - p0;
    return saturate(dot(p - p0, v) / max(dot(v, v), 1e-6));
}

float RegionLayerSpatialMask(float2 uv, int k, float aspect) {
    float mask = 1.0;
    int shape = RegionLayerShape(k);
    if (shape == 2) {
        float t = RegionGradientT(uv * float2(aspect, 1.0), g_regRects[k]);
        mask = 1.0 - smoothstep(0.0, 1.0, t);
    } else {
        float feather = clamp(g_regEffect[k].x, 0.0, 0.20);
        float sdf = RegionLayerSdf(uv, k, aspect);
        if (feather <= 1e-4) mask = (sdf <= 0.0) ? 1.0 : 0.0; // hard edge at 0%
        else mask = 1.0 - smoothstep(-feather * 0.5, feather * 0.5, sdf);
    }
    return mask;
}

float3 RegionRgbToHsv(float3 c) {
    float4 K = float4(0.0, -1.0 / 3.0, 2.0 / 3.0, -1.0);
    float4 p = lerp(float4(c.bg, K.wz), float4(c.gb, K.xy), step(c.b, c.g));
    float4 q = lerp(float4(p.xyw, c.r), float4(c.r, p.yzx), step(p.x, c.r));
    float d = q.x - min(q.w, q.y);
    float e = 1.0e-10;
    return float3(abs(q.z + (q.w - q.y) / (6.0 * d + e)), d / (q.x + e), q.x);
}

// Per-layer content gate: lumaMin and optional hue window (computed on the SDR
// source). gate == 1 when neither is enabled, so modes 0/1/2 are unaffected.
float RegionLayerGate(float3 sdrSrgb, int k) {
    float gate = 1.0;
    float lumaMin = clamp(g_regEffect[k].z, 0.0, 0.95);
    if (lumaMin > 0.005) {
        float luma = dot(sdrSrgb, float3(0.2126, 0.7152, 0.0722));
        gate *= smoothstep(lumaMin - 0.08, lumaMin + 0.08, luma);
    }
    if (g_regEffect[k].w > 0.5) {
        float3 hsv = RegionRgbToHsv(sdrSrgb);
        float hueDeg = hsv.x * 360.0;
        float dh = abs(hueDeg - g_regHue[k].x);
        dh = min(dh, 360.0 - dh);
        float hueRange = clamp(g_regHue[k].y, 5.0, 90.0);
        gate *= (1.0 - smoothstep(hueRange * 0.7, hueRange, dh)) * smoothstep(0.08, 0.22, hsv.y);
    }
    return gate;
}

float RegionBrushLumaGate(float3 sdrSrgb) {
    float lumaMin = clamp(g_regBrush.y, 0.0, 0.95);
    if (lumaMin <= 0.005) return 1.0;
    float luma = dot(sdrSrgb, float3(0.2126, 0.7152, 0.0722));
    return smoothstep(lumaMin - 0.08, lumaMin + 0.08, luma);
}

float3 EvalHdrStrength(float3 sdrLin, float3 hdrCol, float strength, float peakW) {
    float s = max(strength, 0.0);
    if (s <= 1.0) return lerp(sdrLin, hdrCol, s);
    return min(hdrCol + max(hdrCol - sdrLin, 0.0) * ((s - 1.0) * 1.4), peakW);
}

// v1.2.1 per-layer local colour grade, applied to the layer's target colour
// before it is blended into the composite. lc = (temp, contrast, saturation)
// normalized to [-1, 1]; all three near zero => fast path returns c unchanged.
float3 RegionLocalColor(float3 c, int k, float sdrW) {
    float3 lc = g_regColor[k].xyz;
    if (max(max(abs(lc.x), abs(lc.y)), abs(lc.z)) < 1e-4) return c;
    if (abs(lc.x) > 1e-4) {
        // Same energy-conserving linear RGB gain as the global white balance.
        float3 gain = float3(1.0 + lc.x * 0.18, 1.0, 1.0 - lc.x * 0.18);
        gain /= max(dot(gain, float3(0.2126, 0.7152, 0.0722)), 1e-4);
        c *= gain;
    }
    if (abs(lc.y) > 1e-4) {
        // HDR-safe contrast around the SDR mid-grey pivot; negative values
        // compress toward the pivot, positive values expand, never below 0.
        float pivot = max(sdrW * 0.5, 1e-3);
        float slope = 1.0 + lc.y * 0.75;
        c = max((c - pivot) * slope + pivot, 0.0);
    }
    if (abs(lc.z) > 1e-4) {
        float y = dot(c, float3(0.2126, 0.7152, 0.0722));
        c = max(lerp(float3(y, y, y), c, 1.0 + lc.z), 0.0);
    }
    return max(c, 0.0);
}

)";

static const char* const kShadersHlslPartB = R"(
// Mode colors (sRGB -> linear scRGB, scaled to the active SDR white level):
// HDR enhance = #76B900 green, SDR exclude = #F59E0B amber, eye-care dim = #60A5FA blue.
float3 RegionBorderColor(int mode, float sdrW) {
    if (mode == 1) return srgbToLinear(float3(245.0, 158.0, 11.0) / 255.0) * sdrW;
    if (mode == 2) return srgbToLinear(float3(96.0, 165.0, 250.0) / 255.0) * sdrW;
    return srgbToLinear(float3(118.0, 185.0, 0.0) / 255.0) * sdrW;
}

// ~2px core plus anti-aliased falloff (strictly proportional to 1/H pixel units).
float RegionStrokeAlpha(float dist, float invHeight) {
    float hwOuter = 2.2 * invHeight;
    float hwInner = min(1.0 * invHeight, hwOuter);
    return saturate((hwOuter - dist) / max(hwOuter - hwInner, 1e-9));
}

// Gradient preview: t=0.5 middle line plus ring markers at p0 / p1.
float RegionGradientBorderAlpha(float2 uv, int k, float invHeight) {
    float aspect = max(g_regScreen.x, 1e-3);
    float2 p = uv * float2(aspect, 1.0);
    float4 rect = g_regRects[k];
    float2 p0 = rect.xy * float2(aspect, 1.0);
    float2 p1 = rect.zw * float2(aspect, 1.0);
    float2 v = p1 - p0;
    float len = length(v);
    float a = 0.0;
    if (len > 1e-4) {
        float2 dir = v / len;
        float2 mid = (p0 + p1) * 0.5;
        a = RegionStrokeAlpha(abs(dot(p - mid, dir)), invHeight);
    }
    float ringR = 6.0 * invHeight;
    a = max(a, RegionStrokeAlpha(abs(length(p - p0) - ringR), invHeight));
    a = max(a, RegionStrokeAlpha(abs(length(p - p1) - ringR), invHeight));
    return a;
}

float RegionLayerBorderAlpha(float2 uv, int k, float aspect, float invHeight) {
    float a;
    if (RegionLayerShape(k) == 2) a = RegionGradientBorderAlpha(uv, k, invHeight);
    else a = RegionStrokeAlpha(abs(RegionLayerSdf(uv, k, aspect)), invHeight);
    return a;
}

// Shared region + brush + border compositor, used by both PSPostProcess and
// PSHdrFallback. sdrSrgb is saturate(sdrSrc.Sample); hdrCol is the HDR candidate
// (post-graded in the PS path). Called only when g_regMeta.x > 0.5.
float3 ComposeRegions(float2 uv, float3 sdrSrgb, float3 hdrCol, float sdrW, float peakW) {
    float aspect = max(g_regScreen.x, 1e-3);
    float invHeight = max(g_regScreen.y, 1e-9);
    float3 sdrLin = srgbToLinear(sdrSrgb) * sdrW;
    int count = (int)clamp(floor(g_regMeta.y + 0.5), 0.0, 8.0);
    float3 cur = (g_regMeta.z > 0.5) ? hdrCol : sdrLin; // baseHdr selects the starting point

    // Layers are composited in array order: index 0 (bottom) -> count-1 (top).
    [loop] for (int k = 0; k < 8; k++) {
        if (k >= count) break;
        int flags = (int)floor(g_regColor[k].w + 0.5);
        if ((flags & 1) != 0) continue; // hidden layer: no effect, no border
        float spatialMask = RegionLayerSpatialMask(uv, k, aspect);
        float gate = RegionLayerGate(sdrSrgb, k); // 1 when lumaMin == 0 && hue disabled
        float w = spatialMask * gate;
        if ((flags & 2) != 0) w = 1.0 - w; // invert spatialMask * gate
        int mode = RegionLayerMode(k);
        float strength = g_regEffect[k].y;
        float3 target;
        if (mode == 0) {
            target = EvalHdrStrength(sdrLin, hdrCol, strength, peakW);
        } else if (mode == 1) {
            target = sdrLin;
            w *= saturate(strength);
        } else {
            target = sdrLin * (1.0 - clamp(strength, 0.0, 0.85));
        }
        // v1.2.1 local colour grade (temp / contrast / saturation) on this
        // layer's target colour; a zero-grade layer skips the work entirely.
        target = RegionLocalColor(target, k, sdrW);
        cur = lerp(cur, target, saturate(w));
    }

    // Freehand RG8 mask: R = HDR enhance weight (subject to brushLumaMin),
    // G = SDR exclude weight (direct). Both are sampled in normalized screen UV.
    if (g_regScreen.w > 0.5 && g_regBrush.z > 0.5) {
        float2 b = brushMaskTex.Sample(smp, uv).rg;
        float rWeight = saturate(b.r * RegionBrushLumaGate(sdrSrgb));
        float3 hdrBrush = EvalHdrStrength(sdrLin, hdrCol, g_regBrush.x, peakW);
        cur = lerp(cur, hdrBrush, rWeight);
        cur = lerp(cur, sdrLin, saturate(b.g * g_regBrush.w));
    }

    return max(cur, 0.0);
}

// Borders are drawn very last (after global post-processing) so post-grading
// never tints or distorts the mode-coloured preview outlines.
float3 ComposeRegionBorders(float2 uv, float3 cur, float sdrW) {
    float aspect = max(g_regScreen.x, 1e-3);
    float invHeight = max(g_regScreen.y, 1e-9);
    int count = (int)clamp(floor(g_regMeta.y + 0.5), 0.0, 8.0);
    [loop] for (int kb = 0; kb < 8; kb++) {
        if (kb >= count) break;
        int bflags = (int)floor(g_regColor[kb].w + 0.5);
        if ((bflags & 1) != 0) continue; // hidden layer: no border
        float a = RegionLayerBorderAlpha(uv, kb, aspect, invHeight);
        if (a > 0.0) cur = lerp(cur, RegionBorderColor(RegionLayerMode(kb), sdrW), a);
    }
    return max(cur, 0.0);
}

// Format conversion copy (e.g. BGRA8 -> RGBA8)
float4 PSCopy(VSOut i) : SV_Target {
    return float4(saturate(src.Sample(smp, i.uv).rgb), 1.0);
}

// Neutral sRGB -> linear scRGB scaled by Windows SDR white level (when HDR master switch is OFF)
float4 PSNeutral(VSOut i) : SV_Target {
    float3 s = saturate(src.Sample(smp, i.uv).rgb);
    float3 lin = srgbToLinear(s);
    return float4(max(lin * g_white, 0.0), 1.0);
}

// Analytical HDR fallback (only if NGX TrueHDR is unavailable)
float4 PSHdrFallback(VSOut i) : SV_Target {
    float3 s = saturate(src.Sample(smp, i.uv).rgb);
    float3 lin = srgbToLinear(s);
    float3 c = pow(max(lin, 1e-6) / 0.18, lerp(0.85, 1.35, g_contrast)) * 0.18;
    float3 hdr = c * g_white;
    float y = dot(hdr, float3(0.2126, 0.7152, 0.0722));
    hdr = lerp(float3(y, y, y), hdr, 1.0 + (g_saturation - 0.5) * 1.25);
    float mx = max(max(hdr.r, hdr.g), hdr.b);
    if (mx > g_peak) hdr *= g_peak / mx;
    hdr = max(hdr, 0.0);

    if (g_regMeta.x > 0.5) {
        // Same region/brush/border compositor as PSPostProcess. In the fallback
        // pass t0 and t2 are both bound to the SDR shadow buffer.
        float sdrW = max(g_ppSdrWhite, 0.5);
        float peakW = max(g_ppPeak, sdrW * 1.2);
        hdr = ComposeRegions(i.uv, s, hdr, sdrW, peakW);
        if (g_regMeta.w > 0.5) hdr = ComposeRegionBorders(i.uv, hdr, sdrW);
    }
    return float4(max(hdr, 0.0), 1.0);
}

// Linear scRGB Post-Processing & Region Compositing (applied after NGX TrueHDR).
// Pipeline order:
//   1) Selective HDR bloom on the TrueHDR candidate (so SDR-excluded areas
//      never receive phantom HDR bloom spill);
//   2) Region HDR compositing (decides HDR vs SDR vs dim per pixel);
//   3) Global post-processing (shadow lift, roll-off, vibrance, 3D LUT, white
//      balance, 5-point curve) uniformly across the ENTIRE composited frame so
//      global grading is independent of Region HDR masks;
//   4) Optional mode-coloured region preview borders drawn last, un-tinted.
float4 PSPostProcess(VSOut i) : SV_Target {
    float3 hdr = max(src.Sample(smp, i.uv).rgb, 0.0);
    float sdrW = max(g_ppSdrWhite, 0.5);
    float peakW = max(g_ppPeak, sdrW * 1.2);

    // 1. Selective HDR bloom composite (t5 holds the blurred quarter-res glow).
    if (g_regScreen.z > 0.5 && g_pp3.z > 0.5 && g_pp2.w > 0.001) {
        float3 glow = max(bloomTex.Sample(smp, i.uv).rgb, 0.0);
        hdr += glow * (g_pp2.w * 0.65);
    }

    // 2. Region compositing: blends raw TrueHDR (+bloom) vs native SDR per mask.
    if (g_regMeta.x > 0.5) {
        float3 sdrSrgb = saturate(sdrSrc.Sample(smp, i.uv).rgb);
        hdr = ComposeRegions(i.uv, sdrSrgb, hdr, sdrW, peakW);
    }

    // 3. Global post-processing across the entire wallpaper (both HDR & SDR areas).
    if (g_regScreen.z > 0.5) {
    // 3a. Shadow Lift / Black Level (dark toe only, preserves pure black & midtones)
    if (abs(g_ppShadowLift) > 0.001) {
        float y = dot(hdr, float3(0.2126, 0.7152, 0.0722));
        float yn = y / sdrW;
        float wShadow = 1.0 - smoothstep(0.0, 0.35, yn);
        if (y > 1e-5 && wShadow > 0.001) {
            float gamma = (g_ppShadowLift > 0.0)
                ? (1.0 - g_ppShadowLift * 0.65)
                : (1.0 + (-g_ppShadowLift) * 0.75);
            float yTarget = pow(max(yn, 1e-5), gamma) * sdrW;
            float yNew = lerp(y, yTarget, wShadow * 0.85);
            hdr *= (yNew / y);
        }
    }

    // 3b. Highlight Roll-off (smooth C1 Reinhard knee above knee threshold)
    if (g_ppRolloff > 0.001) {
        float mx = max(hdr.r, max(hdr.g, hdr.b));
        float knee = sdrW * lerp(1.25, 0.75, g_ppRolloff);
        float targetMax = lerp(peakW, max(sdrW * 1.45, peakW * 0.55), g_ppRolloff);
        if (mx > knee) {
            float over = mx - knee;
            float headroom = max(targetMax - knee, 0.15);
            float compressed = knee + headroom * (over / (over + headroom));
            hdr *= (compressed / mx);
        }
    }

    // 3c. Vibrance + Skin-Tone Protection
    if (abs(g_ppVibrance) > 0.001) {
        float3 cn = hdr / max(hdr + sdrW * 0.5, 1e-5);
        float cMax = max(cn.r, max(cn.g, cn.b));
        float cMin = min(cn.r, min(cn.g, cn.b));
        float sat = (cMax > 1e-5) ? (cMax - cMin) / cMax : 0.0;

        float skinMask = 0.0;
        if (g_ppSkinProtect > 0.5 && cMax > 0.02) {
            float3 nr = cn / cMax;
            float rDom = smoothstep(0.82, 0.98, nr.r);
            float gRange = smoothstep(0.35, 0.55, nr.g) * (1.0 - smoothstep(0.82, 0.96, nr.g));
            float bBelow = smoothstep(0.03, 0.16, nr.g - nr.b);
            skinMask = rDom * gRange * bBelow;
        }

        float vibWeight = (1.0 - sat * 0.75) * (1.0 - skinMask * 0.85);
        float satScale = max(0.0, 1.0 + g_ppVibrance * 0.75 * vibWeight);
        float y = dot(hdr, float3(0.2126, 0.7152, 0.0722));
        hdr = max(lerp(float3(y, y, y), hdr, satScale), 0.0);
    }

    // 3d. HDR-safe 3D LUT (.cube) grading
    if (g_ppLutSize > 1.5 && g_ppLutStrength > 0.001) {
        float mx = max(hdr.r, max(hdr.g, hdr.b));
        float scale = max(mx, sdrW);
        float3 lin01 = saturate(hdr / scale);
        float3 srgb01 = saturate(linearToSrgb(lin01));
        float invN = 1.0 / g_ppLutSize;
        float3 uvw = srgb01 * (1.0 - invN) + 0.5 * invN;
        float3 gradedSrgb = saturate(lutTex.SampleLevel(smp, uvw, 0).rgb);
        float3 gradedHdr = srgbToLinear(gradedSrgb) * scale;
        hdr = lerp(hdr, gradedHdr, g_ppLutStrength);
    }

    // 3e. Energy-conserving global white balance (linear RGB gain normalized so
    //     that neutral grey keeps its exact luminance).
    if (abs(g_pp2.x) + abs(g_pp2.y) > 0.001) {
        float wbT = g_pp2.x, wbTint = g_pp2.y;
        float3 wbGain = float3(1.0 + wbT * 0.18 + wbTint * 0.06,
                               1.0 - wbTint * 0.12,
                               1.0 - wbT * 0.18 + wbTint * 0.06);
        wbGain /= max(dot(wbGain, float3(0.2126, 0.7152, 0.0722)), 1e-4);
        hdr *= wbGain;
    }

    // 3f. Five-point HDR luminance curve: perceptual log2 mapping [0,1] through
    //     the 256-entry 1D LUT, inverse mapping back to linear, hue preserved.
    if (g_pp2.z > 0.5) {
        float y = dot(hdr, float3(0.2126, 0.7152, 0.0722));
        if (y > 1e-5) {
            float denom = max(log2(1.0 + peakW / sdrW * 4.0), 1e-5);
            float t = saturate(log2(1.0 + y / sdrW * 4.0) / denom);
            float tNew = saturate(curveTex.SampleLevel(smp, t, 0).r);
            float yNew = max(pow(2.0, tNew * denom) - 1.0, 0.0) * sdrW * 0.25;
            hdr *= yNew / y;
        }
    }
    }

    // 4. Optional preview borders drawn last so post-grading never tints them.
    if (g_regMeta.x > 0.5 && g_regMeta.w > 0.5) {
        hdr = ComposeRegionBorders(i.uv, hdr, sdrW);
    }
    return float4(max(hdr, 0.0), 1.0);
}

// ================= Selective HDR Bloom passes (v1.2.1) =================
// Soft-knee bright pass: energy above sdrW * bloomThreshold (g_pp3.x).
float4 PSBloomExtract(VSOut i) : SV_Target {
    float3 c = max(src.Sample(smp, i.uv).rgb, 0.0);
    float sdrW = max(g_pp0.x, 0.5);
    float threshold = sdrW * clamp(g_pp3.x, 1.0, 3.0);
    float knee = max(threshold * 0.5, 1e-3);
    float br = max(c.r, max(c.g, c.b));
    float over = max(br - threshold, 0.0);          // hard zero below the threshold
    float soft = saturate(over / knee);             // smoothstep soft knee above it
    float kneeWeight = soft * soft * (3.0 - 2.0 * soft);
    float contrib = over * kneeWeight / max(br, 1e-5);
    return float4(max(c * contrib, 0.0), 1.0);
}

// 9-tap separable Gaussian blur, quarter resolution, step scaled by bloomRadius.
float4 PSBloomBlurH(VSOut i) : SV_Target {
    float2 texel = float2(g_regScreen.y / max(g_regScreen.x, 1e-3), g_regScreen.y) * 4.0;
    float stepPx = lerp(0.6, 2.4, saturate(g_pp3.y));
    float2 d = float2(texel.x * stepPx, 0.0);
    float3 c = src.Sample(smp, i.uv).rgb * 0.2270270270;
    c += (src.Sample(smp, i.uv + d * 1.0).rgb + src.Sample(smp, i.uv - d * 1.0).rgb) * 0.1945945946;
    c += (src.Sample(smp, i.uv + d * 2.0).rgb + src.Sample(smp, i.uv - d * 2.0).rgb) * 0.1216216216;
    c += (src.Sample(smp, i.uv + d * 3.0).rgb + src.Sample(smp, i.uv - d * 3.0).rgb) * 0.0540540541;
    c += (src.Sample(smp, i.uv + d * 4.0).rgb + src.Sample(smp, i.uv - d * 4.0).rgb) * 0.0162162162;
    return float4(max(c, 0.0), 1.0);
}

float4 PSBloomBlurV(VSOut i) : SV_Target {
    float2 texel = float2(g_regScreen.y / max(g_regScreen.x, 1e-3), g_regScreen.y) * 4.0;
    float stepPx = lerp(0.6, 2.4, saturate(g_pp3.y));
    float2 d = float2(0.0, texel.y * stepPx);
    float3 c = src.Sample(smp, i.uv).rgb * 0.2270270270;
    c += (src.Sample(smp, i.uv + d * 1.0).rgb + src.Sample(smp, i.uv - d * 1.0).rgb) * 0.1945945946;
    c += (src.Sample(smp, i.uv + d * 2.0).rgb + src.Sample(smp, i.uv - d * 2.0).rgb) * 0.1216216216;
    c += (src.Sample(smp, i.uv + d * 3.0).rgb + src.Sample(smp, i.uv - d * 3.0).rgb) * 0.0540540541;
    c += (src.Sample(smp, i.uv + d * 4.0).rgb + src.Sample(smp, i.uv - d * 4.0).rgb) * 0.0162162162;
    return float4(max(c, 0.0), 1.0);
}
)";

static std::string GetShadersHlsl() {
    return std::string(kShadersHlslPartA) + kShadersHlslPartB;
}
