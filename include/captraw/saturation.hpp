// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2019 Alberto Griggio <alberto.griggio@gmail.com>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) src/engine/ipsaturation.cc and
// src/engine/color.h at commit 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b.
// CaptRAW standalone rewrite: no ICCStore, Imagefloat, OpenMP or ART params;
// caller supplies the working-space luminance row explicitly. std::pow
// replaces ART pow_F, so results are not a bit-exact ART pixel oracle.
//
// The original ART notice follows.
/*
 *  This file is part of ART.
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with ART.  If not, see <http://www.gnu.org/licenses/>.
 */
#pragma once

#include <array>

namespace captraw::sat {

enum class Status {
    Ok = 0,
    InvalidArgument = 1,
};

const char* statusMessage(Status status) noexcept;

struct Settings {
    float saturation = 0.0f; // ART percent: factor = 1 + saturation / 100
    float vibrance = 0.0f;   // ART percent: factor = 1 - vibrance / 1000
};

// Working-space row 1 used by ART Color::rgbLuminance(r,g,b,ws).
inline constexpr std::array<float, 3> kSrgbDefaultLuminance{
    0.2126729f, 0.7151521f, 0.0721750f};

// Single-pixel float RGB in ART's 0..65535 working scale (HDR/negative
// inputs allowed) in upstream operation order:
//   l = r*row[0] + g*row[1] + b*row[2]
//   d = channel - l
//   if vibrance != 0: d = sign(origD)*pow(abs(origD/65535),1-vibrance/1000)
//                          *65535 when abs(origD/65535) > 2^-16, else origD
//   channel = max(l + (1+saturation/100)*d, 2^-16)
// All RGB, the three luminance coefficients and both settings must be finite;
// otherwise InvalidArgument is returned and r/g/b are unchanged. When both
// settings are zero the inputs are returned unchanged (upstream enabled-check
// bypass; the noise floor is not applied). Nonzero settings floor all output
// channels at the noise value, including negative input channels.
[[nodiscard]] Status apply(float& r, float& g, float& b,
                           const std::array<float, 3>& luminanceRow,
                           const Settings& settings) noexcept;

}  // namespace captraw::sat
