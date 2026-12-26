// Shared header-only HDR math helpers (C++17, no Windows / D3D dependencies).
// Included by both the DXGI proxy and the control panel so the 5-point HDR
// luminance curve and numeric clamping rules stay identical everywhere.
#pragma once

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdint>

namespace rtxhdr {

// ---------------------------------------------------------------- numeric safety
// NaN maps to the low bound for all three clamps (fail-safe, never propagates).
inline float ClampF(float v, float lo, float hi) {
    if (!(v >= lo)) return lo;
    if (v > hi) return hi;
    return v;
}

inline double ClampD(double v, double lo, double hi) {
    if (!(v >= lo)) return lo;
    if (v > hi) return hi;
    return v;
}

inline int ClampI(int v, int lo, int hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// Double -> float with saturation to the finite float range (so a huge finite
// JSON number is clamped by the sanitizer instead of turning into +inf).
inline float ClampToFloat(double v, float fallback) {
    if (!std::isfinite(v)) return fallback;
    if (v > (double)FLT_MAX) return FLT_MAX;
    if (v < -(double)FLT_MAX) return -FLT_MAX;
    // Clamp in the double domain first, then narrow. (A direct (float)v on a
    // huge constant makes MSVC fold an out-of-range float conversion and emit
    // warning C4756 under /W4.)
    const double inRange = (v > (double)FLT_MAX) ? (double)FLT_MAX
                         : (v < -(double)FLT_MAX) ? -(double)FLT_MAX : v;
    return static_cast<float>(inRange);
}

// Round-to-nearest and clamp in the double domain *before* any integer cast, so
// huge finite JSON numbers (e.g. 1e100) can never trigger float->int UB.
inline int ClampRoundToInt(double v, int lo, int hi) {
    if (!std::isfinite(v) || v <= (double)lo) return lo;
    if (v >= (double)hi) return hi;
    return (int)std::floor(v + 0.5); // safe: lo < v < hi and hi is small
}

// ---------------------------------------------------------------- 5-point HDR curve
// The five control points are evenly spaced on the x axis (black, shadow,
// midtone, highlight, peak). Only their output y values are stored.
// Sanitize: non-finite entries fall back to the linear default (i * 0.25),
// finite values are clamped to [0, 1], and the result is forced non-decreasing
// because Fritsch-Carlson needs monotone data.
inline void SanitizeCurvePoints(float pts[5]) {
    for (int i = 0; i < 5; i++) {
        const float fallback = (float)i * 0.25f;
        pts[i] = ClampF(std::isfinite(pts[i]) ? pts[i] : fallback, 0.0f, 1.0f);
    }
    for (int i = 1; i < 5; i++) pts[i] = (std::max)(pts[i], pts[i - 1]);
}

// True when the (already sanitized) points form the exact identity ramp.
// Non-finite values are treated as non-identity.
inline bool CurveIsIdentity(const float pts[5]) {
    for (int i = 0; i < 5; i++) {
        const float diff = pts[i] - (float)i * 0.25f;
        if (!(std::fabs(diff) <= 1e-4f)) return false;
    }
    return true;
}

namespace detail {

// Fritsch-Carlson monotone tangents for the 4 uniform cubic Hermite segments
// (h = 0.25). The in-place m[] update order is significant and must stay
// identical to the historical BakeCurveLut implementation.
inline void ComputeCurveTangents(const float y[5], float m[5]) {
    const float h = 0.25f;
    float d[4];
    for (int i = 0; i < 4; i++) d[i] = (y[i + 1] - y[i]) / h;
    m[0] = d[0];
    m[4] = d[3];
    for (int i = 1; i < 4; i++) m[i] = (d[i - 1] * d[i] <= 0.0f) ? 0.0f : (d[i - 1] + d[i]) * 0.5f;
    for (int i = 0; i < 4; i++) {
        if (std::fabs(d[i]) < 1e-7f) {
            m[i] = 0.0f;
            m[i + 1] = 0.0f;
            continue;
        }
        const float a = m[i] / d[i];
        const float b = m[i + 1] / d[i];
        const float s = a * a + b * b;
        if (s > 9.0f) {
            const float t = 3.0f / std::sqrt(s);
            m[i] = t * a * d[i];
            m[i + 1] = t * b * d[i];
        }
    }
}

// Evaluate the cubic Hermite spline at x in [0, 1] with precomputed tangents.
inline float EvalCurveHermite(const float y[5], const float m[5], float x) {
    const float h = 0.25f;
    int seg = (int)(x / h);
    if (seg > 3) seg = 3;
    if (seg < 0) seg = 0;
    const float u = (x - (float)seg * h) / h;
    const float u2 = u * u, u3 = u2 * u;
    const float h00 = 2.0f * u3 - 3.0f * u2 + 1.0f;
    const float h10 = u3 - 2.0f * u2 + u;
    const float h01 = -2.0f * u3 + 3.0f * u2;
    const float h11 = u3 - u2;
    const float v = h00 * y[seg] + h10 * h * m[seg] + h01 * y[seg + 1] + h11 * h * m[seg + 1];
    return (std::max)(0.0f, (std::min)(1.0f, v));
}

} // namespace detail

// Monotone cubic Hermite (Fritsch-Carlson) sampled at 256 points (x = k/255).
// Inputs are sanitized on a local copy; identity curves produce the exact
// floating-point ramp k / 255.
inline void BakeCurveLut(const float in[5], float out[256]) {
    float y[5];
    for (int i = 0; i < 5; i++) y[i] = in[i];
    SanitizeCurvePoints(y);
    if (CurveIsIdentity(y)) {
        for (int i = 0; i < 256; i++) out[i] = (float)i / 255.0f; // exact identity
        return;
    }
    float m[5];
    detail::ComputeCurveTangents(y, m);
    for (int k = 0; k < 256; k++) out[k] = detail::EvalCurveHermite(y, m, (float)k / 255.0f);
}

// Single-point evaluation of the same sanitized Fritsch-Carlson spline.
// t is clamped to [0, 1] (non-finite t behaves as 0). For an identity curve the
// exact ramp value t is returned, matching BakeCurveLut() at k / 255.
inline float EvalCurvePoint(const float pts[5], float t) {
    float y[5];
    for (int i = 0; i < 5; i++) y[i] = pts[i];
    SanitizeCurvePoints(y);
    if (!(t > 0.0f)) t = 0.0f; // also catches NaN
    else if (t > 1.0f) t = 1.0f;
    if (CurveIsIdentity(y)) return t;
    float m[5];
    detail::ComputeCurveTangents(y, m);
    return detail::EvalCurveHermite(y, m, t);
}

} // namespace rtxhdr
