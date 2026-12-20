// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2018 Alberto Griggio <alberto.griggio@gmail.com>
// Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) at commit
// 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b:
//   - src/engine/ipsoftlight.cc: Pegtop soft-light blend, 65536-entry LUT
//     built from the ART gamma tables, and per-channel application.
//   - src/engine/color.h and src/engine/color.cc: gamma2/igamma2 double
//     formulas and the 65536-entry gammatab_srgb/igammatab_srgb tables
//     (scaled by 65535.f).
//   - src/engine/LUT.h: float-index lookup behavior for no-clip internal
//     tables and clip-both output curve.
//   - src/engine/rt_math.h: intp(a,b,c) = a*b + (1-a)*c and MAXVALF.
//
// This is a standalone single-threaded CPU slice: ART's ImProcFunctions,
// Imagefloat, processing parameters, OpenMP, logging, global Color tables and
// GUI state are removed. The caller supplies a tightly packed RGB float
// buffer in ART's 0..65535 domain and a strength in [0, 100]. No global or
// mutable static state is kept; tables are built per call and allocation
// failure returns explicitly without modifying the input buffer.
//
// The original RawTherapee/ART copyright notice and GPL text follow.
/*
 *  This file is part of RawTherapee/ART.
 *
 *  RawTherapee/ART is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  RawTherapee/ART is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with RawTherapee/ART.  If not, see <http://www.gnu.org/licenses/>.
 */
#ifndef CAPTRAW_SOFTLIGHT_HPP
#define CAPTRAW_SOFTLIGHT_HPP

#include <cstddef>
#include <cstdint>
#include <vector>

namespace captraw {
namespace softlight {

inline constexpr float kArtMaxValue = 65535.0f;

enum class SoftLightStatus : std::uint8_t {
    Ok = 0,
    InvalidArgument = 1, // null buffer with non-zero pixels, size overflow or strength outside [0,100]/non-finite
    AllocationFailed = 2 // one of the 65536-entry tables could not be allocated; input untouched
};

// Prepared per-call ART soft-light curve. The constructor validates strength
// (finite, [0,100]) and throws std::invalid_argument on violation or
// std::bad_alloc if the 65536-entry output LUT cannot be allocated. Strength 0
// stores no table and apply() is a bit-exact identity. A prepared curve keeps
// immutable tables only; apply() performs no allocation and is safe to call
// repeatedly for individual pixels or tightly packed RGB buffers.
class SoftLightCurve {
public:
    explicit SoftLightCurve(float strength);
    [[nodiscard]] SoftLightStatus apply(float* interleaved_rgb,
                                        std::size_t pixel_count) const noexcept;
    [[nodiscard]] bool identity() const noexcept { return curve_.empty(); }
    [[nodiscard]] float strength() const noexcept { return strength_; }

private:
    float strength_;
    std::vector<float> curve_;
};

// Applies ART's soft-light operator in place to tightly packed RGB float pixels
// (R,G,B order; 3 floats per pixel). pixel_count is the number of pixels.
//
// Contract:
//  - strength must be finite and in [0, 100]; 0 is the identity and leaves all
//    values bit-identical. Operation is per channel, independent of neighbours.
//  - Tables match ART's gammatab_srgb/igammatab_srgb scaled by 65535.f and the
//    per-call 65536-entry LUT curve; lookups reproduce ART's float rounding.
//  - For x <= 65535 (including finite negatives), the output curve LUT applies
//    with clip-below/clip-above; negative and -Infinity inputs map to 0.
//    Values > 65535 (HDR) are returned bit-identically. NaN is left unchanged
//    (ART's `x <= 65535.f` condition is false for NaN). +Infinity is unchanged.
//  - Invalid arguments return InvalidArgument without touching the buffer;
//    table allocation failure returns AllocationFailed before any pixel write.
[[nodiscard]] SoftLightStatus applyRgb(float* interleaved_rgb,
                                       std::size_t pixel_count,
                                       float strength) noexcept;

} // namespace softlight
} // namespace captraw

#endif // CAPTRAW_SOFTLIGHT_HPP
