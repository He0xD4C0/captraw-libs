// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Self-contained smoke test for the pure CPU DCP tables slice. CaptRAW-written
// test code (no ART test sources); expected values are hand-computed or come
// from independent reference formulas in this file.
#include "captraw/dcp_tables.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <utility>
#include <vector>

namespace {

using namespace captraw::dcp;

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(condition)) {                                                     \
            ++g_failures;                                                       \
            std::fprintf(                                                       \
                stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);    \
        }                                                                       \
    } while (false)

#define CHECK_NEAR(actual, expected, tolerance)                                 \
    do {                                                                        \
        ++g_checks;                                                             \
        const double a_ = static_cast<double>(actual);                          \
        const double e_ = static_cast<double>(expected);                        \
        const double t_ = static_cast<double>(tolerance);                       \
        if (!(std::fabs(a_ - e_) <= t_) && !(std::isnan(a_) && std::isnan(e_))) { \
            ++g_failures;                                                       \
            std::fprintf(stderr,                                                \
                         "FAIL %s:%d: %s = %.9g, expected %.9g (tol %.3g)\n",   \
                         __FILE__, __LINE__, #actual, a_, e_, t_);              \
        }                                                                       \
    } while (false)

HsbModify mod(float hue, float sat, float val)
{
    return HsbModify{hue, sat, val};
}

DcpTableDims dims(std::uint32_t h, std::uint32_t s, std::uint32_t v)
{
    DcpTableDims d;
    d.hue_divisions = h;
    d.sat_divisions = s;
    d.val_divisions = v;
    return d;
}

DcpCurvePoint pt(double x, double y)
{
    return DcpCurvePoint{x, y};
}

// ---------------------------------------------------------------------------
// Independent reference formulas used only by the test.
// ---------------------------------------------------------------------------

float refHueInterp(float f0, float hue0, float f1, float hue1)
{
    // ART dcp.cc hue_interpolate formula, rewritten independently.
    float a = std::fmod(hue0, 360.0f);
    float b = std::fmod(hue1, 360.0f);
    float d = b - a;
    if (a > b) {
        std::swap(a, b);
        std::swap(f0, f1);
        d = -d;
    }
    if (d > 180.0f) {
        a += 360.0f;
        return std::fmod((f0 * f1) * a + f1 * (b - a), 360.0f);
    }
    return f0 * a + f1 * b;
}

double refGamma2(double x)
{
    return x <= 0.003040 ? x * 12.92310
                         : 1.055 * std::exp(std::log(x) / 2.4) - 0.055;
}
double refIgamma2(double x)
{
    return x <= 0.039286 ? x / 12.92310
                         : std::exp(std::log((x + 0.055) / 1.055) * 2.4);
}
float refGammaTab(bool encode, int index)
{
    const double x = static_cast<double>(index) / 65535.0;
    return static_cast<float>(encode ? refGamma2(x) : refIgamma2(x));
}
float refSrgbLut(bool encode, float index)
{
    int idx;
    if (index < 0.0f || index != index) {
        idx = 0;
    } else if (index > 65534.0f) {
        idx = 65534;
    } else {
        idx = static_cast<int>(index);
    }
    const float diff = index - static_cast<float>(idx);
    const float p1 = refGammaTab(encode, idx);
    const float p2 = refGammaTab(encode, idx + 1) - p1;
    return p1 + p2 * diff;
}

void refHsvToRgb(float h, float s, float v, float& r, float& g, float& b)
{
    const float value = v * 65535.0f;
    const float vs = value * s;
    const float p = value - vs;
    float hh = std::fmod(h, 6.0f);
    if (hh < 0.0f) {
        hh += 6.0f;
    }
    const int sector = static_cast<int>(hh);
    const float f = hh - static_cast<float>(sector);
    const float q = value - f * vs;
    const float t = p + value - q;
    switch (sector) {
    case 1:
        r = q;
        g = value;
        b = p;
        break;
    case 2:
        r = p;
        g = value;
        b = t;
        break;
    case 3:
        r = p;
        g = q;
        b = value;
        break;
    case 4:
        r = t;
        g = p;
        b = value;
        break;
    case 5:
        r = value;
        g = p;
        b = q;
        break;
    default:
        r = value;
        g = t;
        b = p;
        break;
    }
}

struct RefCurve {
    // 0 = DiagonalCurve identity fallback (getVal(t) == t), 1 = linear,
    // 2 = natural cubic spline.
    int kind = 0;
    std::vector<double> xs;
    std::vector<double> ys;
    std::vector<double> ypp;
};

RefCurve refMakeCurve(const std::vector<DcpCurvePoint>& pts)
{
    RefCurve c;
    const std::size_t n = pts.size();
    for (std::size_t i = 0; i < n; ++i) {
        c.xs.push_back(pts[i].x);
        c.ys.push_back(pts[i].y);
    }
    bool diagonal_identity = c.xs[0] == 0.0 && c.xs[n - 1u] == 1.0;
    if (diagonal_identity) {
        for (std::size_t i = 0; i < n; ++i) {
            if (std::fabs(c.xs[i] - c.ys[i]) >= 0.000009) {
                diagonal_identity = false;
                break;
            }
        }
    }
    if (diagonal_identity) {
        c.kind = 0;
        return c;
    }
    if (n <= 2u) {
        c.kind = 1;
        return c;
    }
    c.kind = 2;
    c.ypp.assign(n, 0.0);
    std::vector<double> u(n, 0.0);
    for (std::size_t i = 1; i + 1u < n; ++i) {
        const double sig =
            (c.xs[i] - c.xs[i - 1u]) / (c.xs[i + 1u] - c.xs[i - 1u]);
        const double p = sig * c.ypp[i - 1u] + 2.0;
        c.ypp[i] = (sig - 1.0) / p;
        u[i] = ((c.ys[i + 1u] - c.ys[i]) / (c.xs[i + 1u] - c.xs[i]) -
                (c.ys[i] - c.ys[i - 1u]) / (c.xs[i] - c.xs[i - 1u]));
        u[i] = (6.0 * u[i] / (c.xs[i + 1u] - c.xs[i - 1u]) -
                sig * u[i - 1u]) /
               p;
    }
    for (std::size_t k = n - 1u; k-- > 0u;) {
        c.ypp[k] = c.ypp[k] * c.ypp[k + 1u] + u[k];
    }
    return c;
}

double refCurveGet(const RefCurve& c, double t)
{
    if (c.kind == 0) {
        return t;
    }
    const std::size_t n = c.xs.size();
    if (t > c.xs[n - 1u]) {
        return c.ys[n - 1u];
    }
    if (t < c.xs[0]) {
        return c.ys[0];
    }
    std::size_t lo = 0;
    std::size_t hi = n - 1u;
    while (hi > lo + 1u) {
        const std::size_t mid = (lo + hi) / 2u;
        if (c.xs[mid] > t) {
            hi = mid;
        } else {
            lo = mid;
        }
    }
    const double h = c.xs[hi] - c.xs[lo];
    if (c.kind == 1) {
        return c.ys[lo] + (t - c.xs[lo]) * (c.ys[hi] - c.ys[lo]) / h;
    }
    const double a = (c.xs[hi] - t) / h;
    const double b = (t - c.xs[lo]) / h;
    const double r =
        a * c.ys[lo] + b * c.ys[hi] +
        ((a * a * a - a) * c.ypp[lo] + (b * b * b - b) * c.ypp[hi]) *
            (h * h) * 0.1666666666666666666666666666666;
    return std::max(r, 0.0);
}

std::vector<float> refBuildLut(const std::vector<DcpCurvePoint>& pts)
{
    const RefCurve c = refMakeCurve(pts);
    std::vector<float> lut(65536u);
    for (int i = 0; i < 65536; ++i) {
        const double t = static_cast<double>(static_cast<float>(i) / 65535.0f);
        lut[static_cast<std::size_t>(i)] =
            static_cast<float>(refCurveGet(c, t)) * 65535.0f;
    }
    return lut;
}

float refLutLookup(const std::vector<float>& lut, float val)
{
    if (val < 0.0f) {
        val = 0.0f;
    }
    if (val != val) {
        return lut[0];
    }
    if (val > 65534.0f) {
        return lut[65535u];
    }
    const int idx = static_cast<int>(val);
    const float diff = val - static_cast<float>(idx);
    const float p1 = lut[static_cast<std::size_t>(idx)];
    const float p2 = lut[static_cast<std::size_t>(idx) + 1u] - p1;
    return p1 + p2 * diff;
}

void refAdobeApply(const std::vector<float>& lut, float& ir, float& ig,
                   float& ib)
{
    float r = std::max(0.0f, std::min(ir, 65535.0f));
    float g = std::max(0.0f, std::min(ig, 65535.0f));
    float b = std::max(0.0f, std::min(ib, 65535.0f));
    const auto tone = [&lut](float& rr, float& gg, float& bb) {
        const float rold = rr;
        const float gold = gg;
        const float bold = bb;
        rr = refLutLookup(lut, rold);
        bb = refLutLookup(lut, bold);
        gg = bb + ((rr - bb) * (gold - bold) / (rold - bold));
    };
    if (r >= g) {
        if (g > b) {
            tone(r, g, b);
        } else if (b > r) {
            tone(b, r, g);
        } else if (b > g) {
            tone(r, b, g);
        } else {
            r = refLutLookup(lut, r);
            g = refLutLookup(lut, g);
            b = g;
        }
    } else {
        if (r >= b) {
            tone(g, r, b);
        } else if (b > g) {
            tone(b, g, r);
        } else {
            tone(g, b, r);
        }
    }
    ir = r;
    ig = g;
    ib = b;
}

// ---------------------------------------------------------------------------
// 1. DCP HSV conversions
// ---------------------------------------------------------------------------
void checkRgbHsv(float r, float g, float b, float eh, float es, float ev,
                 float tol = 1e-4f)
{
    float h = -7.0f;
    float s = -7.0f;
    float v = -7.0f;
    CHECK(rgbToHsvDcp(r, g, b, h, s, v));
    CHECK_NEAR(h, eh, tol);
    CHECK_NEAR(s, es, tol);
    CHECK_NEAR(v, ev, tol);
}

void checkHsvRgb(float h, float s, float v, float er, float eg, float eb,
                 float tol = 0.02f)
{
    float r = -1.0f;
    float g = -1.0f;
    float b = -1.0f;
    hsvToRgbDcp(h, s, v, r, g, b);
    CHECK_NEAR(r, er, tol);
    CHECK_NEAR(g, eg, tol);
    CHECK_NEAR(b, eb, tol);
}

void testRgbHsvConversions()
{
    checkRgbHsv(0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    checkRgbHsv(65535.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f);
    checkRgbHsv(0.0f, 65535.0f, 0.0f, 2.0f, 1.0f, 1.0f);
    checkRgbHsv(0.0f, 0.0f, 65535.0f, 4.0f, 1.0f, 1.0f);
    checkRgbHsv(65535.0f, 65535.0f, 0.0f, 1.0f, 1.0f, 1.0f);
    checkRgbHsv(0.0f, 65535.0f, 65535.0f, 3.0f, 1.0f, 1.0f);
    checkRgbHsv(65535.0f, 0.0f, 65535.0f, 5.0f, 1.0f, 1.0f);
    checkRgbHsv(65535.0f, 32767.5f, 0.0f, 0.5f, 1.0f, 1.0f);
    checkRgbHsv(32767.5f, 65535.0f, 32767.5f, 2.0f, 0.5f, 1.0f);
    checkRgbHsv(65535.0f, 0.0f, 32767.5f, 5.5f, 1.0f, 1.0f);
    checkRgbHsv(123.0f, 123.0f, 123.0f, 0.0f, 0.0f, 123.0f / 65535.0f);
    // |max - min| < 0.00001 takes ART's grey branch (h = s = 0).
    checkRgbHsv(1.0f, 1.000001f, 1.0f, 0.0f, 0.0f, 1.000001f / 65535.0f);
    checkRgbHsv(10000.0f, 5000.0f, 2500.0f, 1.0f / 3.0f, 0.75f,
                10000.0f / 65535.0f);

    // Negative minimum: false and outputs untouched (sentinel values).
    {
        float h = -123.0f;
        float s = -456.0f;
        float v = -789.0f;
        CHECK(!rgbToHsvDcp(-1.0f, 0.0f, 0.0f, h, s, v));
        CHECK(h == -123.0f && s == -456.0f && v == -789.0f);
        CHECK(!rgbToHsvDcp(10.0f, -0.001f, 5.0f, h, s, v));
        CHECK(h == -123.0f && s == -456.0f && v == -789.0f);
        // Zero is not negative: black is a valid (grey) conversion.
        CHECK(rgbToHsvDcp(0.0f, 0.0f, 0.0f, h, s, v));
        CHECK(h == 0.0f && s == 0.0f && v == 0.0f);
    }

    // hsv2rgbdcp: sector mapping (hue 1 = yellow, 2 = green, ...), boundaries.
    checkHsvRgb(0.0f, 1.0f, 1.0f, 65535.0f, 0.0f, 0.0f);
    checkHsvRgb(1.0f, 1.0f, 1.0f, 65535.0f, 65535.0f, 0.0f);
    checkHsvRgb(2.0f, 1.0f, 1.0f, 0.0f, 65535.0f, 0.0f);
    checkHsvRgb(3.0f, 1.0f, 1.0f, 0.0f, 65535.0f, 65535.0f);
    checkHsvRgb(4.0f, 1.0f, 1.0f, 0.0f, 0.0f, 65535.0f);
    checkHsvRgb(5.0f, 1.0f, 1.0f, 65535.0f, 0.0f, 65535.0f);
    // h == 6 wraps to the same red as sector 0 / default branch.
    checkHsvRgb(6.0f, 1.0f, 1.0f, 65535.0f, 0.0f, 0.0f);
    checkHsvRgb(0.5f, 1.0f, 1.0f, 65535.0f, 32767.5f, 0.0f);
    // Just below the h = 6 boundary: r = v, g = 0, b = (1 - f) * v.
    checkHsvRgb(5.9999f, 1.0f, 1.0f, 65535.0f, 0.0f, 6.5535f, 0.02f);
    checkHsvRgb(1.0f, 0.5f, 0.5f, 32767.5f, 32767.5f, 16383.75f);
    // sector 2, f = 0.5, s = 1, v = 50 / 65535 -> (p, v, t) = (0, 50, 25).
    checkHsvRgb(2.5f, 1.0f, 50.0f / 65535.0f, 0.0f, 50.0f, 25.0f);
    checkHsvRgb(3.0f, 0.25f, 0.8f, 39321.0f, 52428.0f, 52428.0f, 0.05f);

    // Robustness beyond ART's contract: non-finite h gives zeros, huge finite
    // h is folded modulo 6 instead of invoking undefined float->int.
    {
        float r = 1.0f;
        float g = 2.0f;
        float b = 3.0f;
        hsvToRgbDcp(std::numeric_limits<float>::quiet_NaN(), 1.0f, 1.0f, r, g,
                    b);
        CHECK(r == 0.0f && g == 0.0f && b == 0.0f);
        r = 1.0f;
        g = 2.0f;
        b = 3.0f;
        hsvToRgbDcp(std::numeric_limits<float>::infinity(), 1.0f, 1.0f, r, g,
                    b);
        CHECK(r == 0.0f && g == 0.0f && b == 0.0f);
        r = -1.0f;
        g = -1.0f;
        b = -1.0f;
        hsvToRgbDcp(1.0e30f, 1.0f, 1.0f, r, g, b);
        CHECK(std::isfinite(r) && std::isfinite(g) && std::isfinite(b));
        // A negative hue outside [0, 6) is still handled without crashing.
        r = -1.0f;
        g = -1.0f;
        b = -1.0f;
        hsvToRgbDcp(-1.0e30f, 1.0f, 1.0f, r, g, b);
        CHECK(std::isfinite(r) && std::isfinite(g) && std::isfinite(b));
    }

    // Round trips hsv -> rgb -> hsv on a grid (s = 0 has undefined hue and is
    // expected to come back as 0).
    for (int hi = 0; hi < 60; ++hi) {
        const float h = static_cast<float>(hi) * 0.1f;
        for (int si = 0; si <= 4; ++si) {
            const float s = static_cast<float>(si) * 0.25f;
            for (int vi = 0; vi <= 4; ++vi) {
                const float v = static_cast<float>(vi) * 0.25f;
                float r;
                float g;
                float b;
                hsvToRgbDcp(h, s, v, r, g, b);
                CHECK(r >= -0.05f && g >= -0.05f && b >= -0.05f);
                CHECK(r <= 65535.05f && g <= 65535.05f && b <= 65535.05f);
                float rh;
                float rs;
                float rv;
                CHECK(rgbToHsvDcp(r, g, b, rh, rs, rv));
                CHECK_NEAR(rv, v, 1e-3f);
                if (v > 0.01f) {
                    CHECK_NEAR(rs, s, 1e-3f);
                    if (s > 0.01f) {
                        double dh = std::fabs(static_cast<double>(rh) - h);
                        dh = std::min(dh, 6.0 - dh);
                        CHECK(dh < 2e-3);
                    } else {
                        CHECK_NEAR(rh, 0.0f, 1e-4f);
                    }
                } else {
                    // v == 0 is black: hue and saturation are both 0.
                    CHECK_NEAR(rs, 0.0f, 1e-4f);
                    CHECK_NEAR(rh, 0.0f, 1e-4f);
                }
            }
        }
    }

    // Round trips rgb -> hsv -> rgb on representative colours.
    const float samples[][3] = {
        {10000.0f, 20000.0f, 30000.0f}, {50000.0f, 10000.0f, 40000.0f},
        {12345.0f, 54321.0f, 22222.0f}, {1.0f, 65000.0f, 300.0f},
        {65535.0f, 65535.0f, 65535.0f}, {0.0f, 0.0f, 0.0f},
        {33333.3f, 11111.1f, 55555.5f}, {4000.0f, 4000.0f, 4001.0f},
    };
    for (const auto& c : samples) {
        float h;
        float s;
        float v;
        CHECK(rgbToHsvDcp(c[0], c[1], c[2], h, s, v));
        float r;
        float g;
        float b;
        hsvToRgbDcp(h, s, v, r, g, b);
        CHECK_NEAR(r, c[0], 0.15f);
        CHECK_NEAR(g, c[1], 0.15f);
        CHECK_NEAR(b, c[2], 0.15f);
    }
}

// ---------------------------------------------------------------------------
// 2. hueInterpolate
// ---------------------------------------------------------------------------
void testHueInterpolate()
{
    // Non-wrap branch: ordinary weighted sum on fmod(., 360).
    CHECK_NEAR(hueInterpolate(0.25f, 30.0f, 0.75f, 150.0f), 120.0f, 1e-4f);
    CHECK_NEAR(hueInterpolate(0.5f, 10.0f, 0.5f, 30.0f), 20.0f, 1e-4f);
    CHECK_NEAR(hueInterpolate(0.5f, -10.0f, 0.5f, 10.0f), 0.0f, 1e-4f);
    CHECK_NEAR(hueInterpolate(1.0f, 30.0f, 0.0f, 150.0f), 30.0f, 1e-4f);
    CHECK_NEAR(hueInterpolate(0.0f, 30.0f, 1.0f, 150.0f), 150.0f, 1e-4f);
    // Inputs are reduced modulo 360 first.
    CHECK_NEAR(hueInterpolate(0.5f, 370.0f, 0.5f, 10.0f), 10.0f, 1e-4f);
    // fmod keeps the sign of the dividend: fmod(-350, 360) = -350, not 10.
    // h1=-350, h2=30 -> h1>h2 false, d=380>180 -> h1=10, then
    // fmod((.5*.5)*10 + .5*(30-10), 360) = fmod(2.5 + 10, 360) = 12.5.
    CHECK_NEAR(hueInterpolate(0.5f, -350.0f, 0.5f, 30.0f), 12.5f, 1e-4f);
    // Exactly 180 apart does not take the wrap branch.
    CHECK_NEAR(hueInterpolate(0.5f, 0.0f, 0.5f, 180.0f), 90.0f, 1e-4f);

    // d > 180 branch with ART's exact formula (dcamprof-derived):
    // hue0=350 (w=0.5), hue1=10 (w=0.5) -> swap to h1=10,h2=350;
    // h1 += 360 -> 370; fmod(0.25*370 + 0.5*(350-370), 360) = 82.5.
    CHECK_NEAR(hueInterpolate(0.5f, 350.0f, 0.5f, 10.0f), 82.5f, 1e-4f);
    // 0.25 * 350 + 0.75 * 10 -> after swap f0=0.75, f1=0.25:
    // fmod((0.75*0.25)*370 + 0.25*(350-370), 360) = 64.375.
    CHECK_NEAR(hueInterpolate(0.25f, 350.0f, 0.75f, 10.0f), 64.375f, 1e-4f);
    // Negative/positive pair around the circle: 170 and -170 ->
    // h1=-170+360=190, fmod(0.25*190 + 0.5*(170-190), 360) = 37.5.
    CHECK_NEAR(hueInterpolate(0.5f, 170.0f, 0.5f, -170.0f), 37.5f, 1e-4f);
    // Cross-check the hand values against the independent reference formula.
    CHECK_NEAR(refHueInterp(0.5f, 350.0f, 0.5f, 10.0f), 82.5f, 1e-4f);
}

// ---------------------------------------------------------------------------
// 3. Table info
// ---------------------------------------------------------------------------
void testTableInfo()
{
    // 6 x 2 x 1 "2.5D" table.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 1);
        map.data1.assign(12u, mod(0.0f, 1.0f, 1.0f));
        DcpTableInfo info;
        info.hue_divisions = -9; // must be overwritten only on Ok
        CHECK(makeHueSatTableInfo(map, info) == DcpTablesStatus::Ok);
        CHECK(info.hue_divisions == 6 && info.sat_divisions == 2 &&
              info.val_divisions == 1);
        CHECK(info.array_count == 12u);
        CHECK(info.hue_step == 2 && info.val_step == 12);
        CHECK(info.pc.h_scale == 1.0f);
        CHECK(info.pc.s_scale == 1.0f);
        CHECK(info.pc.v_scale == 0.0f);
        CHECK(info.pc.max_hue_index0 == 5);
        CHECK(info.pc.max_sat_index0 == 0);
        CHECK(info.pc.max_val_index0 == -1);
        CHECK(info.pc.hue_step == 2 && info.pc.val_step == 12);
        CHECK(!info.srgb_gamma);
    }
    // 6 x 2 x 3 3D table with srgb_gamma set.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 3);
        map.data1.assign(36u, mod(0.0f, 1.0f, 1.0f));
        map.encoding = 1u;
        map.srgb_gamma = true;
        DcpTableInfo info;
        CHECK(makeHueSatTableInfo(map, info) == DcpTablesStatus::Ok);
        CHECK(info.array_count == 36u);
        CHECK(info.hue_step == 2 && info.val_step == 12);
        CHECK(info.pc.h_scale == 1.0f);
        CHECK(info.pc.s_scale == 1.0f);
        CHECK(info.pc.v_scale == 2.0f);
        CHECK(info.pc.max_hue_index0 == 5);
        CHECK(info.pc.max_sat_index0 == 0);
        CHECK(info.pc.max_val_index0 == 1);
        CHECK(info.srgb_gamma);
    }
    // 90 x 30 x 1 (the dimensions used by most bundled ART DCPs).
    {
        DcpHueSatMap map;
        map.dims = dims(90, 30, 1);
        map.data1.assign(2700u, mod(0.0f, 1.0f, 1.0f));
        DcpTableInfo info;
        CHECK(makeHueSatTableInfo(map, info) == DcpTablesStatus::Ok);
        CHECK(info.pc.h_scale == 15.0f);
        CHECK(info.pc.s_scale == 29.0f);
        CHECK(info.pc.v_scale == 0.0f);
        CHECK(info.pc.max_hue_index0 == 89);
        CHECK(info.pc.max_sat_index0 == 28);
        CHECK(info.pc.max_val_index0 == -1);
        CHECK(info.pc.hue_step == 30 && info.pc.val_step == 2700);
    }
    // Single hue division: ART sets h_scale to 0.
    {
        DcpHueSatMap map;
        map.dims = dims(1, 2, 1);
        map.data1.assign(2u, mod(0.0f, 1.0f, 1.0f));
        DcpTableInfo info;
        CHECK(makeHueSatTableInfo(map, info) == DcpTablesStatus::Ok);
        CHECK(info.pc.h_scale == 0.0f);
        CHECK(info.pc.max_hue_index0 == 0);
    }
    // LookTable uses data.size(), same geometry.
    {
        DcpLookTable table;
        table.dims = dims(6, 2, 3);
        table.data.assign(36u, mod(0.0f, 1.0f, 1.0f));
        table.encoding = 0u;
        table.srgb_gamma = false;
        DcpTableInfo info;
        CHECK(makeLookTableInfo(table, info) == DcpTablesStatus::Ok);
        CHECK(info.array_count == 36u);
        CHECK(info.pc.v_scale == 2.0f);
        CHECK(info.srgb_gamma == false);
        table.srgb_gamma = true;
        CHECK(makeLookTableInfo(table, info) == DcpTablesStatus::Ok);
        CHECK(info.srgb_gamma == true);
    }
    // Invalid dimensions and data-size mismatches; out must stay untouched.
    {
        DcpHueSatMap map;
        map.data1.assign(2u, mod(0.0f, 1.0f, 1.0f));
        DcpTableInfo info;
        info.hue_divisions = 4242;

        map.dims = dims(0, 2, 1);
        CHECK(makeHueSatTableInfo(map, info) ==
              DcpTablesStatus::InvalidDimensions);
        CHECK(info.hue_divisions == 4242);

        map.dims = dims(6, 1, 1);
        map.data1.assign(6u, mod(0.0f, 1.0f, 1.0f));
        CHECK(makeHueSatTableInfo(map, info) ==
              DcpTablesStatus::InvalidDimensions);

        map.dims = dims(6, 2, 0);
        map.data1.assign(12u, mod(0.0f, 1.0f, 1.0f));
        CHECK(makeHueSatTableInfo(map, info) ==
              DcpTablesStatus::InvalidDimensions);

        // Large / overflowing dimensions must be rejected without overflow.
        map.dims = dims(0xFFFFFFFFu, 2u, 1u);
        map.data1.assign(2u, mod(0.0f, 1.0f, 1.0f));
        CHECK(makeHueSatTableInfo(map, info) ==
              DcpTablesStatus::InvalidDimensions);

        map.dims = dims(100000u, 100000u, 1u);
        CHECK(makeHueSatTableInfo(map, info) ==
              DcpTablesStatus::InvalidDimensions);

        map.dims = dims(6, 2, 3);
        map.data1.assign(35u, mod(0.0f, 1.0f, 1.0f));
        CHECK(makeHueSatTableInfo(map, info) ==
              DcpTablesStatus::DataSizeMismatch);
        CHECK(info.hue_divisions == 4242);

        DcpLookTable table;
        table.dims = dims(6, 2, 3);
        table.data.assign(12u, mod(0.0f, 1.0f, 1.0f));
        CHECK(makeLookTableInfo(table, info) ==
              DcpTablesStatus::DataSizeMismatch);
        table.dims = dims(1, 1, 1);
        CHECK(makeLookTableInfo(table, info) ==
              DcpTablesStatus::InvalidDimensions);
    }
    // Status messages are non-null for defined and unknown values.
    {
        const DcpTablesStatus known[] = {
            DcpTablesStatus::Ok, DcpTablesStatus::InvalidDimensions,
            DcpTablesStatus::DataSizeMismatch,
            DcpTablesStatus::InvalidToneCurve};
        for (DcpTablesStatus st : known) {
            const char* msg = dcpTablesStatusMessage(st);
            CHECK(msg != nullptr && msg[0] != '\0');
        }
        const char* unknown =
            dcpTablesStatusMessage(static_cast<DcpTablesStatus>(12345));
        CHECK(unknown != nullptr && unknown[0] != '\0');
    }
}

