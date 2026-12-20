// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2019 Alberto Griggio <alberto.griggio@gmail.com>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) src/engine/ipbw.cc at commit
// 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b:
//   computeBWMixerConstants and the non-gamma, non-colorCast RGB mix loop.
//
// This is CaptRAW's standalone C++17 rewrite of the self-contained B&W mixer:
//   * Glib::ustring / std::unordered_map lookups become string_view and fixed
//     tables; the preset/filter values and float operation order are kept;
//   * Imagefloat / OpenMP / SIMD branches become a single-pixel API;
//   * the gamma LUT and colorCast branches need ART pow_F, DiagonalCurve,
//     FlatCurve, hsl2yuv and filmcurve tables and are intentionally not part
//     of this slice; callers must use zero gamma and non-positive color-cast
//     amount through the separate apply entry point below;
//   * finite/range checks are explicit and reported through Status; rejected
//     calls leave outputs unchanged.
//
// The original ART notice follows.
/*
 *  This file is part of ART.
 *
 *  Copyright 2019 Alberto Griggio <alberto.griggio@gmail.com>
 *
 *  ART is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  ART is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 */

#pragma once

#include <string_view>

namespace captraw::bw {

enum class Status {
    Ok = 0,
    InvalidArgument = 1,  // non-finite or out-of-range mixer/constants
};

const char* statusMessage(Status status) noexcept;

// Outputs of ART computeBWMixerConstants for one setting/filter pair.
//   red/green/blue: normalized mixer weights * filter multipliers, divided by
//                   their (clamped) sum (exact ART float arithmetic);
//   filterCorrection: ART filcor (1 for unknown/None filters);
//   kcorec: ART absolute-mode correction, already multiplied by filter sum for
//           RGB-Abs as upstream;
//   rawRed/rawGreen/rawBlue: rrm/ggm/bbm captured after preset override and
//                            before normalization (double, as upstream).
struct MixerConstants {
    float red = 1.0f;
    float green = 1.0f;
    float blue = 1.0f;
    float filterCorrection = 1.0f;
    float kcorec = 1.0f;
    double rawRed = 1.0;
    double rawGreen = 1.0;
    double rawBlue = 1.0;
};

// Implements ART computeBWMixerConstants(setting, filter, ..., mixerRed,
// mixerGreen, mixerBlue, ...). Setting and filter are byte strings; known
// presets/filters replace the corresponding input values/weights, unknown
// values behave as upstream (no preset / identity filter). mixerR/G/B must be
// finite and in ART's GUI range [-100, 200]. Output is assigned only on Ok.
[[nodiscard]] Status computeMixerConstants(std::string_view setting,
                                           std::string_view filter,
                                           float mixerRed,
                                           float mixerGreen,
                                           float mixerBlue,
                                           MixerConstants& out) noexcept;

// Applies the non-gamma, non-colorCast path of ART blackAndWhite:
//   value = (red * r + green * g + blue * b) * kcorec
//   r = g = b = value
// in float arithmetic in upstream order. Inputs may contain negative/HDR or
// non-finite values; IEEE float propagation is preserved. All constants must
// be finite, otherwise InvalidArgument is returned and r/g/b are unchanged.
[[nodiscard]] Status applyMixer(const MixerConstants& constants, float& r,
                                float& g, float& b) noexcept;

}  // namespace captraw::bw
