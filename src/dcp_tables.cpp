// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
// Copyright (c) 2011 Jan Rinze Peterzon <janrinze@gmail.com>
// Copyright (c) 2012 Oliver Duis <www.oliverduis.de>
// Copyright (c) 2015 Anders Torger (dcamprof hue interpolation, via ART)
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) at commit
// 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b:
//   src/engine/dcp.cc            (hue_interpolate, DCPProfile::makeHueSatMap,
//                                 hsdApply, step2ApplyTile, HsdTableInfo setup)
//   src/engine/color.h           (rgb2hsvdcp, hsv2rgbdcp, gamma2, igamma2)
//   src/engine/color.cc          (gammatab_srgb1 / igammatab_srgb1 tables)
//   src/engine/curves.h          (ToneCurve, AdobeToneCurve::Apply/RGBTone,
//                                 curves::setLutVal)
//   src/engine/curves.cc         (ToneCurve::Set LUT construction)
//   src/engine/diagonalcurves.cc (DiagonalCurve spline/linear/empty getVal)
//   src/engine/LUT.h             (LUTf float-index interpolation/clipping)
//   src/engine/rt_math.h         (LIM and min/max ordering)
//   src/utils/curvetypes.h       (DCT_Spline value used by the tone curve)
// Summary of the rewrite: removed DCPProfile/ColorTemp/Imagefloat/ICCStore and
// the camera/XYZ/working-space matrices, ART settings/logging, OpenMP, global
// LUT objects and the embedded Adobe Camera Raw default tone curve. The
// remaining HSV/LUT math is a CPU-only pure-function slice over CaptRAW's
// DcpMetadata PODs: DCP HSV conversions on the 0..65535 RGB scale, literal
// hue_interpolate, HueSatMap/LookTable geometry and 2.5D/3D hsdApply,
// makeHueSatMap temperature interpolation, a natural-cubic-spline/linear
// AdobeToneCurve with the same 65536-entry float LUT, baseline exposure, and a
// step2ApplyTile equivalent without any ICC or matrix conversion. The sRGB
// gamma tables are evaluated with the upstream double formulas on demand.
// Non-finite / malformed inputs are rejected or folded safely where ART would
// perform undefined float-to-int conversions. This is not a full render
// pipeline and has not been checked against ART pixel output.