// ---------------------------------------------------------------------------
// 4. hsdApply: 2.5D path
// ---------------------------------------------------------------------------
bool runHsdMap(const DcpHueSatMap& map, float in_h, float in_s, float in_v,
               float& out_h, float& out_s, float& out_v)
{
    DcpTableInfo info;
    if (makeHueSatTableInfo(map, info) != DcpTablesStatus::Ok) {
        return false;
    }
    out_h = in_h;
    out_s = in_s;
    out_v = in_v;
    return applyHsdTable(info, map.data1, out_h, out_s, out_v);
}

void testHsd25D()
{
    // Constant table: hue shift 10 degrees, sat x2, val x3.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 1);
        map.data1.assign(12u, mod(10.0f, 2.0f, 3.0f));
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 2.25f, 0.5f, 0.25f, h, s, v));
        CHECK_NEAR(h, 2.25f + 10.0f * 6.0f / 360.0f, 1e-4f);
        CHECK_NEAR(s, 1.0f, 1e-5f);
        CHECK_NEAR(v, 0.75f, 1e-5f);
    }
    // Identity table leaves HSV (numerically) unchanged.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 1);
        map.data1.assign(12u, mod(0.0f, 1.0f, 1.0f));
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 3.3f, 0.4f, 0.6f, h, s, v));
        CHECK_NEAR(h, 3.3f, 1e-5f);
        CHECK_NEAR(s, 0.4f, 1e-5f);
        CHECK_NEAR(v, 0.6f, 1e-5f);
    }
    // Bilinear interpolation over hue/saturation corners:
    // index = hue_row * 2 + sat_col.
    //   (h0,s0) = (0,  1,     1)     (h0,s1) = (20, 3, 1.5)
    //   (h1,s0) = (10, 2,     1.25)  (h1,s1) = (30, 4, 1.75)
    // Rows 2..5 are identity but not touched by h = 0.5.
    // Weights at h=0.5, s=0.5 are 0.5 each in both dimensions:
    //   hue = mean(0,20,10,30) = 15 deg -> +0.25 turns
    //   sat_scale = mean(1,3,2,4) = 2.5 ; val_scale = mean(1,1.5,1.25,1.75)=1.375
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 1);
        map.data1.assign(12u, mod(0.0f, 1.0f, 1.0f));
        map.data1[0] = mod(0.0f, 1.0f, 1.0f);
        map.data1[1] = mod(20.0f, 3.0f, 1.5f);
        map.data1[2] = mod(10.0f, 2.0f, 1.25f);
        map.data1[3] = mod(30.0f, 4.0f, 1.75f);
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 0.5f, 0.5f, 0.25f, h, s, v));
        CHECK_NEAR(h, 0.5f + 15.0f * 6.0f / 360.0f, 1e-4f);
        CHECK_NEAR(s, 0.5f * 2.5f, 1e-4f);
        CHECK_NEAR(v, 0.25f * 1.375f, 1e-4f);
    }
    // Hue zero/zero wrap: hue index 5 wraps to row 0.
    // Row 0 hue shift = 10 (both columns); row 5 = 30; others 0.
    // h=5.5 -> h_index0=5, h_index1=0, fract 0.5/0.5, s=0 selects column 0.
    // hue_interpolate(0.5, 30, 0.5, 10) = 20 -> +1/3 turn.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 1);
        map.data1.assign(12u, mod(0.0f, 1.0f, 1.0f));
        map.data1[10] = mod(30.0f, 1.0f, 1.0f);
        map.data1[11] = mod(30.0f, 1.0f, 1.0f);
        map.data1[0] = mod(10.0f, 1.0f, 1.0f);
        map.data1[1] = mod(10.0f, 1.0f, 1.0f);
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 5.5f, 0.0f, 0.25f, h, s, v));
        CHECK_NEAR(h, 5.5f + 20.0f * 6.0f / 360.0f, 1e-4f);
        CHECK_NEAR(s, 0.0f, 1e-6f);
        CHECK_NEAR(v, 0.25f, 1e-6f);

        // h = 5.75: weights row5 .75 and row0 .25 ->
        // hue_interpolate(0.25, 30, 0.75, 10) = 0.75*10+0.25*30 = 15 deg.
        CHECK(runHsdMap(map, 5.75f, 0.0f, 0.25f, h, s, v));
        CHECK_NEAR(h, 5.75f + 15.0f * 6.0f / 360.0f, 1e-4f);
        CHECK_NEAR(h, 6.0f, 1e-4f);
    }
    // Saturation clamp and extrapolation on a 6x3x1 table:
    // row 0 columns have sat_scale 0.5, 1.0, 2.0 (hue/sat scale = 2).
    // s = 0.75 -> s_scaled = 1.5 -> index 1, fract 0.5 -> scale 1.5,
    //   s_out = 0.75 * 1.5 = 1.125 (no clipping inside hsdApply).
    // s = 1.5 -> s_scaled = 3 -> index clamped to 1, fract 2, so
    //   s_fract0 = -1, s_fract1 = 2 and the last two sat scales are 1.0, 2.0:
    //   sat_scale = -1 * 1.0 + 2 * 2.0 = 3.0 -> s_out = 1.5 * 3.0 = 4.5
    //   (ART extrapolates the fraction past the last column).
    {
        DcpHueSatMap map;
        map.dims = dims(6, 3, 1);
        map.data1.assign(18u, mod(0.0f, 1.0f, 1.0f));
        map.data1[0] = mod(0.0f, 0.5f, 1.0f);
        map.data1[1] = mod(0.0f, 1.0f, 1.0f);
        map.data1[2] = mod(0.0f, 2.0f, 1.0f);
        for (int row = 1; row < 6; ++row) {
            for (int col = 0; col < 3; ++col) {
                map.data1[static_cast<std::size_t>(row * 3 + col)] =
                    mod(0.0f, 1.0f, 1.0f);
            }
        }
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 0.0f, 0.75f, 0.5f, h, s, v));
        CHECK_NEAR(h, 0.0f, 1e-6f);
        CHECK_NEAR(s, 1.125f, 1e-5f);
        CHECK_NEAR(v, 0.5f, 1e-5f);
        CHECK(runHsdMap(map, 0.0f, 1.5f, 0.5f, h, s, v));
        CHECK_NEAR(s, 4.5f, 1e-4f);
    }
    // Rejections: wrong table size, tampered precomputed info, non-finite HSV.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 1);
        map.data1.assign(12u, mod(0.0f, 1.0f, 1.0f));
        DcpTableInfo info;
        CHECK(makeHueSatTableInfo(map, info) == DcpTablesStatus::Ok);

        std::vector<HsbModify> short_table(11u, mod(0.0f, 1.0f, 1.0f));
        float h = 1.0f;
        float s = 0.5f;
        float v = 0.25f;
        CHECK(!applyHsdTable(info, short_table, h, s, v));
        CHECK(h == 1.0f && s == 0.5f && v == 0.25f);

        DcpTableInfo bad = info;
        bad.pc.s_scale = 2.0f;
        CHECK(!applyHsdTable(bad, map.data1, h, s, v));
        CHECK(h == 1.0f && s == 0.5f && v == 0.25f);

        DcpTableInfo empty_info;
        CHECK(!applyHsdTable(empty_info, map.data1, h, s, v));
        CHECK(h == 1.0f && s == 0.5f && v == 0.25f);

        float nan = std::numeric_limits<float>::quiet_NaN();
        CHECK(!applyHsdTable(info, map.data1, nan, s, v));
        CHECK(h == 1.0f && s == 0.5f && v == 0.25f);
        h = 1.0f;
        float inf = std::numeric_limits<float>::infinity();
        CHECK(!applyHsdTable(info, map.data1, h, s, inf));
        CHECK(h == 1.0f && s == 0.5f);
    }
}

