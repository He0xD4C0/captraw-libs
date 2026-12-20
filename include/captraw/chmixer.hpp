// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2019 Alberto Griggio <alberto.griggio@gmail.com>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) at commit
// 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b:
//   src/engine/ipchmixer.cc  (get_mixer_matrix, ImProcFunctions::channelMixer)
//   src/engine/coord.h       (CoordD, PolarCoord)
//   src/engine/coord.cc      (polar/Cartesian conversions and addition)
//   src/engine/linalgebra.h  (Mat33, Vec3f, inverse, dot_product)
//   src/engine/rt_math.h     (RT_PI)
//
// This is CaptRAW's standalone C++17 rewrite of ART's channel mixer:
//   * the working RGB-to-XYZ matrix (TMatrix) is an explicit float[3][3]
//     parameter rather than an ICCStore lookup;
//   * procparams ChannelMixerParams becomes the plain ChannelMixerParams POD;
//   * the two modes (RGB_MATRIX and PRIMARIES_CHROMA) keep ART's formulas,
//     float/double arithmetic order, inversion threshold, identity fallback
//     and per-channel zero clamp, without ICCStore, GUI, settings, OpenMP or
//     Imagefloat;
//   * parameter bounds from ART's GUI/params (channel coefficients
//     [-5000,5000] representing -5.0..5.0 after /1000, hue/sat tweaks
//     [-100,100]) are validated explicitly and reported through a status.
//
// The original RawTherapee/ART notices follow.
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

#ifndef CAPTRAW_CHMIXER_HPP
#define CAPTRAW_CHMIXER_HPP

#include <cstdint>

namespace captraw {
namespace chmixer {

// Row-major 3x3 matrix, matching ART's Mat33<float> member order. In
// PrimariesChroma mode rgbToXyz maps working RGB to XYZ (columns are the RGB
// primaries in XYZ); the resulting channel-mixer matrix maps input RGB rows
// to output RGB rows.
struct Matrix3f {
    float m[3][3] = {};
};

enum class ChannelMixerMode : std::uint8_t {
    RgbMatrix = 0,       // ART RGB_MATRIX: direct coefficient matrix
    PrimariesChroma = 1  // ART PRIMARIES_CHROMA: primaries derived matrix
};

// Defaults reproduce ART's ChannelMixerParams (identity RGB matrix, no tweaks).
struct ChannelMixerParams {
    ChannelMixerMode mode = ChannelMixerMode::RgbMatrix;
    int red[3] = {1000, 0, 0};
    int green[3] = {0, 1000, 0};
    int blue[3] = {0, 0, 1000};
    int hueTweak[3] = {0, 0, 0};
    int satTweak[3] = {0, 0, 0};
};

enum class ChannelMixerStatus : std::uint8_t {
    Ok = 0,
    InvalidArgument = 1
};

// Returns a static human-readable description for every status.
const char* channelMixerStatusMessage(ChannelMixerStatus status) noexcept;

// Checks mode, all nine coefficients in [-5000,5000] and all hue/sat tweaks
// in [-100,100]. All fields are checked even when unused by RgbMatrix mode.
bool isValidChannelMixerParams(const ChannelMixerParams& params) noexcept;

// Builds the channel-mixer matrix in the given mode.
//   RgbMatrix: row 0 = red/1000, row 1 = green/1000, row 2 = blue/1000;
//              rgbToXyz is ignored (may contain any bytes).
//   PrimariesChroma: rgbToXyz must be finite (9 values). ART's polar tweaks
//              rotate/scale each RGB primary around D65 xy (0.3127, 0.3290)
//              with hue limits 0.075/0.1/0.075 turns and saturation scales
//              0.3/0.5/0.5, derive normalized matrices to D65 white, and
//              return N * inverse(M). Singular inverse (|det| < 1e-10) yields
//              ART's zero matrix; if inverse(M) entry [1][1] is zero the
//              result is the identity matrix.
// On InvalidArgument, out is not modified. All outputs for accepted inputs
// are finite (singular/non-finite intermediate fallbacks follow ART).
ChannelMixerStatus buildChannelMixerMatrix(
    const Matrix3f& rgbToXyz,
    const ChannelMixerParams& params,
    Matrix3f& out) noexcept;

// Applies ART's per-pixel mix in place:
//   r' = max(r*m[0][0] + g*m[0][1] + b*m[0][2], 0)
//   g' = max(r*m[1][0] + g*m[1][1] + b*m[1][2], 0)
//   b' = max(r*m[2][0] + g*m[2][1] + b*m[2][2], 0)
// Inputs are read before any output is written. NaN input/coefficients
// propagate through max exactly as in ART's rt_math max(a,b).
void applyChannelMixerRgb(const Matrix3f& matrix,
                          float& r, float& g, float& b) noexcept;

}  // namespace chmixer
}  // namespace captraw

#endif  // CAPTRAW_CHMIXER_HPP