/*
 *  This file is part of RawTherapee.
 *
 *  RawTherapee is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  RawTherapee is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with RawTherapee.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "captraw/dcp_tables.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

namespace captraw {
namespace dcp {
namespace {

constexpr int kMaxInt = (std::numeric_limits<int>::max)();
constexpr std::uint64_t kMaxU32 =
    static_cast<std::uint64_t>((std::numeric_limits<std::uint32_t>::max)());

// ART's art::engine::min/max order is `a < b ? b : a` / `b < a ? b : a`; the
// order matters only for NaN, so keep it instead of std::min/std::max.
inline float artMin(float a, float b) noexcept
{
    return b < a ? b : a;
}
inline float artMax(float a, float b) noexcept
{
    return a < b ? b : a;
}
// ART rt_math.h LIM(val, low, high) = max(low, min(val, high)).
inline float artLim(float val, float low, float high) noexcept
{
    return artMax(low, artMin(val, high));
}

// ART step2ApplyTile macros:
//   FCLIP(a) ((a) > 0.0 ? ((a) < 65535.5 ? (a) : 65535.5) : 0.0)
//   CLIP01(a) ((a) > 0 ? ((a) < 1 ? (a) : 1) : 0)
// The double literals in FCLIP promote the middle operand to double.
inline float fclip(float a) noexcept
{
    return static_cast<float>(
        a > 0.0 ? (a < 65535.5 ? static_cast<double>(a) : 65535.5) : 0.0);
}
inline float clip01(float a) noexcept
{
    return a > 0.0f ? (a < 1.0f ? a : 1.0f) : 0.0f;
}

// ---------------------------------------------------------------------------
// ART Color::gammatab_srgb1 / igammatab_srgb1
// ---------------------------------------------------------------------------
// color.h gamma2 / igamma2 (double arithmetic, sRGBGammaCurve = 2.4); ART
// fills 65536 float entries with gamma2(i / 65535.0) (the sRGB1 tables are
// NOT multiplied by 65535, unlike gammatab_srgb/igammatab_srgb).
double gamma2(double x) noexcept
{
    return x <= 0.003040 ? x * 12.92310
                         : 1.055 * std::exp(std::log(x) / 2.4) - 0.055;
}
double igamma2(double x) noexcept
{
    return x <= 0.039286 ? x / 12.92310
                         : std::exp(std::log((x + 0.055) / 1.055) * 2.4);
}
float gammaTableValue(bool encode, int index) noexcept
{
    const double x = static_cast<double>(index) / 65535.0;
    return static_cast<float>(encode ? gamma2(x) : igamma2(x));
}
// LUTf::operator[](float) with clip = 0: truncate to int, clamp the *indexes*
// (not the result) to 0 / 65534 for negative/NaN or > 65534 and linearly
// interpolate or extrapolate using data[idx] and data[idx + 1].
float srgbTableLookup(bool encode, float index) noexcept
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
    const float p1 = gammaTableValue(encode, idx);
    const float p2 = gammaTableValue(encode, idx + 1) - p1;
    return p1 + p2 * diff;
}

// ---------------------------------------------------------------------------
// Table geometry
// ---------------------------------------------------------------------------
DcpTablesStatus buildTableInfo(std::uint32_t hue_u, std::uint32_t sat_u,
                               std::uint32_t val_u, bool srgb_gamma,
                               std::size_t data_count,
                               DcpTableInfo& out) noexcept
{
    if (hue_u == 0u || sat_u < 2u || val_u == 0u) {
        return DcpTablesStatus::InvalidDimensions;
    }
    if (hue_u > static_cast<std::uint32_t>(kMaxInt) ||
        sat_u > static_cast<std::uint32_t>(kMaxInt) ||
        val_u > static_cast<std::uint32_t>(kMaxInt)) {
        return DcpTablesStatus::InvalidDimensions;
    }
    const std::uint64_t h = static_cast<std::uint64_t>(hue_u);
    const std::uint64_t s = static_cast<std::uint64_t>(sat_u);
    const std::uint64_t v = static_cast<std::uint64_t>(val_u);
    if (h > kMaxU32 / s) {
        return DcpTablesStatus::InvalidDimensions;
    }
    const std::uint64_t hs = h * s;
    if (hs > kMaxU32 / v) {
        return DcpTablesStatus::InvalidDimensions;
    }
    const std::uint64_t count = hs * v;
    // pc.val_step is an int in ART; keep the product representable.
    if (hs > static_cast<std::uint64_t>(kMaxInt)) {
        return DcpTablesStatus::InvalidDimensions;
    }
    if (count != static_cast<std::uint64_t>(data_count)) {
        return DcpTablesStatus::DataSizeMismatch;
    }

    DcpTableInfo info;
    info.hue_divisions = static_cast<int>(hue_u);
    info.sat_divisions = static_cast<int>(sat_u);
    info.val_divisions = static_cast<int>(val_u);
    info.hue_step = info.sat_divisions;
    info.val_step = static_cast<int>(hs);
    info.array_count = static_cast<std::uint32_t>(count);
    info.srgb_gamma = srgb_gamma;
    info.pc.h_scale =
        hue_u < 2u ? 0.0f : static_cast<float>(hue_u) / 6.0f;
    info.pc.s_scale = static_cast<float>(info.sat_divisions - 1);
    info.pc.v_scale = static_cast<float>(info.val_divisions - 1);
    info.pc.max_hue_index0 = info.hue_divisions - 1;
    info.pc.max_sat_index0 = info.sat_divisions - 2;
    info.pc.max_val_index0 = info.val_divisions - 2;
    info.pc.hue_step = info.sat_divisions;
    info.pc.val_step = static_cast<int>(hs);
    out = info;
    return DcpTablesStatus::Ok;
}

// Checks that a caller-provided DcpTableInfo is exactly what its dimensions
// imply and that the table has the matching number of entries.
bool validInfo(const DcpTableInfo& info, std::size_t table_size) noexcept
{
    if (info.hue_divisions < 1 || info.sat_divisions < 2 ||
        info.val_divisions < 1) {
        return false;
    }
    DcpTableInfo expected;
    if (buildTableInfo(static_cast<std::uint32_t>(info.hue_divisions),
                       static_cast<std::uint32_t>(info.sat_divisions),
                       static_cast<std::uint32_t>(info.val_divisions),
                       info.srgb_gamma, table_size,
                       expected) != DcpTablesStatus::Ok) {
        return false;
    }
    return info.hue_divisions == expected.hue_divisions &&
           info.sat_divisions == expected.sat_divisions &&
           info.val_divisions == expected.val_divisions &&
           info.hue_step == expected.hue_step &&
           info.val_step == expected.val_step &&
           info.array_count == expected.array_count &&
           info.pc.h_scale == expected.pc.h_scale &&
           info.pc.s_scale == expected.pc.s_scale &&
           info.pc.v_scale == expected.pc.v_scale &&
           info.pc.max_hue_index0 == expected.pc.max_hue_index0 &&
           info.pc.max_sat_index0 == expected.pc.max_sat_index0 &&
           info.pc.max_val_index0 == expected.pc.max_val_index0 &&
           info.pc.hue_step == expected.pc.hue_step &&
           info.pc.val_step == expected.pc.val_step;
}

// ART: std::max(std::min<int>(scaled, max_index0), 0), with safe conversion
// for NaN, negative and out-of-int-range values.
int clampedIndex(float scaled, int max_index0) noexcept
{
    if (!(scaled > 0.0f)) {
        return 0;
    }
    if (scaled >= static_cast<float>(max_index0)) {
        return max_index0;
    }
    return static_cast<int>(scaled);
}

// Adds (h_index1 - h_index0) * step to a valid table offset without relying on
// unsigned wrap-around for the hue_last -> hue_0 case.
std::size_t hueNeighbourIndex(std::size_t base, int index0, int index1,
                              int hue_step) noexcept
{
    const std::ptrdiff_t delta =
        static_cast<std::ptrdiff_t>(index1 - index0) *
        static_cast<std::ptrdiff_t>(hue_step);
    return static_cast<std::size_t>(static_cast<std::ptrdiff_t>(base) + delta);
}

// ---------------------------------------------------------------------------
// Tone curve helpers (ART DiagonalCurve subset + ToneCurve::Set LUT)
// ---------------------------------------------------------------------------
enum class ToneKind {
    Empty,  // DiagonalCurve identity fallback: getVal(t) == t
    Linear, // two control points (or non-spline fallback)
    Spline, // natural cubic spline through three or more points
};

void computeNaturalSpline(const std::vector<double>& xs,
                          const std::vector<double>& ys,
                          std::vector<double>& ypp)
{
    const std::size_t n = xs.size();
    ypp.assign(n, 0.0);
    if (n <= 2u) {
        return;
    }
    std::vector<double> u(n, 0.0);
    ypp[0] = 0.0;
    u[0] = 0.0;
    for (std::size_t i = 1; i + 1u < n; ++i) {
        const double sig =
            (xs[i] - xs[i - 1u]) / (xs[i + 1u] - xs[i - 1u]);
        const double p = sig * ypp[i - 1u] + 2.0;
        ypp[i] = (sig - 1.0) / p;
        u[i] = ((ys[i + 1u] - ys[i]) / (xs[i + 1u] - xs[i]) -
                (ys[i] - ys[i - 1u]) / (xs[i] - xs[i - 1u]));
        u[i] = (6.0 * u[i] / (xs[i + 1u] - xs[i - 1u]) -
                sig * u[i - 1u]) /
               p;
    }
    ypp[n - 1u] = 0.0;
    for (std::ptrdiff_t k = static_cast<std::ptrdiff_t>(n) - 2; k >= 0;
         --k) {
        const std::size_t ku = static_cast<std::size_t>(k);
        ypp[ku] = ypp[ku] * ypp[ku + 1u] + u[ku];
    }
}

double toneGetVal(ToneKind kind, const std::vector<double>& xs,
                  const std::vector<double>& ys,
                  const std::vector<double>& ypp, double t) noexcept
{
    if (kind == ToneKind::Empty) {
        return t;
    }
    const std::size_t n = xs.size();

    // DiagonalCurve::getVal: flat extension below/above the control points.
    if (t > xs[n - 1u]) {
        return ys[n - 1u];
    }
    if (t < xs[0]) {
        return ys[0];
    }

    // Binary search for the right interval (identical to ART's loop).
    std::size_t k_lo = 0;
    std::size_t k_hi = n - 1u;
    while (k_hi > 1u + k_lo) {
        const std::size_t k = (k_hi + k_lo) / 2u;
        if (xs[k] > t) {
            k_hi = k;
        } else {
            k_lo = k;
        }
    }
    const double h = xs[k_hi] - xs[k_lo];
    if (kind == ToneKind::Linear) {
        return ys[k_lo] + (t - xs[k_lo]) * (ys[k_hi] - ys[k_lo]) / h;
    }
    const double a = (xs[k_hi] - t) / h;
    const double b = (t - xs[k_lo]) / h;
    const double r =
        a * ys[k_lo] + b * ys[k_hi] +
        ((a * a * a - a) * ypp[k_lo] + (b * b * b - b) * ypp[k_hi]) *
            (h * h) * 0.1666666666666666666666666666666;
    return std::max(r, 0.0); // ART CLIPD: std::max(d, 0.0)
}

} // namespace

// ===========================================================================
// Public API
// ===========================================================================

const char* dcpTablesStatusMessage(DcpTablesStatus status) noexcept
{
    switch (status) {
    case DcpTablesStatus::Ok:
        return "success";
    case DcpTablesStatus::InvalidDimensions:
        return "DCP table dimensions are invalid or overflow integer limits";
    case DcpTablesStatus::DataSizeMismatch:
        return "DCP table data count does not match hue * sat * val";
    case DcpTablesStatus::InvalidToneCurve:
        return "DCP tone curve is malformed";
    default:
        return "unknown DCP tables status";
    }
}

bool rgbToHsvDcp(float r, float g, float b, float& h, float& s,
                 float& v) noexcept
{
    // color.h Color::rgb2hsvdcp, including ART's min/max call order. The
    // doc comment in the header lists the untouched-output failure behaviour.
    const float var_Min = artMin(artMin(r, g), b);
    if (var_Min < 0.0f) {
        return false;
    }
    const float var_Max = artMax(artMax(r, g), b);
    const float del_Max = var_Max - var_Min;
    v = var_Max / 65535.0f;

    if (std::fabs(del_Max) < 0.00001f) {
        h = 0.0f;
        s = 0.0f;
    } else {
        s = del_Max / var_Max;
        if (r == var_Max) {
            h = (g - b) / del_Max;
        } else if (g == var_Max) {
            h = 2.0f + (b - r) / del_Max;
        } else { /* if ( b == var_Max ) */
            h = 4.0f + (r - g) / del_Max;
        }
        if (h < 0.0f) {
            h += 6.0f;
        } else if (h > 6.0f) {
            h -= 6.0f;
        }
    }
    return true;
}