// ---------------------------------------------------------------------------
// 5. hsdApply: 3D path and sRGB gamma
// ---------------------------------------------------------------------------
void testHsd3D()
{
    // Identity 6x2x3 table.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 3);
        map.data1.assign(36u, mod(0.0f, 1.0f, 1.0f));
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 3.3f, 0.4f, 0.6f, h, s, v));
        CHECK_NEAR(h, 3.3f, 1e-5f);
        CHECK_NEAR(s, 0.4f, 1e-5f);
        CHECK_NEAR(v, 0.6f, 1e-5f);
    }
    // Trilinear interpolation with distinct corners:
    // index = v * (hue_step * hue) + h * hue_step + s = v*12 + h*2 + s.
    //   hue_shift = 10*h + 20*s + 40*v  (all < 180 apart -> linear weights)
    //   sat_scale = 1 + h + 2*s + 4*v
    //   val_scale = 1 + 0.5*h + 0.25*s + 0.125*v
    // Input h=0.5, s=0.5, v=0.25 -> h_scaled=0.5, s_scaled=0.5, v_scaled=0.5
    // -> weights 0.5 for h layers 0/1, s columns 0/1, v layers 0/1.
    // Mean of each linear function at (0.5, 0.5, 0.5):
    //   hue 35 deg, sat 4.5, val 1.4375.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 3);
        map.data1.assign(36u, mod(0.0f, 1.0f, 1.0f));
        for (int vv = 0; vv < 3; ++vv) {
            for (int hh = 0; hh < 6; ++hh) {
                for (int ss = 0; ss < 2; ++ss) {
                    const std::size_t idx =
                        static_cast<std::size_t>(vv * 12 + hh * 2 + ss);
                    map.data1[idx] =
                        mod(10.0f * static_cast<float>(hh) +
                                20.0f * static_cast<float>(ss) +
                                40.0f * static_cast<float>(vv),
                            1.0f + static_cast<float>(hh) +
                                2.0f * static_cast<float>(ss) +
                                4.0f * static_cast<float>(vv),
                            1.0f + 0.5f * static_cast<float>(hh) +
                                0.25f * static_cast<float>(ss) +
                                0.125f * static_cast<float>(vv));
                }
            }
        }
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 0.5f, 0.5f, 0.25f, h, s, v));
        CHECK_NEAR(h, 0.5f + 35.0f * 6.0f / 360.0f, 1e-4f);
        CHECK_NEAR(s, 0.5f * 4.5f, 1e-4f);
        CHECK_NEAR(v, 0.25f * 1.4375f, 1e-4f);
    }
    // val_divisions == 2 is the 3D path (not 2.5D): two value layers with
    // val_scale 1 and 2. v=0.5 -> v_scaled=0.5 -> layer index0=0, fract 0.5
    // -> val_scale = 1.5 -> v_out = 0.5 * 1.5 = 0.75.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 2);
        map.data1.assign(24u, mod(0.0f, 1.0f, 1.0f));
        for (std::size_t i = 0; i < 12u; ++i) {
            map.data1[i].val_scale = 1.0f;
        }
        for (std::size_t i = 12u; i < 24u; ++i) {
            map.data1[i].val_scale = 2.0f;
        }
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 0.0f, 1.0f, 0.5f, h, s, v));
        CHECK_NEAR(h, 0.0f, 1e-5f);
        CHECK_NEAR(s, 1.0f, 1e-5f);
        CHECK_NEAR(v, 0.75f, 1e-5f);
    }
    // srgb_gamma == false, 6x2x3 constant table {0, 1, 0.5}:
    // v_scaled = 0.5 * 2 = 1.0 (v_scale = val_divisions - 1 = 2), val_scale
    // 0.5 -> v_out = 0.25.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 3);
        map.data1.assign(36u, mod(0.0f, 1.0f, 0.5f));
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 0.0f, 1.0f, 0.5f, h, s, v));
        CHECK_NEAR(h, 0.0f, 1e-5f);
        CHECK_NEAR(s, 1.0f, 1e-5f);
        CHECK_NEAR(v, 0.25f, 1e-5f);
    }
    // srgb_gamma == true, same table: forward-encode v, multiply the encoded
    // value by val_scale, inverse-decode. v = 0.5 -> gamma(0.5) ~ 0.7354,
    // * 0.5 -> inverse gamma ~ 0.1113.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 3);
        map.data1.assign(36u, mod(0.0f, 1.0f, 0.5f));
        map.srgb_gamma = true;
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 0.0f, 1.0f, 0.5f, h, s, v));
        const float encoded = refSrgbLut(true, 0.5f * 65535.0f);
        const float expected_v = refSrgbLut(false, encoded * 0.5f * 65535.0f);
        CHECK_NEAR(v, expected_v, 2e-4f);
        CHECK(std::fabs(v - 0.25f) > 0.05f); // clearly not the linear path
        CHECK_NEAR(h, 0.0f, 1e-5f);
        CHECK_NEAR(s, 1.0f, 1e-5f);
    }
    // srgb_gamma == true with identity scales ({0,1,1}) round-trips v.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 3);
        map.data1.assign(36u, mod(0.0f, 1.0f, 1.0f));
        map.srgb_gamma = true;
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 0.0f, 1.0f, 0.25f, h, s, v));
        const float encoded = refSrgbLut(true, 0.25f * 65535.0f);
        const float expected_v = refSrgbLut(false, encoded * 65535.0f);
        CHECK_NEAR(v, expected_v, 2e-4f);
        CHECK_NEAR(v, 0.25f, 2e-4f);
    }
    // ART quirk preserved: a 2.5D table with srgb_gamma == true does NOT
    // forward-encode v (that encode only exists in the 3D branch) but still
    // inverse-decodes v * val_scale at the end.
    // Table 6x2x1 constant {0, 1, 1}: v = 0.25 -> igamma(0.25) ~ 0.0507.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 1);
        map.data1.assign(12u, mod(0.0f, 1.0f, 1.0f));
        map.srgb_gamma = true;
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 0.0f, 1.0f, 0.25f, h, s, v));
        const float expected_v = refSrgbLut(false, 0.25f * 65535.0f);
        CHECK_NEAR(v, expected_v, 2e-4f);
        CHECK(std::fabs(v - 0.25f) > 0.1f);
        CHECK_NEAR(h, 0.0f, 1e-5f);
        CHECK_NEAR(s, 1.0f, 1e-5f);
    }
    // No clipping of s/v inside hsdApply (the applyDcpTables LookTable path
    // clips them afterwards; applyHueSatMap does not).
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 1);
        map.data1.assign(12u, mod(0.0f, 4.0f, 4.0f));
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 0.0f, 0.7f, 0.3f, h, s, v));
        CHECK_NEAR(s, 2.8f, 1e-5f);
        CHECK_NEAR(v, 1.2f, 1e-5f);
    }
    // 3D hue row wrap: h=5.5 selects hue rows 5 and 0. Row 5 hue 30, row 0
    // hue 10, all val_scale 1 / sat_scale 1 -> hue shift 20 deg -> +1/3.
    {
        DcpHueSatMap map;
        map.dims = dims(6, 2, 3);
        map.data1.assign(36u, mod(0.0f, 1.0f, 1.0f));
        for (int vv = 0; vv < 3; ++vv) {
            for (int ss = 0; ss < 2; ++ss) {
                map.data1[static_cast<std::size_t>(vv * 12 + 5 * 2 + ss)] =
                    mod(30.0f, 1.0f, 1.0f);
                map.data1[static_cast<std::size_t>(vv * 12 + 0 * 2 + ss)] =
                    mod(10.0f, 1.0f, 1.0f);
            }
        }
        float h;
        float s;
        float v;
        CHECK(runHsdMap(map, 5.5f, 0.0f, 0.25f, h, s, v));
        CHECK_NEAR(h, 5.5f + 20.0f * 6.0f / 360.0f, 1e-4f);
        CHECK_NEAR(s, 0.0f, 1e-6f);
        CHECK_NEAR(v, 0.25f, 1e-5f);
    }
}

