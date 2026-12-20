// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) src/engine/colortemp.h and
// src/engine/colortemp.cc (plus the sRGBd65_xyz matrix from
// src/engine/iccmatrices.h) at commit 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b.
//
// Summary: reworked ART's ColorTemp white-balance temperature/green/equal
// model into a self-contained C++17 class in namespace captraw::color. The
// spectral tables (CIE 1931 2-degree observer, D daylight s0/s1/s2) and the
// temperature -> xy -> XYZ -> RGB multiplier math, including the reverse
// mul2temp bisection, are kept from upstream. Glib/rtengine/sleef includes,
// xexp, asserts and the unused model string logic were removed or replaced
// with std math. Non-finite inputs and non-positive multipliers are rejected
// with std::invalid_argument; finite out-of-range temperature/green/equal are
// clamped to the upstream ranges and reported by clipped().

/*
 *  This file is part of RawTherapee.
 *
 *  Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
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

#ifndef CAPTRAW_COLORTEMP_HPP
#define CAPTRAW_COLORTEMP_HPP

#include <array>
#include <string_view>

namespace captraw {
namespace color {

// Upstream limits and branch thresholds (ART src/engine/colortemp.h/.cc).
// Temperatures are in Kelvin, green is a relative green multiplier and equal
// is the "equalizer" / magenta-green slider factor.
constexpr double MINTEMP = 1500.0;
constexpr double MAXTEMP = 60000.0;
constexpr double MINGREEN = 0.02;
constexpr double MAXGREEN = 10.0;
constexpr double MINEQUAL = 0.8;
constexpr double MAXEQUAL = 1.5;
// temp2mulxyz() uses the Planck blackbody spectrum for temp <= 4000 K and the
// CIE D daylight reconstruction above 4000 K (ART "initial blackbody").
constexpr double INITIALBLACKBODY = 4000.0;
// Defined in ART colortemp.h for camera white-balance callers (rawimagesource /
// stdimagesource clamp their multipliers to this limit). ColorTemp's own math
// does not use it; kept here so those callers can port the constant with it.
constexpr double MAX_WB_MUL = 20.0;

// White-balance model: temperature (K), green (relative G gain) and equal
// (magenta/green equalizer). The object is either in temperature mode
// (getMultipliers() evaluates the colour-science model) or in raw-multiplier
// mode (getMultipliers() returns the stored triple unchanged, as upstream).
//
// Input contract (CaptRAW):
//  - Every double parameter must be finite, otherwise std::invalid_argument is
//    thrown and, for update(), the object is left unchanged. mul2temp() also
//    requires rmul, gmul and bmul to be strictly positive (a zero/negative
//    reference multiplier has no upstream-defined meaning and would divide by
//    zero or produce NaN) and leaves its outputs untouched when it throws.
//  - Finite out-of-range temperature/green/equal values are clamped to the same
//    ranges as upstream (LIM: max(low, min(value, high))) and set clipped().
//    Clipping is evaluated from the caller's value, not from the already-clamped
//    member.
//  - Negative zero and huge finite values (e.g. +/-1e308) are accepted and
//    clamped like any other finite value; subnormals are accepted as well.
//
// State and outputs:
//  - Default construction gives raw-multiplier mode with multipliers (1,1,1),
//    getTemp()==getGreen()==-1, getEqual()==1 and clipped()==false.
//  - Temperature mode always stores temp in [MINTEMP, MAXTEMP], green in
//    [MINGREEN, MAXGREEN] and equal in [MINEQUAL, MAXEQUAL]. getMultipliers()
//    therefore returns finite, strictly positive values with gmul == 1 and
//    max(rmul, gmul, bmul) >= 1 (one channel reaches maxRGB / gmul before the
//    final division by gmul), for every finite input accepted by this API.
//    Raw-multiplier mode returns the stored triple
//    verbatim (finite and positive because the constructors validate it; it is
//    normalized only by the temperature-mode model, matching upstream).
//  - getMultipliers() may still evaluate the clipping of a placeholder created
//    by ColorTemp(equal) (temp/green are -1 until then) and set clipped(), as
//    upstream's mutable clip() does through temp2mul().
//
// Equality (upstream semantics): objects compare equal only in the same mode.
// Temperature mode compares |temp-other.temp| < 1e-10 and
// |green-other.green| < 1e-10 and ignores equal, clipped and the raw
// multiplier storage. Raw-multiplier mode compares the three stored multipliers
// exactly.
//
// Model string: upstream's ColorTemp(t, g, e, const std::string &m) never reads
// m; "Custom" and "" are the only strings its callers pass, while camera/auto
// white-balance selection happens outside ColorTemp. The overload below keeps
// those two spellings and rejects anything else (e.g. "Camera", "Auto",
// "Daylight") with std::invalid_argument instead of pretending to implement a
// model. As in upstream, the three-double constructor takes raw multipliers;
// temperature mode is always selected through this four-argument overload.
//
// Differences from ART are deliberate and limited to input safety: std::exp
// replaces sleef's xexp (same planck formula, up to floating-point rounding),
// non-finite inputs and non-positive multipliers throw, and equal is clamped
// eagerly in every entry point that accepts it (upstream left equal raw in
// ColorTemp(equal), update(), useDefaults() and the multiplier constructors,
// clamping only the local copy used by temp2mul()). All colour-science
// constants, equations, operation order, clamp ranges and the mul2temp search
// are otherwise preserved from the fixed ART commit.
class ColorTemp {
public:
    // Raw-multiplier mode: temp=-1, green=-1, equal=1, multipliers (1,1,1).
    ColorTemp() noexcept;

    // Upstream placeholder used when auto-WB has too few samples: temperature
    // mode with temp=-1, green=-1 and the given (clamped) equal. Calling
    // getMultipliers() on it evaluates the model at the clamp boundaries
    // (1500 K, green 0.02) and sets clipped().
    explicit ColorTemp(double equal);

    // Temperature mode. Clamps temperature, green and equal to the upstream
    // ranges and sets clipped() when any of them was out of range. Throws
    // std::invalid_argument if any argument is not finite. Only the upstream
    // model spellings "" and "Custom" are accepted (upstream ignores the
    // string entirely); any other model string is rejected with
    // std::invalid_argument. Note that the three-double constructor below is
    // the upstream raw-multiplier constructor, not temperature mode.
    ColorTemp(double temperature, double green, double equal,
              std::string_view model);

    // Temperature mode from reference multipliers and equal. rmul, gmul and
    // bmul must be finite and > 0; equal is clamped and flagged. temp and green
    // are recovered with the mul2temp() bisection, so this is lossy to the 1 K
    // bisection resolution and to the [MINGREEN, MAXGREEN] clamp.
    ColorTemp(double mulr, double mulg, double mulb, double equal);

    // Raw-multiplier mode: stores the triple verbatim (not normalized, as
    // upstream) and also estimates temp/green via mul2temp() with equal=1.
    // rmul, gmul and bmul must be finite and > 0.
    ColorTemp(double mulr, double mulg, double mulb);

    // Assign the reference multipliers and equal: switches to temperature mode
    // and recovers temp/green with mul2temp(). Strong guarantee: validates all
    // arguments before modifying the object.
    void update(double rmul, double gmul, double bmul, double equal);

    // Switch to temperature mode with ART's defaults: temp=6504 K, green=1,
    // equal as given (clamped and flagged). clipped() is cleared first.
    void useDefaults(double equal);

    bool clipped() const noexcept { return clipped_; }

    double getTemp() const noexcept { return temp_; }
    double getGreen() const noexcept { return green_; }
    double getEqual() const noexcept { return equal_; }

    // Writes the effective RGB multipliers. In temperature mode the RGB ratios
    // are normalized by the largest channel and then divided by the green
    // channel, so gmul == 1 and max(rmul, gmul, bmul) >= 1 (the maximum is not
    // rescaled back to exactly 1 when green was not the largest pre-division
    // channel). In raw-multiplier mode the stored triple is returned unchanged.
    void getMultipliers(double& mulr, double& mulg, double& mulb) const;

    // Reverse mapping: bisection on temperature over [MINTEMP, MAXTEMP] using
    // bmul/rmul = tmpb/tmpr (as upstream), then green from gmul/rmul at the
    // resulting temperature; both outputs are clamped. Stops when the bracket
    // is at most 1 K wide, so inside a monotonic branch reconstructed
    // temperatures are accurate to at most 0.5 K (measured worst case on the
    // smoke grid: 0.45 K) and green to about 2e-3 relative.
    // The upstream model switches from Planck blackbody to daylight at 4000 K
    // with a small jump in the b/r ratio (about 0.3774 at 4000 K versus 0.3544
    // just above it). The inverse is therefore not unique for ratios in that
    // gap: mul2temp() may return a temperature on the other branch (up to
    // roughly 100 K away, e.g. 3950 K maps to about 4045 K) with a compensating
    // green. getMultipliers() still reproduces the normalized multipliers from
    // that pair (the residual error is dominated by the bisection resolution:
    // measured worst case on the smoke grid is about 0.5 % relative, at 2000 K
    // where the blue multiplier changes quickly with temperature; away from
    // that region it is typically a few 1e-4), but getTemp()/getGreen() must
    // not be expected to round-trip within a few Kelvin near 4000 K.
    // Temperatures whose inverse green would fall outside [MINGREEN, MAXGREEN]
    // are clamped and flagged by clipped().
    // Throws std::invalid_argument for non-finite equal, non-finite or
    // non-positive multipliers, and does not write temp/green in that case.
    // Like upstream, this const method may still set clipped() on *this when
    // the computed green or equal is out of range and gets clamped.
    void mul2temp(double rmul, double gmul, double bmul, double equal,
                  double& temp, double& green) const;

    bool operator==(const ColorTemp& other) const noexcept;
    bool operator!=(const ColorTemp& other) const noexcept
    {
        return !(*this == other);
    }

private:
    enum class Mode { TempTint, Multipliers };

    void clip(double& temp, double& green) const;
    double clipEqual(double equal) const;
    void temp2mul(double temp, double green, double equal, double& rmul,
                  double& gmul, double& bmul) const;

    Mode mode_;
    double temp_;
    double green_;
    double equal_;
    std::array<double, 3> mult_;
    mutable bool clipped_;
};

} // namespace color
} // namespace captraw

#endif // CAPTRAW_COLORTEMP_HPP