void hsvToRgbDcp(float h, float s, float v, float& r, float& g,
                 float& b) noexcept
{
    // color.h Color::hsv2rgbdcp. Guard the float -> int sector conversion that
    // ART performs on its trusted [0, 6] hue input.
    if (!std::isfinite(h)) {
        r = 0.0f;
        g = 0.0f;
        b = 0.0f;
        return;
    }
    float hh = h;
    if (!(hh > -2147483648.0f && hh < 2147483648.0f)) {
        hh = std::fmod(hh, 6.0f);
    }
    const int sector = static_cast<int>(hh); // sector 0 to 5 (truncation)
    const float f = hh - static_cast<float>(sector); // fractional hue

    const float value = v * 65535.0f;
    const float vs = value * s;
    const float p = value - vs;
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

float hueInterpolate(float weight0, float hue0, float weight1,
                     float hue1) noexcept
{
    // dcp.cc hue_interpolate (adapted from dcamprof, Copyright 2015 Anders
    // Torger). Literal float port; the d > 180 branch keeps ART's formula.
    float h1 = std::fmod(hue0, 360.0f);
    float h2 = std::fmod(hue1, 360.0f);
    float d = h2 - h1;
    float res = 0.0f;
    if (h1 > h2) {
        std::swap(h1, h2);
        std::swap(weight0, weight1);
        d = -d;
    }
    if (d > 180.0f) {
        h1 += 360.0f;
        res = std::fmod((weight0 * weight1) * h1 + weight1 * (h2 - h1),
                        360.0f);
    } else {
        res = weight0 * h1 + weight1 * h2;
    }
    return res;
}

DcpTablesStatus makeHueSatTableInfo(const DcpHueSatMap& map,
                                    DcpTableInfo& out) noexcept
{
    return buildTableInfo(map.dims.hue_divisions, map.dims.sat_divisions,
                          map.dims.val_divisions, map.srgb_gamma,
                          map.data1.size(), out);
}

DcpTablesStatus makeLookTableInfo(const DcpLookTable& table,
                                  DcpTableInfo& out) noexcept
{
    return buildTableInfo(table.dims.hue_divisions, table.dims.sat_divisions,
                          table.dims.val_divisions, table.srgb_gamma,
                          table.data.size(), out);
}

bool applyHsdTable(const DcpTableInfo& info,
                   const std::vector<HsbModify>& table, float& h, float& s,
                   float& v) noexcept
{
    if (!validInfo(info, table.size())) {
        return false;
    }
    if (!std::isfinite(h) || !std::isfinite(s) || !std::isfinite(v)) {
        return false;
    }

    // Apply the HueSatMap. Ported from Adobe's reference implementation via
    // ART's DCPProfile::hsdApply. As in ART, the raw table entries are used
    // directly: h += hue_shift, s *= sat_scale, v *= val_scale.
    float hue_shift;
    float sat_scale;
    float val_scale;
    float v_encoded = v;

    if (info.val_divisions < 2) {
        // Optimize most common case of "2.5D" table.
        const float h_scaled = h * info.pc.h_scale;
        const float s_scaled = s * info.pc.s_scale;

        int h_index0;
        if (!(h_scaled > 0.0f)) {
            h_index0 = 0;
        } else if (h_scaled >=
                   static_cast<float>(info.pc.max_hue_index0)) {
            h_index0 = info.pc.max_hue_index0;
        } else {
            h_index0 = static_cast<int>(h_scaled);
        }
        const int s_index0 = clampedIndex(s_scaled, info.pc.max_sat_index0);

        int h_index1 = h_index0 + 1;
        if (h_index0 >= info.pc.max_hue_index0) {
            h_index0 = info.pc.max_hue_index0;
            h_index1 = 0;
        }

        const float h_fract1 = h_scaled - static_cast<float>(h_index0);
        const float s_fract1 = s_scaled - static_cast<float>(s_index0);

        const float h_fract0 = 1.0f - h_fract1;
        const float s_fract0 = 1.0f - s_fract1;

        std::size_t e00_index =
            static_cast<std::size_t>(h_index0) *
                static_cast<std::size_t>(info.pc.hue_step) +
            static_cast<std::size_t>(s_index0);
        std::size_t e01_index =
            hueNeighbourIndex(e00_index, h_index0, h_index1, info.pc.hue_step);

        const float hue_shift0 =
            hueInterpolate(h_fract0, table[e00_index].hue_shift, h_fract1,
                           table[e01_index].hue_shift);
        const float sat_scale0 =
            h_fract0 * table[e00_index].sat_scale +
            h_fract1 * table[e01_index].sat_scale;
        const float val_scale0 =
            h_fract0 * table[e00_index].val_scale +
            h_fract1 * table[e01_index].val_scale;

        ++e00_index;
        ++e01_index;

        const float hueShift1 =
            hueInterpolate(h_fract0, table[e00_index].hue_shift, h_fract1,
                           table[e01_index].hue_shift);
        const float satScale1 =
            h_fract0 * table[e00_index].sat_scale +
            h_fract1 * table[e01_index].sat_scale;
        const float valScale1 =
            h_fract0 * table[e00_index].val_scale +
            h_fract1 * table[e01_index].val_scale;

        hue_shift = hueInterpolate(s_fract0, hue_shift0, s_fract1, hueShift1);
        sat_scale = s_fract0 * sat_scale0 + s_fract1 * satScale1;
        val_scale = s_fract0 * val_scale0 + s_fract1 * valScale1;
    } else {
        const float h_scaled = h * info.pc.h_scale;
        const float s_scaled = s * info.pc.s_scale;

        if (info.srgb_gamma) {
            // gammatab_srgb1[v * 65535.f] (not multiplied by 65535).
            v_encoded = srgbTableLookup(true, v * 65535.0f);
        }

        const float v_scaled = v_encoded * info.pc.v_scale;

        int h_index0;
        if (h_scaled >= static_cast<float>(info.pc.max_hue_index0)) {
            h_index0 = info.pc.max_hue_index0;
        } else if (!(h_scaled > 0.0f)) {
            // ART truncates (-1, 0) to 0; negative/NaN beyond that would index
            // out of bounds, so fold them to the first row as well.
            h_index0 = 0;
        } else {
            h_index0 = static_cast<int>(h_scaled);
        }
        const int s_index0 = clampedIndex(s_scaled, info.pc.max_sat_index0);
        const int v_index0 = clampedIndex(v_scaled, info.pc.max_val_index0);

        int h_index1 = h_index0 + 1;
        if (h_index0 >= info.pc.max_hue_index0) {
            h_index0 = info.pc.max_hue_index0;
            h_index1 = 0;
        }

        const float h_fract1 = h_scaled - static_cast<float>(h_index0);
        const float s_fract1 = s_scaled - static_cast<float>(s_index0);
        const float v_fract1 = v_scaled - static_cast<float>(v_index0);

        const float h_fract0 = 1.0f - h_fract1;
        const float s_fract0 = 1.0f - s_fract1;
        const float v_fract0 = 1.0f - v_fract1;

        const std::size_t val_step = static_cast<std::size_t>(info.pc.val_step);
        const std::size_t e00_index =
            static_cast<std::size_t>(v_index0) * val_step +
            static_cast<std::size_t>(h_index0) *
                static_cast<std::size_t>(info.pc.hue_step) +
            static_cast<std::size_t>(s_index0);
        const std::size_t e01_index =
            hueNeighbourIndex(e00_index, h_index0, h_index1, info.pc.hue_step);
        const std::size_t e10_index = e00_index + val_step;
        const std::size_t e11_index = e01_index + val_step;

        const float hueShift0 = hueInterpolate(
            v_fract0,
            hueInterpolate(h_fract0, table[e00_index].hue_shift, h_fract1,
                           table[e01_index].hue_shift),
            v_fract1,
            hueInterpolate(h_fract0, table[e10_index].hue_shift, h_fract1,
                           table[e11_index].hue_shift));
        const float satScale0 =
            v_fract0 * (h_fract0 * table[e00_index].sat_scale +
                        h_fract1 * table[e01_index].sat_scale) +
            v_fract1 * (h_fract0 * table[e10_index].sat_scale +
                        h_fract1 * table[e11_index].sat_scale);
        const float valScale0 =
            v_fract0 * (h_fract0 * table[e00_index].val_scale +
                        h_fract1 * table[e01_index].val_scale) +
            v_fract1 * (h_fract0 * table[e10_index].val_scale +
                        h_fract1 * table[e11_index].val_scale);

        std::size_t e00_sat1 = e00_index + 1u;
        std::size_t e01_sat1 = e01_index + 1u;
        std::size_t e10_sat1 = e10_index + 1u;
        std::size_t e11_sat1 = e11_index + 1u;

        const float hueShift1 = hueInterpolate(
            v_fract0,
            hueInterpolate(h_fract0, table[e00_sat1].hue_shift, h_fract1,
                           table[e01_sat1].hue_shift),
            v_fract1,
            hueInterpolate(h_fract0, table[e10_sat1].hue_shift, h_fract1,
                           table[e11_sat1].hue_shift));
        const float satScale1 =
            v_fract0 * (h_fract0 * table[e00_sat1].sat_scale +
                        h_fract1 * table[e01_sat1].sat_scale) +
            v_fract1 * (h_fract0 * table[e10_sat1].sat_scale +
                        h_fract1 * table[e11_sat1].sat_scale);
        const float valScale1 =
            v_fract0 * (h_fract0 * table[e00_sat1].val_scale +
                        h_fract1 * table[e01_sat1].val_scale) +
            v_fract1 * (h_fract0 * table[e10_sat1].val_scale +
                        h_fract1 * table[e11_sat1].val_scale);

        hue_shift = hueInterpolate(s_fract0, hueShift0, s_fract1, hueShift1);
        sat_scale = s_fract0 * satScale0 + s_fract1 * satScale1;
        val_scale = s_fract0 * valScale0 + s_fract1 * valScale1;
    }

    hue_shift *= 6.0f / 360.0f; // Convert to internal hue range.

    h += hue_shift;
    s *= sat_scale; // No clipping here, we are RT float :-)

    if (info.srgb_gamma) {
        // igammatab_srgb1[v_encoded * val_scale * 65535.f]
        v = srgbTableLookup(false, v_encoded * val_scale * 65535.0f);
    } else {
        v *= val_scale;
    }
    return true;
}

std::vector<HsbModify> makeHueSatMap(const DcpMetadata& metadata,
                                     double white_balance_temperature,
                                     int preferred_illuminant)
{
    if (!metadata.hue_sat_map.has_value() ||
        metadata.hue_sat_map->data1.empty()) {
        return std::vector<HsbModify>();
    }
    const DcpHueSatMap& map = *metadata.hue_sat_map;
    const std::vector<HsbModify>& deltas_1 = map.data1;

    // ART fills deltas_2 only inside "if (light_source_2 != -1)", i.e. only
    // when CalibrationIlluminant2 is present and is not the signed-short
    // sentinel. ART reads the SHORT 0xFFFF into a signed short as -1, so raw
    // illuminant 0xFFFF is treated as "no second illuminant" here too. A data2
    // tag without an effective second illuminant (or with a different size,
    // which parsed metadata never has) is ignored.
    const bool second_illuminant_active =
        metadata.calibration_illuminant_2.has_value() &&
        *metadata.calibration_illuminant_2 != 0xFFFFu;
    const bool has_deltas_2 =
        map.data2.has_value() && !map.data2->empty() &&
        second_illuminant_active &&
        map.data2->size() == deltas_1.size();
    if (!has_deltas_2) {
        return deltas_1;
    }
    const std::vector<HsbModify>& deltas_2 = *map.data2;

    if (preferred_illuminant == 1) {
        return deltas_1;
    }
    if (preferred_illuminant == 2) {
        return deltas_2;
    }

    // Interpolate based on colour temperature.
    const double temperature_1 = metadata.temperature_1;
    const double temperature_2 = metadata.temperature_2;
    if (temperature_1 <= 0.0 || temperature_2 <= 0.0 ||
        temperature_1 == temperature_2) {
        return deltas_1;
    }
    if (!std::isfinite(white_balance_temperature)) {
        // Defensive fallback (ART has no check and would produce NaN entries
        // for NaN, or select an endpoint for infinities through its compares).
        return deltas_1;
    }

    const bool reverse = temperature_1 > temperature_2;
    const double t1 = reverse ? temperature_2 : temperature_1;
    const double t2 = reverse ? temperature_1 : temperature_2;

    double mix;
    if (white_balance_temperature <= t1) {
        mix = 1.0;
    } else if (white_balance_temperature >= t2) {
        mix = 0.0;
    } else {
        const double invT = 1.0 / white_balance_temperature;
        mix = (invT - (1.0 / t2)) / ((1.0 / t1) - (1.0 / t2));
    }
    if (reverse) {
        mix = 1.0 - mix;
    }
    if (mix >= 1.0) {
        return deltas_1;
    }
    if (mix <= 0.0) {
        return deltas_2;
    }

    // Interpolate between the tables (raw DCP entries, all in float).
    std::vector<HsbModify> res(deltas_1.size());
    const float w1 = static_cast<float>(mix);
    const float w2 = 1.0f - w1;
    for (std::size_t i = 0; i < deltas_1.size(); ++i) {
        res[i].hue_shift = hueInterpolate(w1, deltas_1[i].hue_shift, w2,
                                          deltas_2[i].hue_shift);
        res[i].sat_scale =
            w1 * deltas_1[i].sat_scale + w2 * deltas_2[i].sat_scale;
        res[i].val_scale =
            w1 * deltas_1[i].val_scale + w2 * deltas_2[i].val_scale;
    }
    return res;
}

// ===========================================================================
// AdobeToneCurve
// ===========================================================================

AdobeToneCurve::AdobeToneCurve() = default;
AdobeToneCurve::~AdobeToneCurve() = default;
AdobeToneCurve::AdobeToneCurve(const AdobeToneCurve&) = default;
AdobeToneCurve& AdobeToneCurve::operator=(const AdobeToneCurve&) = default;
AdobeToneCurve::AdobeToneCurve(AdobeToneCurve&&) noexcept = default;
AdobeToneCurve& AdobeToneCurve::operator=(AdobeToneCurve&&) noexcept =
    default;

DcpTablesStatus AdobeToneCurve::build(const DcpToneCurve& curve)
{
    lut_.clear();
    const std::vector<DcpCurvePoint>& pts = curve.points;

    // DCPProfile constructor: curve_is_linear stays true iff every x == y.
    // In that case has_tone_curve is false and ART never builds a LUT.
    bool all_equal = true;
    for (const DcpCurvePoint& p : pts) {
        if (!(p.x == p.y)) {
            all_equal = false;
            break;
        }
    }
    if (all_equal) {
        return DcpTablesStatus::Ok;
    }

    const std::size_t n = pts.size();
    if (n < 2u) {
        return DcpTablesStatus::InvalidToneCurve;
    }
    std::vector<double> xs(n);
    std::vector<double> ys(n);
    for (std::size_t i = 0; i < n; ++i) {
        const double x = pts[i].x;
        const double y = pts[i].y;
        if (!std::isfinite(x) || !std::isfinite(y)) {
            return DcpTablesStatus::InvalidToneCurve;
        }
        if (x < 0.0 || x > 1.0 || y < 0.0 || y > 1.0) {
            return DcpTablesStatus::InvalidToneCurve;
        }
        if (i > 0u && !(x > xs[i - 1u])) {
            return DcpTablesStatus::InvalidToneCurve;
        }
        xs[i] = x;
        ys[i] = y;
    }

    // DiagonalCurve identity check (all |x - y| < 0.000009 and endpoints
    // (0,0)/(1,1)); then Spline for N > 2, otherwise Linear.
    bool diagonal_identity = xs[0] == 0.0 && xs[n - 1u] == 1.0;
    if (diagonal_identity) {
        for (std::size_t i = 0; i < n; ++i) {
            if (std::fabs(xs[i] - ys[i]) >= 0.000009) {
                diagonal_identity = false;
                break;
            }
        }
    }
    ToneKind kind;
    std::vector<double> ypp;
    if (diagonal_identity) {
        kind = ToneKind::Empty;
    } else if (n > 2u) {
        kind = ToneKind::Spline;
        computeNaturalSpline(xs, ys, ypp);
        // CaptRAW numerical guard (ART assumes well-conditioned parsed
        // points): extremely close x spacing or extreme gaps can overflow
        // the double spline coefficients to Inf/NaN. Reject them before any
        // LUT entry is sampled; lut_ was already cleared above.
        for (double coefficient : ypp) {
            if (!std::isfinite(coefficient)) {
                return DcpTablesStatus::InvalidToneCurve;
            }
        }
    } else {
        kind = ToneKind::Linear;
    }

    // ToneCurve::Set: 65536 entries, default clip flags, whitecoeff = 1.
    std::vector<float> lut(65536u);
    for (int i = 0; i < 65536; ++i) {
        const double t =
            static_cast<double>(static_cast<float>(i) / 65535.0f);
        const double v = toneGetVal(kind, xs, ys, ypp, t);
        // ART: lutToneCurve[i] = (float)pCurve.getVal(...) * 65535.f;
        const float value = static_cast<float>(v) * 65535.0f;
        // Even finite double coefficients can overflow to a non-finite value
        // when sampled/cast into the float LUT. Never retain NaN/Inf in the
        // table: reject the curve and leave lut_ empty (cleared at entry).
        if (!std::isfinite(value)) {
            return DcpTablesStatus::InvalidToneCurve;
        }
        lut[static_cast<std::size_t>(i)] = value;
    }
    lut_ = std::move(lut);
    return DcpTablesStatus::Ok;
}

void AdobeToneCurve::setLutValue(float& value) const noexcept
{
    // curves::setLutVal:
    //   if (val <= 65535.f || !curve) val = lut[std::max(val, 0.f)];
    //   else val = curve->getVal(val / 65535.f) * 65535.f;
    // Apply() clamps first, so values are always <= 65535.f and only the LUT
    // branch is reachable here. Reproduce LUTf::operator[](float) with both
    // clip flags set: integer index clamped, NaN/negative -> data[0],
    // index > 65534 -> data[65535], otherwise linear interpolation.
    const float index = artMax(value, 0.0f);
    float result;
    if (index < 0.0f || index != index) {
        result = lut_[0];
    } else if (index > 65534.0f) {
        result = lut_[65535];
    } else {
        const int idx = static_cast<int>(index);
        const float diff = index - static_cast<float>(idx);
        const float p1 = lut_[static_cast<std::size_t>(idx)];
        const float p2 = lut_[static_cast<std::size_t>(idx) + 1u] - p1;
        result = p1 + p2 * diff;
    }
    value = result;
}

void AdobeToneCurve::apply(float& ir, float& ig, float& ib) const noexcept
{
    if (lut_.size() != 65536u) {
        return;
    }

    // ART AdobeToneCurve::Apply, whitept = 65535 * whitecoeff = 65535.
    float r = artLim(ir, 0.0f, 65535.0f);
    float g = artLim(ig, 0.0f, 65535.0f);
    float b = artLim(ib, 0.0f, 65535.0f);

    // ART AdobeToneCurve::RGBTone.
    auto rgb_tone = [this](float& rr, float& gg, float& bb) noexcept {
        const float rold = rr;
        const float gold = gg;
        const float bold = bb;
        setLutValue(rr);
        setLutValue(bb);
        gg = bb + ((rr - bb) * (gold - bold) / (rold - bold));
    };

    if (r >= g) {
        if (g > b) {
            rgb_tone(r, g, b); // Case 1: r >= g >  b
        } else if (b > r) {
            rgb_tone(b, r, g); // Case 2: b >  r >= g
        } else if (b > g) {
            rgb_tone(r, b, g); // Case 3: r >= b >  g
        } else { // Case 4: r >= g == b
            setLutValue(r);
            setLutValue(g);
            b = g;
        }
    } else {
        if (r >= b) {
            rgb_tone(g, r, b); // Case 5: g >  r >= b
        } else if (b > g) {
            rgb_tone(b, g, r); // Case 6: b >  g >  r
        } else {
            rgb_tone(g, b, r); // Case 7: g >= b >  r
        }
    }

    ir = r;
    ig = g;
    ib = b;
}

// ===========================================================================
// Apply functions
// ===========================================================================

DcpTablesStatus applyHueSatMap(const DcpMetadata& metadata,
                              double white_balance_temperature,
                              int preferred_illuminant, float& r, float& g,
                              float& b)
{
    if (!metadata.hue_sat_map.has_value() ||
        metadata.hue_sat_map->data1.empty()) {
        return DcpTablesStatus::Ok;
    }
    DcpTableInfo info;
    const DcpTablesStatus status =
        makeHueSatTableInfo(*metadata.hue_sat_map, info);
    if (status != DcpTablesStatus::Ok) {
        return status;
    }
    const std::vector<HsbModify> delta_base = makeHueSatMap(
        metadata, white_balance_temperature, preferred_illuminant);
    if (delta_base.empty()) {
        return DcpTablesStatus::Ok;
    }
    if (delta_base.size() != static_cast<std::size_t>(info.array_count)) {
        return DcpTablesStatus::DataSizeMismatch;
    }

    float h;
    float s;
    float v;
    if (!rgbToHsvDcp(r, g, b, h, s, v)) {
        // ART checks the return of rgb2hsvdcp and leaves negative pixels to
        // the following matrix only (no LUT).
        return DcpTablesStatus::Ok;
    }
    if (!applyHsdTable(info, delta_base, h, s, v)) {
        // Non-finite RGB/HSV values: leave the pixel unchanged (ART would
        // perform undefined float-to-int conversions here).
        return DcpTablesStatus::Ok;
    }

    // RT range correction.
    if (h < 0.0f) {
        h += 6.0f;
    } else if (h >= 6.0f) {
        h -= 6.0f;
    }

    float newr;
    float newg;
    float newb;
    hsvToRgbDcp(h, s, v, newr, newg, newb);
    r = newr;
    g = newg;
    b = newb;
    return DcpTablesStatus::Ok;
}

DcpTablesStatus applyDcpTables(const DcpMetadata& metadata,
                              double white_balance_temperature,
                              int preferred_illuminant,
                              const DcpApplyOptions& options, float& r,
                              float& g, float& b)
{
    // -------- Validate and prepare every requested stage before touching RGB.
    bool hue_sat_active = false;
    DcpTableInfo hue_info;
    std::vector<HsbModify> computed_hue_base;
    const std::vector<HsbModify>* hue_base = nullptr;
    if (options.apply_hue_sat_map && metadata.hue_sat_map.has_value() &&
        !metadata.hue_sat_map->data1.empty()) {
        const DcpTablesStatus status =
            makeHueSatTableInfo(*metadata.hue_sat_map, hue_info);
        if (status != DcpTablesStatus::Ok) {
            return status;
        }
        if (options.hue_sat_base_table != nullptr) {
            hue_base = options.hue_sat_base_table;
            if (hue_base->size() !=
                static_cast<std::size_t>(hue_info.array_count)) {
                return DcpTablesStatus::DataSizeMismatch;
            }
        } else {
            computed_hue_base = makeHueSatMap(
                metadata, white_balance_temperature, preferred_illuminant);
            if (!computed_hue_base.empty()) {
                if (computed_hue_base.size() !=
                    static_cast<std::size_t>(hue_info.array_count)) {
                    return DcpTablesStatus::DataSizeMismatch;
                }
                hue_base = &computed_hue_base;
            }
        }
        hue_sat_active = hue_base != nullptr && !hue_base->empty();
    }

    bool look_active = false;
    DcpTableInfo look_info;
    if (options.apply_look_table && metadata.look_table.has_value() &&
        !metadata.look_table->data.empty()) {
        const DcpTablesStatus status =
            makeLookTableInfo(*metadata.look_table, look_info);
        if (status != DcpTablesStatus::Ok) {
            return status;
        }
        look_active = true;
    }

    bool tone_active = false;
    AdobeToneCurve tone_curve;
    if (options.apply_tone_curve && metadata.tone_curve.has_value()) {
        const std::vector<DcpCurvePoint>& pts =
            metadata.tone_curve->points;
        bool any_difference = false;
        for (const DcpCurvePoint& p : pts) {
            if (!(p.x == p.y)) {
                any_difference = true;
                break;
            }
        }
        if (any_difference) {
            const DcpTablesStatus status =
                tone_curve.build(*metadata.tone_curve);
            if (status != DcpTablesStatus::Ok) {
                return status;
            }
            tone_active = tone_curve.ready();
        }
    }

    // -------- Stage 1: HueSatMap (ART DCPProfile::apply, without matrices).
    float pr = r;
    float pg = g;
    float pb = b;
    if (hue_sat_active) {
        float h;
        float s;
        float v;
        if (rgbToHsvDcp(pr, pg, pb, h, s, v)) {
            if (applyHsdTable(hue_info, *hue_base, h, s, v)) {
                if (h < 0.0f) {
                    h += 6.0f;
                } else if (h >= 6.0f) {
                    h -= 6.0f;
                }
                float newr;
                float newg;
                float newb;
                hsvToRgbDcp(h, s, v, newr, newg, newb);
                pr = newr;
                pg = newg;
                pb = newb;
            }
        }
    }

    // -------- Stage 2: baseline exposure (ART setStep2ApplyState).
    float exp_scale = 1.0f;
    if (options.apply_baseline_exposure &&
        metadata.baseline_exposure_offset.has_value()) {
        // ART: as_out.data->bl_scale = powf(2, baseline_exposure_offset);
        exp_scale = std::pow(2.0f,
                             static_cast<float>(
                                 *metadata.baseline_exposure_offset));
    }

    // -------- Stage 3: fast path when neither LookTable nor tone curve is on.
    if (!look_active && !tone_active) {
        if (exp_scale != 1.0f) {
            pr *= exp_scale;
            pg *= exp_scale;
            pb *= exp_scale;
        }
        r = pr;
        g = pg;
        b = pb;
        return DcpTablesStatus::Ok;
    }

    // -------- Stage 4: ART step2ApplyTile with already_pro_photo = true.
    float newr = pr * exp_scale;
    float newg = pg * exp_scale;
    float newb = pb * exp_scale;

    // "with looktable and tonecurve we need to clip" -> max(newr, 0.f).
    if (look_active || tone_active) {
        newr = artMax(newr, 0.0f);
        newg = artMax(newg, 0.0f);
        newb = artMax(newb, 0.0f);
    }

    if (look_active) {
        float cnewr = fclip(newr);
        float cnewg = fclip(newg);
        float cnewb = fclip(newb);

        float h;
        float s;
        float v;
        rgbToHsvDcp(cnewr, cnewg, cnewb, h, s, v);

        if (applyHsdTable(look_info, metadata.look_table->data, h, s, v)) {
            s = clip01(s);
            v = clip01(v);

            // RT range correction.
            if (h < 0.0f) {
                h += 6.0f;
            } else if (h >= 6.0f) {
                h -= 6.0f;
            }

            hsvToRgbDcp(h, s, v, cnewr, cnewg, cnewb);
        }
        // On false (only possible for non-finite HSV, which FCLIP precludes
        // for finite RGB) the pre-table clipped values are kept.
        newr = cnewr;
        newg = cnewg;
        newb = cnewb;
    }

    if (tone_active) {
        tone_curve.apply(newr, newg, newb);
    }

    r = newr;
    g = newg;
    b = newb;
    return DcpTablesStatus::Ok;
}

} // namespace dcp
} // namespace captraw