// ---------------------------------------------------------------------------
// 6. makeHueSatMap
// ---------------------------------------------------------------------------
DcpMetadata makeTwoIlluminantMetadata()
{
    DcpMetadata md;
    DcpHueSatMap map;
    map.dims = dims(1, 2, 1);
    map.data1 = {mod(10.0f, 2.0f, 1.0f), mod(30.0f, 4.0f, 3.0f)};
    map.data2 = std::vector<HsbModify>{mod(-10.0f, 1.0f, 5.0f),
                                       mod(10.0f, 2.0f, 7.0f)};
    md.hue_sat_map = map;
    md.calibration_illuminant_1 =
        static_cast<std::uint16_t>(17u); // Standard Light A -> 2850 K
    md.calibration_illuminant_2 =
        static_cast<std::uint16_t>(21u); // D65 -> 6500 K
    md.temperature_1 = 2850.0;
    md.temperature_2 = 6500.0;
    return md;
}

void testMakeHueSatMap()
{
    const DcpMetadata base = makeTwoIlluminantMetadata();
    const std::vector<HsbModify> d1 = base.hue_sat_map->data1;
    const std::vector<HsbModify> d2 = *base.hue_sat_map->data2;
    CHECK(d1.size() == 2u && d2.size() == 2u);

    // Missing map / empty data1 -> empty vector.
    {
        DcpMetadata md;
        CHECK(makeHueSatMap(md, 5000.0, 0).empty());
        DcpHueSatMap empty;
        empty.dims = dims(1, 2, 1);
        md.hue_sat_map = empty;
        CHECK(makeHueSatMap(md, 5000.0, 0).empty());
    }
    // Only data1 -> always data1, regardless of preference/temperature.
    {
        DcpMetadata md = base;
        md.hue_sat_map->data2.reset();
        const auto r = makeHueSatMap(md, 5000.0, 2);
        CHECK(r.size() == 2u);
        for (std::size_t i = 0; i < r.size(); ++i) {
            CHECK(r[i] == d1[i]);
        }
    }
    // data2 present but CalibrationIlluminant2 absent: ART never fills
    // deltas_2, so even preferred_illuminant == 2 returns data1.
    {
        DcpMetadata md = base;
        md.calibration_illuminant_2.reset();
        md.temperature_2 = 0.0;
        CHECK(makeHueSatMap(md, 4000.0, 2) == d1);
        CHECK(makeHueSatMap(md, 4000.0, 0) == d1);
    }
    // Explicit preferred illuminant selects data1/data2 even outside range.
    {
        CHECK(makeHueSatMap(base, 2800.0, 1) == d1);
        CHECK(makeHueSatMap(base, 10000.0, 1) == d1);
        CHECK(makeHueSatMap(base, 2800.0, 2) == d2);
        CHECK(makeHueSatMap(base, 10000.0, 2) == d2);
        // Unknown preferred value behaves like auto (ART only checks 1/2).
        CHECK(makeHueSatMap(base, 1000.0, 3) == d1);
        CHECK(makeHueSatMap(base, 10000.0, 3) == d2);
    }
    // Temperature path endpoints and fallbacks.
    {
        CHECK(makeHueSatMap(base, 1000.0, 0) == d1);
        CHECK(makeHueSatMap(base, 2850.0, 0) == d1);
        CHECK(makeHueSatMap(base, 6500.0, 0) == d2);
        CHECK(makeHueSatMap(base, 10000.0, 0) == d2);
        CHECK(makeHueSatMap(base, 0.0, 0) == d1);
        CHECK(makeHueSatMap(base, -50.0, 0) == d1);

        DcpMetadata md = base;
        const float nan = std::numeric_limits<float>::quiet_NaN();
        CHECK(makeHueSatMap(md, static_cast<double>(nan), 0) == d1);
        CHECK(makeHueSatMap(md, std::numeric_limits<double>::infinity(), 0) ==
              d1);

        md.temperature_1 = 0.0; // missing/unknown illuminant 1
        CHECK(makeHueSatMap(md, 4000.0, 0) == d1);
        md = base;
        md.temperature_2 = 0.0;
        CHECK(makeHueSatMap(md, 4000.0, 0) == d1);
        md = base;
        md.temperature_2 = md.temperature_1;
        CHECK(makeHueSatMap(md, 4000.0, 0) == d1);
        // Explicit preference 2 still returns data2 when temperature_2 is 0
        // but CalibrationIlluminant2 exists (ART checks preference first).
        md = base;
        md.temperature_2 = 0.0;
        CHECK(makeHueSatMap(md, 4000.0, 2) == d2);
        // CalibrationIlluminant2 == 0xFFFF is ART's signed-short -1 sentinel:
        // no second illuminant is active, so data2 is never used.
        md = base;
        md.calibration_illuminant_2 = static_cast<std::uint16_t>(0xFFFFu);
        CHECK(makeHueSatMap(md, 4000.0, 2) == d1);
        CHECK(makeHueSatMap(md, 4000.0, 0) == d1);
        // 0xFFFE is not the sentinel and stays active.
        md.calibration_illuminant_2 = static_cast<std::uint16_t>(0xFFFEu);
        CHECK(makeHueSatMap(md, 4000.0, 2) == d2);
    }
    // Midpoint in reciprocal temperature -> mix = 0.5.
    {
        const double wb_mid = 1.0 / ((1.0 / 2850.0 + 1.0 / 6500.0) / 2.0);
        const auto r = makeHueSatMap(base, wb_mid, 0);
        CHECK(r.size() == 2u);
        // entry 0: hue_interpolate(.5, 10, .5, -10) = 0
        //          sat = .5*2+.5*1 = 1.5 ; val = .5*1+.5*5 = 3
        CHECK_NEAR(r[0].hue_shift, 0.0f, 1e-4f);
        CHECK_NEAR(r[0].sat_scale, 1.5f, 1e-5f);
        CHECK_NEAR(r[0].val_scale, 3.0f, 1e-5f);
        // entry 1: hue_interpolate(.5, 30, .5, 10) = 20
        //          sat = .5*4+.5*2 = 3 ; val = .5*3+.5*7 = 5
        CHECK_NEAR(r[1].hue_shift, 20.0f, 1e-4f);
        CHECK_NEAR(r[1].sat_scale, 3.0f, 1e-5f);
        CHECK_NEAR(r[1].val_scale, 5.0f, 1e-5f);
    }
    // Arbitrary temperature 4000 K: independent mix computation.
    {
        const double invT = 1.0 / 4000.0;
        double mix =
            (invT - (1.0 / 6500.0)) / ((1.0 / 2850.0) - (1.0 / 6500.0));
        CHECK(mix > 0.0 && mix < 1.0);
        const float w1 = static_cast<float>(mix);
        const float w2 = 1.0f - w1;
        const auto r = makeHueSatMap(base, 4000.0, 0);
        CHECK(r.size() == 2u);
        CHECK_NEAR(r[0].hue_shift,
                   refHueInterp(w1, 10.0f, w2, -10.0f), 1e-4f);
        CHECK_NEAR(r[0].sat_scale, w1 * 2.0f + w2 * 1.0f, 1e-5f);
        CHECK_NEAR(r[0].val_scale, w1 * 1.0f + w2 * 5.0f, 1e-5f);
        CHECK_NEAR(r[1].hue_shift, refHueInterp(w1, 30.0f, w2, 10.0f), 1e-4f);
        CHECK_NEAR(r[1].sat_scale, w1 * 4.0f + w2 * 2.0f, 1e-5f);
        CHECK_NEAR(r[1].val_scale, w1 * 3.0f + w2 * 7.0f, 1e-5f);
    }
    // Reversed calibration temperatures: temperature_1 > temperature_2.
    // At wb == 2850 the raw mix is 1 but is flipped to 0 -> data2.
    // At wb == 6500 raw mix is 0 -> flipped to 1 -> data1.
    {
        DcpMetadata md = base;
        md.temperature_1 = 6500.0;
        md.temperature_2 = 2850.0;
        CHECK(makeHueSatMap(md, 2850.0, 0) == d2);
        CHECK(makeHueSatMap(md, 6500.0, 0) == d1);
        CHECK(makeHueSatMap(md, 1000.0, 0) == d2);
        CHECK(makeHueSatMap(md, 10000.0, 0) == d1);

        const double invT = 1.0 / 4000.0;
        const double raw_mix =
            (invT - (1.0 / 6500.0)) / ((1.0 / 2850.0) - (1.0 / 6500.0));
        const float w1 = static_cast<float>(1.0 - raw_mix);
        const auto r = makeHueSatMap(md, 4000.0, 0);
        CHECK(r.size() == 2u);
        CHECK_NEAR(r[0].sat_scale, w1 * 2.0f + (1.0f - w1) * 1.0f, 1e-5f);
        CHECK_NEAR(r[1].val_scale, w1 * 3.0f + (1.0f - w1) * 7.0f, 1e-5f);
    }
    // Mismatched / empty data2 is ignored and falls back to data1.
    {
        DcpMetadata md = base;
        md.hue_sat_map->data2 = std::vector<HsbModify>{mod(-10.0f, 1.0f, 5.0f)};
        CHECK(makeHueSatMap(md, 4000.0, 2) == d1);
        md.hue_sat_map->data2 = std::vector<HsbModify>{};
        CHECK(makeHueSatMap(md, 4000.0, 2) == d1);
        CHECK(makeHueSatMap(md, 4000.0, 0) == d1);
    }
}

// ---------------------------------------------------------------------------
// 7. AdobeToneCurve
// ---------------------------------------------------------------------------
void checkCurveApply(const AdobeToneCurve& curve,
                     const std::vector<float>& ref_lut, float r, float g,
                     float b, float tol = 0.05f)
{
    float rr = r;
    float gg = g;
    float bb = b;
    curve.apply(rr, gg, bb);
    float er = r;
    float eg = g;
    float eb = b;
    refAdobeApply(ref_lut, er, eg, eb);
    CHECK_NEAR(rr, er, tol);
    CHECK_NEAR(gg, eg, tol);
    CHECK_NEAR(bb, eb, tol);
}

void testToneCurve()
{
    // Identity curve: all x == y -> build Ok, ready() == false, apply no-op.
    {
        DcpToneCurve id;
        id.points = {pt(0.0, 0.0), pt(0.25, 0.25), pt(1.0, 1.0)};
        id.is_identity = true;
        AdobeToneCurve curve;
        CHECK(curve.build(id) == DcpTablesStatus::Ok);
        CHECK(!curve.ready());
        float r = 100000.0f;
        float g = -5.0f;
        float b = 70000.0f;
        curve.apply(r, g, b);
        CHECK(r == 100000.0f && g == -5.0f && b == 70000.0f);
        // A freshly constructed curve is also a no-op.
        AdobeToneCurve fresh;
        CHECK(!fresh.ready());
        fresh.apply(r, g, b);
        CHECK(r == 100000.0f && g == -5.0f && b == 70000.0f);
    }
    // Single identity point / empty points also disable without error.
    {
        AdobeToneCurve curve;
        DcpToneCurve single;
        single.points = {pt(0.5, 0.5)};
        CHECK(curve.build(single) == DcpTablesStatus::Ok);
        CHECK(!curve.ready());
        DcpToneCurve empty;
        CHECK(curve.build(empty) == DcpTablesStatus::Ok);
        CHECK(!curve.ready());
    }
    // Linear two-point curve (0,0) -> (1,0.5): y = 0.5 * x.
    {
        DcpToneCurve lc;
        lc.points = {pt(0.0, 0.0), pt(1.0, 0.5)};
        lc.is_identity = false;
        AdobeToneCurve curve;
        CHECK(curve.build(lc) == DcpTablesStatus::Ok);
        CHECK(curve.ready());
        const std::vector<float> ref = refBuildLut(lc.points);

        // Pure red: case 4 (r >= g == b): r -> LUT[r], g -> LUT[0], b = g.
        float r = 65535.0f;
        float g = 0.0f;
        float b = 0.0f;
        curve.apply(r, g, b);
        CHECK_NEAR(r, 32767.5f, 0.05f);
        CHECK_NEAR(g, 0.0f, 0.001f);
        CHECK_NEAR(b, 0.0f, 0.001f);

        // r >= g > b: linear curve scales all three channels by 0.5
        // (hue-preserving middle-channel formula reduces to 0.5 * g).
        const float triples[][6] = {
            {30000.0f, 20000.0f, 10000.0f, 15000.0f, 10000.0f, 5000.0f},
            {20000.0f, 20000.0f, 10000.0f, 10000.0f, 10000.0f, 5000.0f},
            {10000.0f, 5000.0f, 30000.0f, 5000.0f, 2500.0f, 15000.0f},
            {30000.0f, 10000.0f, 20000.0f, 15000.0f, 5000.0f, 10000.0f},
            {10000.0f, 30000.0f, 5000.0f, 5000.0f, 15000.0f, 2500.0f},
            {10000.0f, 30000.0f, 20000.0f, 5000.0f, 15000.0f, 10000.0f},
            {10000.0f, 5000.0f, 30000.0f, 5000.0f, 2500.0f, 15000.0f},
            {20000.0f, 20000.0f, 20000.0f, 10000.0f, 10000.0f, 10000.0f},
            {30000.0f, 30000.0f, 10000.0f, 15000.0f, 15000.0f, 5000.0f},
        };
        for (const auto& t : triples) {
            float rr = t[0];
            float gg = t[1];
            float bb = t[2];
            curve.apply(rr, gg, bb);
            CHECK_NEAR(rr, t[3], 0.08f);
            CHECK_NEAR(gg, t[4], 0.08f);
            CHECK_NEAR(bb, t[5], 0.08f);
            checkCurveApply(curve, ref, t[0], t[1], t[2], 0.08f);
        }
        // Inputs are clamped to [0, 65535] before the tone algorithm:
        // (100000, 50000, -200) -> (65535, 50000, 0) -> halves to
        // (32767.5, 25000, 0); middle = 0 + (32767.5-0)*(50000-0)/(65535-0).
        r = 100000.0f;
        g = 50000.0f;
        b = -200.0f;
        curve.apply(r, g, b);
        CHECK_NEAR(r, 32767.5f, 0.05f);
        CHECK_NEAR(g, 25000.0f, 0.5f);
        CHECK_NEAR(b, 0.0f, 0.001f);
        checkCurveApply(curve, ref, 100000.0f, 50000.0f, -200.0f, 0.5f);
        // Negative saturation-like ordering b > r >= g with clamping.
        r = 10000.0f;
        g = -30000.0f;
        b = 70000.0f;
        curve.apply(r, g, b);
        CHECK_NEAR(r, 5000.0f, 0.05f);
        CHECK_NEAR(g, 0.0f, 0.001f);
        CHECK_NEAR(b, 32767.5f, 0.05f);
    }
    // Linear curve whose control points do not span [0, 1]:
    // (0.25, 0.1) -> (0.75, 0.9), slope 1.6. Outside is flat (first/last y).
    {
        DcpToneCurve lc;
        lc.points = {pt(0.25, 0.1), pt(0.75, 0.9)};
        lc.is_identity = false;
        AdobeToneCurve curve;
        CHECK(curve.build(lc) == DcpTablesStatus::Ok);
        const std::vector<float> ref = refBuildLut(lc.points);
        const float grays[] = {0.0f, 10000.0f, 32768.0f, 50000.0f, 65535.0f};
        for (float gray : grays) {
            float r = gray;
            float g = gray;
            float b = gray;
            curve.apply(r, g, b);
            CHECK_NEAR(r, ref[static_cast<std::size_t>(gray)], 0.05f);
            CHECK_NEAR(g, r, 1e-4f);
            CHECK_NEAR(b, r, 1e-4f);
        }
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
        curve.apply(r, g, b);
        CHECK_NEAR(r, 0.1f * 65535.0f, 0.05f); // 6553.5
        r = 65535.0f;
        g = 65535.0f;
        b = 65535.0f;
        curve.apply(r, g, b);
        CHECK_NEAR(r, 0.9f * 65535.0f, 0.05f); // 58981.5
        // At t ~ 0.5 the linear curve passes through y ~ 0.5 -> ~32768.
        r = 32768.0f;
        g = 32768.0f;
        b = 32768.0f;
        curve.apply(r, g, b);
        CHECK_NEAR(r, 32768.0f, 1.0f);
    }
    // Three-point natural cubic spline through (0,0), (0.5,0.25), (1,1).
    // Unlike a parabola or piecewise-linear curve, at t=0.25 the natural
    // spline evaluates to 0.078125 * 65535 = 5119.921875 (not 8192 or 4096).
    {
        DcpToneCurve sc;
        sc.points = {pt(0.0, 0.0), pt(0.5, 0.25), pt(1.0, 1.0)};
        sc.is_identity = false;
        AdobeToneCurve curve;
        CHECK(curve.build(sc) == DcpTablesStatus::Ok);
        CHECK(curve.ready());
        const std::vector<float> ref = refBuildLut(sc.points);

        // Gray path (Art case 4): output == LUT[gray].
        const float grays[] = {0.0f, 8192.0f, 16384.0f, 24576.0f, 32768.0f,
                               40960.0f, 50000.0f, 60000.0f, 65535.0f};
        for (float gray : grays) {
            float r = gray;
            float g = gray;
            float b = gray;
            curve.apply(r, g, b);
            CHECK_NEAR(r, ref[static_cast<std::size_t>(gray)], 0.05f);
            CHECK_NEAR(g, r, 1e-4f);
            CHECK_NEAR(b, r, 1e-4f);
        }
        // Hand-checked spline values (spline, not linear/quadratic).
        float r = 16384.0f;
        float g = 16384.0f;
        float b = 16384.0f;
        curve.apply(r, g, b);
        CHECK(r > 5115.0f && r < 5125.0f); // ~5120.03, linear would be 8192
        r = 8192.0f;
        g = 8192.0f;
        b = 8192.0f;
        curve.apply(r, g, b);
        CHECK(r > 2170.0f && r < 2182.0f); // ~2175.9, linear would be 4096
        r = 32768.0f;
        g = 32768.0f;
        b = 32768.0f;
        curve.apply(r, g, b);
        CHECK_NEAR(r, 16384.0f, 0.5f); // knot (0.5, 0.25) * 65535

        // Non-grey triple r >= g > b: largest/smallest go through the curve,
        // middle is hue-preserving:
        //   r' = LUT[32768] ~ 16384.08
        //   b' = LUT[8192]  ~ 2175.98
        //   g' = b' + (r' - b') * (16384 - 8192) / (32768 - 8192)
        //      = b' + (r' - b') / 3 ~ 6912.01
        // A per-channel LUT would give g' = LUT[16384] ~ 5120 instead.
        r = 32768.0f;
        g = 16384.0f;
        b = 8192.0f;
        curve.apply(r, g, b);
        CHECK_NEAR(r, ref[32768u], 0.05f);
        CHECK_NEAR(b, ref[8192u], 0.05f);
        CHECK_NEAR(g, 6912.0f, 1.5f);
        CHECK(std::fabs(g - ref[16384u]) > 1000.0f);
        checkCurveApply(curve, ref, 32768.0f, 16384.0f, 8192.0f, 0.05f);

        // All seven ART ordering branches plus ties.
        const float cases[][3] = {
            {60000.0f, 40000.0f, 20000.0f}, // case 1: r >= g > b
            {10000.0f, 5000.0f, 60000.0f},  // case 2: b > r >= g
            {60000.0f, 10000.0f, 30000.0f}, // case 3: r >= b > g
            {60000.0f, 20000.0f, 20000.0f}, // case 4: r >= g == b
            {5000.0f, 60000.0f, 10000.0f},  // case 5: g > r >= b
            {10000.0f, 20000.0f, 60000.0f}, // case 6: b > g > r
            {10000.0f, 50000.0f, 30000.0f}, // case 7: g >= b > r
            {40000.0f, 40000.0f, 10000.0f}, // r == g > b (case 1)
            {40000.0f, 20000.0f, 20000.0f}, // r > g == b (case 4)
            {10000.0f, 40000.0f, 10000.0f}, // g > r == b (case 5)
            {10000.0f, 10000.0f, 40000.0f}, // b > g == r (case 6)
            {40000.0f, 10000.0f, 40000.0f}, // b == r > g (case 3)
            {10000.0f, 40000.0f, 40000.0f}, // g == b > r (case 7)
            {40000.0f, 40000.0f, 40000.0f}, // r == g == b (case 4)
        };
        for (const auto& t : cases) {
            checkCurveApply(curve, ref, t[0], t[1], t[2], 0.05f);
        }
    }
    // Near-identity curve that still differs from x == y: ART enables the
    // tone curve, but DiagonalCurve's identity shortcut (|x - y| < 0.000009
    // with endpoints (0,0)/(1,1)) makes getVal(t) == t; the LUT is thus
    // float(float(i)/65535) * 65535, numerically ~i. Apply still runs.
    {
        DcpToneCurve nc;
        nc.points = {pt(0.0, 0.0), pt(0.5, 0.500001), pt(1.0, 1.0)};
        nc.is_identity = false;
        AdobeToneCurve curve;
        CHECK(curve.build(nc) == DcpTablesStatus::Ok);
        CHECK(curve.ready());
        float r = 20000.0f;
        float g = 20000.0f;
        float b = 20000.0f;
        curve.apply(r, g, b);
        CHECK_NEAR(r, 20000.0f, 0.05f);
        CHECK_NEAR(g, 20000.0f, 0.05f);
        CHECK_NEAR(b, 20000.0f, 0.05f);
        // Non-grey passes through the RGBTone path but is still ~identity.
        r = 30000.0f;
        g = 20000.0f;
        b = 10000.0f;
        curve.apply(r, g, b);
        CHECK_NEAR(r, 30000.0f, 0.1f);
        CHECK_NEAR(g, 20000.0f, 0.1f);
        CHECK_NEAR(b, 10000.0f, 0.1f);
    }
    // Malformed tone curves are rejected and clear any previously built LUT.
    {
        AdobeToneCurve curve;
        DcpToneCurve good;
        good.points = {pt(0.0, 0.0), pt(1.0, 0.5)};
        CHECK(curve.build(good) == DcpTablesStatus::Ok);
        CHECK(curve.ready());
        float r = 10000.0f;
        float g = 10000.0f;
        float b = 10000.0f;
        curve.apply(r, g, b);
        CHECK_NEAR(r, 5000.0f, 0.05f);

        DcpToneCurve bad;
        bad.points = {pt(0.5, 0.5), pt(0.5, 0.6)}; // x not increasing
        CHECK(curve.build(bad) == DcpTablesStatus::InvalidToneCurve);
        CHECK(!curve.ready());
        r = 123.0f;
        g = 456.0f;
        b = 789.0f;
        curve.apply(r, g, b);
        CHECK(r == 123.0f && g == 456.0f && b == 789.0f);

        bad.points = {pt(0.6, 0.5), pt(0.5, 0.6)}; // decreasing
        CHECK(curve.build(bad) == DcpTablesStatus::InvalidToneCurve);
        bad.points = {pt(0.1, 0.2)}; // single non-identity point
        CHECK(curve.build(bad) == DcpTablesStatus::InvalidToneCurve);
        bad.points = {pt(std::numeric_limits<double>::quiet_NaN(), 0.0),
                      pt(1.0, 1.0)};
        CHECK(curve.build(bad) == DcpTablesStatus::InvalidToneCurve);
        bad.points = {pt(0.0, 0.0), pt(1.2, 1.0)};
        CHECK(curve.build(bad) == DcpTablesStatus::InvalidToneCurve);
        bad.points = {pt(0.0, 0.0), pt(1.0, 1.1)};
        CHECK(curve.build(bad) == DcpTablesStatus::InvalidToneCurve);
        bad.points = {pt(0.0, 0.0), pt(1.0, -0.1)};
        CHECK(curve.build(bad) == DcpTablesStatus::InvalidToneCurve);
        bad.points = {pt(0.0, std::numeric_limits<double>::infinity()),
                      pt(1.0, 1.0)};
        CHECK(curve.build(bad) == DcpTablesStatus::InvalidToneCurve);
        CHECK(!curve.ready());
    }
    // F1 pinned contract: the exact all-x==y identity shortcut runs BEFORE
    // point-count, finiteness, [0,1] range and strict-x checks. All-equal
    // curves with out-of-range, duplicate-x or non-finite points are accepted
    // as Ok, clear any previously built LUT, stay not ready and apply() is a
    // no-op (ART curve_is_linear semantics on raw points).
    {
        const double inf = std::numeric_limits<double>::infinity();
        const double nan = std::numeric_limits<double>::quiet_NaN();
        std::vector<DcpToneCurve> cases(7);
        cases[0].points = {pt(2.0, 2.0), pt(3.0, 3.0)};   // out of range
        cases[1].points = {pt(0.2, 0.2), pt(1.2, 1.2)};   // partly out of range
        cases[2].points = {pt(0.5, 0.5), pt(0.5, 0.5)};   // duplicate x
        cases[3].points = {pt(inf, inf), pt(inf, inf)};   // non-finite
        cases[4].points = {pt(-0.5, -0.5), pt(0.5, 0.5)}; // negative coordinate
        cases[5].points = {pt(0.3, 0.3)};                 // one equal point
        cases[6].points = {};                             // empty
        for (DcpToneCurve& c : cases) {
            c.is_identity = false; // trusted flag must not matter
        }
        for (const DcpToneCurve& c : cases) {
            AdobeToneCurve curve;
            DcpToneCurve good;
            good.points = {pt(0.0, 0.0), pt(1.0, 0.5)};
            CHECK(curve.build(good) == DcpTablesStatus::Ok);
            CHECK(curve.ready());
            CHECK(curve.build(c) == DcpTablesStatus::Ok);
            CHECK(!curve.ready());
            float r = 100000.0f;
            float g = -5.0f;
            float b = 70000.0f;
            curve.apply(r, g, b);
            CHECK(r == 100000.0f && g == -5.0f && b == 70000.0f);
        }
        // NaN is never x == y (NaN != NaN), so a NaN "equal" curve is
        // non-identity and falls through to structural validation.
        DcpToneCurve nan_case;
        nan_case.points = {pt(nan, nan)};
        AdobeToneCurve curve;
        CHECK(curve.build(nan_case) == DcpTablesStatus::InvalidToneCurve);
        CHECK(!curve.ready());
        // Non-identity points keep the strict validation path.
        DcpToneCurve mixed;
        mixed.points = {pt(2.0, 2.0), pt(3.0, 4.0)};
        CHECK(curve.build(mixed) == DcpTablesStatus::InvalidToneCurve);
        CHECK(!curve.ready());
    }
    // CaptRAW non-finite spline/LUT guard: these points are finite, inside
    // [0, 1] and strictly increasing in x, but extreme spacing drives the
    // double spline coefficients or the float LUT entries non-finite.
    // build() must return InvalidToneCurve, clear a previously built LUT,
    // stay not ready and leave apply() a no-op. The first case is the exact
    // reported regression (1e-310 spacing -> NaN LUT before the guard).
    {
        const std::vector<std::vector<DcpCurvePoint>> non_finite_curves = {
            {pt(0.0, 0.0), pt(1e-310, 0.5), pt(1.0, 1.0)}, // exact report
            {pt(0.0, 0.0), pt(1e-320, 0.5), pt(1.0, 1.0)}, // subnormal gap
            {pt(0.0, 0.0),
             pt(std::numeric_limits<double>::denorm_min(), 0.5),
             pt(1.0, 1.0)}, // smallest subnormal gap
            // ypp itself overflows: ~6*(-5e307)/2 -> -Inf/NaN.
            {pt(0.0, 0.0), pt(1e-308, 0.5), pt(1.0, 1.0)},
            // ypp is finite (~-1.5e200) but the sampled double and the float
            // LUT entry (~1e195 * 65535) overflow to +Inf.
            {pt(0.0, 0.0), pt(1e-200, 0.5), pt(1.0, 1.0)},
            // Tiny gap in the middle with opposite jumps -> non-finite ypp.
            {pt(0.0, 0.0), pt(0.5, 0.25), pt(0.5 + 1e-310, 0.75),
             pt(1.0, 1.0)},
            // Tiny middle gap with finite coefficients but non-finite sampled
            // float LUT entries near the gap.
            {pt(0.0, 0.0), pt(0.5, 0.25), pt(0.5 + 1e-200, 0.75),
             pt(1.0, 1.0)},
            // Four points with an extreme jump over a 1e-310 first gap.
            {pt(0.0, 0.0), pt(1e-310, 0.25), pt(0.5, 0.75), pt(1.0, 1.0)},
        };
        for (const auto& pts : non_finite_curves) {
            DcpToneCurve bad;
            bad.points = pts;
            bad.is_identity = false;
            AdobeToneCurve curve;
            DcpToneCurve good;
            good.points = {pt(0.0, 0.0), pt(1.0, 0.5)};
            CHECK(curve.build(good) == DcpTablesStatus::Ok);
            CHECK(curve.ready());
            CHECK(curve.build(bad) == DcpTablesStatus::InvalidToneCurve);
            CHECK(!curve.ready());
            float r = 10000.0f;
            float g = 20000.0f;
            float b = 30000.0f;
            curve.apply(r, g, b);
            CHECK(r == 10000.0f && g == 20000.0f && b == 30000.0f);
        }
        // The guard rejects non-finite results, not small gaps in general:
        // this 1e-8 spacing has huge but finite LUT values (~hundreds in
        // RGB units) and is still accepted with finite outputs.
        DcpToneCurve finite_gap;
        finite_gap.points = {pt(0.0, 0.0), pt(1e-8, 0.5), pt(1.0, 1.0)};
        finite_gap.is_identity = false;
        AdobeToneCurve curve;
        CHECK(curve.build(finite_gap) == DcpTablesStatus::Ok);
        CHECK(curve.ready());
        const float grays[] = {0.0f, 100.0f, 8192.0f, 32768.0f, 65535.0f};
        for (float gray : grays) {
            float r = gray;
            float g = gray;
            float b = gray;
            curve.apply(r, g, b);
            CHECK(std::isfinite(r) && std::isfinite(g) && std::isfinite(b));
            CHECK_NEAR(r, g, 1e-3f);
            CHECK_NEAR(g, b, 1e-3f);
        }
    }
    // Invariant: for successfully built curves (all-finite LUTs), apply()
    // never yields NaN for any float input. LIM folds NaN/Inf channels into
    // [0, 65535], and finite non-negative LUT values keep the RGBTone branches
    // well-formed. Normal linear/spline curves and the finite small-gap curve
    // above must all produce finite outputs.
    {
        std::vector<DcpToneCurve> built(3);
        built[0].points = {pt(0.0, 0.0), pt(1.0, 0.5)};
        built[1].points = {pt(0.0, 0.0), pt(0.5, 0.25), pt(1.0, 1.0)};
        built[2].points = {pt(0.0, 0.0), pt(1e-8, 0.5), pt(1.0, 1.0)};
        for (DcpToneCurve& c : built) {
            c.is_identity = false;
        }
        const float inf = std::numeric_limits<float>::infinity();
        const float values[] = {-inf,
                                -1.0f,
                                0.0f,
                                1.0f,
                                16384.0f,
                                32768.0f,
                                65535.0f,
                                65536.0f,
                                inf,
                                std::numeric_limits<float>::quiet_NaN()};
        const std::size_t count = sizeof(values) / sizeof(values[0]);
        for (const DcpToneCurve& c : built) {
            AdobeToneCurve curve;
            CHECK(curve.build(c) == DcpTablesStatus::Ok);
            CHECK(curve.ready());
            for (std::size_t i = 0; i < count; ++i) {
                for (std::size_t j = 0; j < count; ++j) {
                    float r = values[i];
                    float g = values[j];
                    float b = values[(i + j) % count];
                    curve.apply(r, g, b);
                    CHECK(!std::isnan(r) && !std::isnan(g) && !std::isnan(b));
                    CHECK(std::isfinite(r) && std::isfinite(g) &&
                          std::isfinite(b));
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// 8. applyHueSatMap (HueSatMap stage without matrices)
// ---------------------------------------------------------------------------
DcpMetadata makeConstantHueMetadata(float hue_deg, float sat, float val)
{
    DcpMetadata md;
    DcpHueSatMap map;
    map.dims = dims(6, 2, 1);
    map.data1.assign(12u, mod(hue_deg, sat, val));
    md.hue_sat_map = map;
    return md;
}

void testApplyHueSatMap()
{
    // Constant table: 30 degree shift, sat * 0.5, val * 0.5 on pure red.
    {
        const DcpMetadata md = makeConstantHueMetadata(30.0f, 0.5f, 0.5f);
        float r = 65535.0f;
        float g = 0.0f;
        float b = 0.0f;
        CHECK(applyHueSatMap(md, 5500.0, 0, r, g, b) ==
              DcpTablesStatus::Ok);
        // h = 0.5 turns, s = 0.5, v = 0.5 ->
        // (v, t, p) = (32767.5, 24575.625, 16383.75).
        CHECK_NEAR(r, 32767.5f, 0.1f);
        CHECK_NEAR(g, 24575.625f, 0.1f);
        CHECK_NEAR(b, 16383.75f, 0.1f);
    }
    // Negative RGB minimum: rgb2hsvdcp returns false, pixel untouched.
    {
        const DcpMetadata md = makeConstantHueMetadata(30.0f, 0.5f, 0.5f);
        float r = -100.0f;
        float g = 50.0f;
        float b = 25.0f;
        CHECK(applyHueSatMap(md, 5500.0, 0, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == -100.0f && g == 50.0f && b == 25.0f);
    }
    // Identity table: HSV round trip returns the original colour.
    {
        const DcpMetadata md = makeConstantHueMetadata(0.0f, 1.0f, 1.0f);
        float r = 10000.0f;
        float g = 20000.0f;
        float b = 30000.0f;
        CHECK(applyHueSatMap(md, 5500.0, 0, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 10000.0f, 0.15f);
        CHECK_NEAR(g, 20000.0f, 0.15f);
        CHECK_NEAR(b, 30000.0f, 0.15f);
    }
    // Hue wrap: input hue is 5.9, +30 degrees (0.5 turns) -> 6.4 -> 0.4.
    // Input (32767.5, 0, 3276.75): v=0.5, s=1, h=5.9.
    // Expected refHsvToRgb(0.4, 1, 0.5) = (32767.5, 13107, 0).
    {
        const DcpMetadata md = makeConstantHueMetadata(30.0f, 1.0f, 1.0f);
        float r = 32767.5f;
        float g = 0.0f;
        float b = 3276.75f;
        CHECK(applyHueSatMap(md, 5500.0, 0, r, g, b) ==
              DcpTablesStatus::Ok);
        float er;
        float eg;
        float eb;
        refHsvToRgb(0.4f, 1.0f, 0.5f, er, eg, eb);
        CHECK_NEAR(er, 32767.5f, 0.02f);
        CHECK_NEAR(eg, 13107.0f, 0.02f);
        CHECK_NEAR(eb, 0.0f, 0.02f);
        CHECK_NEAR(r, er, 1.0f);
        CHECK_NEAR(g, eg, 1.0f);
        CHECK_NEAR(b, eb, 0.02f);
    }
    // Missing HueSatMap is an Ok no-op.
    {
        DcpMetadata md;
        float r = 1234.0f;
        float g = 5678.0f;
        float b = 9012.0f;
        CHECK(applyHueSatMap(md, 5500.0, 0, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 1234.0f && g == 5678.0f && b == 9012.0f);
    }
    // Malformed metadata: invalid dims / data mismatch, pixel untouched.
    {
        DcpMetadata md;
        DcpHueSatMap map;
        map.dims = dims(6, 1, 1);
        map.data1.assign(6u, mod(0.0f, 1.0f, 1.0f));
        md.hue_sat_map = map;
        float r = 111.0f;
        float g = 222.0f;
        float b = 333.0f;
        CHECK(applyHueSatMap(md, 5500.0, 0, r, g, b) ==
              DcpTablesStatus::InvalidDimensions);
        CHECK(r == 111.0f && g == 222.0f && b == 333.0f);

        md.hue_sat_map->dims = dims(6, 2, 1);
        CHECK(applyHueSatMap(md, 5500.0, 0, r, g, b) ==
              DcpTablesStatus::DataSizeMismatch);
        CHECK(r == 111.0f && g == 222.0f && b == 333.0f);
    }
    // Two illuminants: explicit preference and temperature-based choice.
    // data1 = constant {10 deg, 0.5, 0.5}; data2 = constant {40 deg, 0.8, 0.6}.
    {
        DcpMetadata md = makeTwoIlluminantMetadata();
        md.hue_sat_map->dims = dims(6, 2, 1);
        md.hue_sat_map->data1.assign(12u, mod(10.0f, 0.5f, 0.5f));
        md.hue_sat_map->data2 = std::vector<HsbModify>(
            12u, mod(40.0f, 0.8f, 0.6f));

        float er1;
        float eg1;
        float eb1;
        refHsvToRgb(10.0f * 6.0f / 360.0f, 0.5f, 0.5f, er1, eg1, eb1);
        float er2;
        float eg2;
        float eb2;
        refHsvToRgb(40.0f * 6.0f / 360.0f, 0.8f, 0.6f, er2, eg2, eb2);

        float r = 65535.0f;
        float g = 0.0f;
        float b = 0.0f;
        CHECK(applyHueSatMap(md, 2800.0, 0, r, g, b) == DcpTablesStatus::Ok);
        CHECK_NEAR(r, er1, 0.4f);
        CHECK_NEAR(g, eg1, 0.4f);
        CHECK_NEAR(b, eb1, 0.4f);

        r = 65535.0f;
        g = 0.0f;
        b = 0.0f;
        CHECK(applyHueSatMap(md, 8000.0, 0, r, g, b) == DcpTablesStatus::Ok);
        CHECK_NEAR(r, er2, 0.4f);
        CHECK_NEAR(g, eg2, 0.4f);
        CHECK_NEAR(b, eb2, 0.4f);

        // Explicit preferred illuminant 1 / 2 overrides the temperature.
        r = 65535.0f;
        g = 0.0f;
        b = 0.0f;
        CHECK(applyHueSatMap(md, 8000.0, 1, r, g, b) == DcpTablesStatus::Ok);
        CHECK_NEAR(r, er1, 0.4f);
        CHECK_NEAR(g, eg1, 0.4f);
        CHECK_NEAR(b, eb1, 0.4f);
        r = 65535.0f;
        g = 0.0f;
        b = 0.0f;
        CHECK(applyHueSatMap(md, 2800.0, 2, r, g, b) == DcpTablesStatus::Ok);
        CHECK_NEAR(r, er2, 0.4f);
        CHECK_NEAR(g, eg2, 0.4f);
        CHECK_NEAR(b, eb2, 0.4f);

        // Invalid (zero) temperature falls back to data1.
        r = 65535.0f;
        g = 0.0f;
        b = 0.0f;
        CHECK(applyHueSatMap(md, 0.0, 0, r, g, b) == DcpTablesStatus::Ok);
        CHECK_NEAR(r, er1, 0.4f);
        CHECK_NEAR(g, eg1, 0.4f);
        CHECK_NEAR(b, eb1, 0.4f);

        // No CalibrationIlluminant2: data2 is not used even if preferred 2.
        md.calibration_illuminant_2.reset();
        md.temperature_2 = 0.0;
        r = 65535.0f;
        g = 0.0f;
        b = 0.0f;
        CHECK(applyHueSatMap(md, 8000.0, 2, r, g, b) == DcpTablesStatus::Ok);
        CHECK_NEAR(r, er1, 0.4f);
        CHECK_NEAR(g, eg1, 0.4f);
        CHECK_NEAR(b, eb1, 0.4f);
    }
}

// ---------------------------------------------------------------------------
// 9. applyDcpTables: LookTable, baseline exposure and ordering
// ---------------------------------------------------------------------------
DcpMetadata makeLookMetadata(float hue_deg, float sat, float val,
                             std::uint32_t vdiv = 1,
                             bool srgb_gamma = false)
{
    DcpMetadata md;
    DcpLookTable table;
    table.dims = dims(6, 2, vdiv);
    table.data.assign(static_cast<std::size_t>(6u * 2u * vdiv),
                      mod(hue_deg, sat, val));
    table.encoding = srgb_gamma ? 1u : 0u;
    table.srgb_gamma = srgb_gamma;
    md.look_table = table;
    return md;
}

void testLookTableAndBaseline()
{
    // Constant LookTable {30 deg, 0.5, 0.5} on pure red, defaults.
    {
        const DcpMetadata md = makeLookMetadata(30.0f, 0.5f, 0.5f);
        const DcpApplyOptions opt;
        float r = 65535.0f;
        float g = 0.0f;
        float b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 32767.5f, 0.2f);
        CHECK_NEAR(g, 24575.625f, 0.2f);
        CHECK_NEAR(b, 16383.75f, 0.2f);

        // LookTable disabled: no tone curve and factor 1 -> fast path no-op.
        DcpApplyOptions off = opt;
        off.apply_look_table = false;
        r = 65535.0f;
        g = 0.0f;
        b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, off, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 65535.0f && g == 0.0f && b == 0.0f);
    }
    // LookTable clips saturation/value to [0, 1] after hsdApply.
    // {0, 4, 0.5}: s = 1*4 -> 1, v = 1*0.5 -> 0.5 -> (32767.5, 0, 0).
    {
        const DcpMetadata md = makeLookMetadata(0.0f, 4.0f, 0.5f);
        const DcpApplyOptions opt;
        float r = 65535.0f;
        float g = 0.0f;
        float b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 32767.5f, 0.1f);
        CHECK_NEAR(g, 0.0f, 0.01f);
        CHECK_NEAR(b, 0.0f, 0.01f);
    }
    // {0, 0.5, 4}: s -> 0.5, v -> 1 -> (v, t, p) = (65535, 32767.5, 32767.5).
    {
        const DcpMetadata md = makeLookMetadata(0.0f, 0.5f, 4.0f);
        const DcpApplyOptions opt;
        float r = 65535.0f;
        float g = 0.0f;
        float b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 65535.0f, 0.1f);
        CHECK_NEAR(g, 32767.5f, 0.1f);
        CHECK_NEAR(b, 32767.5f, 0.1f);
    }
    // Identity LookTable on a negative channel: ART clamps max(r, 0) before
    // the look table, so (-100, 50, 25) -> (0, 50, 25).
    {
        const DcpMetadata md = makeLookMetadata(0.0f, 1.0f, 1.0f);
        const DcpApplyOptions opt;
        float r = -100.0f;
        float g = 50.0f;
        float b = 25.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 0.0f, 0.05f);
        CHECK_NEAR(g, 50.0f, 0.1f);
        CHECK_NEAR(b, 25.0f, 0.1f);
    }
    // Identity LookTable on a normal colour: HSV round trip.
    {
        const DcpMetadata md = makeLookMetadata(0.0f, 1.0f, 1.0f);
        const DcpApplyOptions opt;
        float r = 10000.0f;
        float g = 20000.0f;
        float b = 30000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 10000.0f, 0.2f);
        CHECK_NEAR(g, 20000.0f, 0.2f);
        CHECK_NEAR(b, 30000.0f, 0.2f);
    }
    // sRGB LookTable (3D, 6x2x3, constant val_scale 0.5) on pure red:
    // encode v=1, * 0.5, decode -> ~0.214 -> red ~14030 (linear would be
    // 16383.75 with v = 0.25).
    {
        const DcpMetadata md = makeLookMetadata(0.0f, 1.0f, 0.5f, 3u, true);
        const DcpApplyOptions opt;
        const float encoded = refSrgbLut(true, 65535.0f);
        const float expected_v =
            refSrgbLut(false, encoded * 0.5f * 65535.0f);
        const float expected_r = expected_v * 65535.0f;

        float r = 65535.0f;
        float g = 0.0f;
        float b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, expected_r, 0.5f);
        CHECK_NEAR(g, 0.0f, 0.01f);
        CHECK_NEAR(b, 0.0f, 0.01f);
        CHECK(r < 15000.0f && r > 13000.0f); // ~14030, not 16383.75

        // Same table without sRGB encoding: v_scaled = 1 * 2 = 2, val_scale
        // 0.5 -> v = 1 * 0.5 = 0.5 -> red 32767.5 (v_scale/val_scale still
        // come from the 6x2x3 dimensions).
        DcpMetadata linear = md;
        linear.look_table->srgb_gamma = false;
        linear.look_table->encoding = 0u;
        r = 65535.0f;
        g = 0.0f;
        b = 0.0f;
        CHECK(applyDcpTables(linear, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 32767.5f, 0.3f);
        CHECK_NEAR(g, 0.0f, 0.01f);
        CHECK_NEAR(b, 0.0f, 0.01f);
    }
    // 2.5D LookTable with srgb_gamma == true: ART applies only the inverse
    // sRGB lookup to v * val_scale (no forward encode). Input pure red at
    // v = 0.25 (RGB 16383.75, 0, 0), sat/val scale {1, 1} -> v becomes
    // igammatab_srgb1[0.25 * 65535] ~ 0.0507 -> red ~3322 instead of 16384.
    {
        const DcpMetadata md = makeLookMetadata(0.0f, 1.0f, 1.0f, 1u, true);
        const DcpApplyOptions opt;
        const float expected_v = refSrgbLut(false, 0.25f * 65535.0f);
        const float expected_r = expected_v * 65535.0f;
        float r = 16383.75f;
        float g = 0.0f;
        float b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, expected_r, 1.0f);
        CHECK_NEAR(g, 0.0f, 0.01f);
        CHECK_NEAR(b, 0.0f, 0.01f);
        CHECK(r < 4000.0f);

        DcpMetadata linear = md;
        linear.look_table->srgb_gamma = false;
        linear.look_table->encoding = 0u;
        r = 16383.75f;
        g = 0.0f;
        b = 0.0f;
        CHECK(applyDcpTables(linear, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 16383.75f, 0.3f);
    }
    // LookTable present but data empty: ART disables it
    // (look_table.empty() -> apply_look_table = false), so combined with a
    // nonzero baseline the fast path multiplies without clipping.
    {
        DcpMetadata md;
        DcpLookTable table;
        table.dims = dims(6, 2, 1);
        // data intentionally empty
        md.look_table = table;
        md.baseline_exposure_offset = 1.0;
        const DcpApplyOptions opt;
        float r = 100000.0f;
        float g = -50.0f;
        float b = 40000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 200000.0f && g == -100.0f && b == 80000.0f);
    }
    // Baseline exposure alone: 2^offset scaling, no clipping on the fast path.
    {
        DcpMetadata md;
        const DcpApplyOptions opt;
        float r = 12345.0f;
        float g = 23456.0f;
        float b = 34567.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 12345.0f && g == 23456.0f && b == 34567.0f);

        md.baseline_exposure_offset = 0.0;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 12345.0f && g == 23456.0f && b == 34567.0f);

        md.baseline_exposure_offset = 1.0;
        r = 10000.0f;
        g = 20000.0f;
        b = 30000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 20000.0f, 0.001f);
        CHECK_NEAR(g, 40000.0f, 0.001f);
        CHECK_NEAR(b, 60000.0f, 0.001f);

        md.baseline_exposure_offset = -1.0;
        r = 10000.0f;
        g = 20000.0f;
        b = 30000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 5000.0f, 0.001f);
        CHECK_NEAR(g, 10000.0f, 0.001f);
        CHECK_NEAR(b, 15000.0f, 0.001f);

        md.baseline_exposure_offset = 0.5;
        r = 10000.0f;
        g = 20000.0f;
        b = 30000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        const float factor = std::pow(2.0f, 0.5f);
        CHECK_NEAR(r, 10000.0f * factor, 0.01f);
        CHECK_NEAR(g, 20000.0f * factor, 0.01f);
        CHECK_NEAR(b, 30000.0f * factor, 0.02f);

        // Disabled baseline: identity.
        DcpApplyOptions off = opt;
        off.apply_baseline_exposure = false;
        r = 10000.0f;
        g = 20000.0f;
        b = 30000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, off, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 10000.0f && g == 20000.0f && b == 30000.0f);

        // Fast path does not clamp negative or > 65535 values.
        md.baseline_exposure_offset = 1.0;
        r = 100000.0f;
        g = -50.0f;
        b = 40000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 200000.0f && g == -100.0f && b == 80000.0f);
    }
    // Identity tone curve does not activate the slow path: values above
    // 65535 and below 0 are still scaled without clipping.
    {
        DcpMetadata md;
        md.baseline_exposure_offset = 1.0;
        DcpToneCurve id;
        id.points = {pt(0.0, 0.0), pt(0.5, 0.5), pt(1.0, 1.0)};
        id.is_identity = true;
        md.tone_curve = id;
        const DcpApplyOptions opt;
        float r = 100000.0f;
        float g = -50.0f;
        float b = 40000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 200000.0f && g == -100.0f && b == 80000.0f);

        // Without baseline, identity tone is a complete no-op.
        md.baseline_exposure_offset.reset();
        r = 100000.0f;
        g = -50.0f;
        b = 40000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 100000.0f && g == -50.0f && b == 40000.0f);
    }
    // LookTable + baseline: multiply, clamp below zero, FCLIP at 65535.5,
    // HSV round trip. Identity look table on (100000, -50, 40000) with
    // offset 1 (x2): (200000, -100, 80000) -> max(.,0) ->
    // (200000, 0, 80000) -> FCLIP -> (65535.5, 0, 65535.5) -> HSV = h 5,
    // s 1, v 1.0000076 -> identity -> CLIP01 -> hsv(5, 1, 1) =
    // (65535, 0, 65535).
    {
        DcpMetadata md = makeLookMetadata(0.0f, 1.0f, 1.0f);
        md.baseline_exposure_offset = 1.0;
        const DcpApplyOptions opt;
        float r = 100000.0f;
        float g = -50.0f;
        float b = 40000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 65535.0f, 0.05f);
        CHECK_NEAR(g, 0.0f, 0.05f);
        CHECK_NEAR(b, 65535.0f, 0.05f);
    }
    // Baseline is applied BEFORE the tone curve. With a 3-point spline and
    // offset 1 (x2), gray 8192 first becomes 16384 and then LUT[16384]
    // (~5120.03), not 2 * LUT[8192] (~4351.8).
    {
        DcpMetadata md;
        md.baseline_exposure_offset = 1.0;
        DcpToneCurve sc;
        sc.points = {pt(0.0, 0.0), pt(0.5, 0.25), pt(1.0, 1.0)};
        sc.is_identity = false;
        md.tone_curve = sc;
        const DcpApplyOptions opt;
        const std::vector<float> ref = refBuildLut(sc.points);
        float r = 8192.0f;
        float g = 8192.0f;
        float b = 8192.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, ref[16384u], 0.1f);
        CHECK_NEAR(g, ref[16384u], 0.1f);
        CHECK_NEAR(b, ref[16384u], 0.1f);
        CHECK(std::fabs(r - 2.0f * ref[8192u]) > 500.0f);

        // Disabling the baseline leaves the tone curve as the only stage:
        // gray 8192 -> LUT[8192] (~2176).
        DcpApplyOptions no_base = opt;
        no_base.apply_baseline_exposure = false;
        r = 8192.0f;
        g = 8192.0f;
        b = 8192.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, no_base, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, ref[8192u], 0.05f);
    }
    // Tone curve active but apply_tone_curve == false: only look/baseline.
    {
        DcpMetadata md = makeLookMetadata(30.0f, 0.5f, 0.5f);
        DcpToneCurve lc;
        lc.points = {pt(0.0, 0.0), pt(1.0, 0.5)};
        lc.is_identity = false;
        md.tone_curve = lc;
        DcpApplyOptions opt;
        opt.apply_tone_curve = false;
        float r = 65535.0f;
        float g = 0.0f;
        float b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        // LookTable result (32767.5, 24575.625, 16383.75) without the 0.5
        // tone curve.
        CHECK_NEAR(r, 32767.5f, 0.2f);
        CHECK_NEAR(g, 24575.625f, 0.2f);
        CHECK_NEAR(b, 16383.75f, 0.2f);
    }
    // Full order sanity: HueSatMap identity -> baseline x2 -> LookTable
    // {30 deg, 0.5, 0.5} -> tone curve (0,0)-(1,0.5).
    // Pure red (65535,0,0):
    //   huesat identity -> ~(65535,0,0)
    //   x2 -> (131070,0,0); max(.,0); FCLIP -> (65535.5,0,0)
    //   HSV -> h=0, s=1, v=65535.5/65535=1.0000076
    //   look -> h=.5, s=.5, v=.5000038 -> CLIP01 -> same
    //   hsv2rgbdcp(.5,.5,.5000038) ~ (32767.75, 24575.81, 16383.875)
    //   linear tone x0.5 -> ~(16383.875, 12287.9, 8191.9)
    {
        DcpMetadata md = makeConstantHueMetadata(0.0f, 1.0f, 1.0f);
        md.baseline_exposure_offset = 1.0;
        md.look_table = makeLookMetadata(30.0f, 0.5f, 0.5f).look_table;
        DcpToneCurve lc;
        lc.points = {pt(0.0, 0.0), pt(1.0, 0.5)};
        lc.is_identity = false;
        md.tone_curve = lc;
        DcpApplyOptions opt;
        opt.apply_hue_sat_map = true;
        float r = 65535.0f;
        float g = 0.0f;
        float b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        float er;
        float eg;
        float eb;
        refHsvToRgb(0.5f, 0.5f, 0.5000038f, er, eg, eb);
        CHECK_NEAR(r, er * 0.5f, 2.0f);
        CHECK_NEAR(g, eg * 0.5f, 2.0f);
        CHECK_NEAR(b, eb * 0.5f, 2.0f);
    }
}

// ---------------------------------------------------------------------------
// 10. applyDcpTables: HueSatMap option, caller base table, malformed metadata
// ---------------------------------------------------------------------------
void testApplyDcpTablesHueSatAndErrors()
{
    // apply_hue_sat_map computes the base table via makeHueSatMap.
    {
        const DcpMetadata md = makeConstantHueMetadata(30.0f, 0.5f, 0.5f);
        DcpApplyOptions opt;
        opt.apply_hue_sat_map = true;
        float r = 65535.0f;
        float g = 0.0f;
        float b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 32767.5f, 0.15f);
        CHECK_NEAR(g, 24575.625f, 0.15f);
        CHECK_NEAR(b, 16383.75f, 0.15f);

        // Off by default: no change.
        const DcpApplyOptions off;
        r = 65535.0f;
        g = 0.0f;
        b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, off, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 65535.0f && g == 0.0f && b == 0.0f);
    }
    // Caller-provided "final base table" overrides the computed one.
    // Metadata table is non-identity, caller table is identity -> unchanged.
    {
        const DcpMetadata md = makeConstantHueMetadata(30.0f, 0.5f, 0.5f);
        std::vector<HsbModify> identity_base(12u, mod(0.0f, 1.0f, 1.0f));
        DcpApplyOptions opt;
        opt.apply_hue_sat_map = true;
        opt.hue_sat_base_table = &identity_base;
        float r = 10000.0f;
        float g = 20000.0f;
        float b = 30000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 10000.0f, 0.15f);
        CHECK_NEAR(g, 20000.0f, 0.15f);
        CHECK_NEAR(b, 30000.0f, 0.15f);

        // Explicit data2-style base table (selected by caller): constant
        // {0, 1, 0.5} on pure red -> v halved -> red 32767.5.
        std::vector<HsbModify> alt_base(12u, mod(0.0f, 1.0f, 0.5f));
        opt.hue_sat_base_table = &alt_base;
        r = 65535.0f;
        g = 0.0f;
        b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 32767.5f, 0.15f);
        CHECK_NEAR(g, 0.0f, 0.01f);
        CHECK_NEAR(b, 0.0f, 0.01f);

        // Wrong-size caller base table: rejected before any mutation.
        std::vector<HsbModify> too_short(11u, mod(0.0f, 1.0f, 1.0f));
        opt.hue_sat_base_table = &too_short;
        r = 123.0f;
        g = 456.0f;
        b = 789.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::DataSizeMismatch);
        CHECK(r == 123.0f && g == 456.0f && b == 789.0f);
    }
    // No HueSatMap: option true with or without a base table is a no-op.
    {
        DcpMetadata md;
        std::vector<HsbModify> base(12u, mod(30.0f, 2.0f, 2.0f));
        DcpApplyOptions opt;
        opt.apply_hue_sat_map = true;
        float r = 123.0f;
        float g = 456.0f;
        float b = 789.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 123.0f && g == 456.0f && b == 789.0f);
        opt.hue_sat_base_table = &base;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 123.0f && g == 456.0f && b == 789.0f);
    }
    // HueSatMap present but data1 empty: same as absent (ART
    // getHasHueSatMap() == false / deltas_1.empty()).
    {
        DcpMetadata md;
        DcpHueSatMap map;
        map.dims = dims(6, 2, 1);
        md.hue_sat_map = map;
        std::vector<HsbModify> base(12u, mod(30.0f, 2.0f, 2.0f));
        DcpApplyOptions opt;
        opt.apply_hue_sat_map = true;
        opt.hue_sat_base_table = &base;
        float r = 100.0f;
        float g = 200.0f;
        float b = 300.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 100.0f && g == 200.0f && b == 300.0f);
    }
    // Negative pixel with only the HueSatMap stage: unchanged (no clamp;
    // ART's rgb2hsvdcp check skips the LUT).
    {
        DcpMetadata md = makeConstantHueMetadata(30.0f, 0.5f, 0.5f);
        DcpApplyOptions opt;
        opt.apply_hue_sat_map = true;
        float r = -100.0f;
        float g = 50.0f;
        float b = 25.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == -100.0f && g == 50.0f && b == 25.0f);
    }
    // Malformed HueSatMap requested: error status and pixel untouched.
    {
        DcpMetadata md;
        DcpHueSatMap map;
        map.dims = dims(6, 1, 1);
        map.data1.assign(6u, mod(0.0f, 1.0f, 1.0f));
        md.hue_sat_map = map;
        DcpApplyOptions opt;
        opt.apply_hue_sat_map = true;
        float r = 123.0f;
        float g = 456.0f;
        float b = 789.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::InvalidDimensions);
        CHECK(r == 123.0f && g == 456.0f && b == 789.0f);

        md.hue_sat_map->dims = dims(6, 2, 1); // data still 6 != 12
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::DataSizeMismatch);
        CHECK(r == 123.0f && g == 456.0f && b == 789.0f);

        // Not requested -> the malformed hue map is ignored.
        DcpApplyOptions off;
        CHECK(applyDcpTables(md, 5500.0, 0, off, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 123.0f && g == 456.0f && b == 789.0f);
    }
    // Malformed LookTable.
    {
        DcpMetadata md;
        DcpLookTable look;
        look.dims = dims(0, 2, 1);
        look.data.assign(2u, mod(0.0f, 1.0f, 1.0f));
        md.look_table = look;
        const DcpApplyOptions opt;
        float r = 123.0f;
        float g = 456.0f;
        float b = 789.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::InvalidDimensions);
        CHECK(r == 123.0f && g == 456.0f && b == 789.0f);

        md.look_table->dims = dims(6, 2, 1); // data 2 != 12
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::DataSizeMismatch);
        CHECK(r == 123.0f && g == 456.0f && b == 789.0f);

        // Disabled look table ignores the bad metadata; baseline still runs.
        md.baseline_exposure_offset = 1.0;
        DcpApplyOptions off;
        off.apply_look_table = false;
        CHECK(applyDcpTables(md, 5500.0, 0, off, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 246.0f && g == 912.0f && b == 1578.0f);
    }
    // Malformed tone curves requested via applyDcpTables: rejected, untouched.
    {
        DcpMetadata md;
        DcpToneCurve curve;
        curve.points = {pt(0.5, 0.5), pt(0.5, 0.6)};
        curve.is_identity = false;
        md.tone_curve = curve;
        const DcpApplyOptions opt;
        float r = 123.0f;
        float g = 456.0f;
        float b = 789.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::InvalidToneCurve);
        CHECK(r == 123.0f && g == 456.0f && b == 789.0f);

        // Disabled tone curve: malformed metadata ignored.
        DcpApplyOptions off;
        off.apply_tone_curve = false;
        CHECK(applyDcpTables(md, 5500.0, 0, off, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 123.0f && g == 456.0f && b == 789.0f);
    }
    // Tone curve metadata whose points are all x == y is disabled based on
    // the points even when is_identity is false (ART's curve_is_linear).
    {
        DcpMetadata md;
        DcpToneCurve curve;
        curve.points = {pt(0.0, 0.0), pt(0.4, 0.4), pt(0.8, 0.8)};
        curve.is_identity = false;
        md.tone_curve = curve;
        const DcpApplyOptions opt;
        float r = 100000.0f;
        float g = -50.0f;
        float b = 40000.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 100000.0f && g == -50.0f && b == 40000.0f);
    }
    // F1 contract via applyDcpTables: an all-x==y tone curve is skipped as
    // inactive without building a LUT, even when its points are out of range,
    // duplicate in x or non-finite (Ok, no InvalidToneCurve, no slow path).
    // With baseline exposure 1.0 the fast path doubles and does not clip, so
    // an accidentally built/active tone curve would be caught (it would clamp
    // 200000 to 65535 and run the LUT).
    {
        const double inf = std::numeric_limits<double>::infinity();
        std::vector<DcpToneCurve> cases(5);
        cases[0].points = {pt(2.0, 2.0), pt(3.0, 3.0)};
        cases[1].points = {pt(0.2, 0.2), pt(1.2, 1.2)};
        cases[2].points = {pt(0.5, 0.5), pt(0.5, 0.5)};
        cases[3].points = {pt(inf, inf), pt(inf, inf)};
        cases[4].points = {pt(-1.0, -1.0), pt(0.5, 0.5)};
        for (DcpToneCurve& c : cases) {
            c.is_identity = false;
        }
        const DcpApplyOptions opt;
        for (const DcpToneCurve& c : cases) {
            DcpMetadata md;
            md.tone_curve = c;
            float r = 100000.0f;
            float g = -50.0f;
            float b = 40000.0f;
            CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
                  DcpTablesStatus::Ok);
            CHECK(r == 100000.0f && g == -50.0f && b == 40000.0f);

            md.baseline_exposure_offset = 1.0;
            r = 100000.0f;
            g = -50.0f;
            b = 40000.0f;
            CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
                  DcpTablesStatus::Ok);
            CHECK(r == 200000.0f && g == -100.0f && b == 80000.0f);
        }
    }
    // Non-finite spline/LUT regression through applyDcpTables: structurally
    // valid but ill-conditioned non-identity curves must return
    // InvalidToneCurve before any pixel mutation, even when baseline/look
    // stages are also requested (no NaN LUT, no partial write). Disabling the
    // tone curve makes the same metadata succeed via the fast path.
    {
        const std::vector<std::vector<DcpCurvePoint>> bad_curves = {
            {pt(0.0, 0.0), pt(1e-310, 0.5), pt(1.0, 1.0)},
            {pt(0.0, 0.0), pt(1e-200, 0.5), pt(1.0, 1.0)},
            {pt(0.0, 0.0), pt(0.5, 0.25), pt(0.5 + 1e-310, 0.75),
             pt(1.0, 1.0)},
        };
        for (const auto& pts : bad_curves) {
            DcpMetadata md;
            DcpToneCurve curve;
            curve.points = pts;
            curve.is_identity = false;
            md.tone_curve = curve;
            md.baseline_exposure_offset = 1.0;
            DcpApplyOptions opt;
            float r = 1000.0f;
            float g = 2000.0f;
            float b = 3000.0f;
            CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
                  DcpTablesStatus::InvalidToneCurve);
            CHECK(r == 1000.0f && g == 2000.0f && b == 3000.0f);

            DcpApplyOptions off;
            off.apply_tone_curve = false;
            CHECK(applyDcpTables(md, 5500.0, 0, off, r, g, b) ==
                  DcpTablesStatus::Ok);
            CHECK(r == 2000.0f && g == 4000.0f && b == 6000.0f);
        }
    }
}

void testCombinedOptionsAndLookWrap()
{
    // LookTable hue shift that pushes h past 6 must wrap once:
    // input magenta (h=5, s=1, v=1), +90 degrees (+1.5 turns) -> 6.5 -> 0.5.
    // look {90 deg, 1, 1} -> hsv(0.5, 1, 1) = (65535, 32767.5, 0).
    {
        const DcpMetadata md = makeLookMetadata(90.0f, 1.0f, 1.0f);
        const DcpApplyOptions opt;
        float r = 65535.0f;
        float g = 0.0f;
        float b = 65535.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, 65535.0f, 0.2f);
        CHECK_NEAR(g, 32767.5f, 0.2f);
        CHECK_NEAR(b, 0.0f, 0.05f);
    }
    // All options disabled: complete no-op even with data present.
    {
        DcpMetadata md = makeLookMetadata(90.0f, 2.0f, 2.0f);
        md.baseline_exposure_offset = 1.0;
        DcpToneCurve lc;
        lc.points = {pt(0.0, 0.0), pt(1.0, 0.5)};
        lc.is_identity = false;
        md.tone_curve = lc;
        DcpApplyOptions opt;
        opt.apply_baseline_exposure = false;
        opt.apply_look_table = false;
        opt.apply_tone_curve = false;
        float r = 123.4f;
        float g = 234.5f;
        float b = 345.6f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK(r == 123.4f && g == 234.5f && b == 345.6f);
    }
    // sRGB LookTable 3D with distinct value layers to exercise trilinear
    // weights and forward/inverse gamma in the full step2 path.
    // 6x2x3 table: hue shift 0, sat 1, val_scale = 0.5 + 0.25 * v
    // (layers 0.5, 0.75, 1.0),
    // srgb_gamma true. Input pure red at RGB (16383.75, 0, 0) (v = 0.25).
    // v_encoded = gamma(0.25) ~ 0.537; v_scaled = v_encoded * 2 ~ 1.074
    // -> layer index 1, fract ~0.074 -> val_scale ~0.77 -> decoded v ~0.14
    // (in range, so ART's CLIP01 of v after the LookTable leaves it alone).
    {
        DcpMetadata md;
        DcpLookTable table;
        table.dims = dims(6, 2, 3);
        table.data.assign(36u, mod(0.0f, 1.0f, 1.0f));
        for (int vv = 0; vv < 3; ++vv) {
            for (int hh = 0; hh < 6; ++hh) {
                for (int ss = 0; ss < 2; ++ss) {
                    const std::size_t idx =
                        static_cast<std::size_t>(vv * 12 + hh * 2 + ss);
                    table.data[idx] =
                        mod(0.0f, 1.0f, 0.5f + 0.25f * static_cast<float>(vv));
                }
            }
        }
        table.srgb_gamma = true;
        md.look_table = table;
        const DcpApplyOptions opt;

        const float in_v = 16383.75f / 65535.0f; // 0.25
        const float encoded = refSrgbLut(true, in_v * 65535.0f);
        const float v_scaled = encoded * 2.0f;
        const int v_index0 = std::min(static_cast<int>(v_scaled), 1);
        const float v_fract1 = v_scaled - static_cast<float>(v_index0);
        const float v_fract0 = 1.0f - v_fract1;
        const float val_scale =
            v_fract0 * (0.5f + 0.25f * static_cast<float>(v_index0)) +
            v_fract1 * (0.75f + 0.25f * static_cast<float>(v_index0));
        const float expected_v =
            refSrgbLut(false, encoded * val_scale * 65535.0f);
        const float expected_r = expected_v * 65535.0f;

        float r = 16383.75f;
        float g = 0.0f;
        float b = 0.0f;
        CHECK(applyDcpTables(md, 5500.0, 0, opt, r, g, b) ==
              DcpTablesStatus::Ok);
        CHECK_NEAR(r, expected_r, 1.0f);
        CHECK(r > 8000.0f && r < 11000.0f);
        CHECK_NEAR(g, 0.0f, 0.02f);
        CHECK_NEAR(b, 0.0f, 0.02f);
    }
}

} // namespace

int main()
{
    testRgbHsvConversions();
    testHueInterpolate();
    testTableInfo();
    testHsd25D();
    testHsd3D();
    testMakeHueSatMap();
    testToneCurve();
    testApplyHueSatMap();
    testLookTableAndBaseline();
    testApplyDcpTablesHueSatAndErrors();
    testCombinedOptionsAndLookWrap();

    std::printf("captraw_dcp_tables_smoke: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
