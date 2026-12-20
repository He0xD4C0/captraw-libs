// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
// Copyright (c) 2012 Oliver Duis <www.oliverduis.de>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) at commit
// 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b:
//   - src/engine/dcp.cc: invert3x3, multiply3x3, multiply3x3_v3, mix3x3,
//     mapWhiteMatrix (itself "adapted from dng_color_spec::MapWhiteMatrix"),
//     xyzToXy, xyToXyz, xyCoordToTemperature,
//     DCPProfile::findXyztoCamera, DCPProfile::neutralToXy and
//     DCPProfile::makeXyzCam (including its white-balance/pre_mul neutral
//     computation, "adapted from dng_color_spec::FindXYZtoCamera").
//   - src/engine/dcp.h: DCPProfile::Triple/Matrix type aliases and the private
//     declarations of the functions above.
//   - src/engine/iccmatrices.h: xyz_sRGB, prophoto_xyz and xyz_prophoto
//     (float literals kept exactly as in ART so double arithmetic promotes the
//     same values as ART does).
//   - src/engine/rawimagesource.cc: the RawImageSource::inverse33 arithmetic
//     used by makeXyzCam for the final rgb_cam inversion.
//
// Summary of the rewrite: this is a pure C++17 camera-colour-matrix slice of
// ART's DCPProfile over CaptRAW's DcpMetadata. ART's DCPProfile object,
// ColorTemp, ICCStore, Imagefloat, ART settings/logging, DCPStore and OpenMP
// are removed. White balance is passed explicitly as a minimal
// DcpWhiteBalance value (Kelvin temperature + sRGB-space RGB multipliers,
// the same values ART reads through ColorTemp::getTemp()/getMultipliers());
// there is no dependency on any ColorTemp header. Invalid/singular inputs
// return explicit DcpColorStatus values instead of ART's verbose-only
// singular-matrix fallback, division by zero or propagation of NaN.
// Non-finite intermediate or final values (including overflow from
// finite-but-huge operands) are reported as InvalidInput. No pixel data is
// touched and no ICC/working-space handling is performed.
//
// The original RawTherapee/ART copyright notice and GPL text follow.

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

#ifndef CAPTRAW_DCP_COLOR_HPP
#define CAPTRAW_DCP_COLOR_HPP

#include "captraw/dcp_metadata.hpp"

#include <array>
#include <cstddef>

namespace captraw {
namespace dcp {

// ---------------------------------------------------------------------------
// Types and units
// ---------------------------------------------------------------------------
// Matrix/vector convention follows ART's DCPProfile::Matrix/Triple:
//   ColorMatrix3 m;  m[row][col], applied as out[row] = sum_col m[row][col] * v[col].
// All public functions work on double values. Colour matrices coming from
// DcpMetadata are the DCP values "as-is" (DNG ColorMatrix1/2 map XYZ D50 to
// camera RGB; ForwardMatrix1/2 map white-balanced camera RGB to XYZ D50).
// Nothing here performs pixel processing or depends on ICC profiles.

using ColorTriple = std::array<double, 3>;
using ColorMatrix3 = std::array<ColorTriple, 3>;

// Matrices copied verbatim (same float literals and float precision) from ART
// src/engine/iccmatrices.h. xyz_sRGB is the D50-adapted XYZ -> linear sRGB
// matrix (ART's "adapted to D50 using Bradford transform" variant, NOT the
// D65 xyz_sRGBd65 table); prophoto_xyz maps XYZ D50 -> linear ProPhoto and
// xyz_prophoto maps linear ProPhoto -> XYZ D50. They are exposed for the
// later working-space/table assembly step (ART's DCPProfile::apply uses
// prophoto_xyz * xyz_cam for the table path and xyz_prophoto for the
// ProPhoto -> working-space matrix); this slice itself only uses xyz_sRGB.
inline constexpr float xyz_sRGB[3][3] = {
    {0.4360747f, 0.3850649f, 0.1430804f},
    {0.2225045f, 0.7168786f, 0.0606169f},
    {0.0139322f, 0.0971045f, 0.7141733f}};

inline constexpr float prophoto_xyz[3][3] = {
    {1.3459433f, -0.2556075f, -0.0511118f},
    {-0.5445989f, 1.5081673f, 0.0205351f},
    {0.0000000f, 0.0000000f, 1.2118128f}};

inline constexpr float xyz_prophoto[3][3] = {
    {0.7976749f, 0.1351917f, 0.0313534f},
    {0.2880402f, 0.7118741f, 0.0000857f},
    {0.0000000f, 0.0000000f, 0.8252100f}};

// ---------------------------------------------------------------------------
// Status codes
// ---------------------------------------------------------------------------
// Any value other than Ok means the call was rejected and the output
// parameter(s) were left unchanged.
enum class DcpColorStatus {
    Ok = 0,
    // metadata.color_matrix_1 is the all-zero default of an unparsed
    // DcpMetadata (ART only constructs a valid DCPProfile when tag 50721 is
    // present, so this state is treated as "no colour matrix").
    NoColorMatrix,
    // A 3x3 matrix that must be inverted has |det| < 1e-10 or a non-finite
    // determinant (ART's invert3x3 threshold; the final inverse33's
    // determinant is included), or a finite row-normalisation sum in
    // makeXyzCam is numerically zero (|sum| <= 1e-12 * max |entry| of the row).
    // Non-finite row sums/row scales from finite overflow are InvalidInput.
    SingularMatrix,
    // Non-finite input or used matrix, zero pre_mul entry, non-positive or
    // non-finite neutral normalisation, or a non-finite intermediate/final
    // value produced from finite operands (overflow), e.g. neutralToXy's
    // inverse(camera matrix) * neutral or makeXyzCam's cam_rgb row sums,
    // rgb_cam or final camera_to_xyz.
    InvalidInput,
    // The illuminant-temperature interpolation could not be formed:
    // negative/non-finite temperature_1/temperature_2 while a dual-matrix mix
    // is required, a failed xy -> temperature conversion, or a non-finite mix
    // factor (e.g. temperature_2 == 0 with 0 < wbtemp < temperature_1, where
    // ART divides -inf by -inf and propagates NaN).
    InvalidInterpolation,
};

// Returns a static, non-null, human-readable description for every status.
const char* dcpColorStatusMessage(DcpColorStatus status) noexcept;

// ---------------------------------------------------------------------------
// 3x3 linear algebra (adapted from ART dcp.cc anonymous namespace, DNG SDK
// derived formulas)
// ---------------------------------------------------------------------------

// ART invert3x3 arithmetic. Returns false and leaves out unchanged when any
// entry of a is non-finite, the determinant is non-finite, or |det| < 1e-10.
// The threshold matches ART's |det| < 1e-10 test, but ART's reaction depends
// on settings->verbose: only a verbose build logs the warning and returns the
// input matrix unchanged; a normal ART build falls through and divides by the
// sub-threshold determinant, producing huge values or inf/NaN. This
// implementation rejects the matrix unconditionally (and callers surface
// SingularMatrix); it has no verbose mode or fallback. On success writes a^-1
// to out and returns true.
bool invert3x3(const ColorMatrix3& a, ColorMatrix3& out) noexcept;

// Matrix product a * b.
ColorMatrix3 multiply3x3(const ColorMatrix3& a, const ColorMatrix3& b) noexcept;

// Matrix-vector product a * b (ART's multiply3x3_v3).
ColorTriple multiply3x3v3(const ColorMatrix3& a, const ColorTriple& b) noexcept;

// Element-wise weighted sum a * mul_a + b * mul_b (ART's mix3x3).
ColorMatrix3 mix3x3(const ColorMatrix3& a, double mul_a,
                    const ColorMatrix3& b, double mul_b) noexcept;

// ART/DNG Bradford white-point adaptation matrix: maps a colour adapted to
// white1 so that it is adapted to white2, using the linearized Bradford
// matrix and the DNG reference clamping (negative cone responses become 0,
// cone ratios are limited to [0.1, 10]). white1 and white2 are XYZ triples.
// The std::max/std::min argument order matches ART, so non-finite components
// are absorbed into the 0.1/10.0 clamp rather than producing NaN.
ColorMatrix3 mapWhiteMatrix(const ColorTriple& white1,
                            const ColorTriple& white2) noexcept;

// ---------------------------------------------------------------------------
// xy / XYZ helpers (adapted from ART dcp.cc)
// ---------------------------------------------------------------------------

// Chromaticity of an XYZ triple: {X / (X+Y+Z), Y / (X+Y+Z)}.
// For any non-finite component, or when the total is not > 0, returns the
// D50 default {0.3457, 0.3585} that ART uses for total <= 0. For finite
// inputs with total > 0 this is exactly ART's formula.
std::array<double, 2> xyzToXy(const ColorTriple& xyz) noexcept;

// XYZ triple ({x/y, 1, (1-x-y)/y}) for chromaticity coordinates. xy is
// clamped to [0.000001, 0.999999] per component and scaled so that x+y does
// not exceed 0.999999, exactly like ART (to keep extreme user
// temperature/tint coordinates in a sensible range). CaptRAW addition: a
// non-finite coordinate is replaced by the D50 chromaticity {0.3457, 0.3585}
// first (ART would propagate NaN).
ColorTriple xyToXyz(std::array<double, 2> xy) noexcept;

// ART/DNG reference xy -> correlated colour temperature helper (the
// xyCoordToTemperature copied from dng_color_spec into dcp.cc; table of
// mired-like r values from 0 to 600, reciprocal interpolation, U/V slope
// search). Returns Kelvin. CaptRAW addition: returns 0.0 (the same value
// illuminantTemperature() uses for "unknown") when the chromaticity is
// non-finite, 1.5 - x + 6y is zero/non-finite, or the computed temperature
// is non-positive/non-finite; ART returns NaN for such degenerate input.
double xyCoordToTemperature(const std::array<double, 2>& white_xy) noexcept;

// ---------------------------------------------------------------------------
// White balance input bridge (no ColorTemp dependency)
// ---------------------------------------------------------------------------
// Minimum input DCPProfile::apply() reads from ART's ColorTemp:
//   temperature:  Kelvin, same unit as ColorTemp::getTemp().
//   multipliers:  {r, g, b}, same values as ColorTemp::getMultipliers(r,g,b)
//                 (the sRGB-space white-balance multipliers).
// A caller bridging the separate CaptRAW colortemp module fills these two
// fields; this module never includes or names that module's types.
// The default temperature -1.0 mirrors a default-constructed ART ColorTemp
// and is treated by makeXyzCam exactly as ART does (as a finite wbtemp that
// selects the first matrix when temperatures are positive); it is not a
// special case. temperature_1/temperature_2 used for mixing are always
// metadata.temperature_1/temperature_2.
struct DcpWhiteBalance {
    double temperature = -1.0;
    ColorTriple multipliers = {1.0, 1.0, 1.0};
};

// ---------------------------------------------------------------------------
// DCP colour math over DcpMetadata
// ---------------------------------------------------------------------------

// ART's white-balance/pre_mul path from DCPProfile::makeXyzCam, exposed as a
// helper: turns the sRGB-space WB multipliers into the normalised camera-space
// neutral that DCPProfile::apply() feeds to neutralToXy().
//   cam_rgb   = inverse(cam_wb_matrix) * xyz_sRGB      (float constants promoted to double)
//   camwb[i]  = dot(cam_rgb row i, white_balance.multipliers)
//   neutral[i] = camwb[i] / pre_mul[i]
//   neutral  /= max(neutral[0..2])
// cam_wb_matrix is ART's camMatrix argument to DCPProfile::apply() (the
// raw loader's imatrices.xyz_cam = xyz_sRGB * rgb_cam, a camera RGB -> XYZ D50
// matrix built before WB multipliers are applied). pre_mul is the raw
// loader's dcraw-style pre-multiplier triple (ri->get_pre_mul(0..2)); the
// division by pre_mul is ART's pre-multiplier compensation and is the only
// place pre_mul is used by the DCP colour matrix path. No pixels are scaled
// here.
// Errors (out untouched): InvalidInput if any multiplier, temperature,
// pre_mul or cam_wb_matrix entry is non-finite, a pre_mul entry is zero, or
// the neutral is not finite with a positive finite maximum; SingularMatrix
// if cam_wb_matrix cannot be inverted with invert3x3().
DcpColorStatus computeCameraNeutral(const DcpWhiteBalance& white_balance,
                                    const ColorTriple& pre_mul,
                                    const ColorMatrix3& cam_wb_matrix,
                                    ColorTriple& out) noexcept;

// ART DCPProfile::findXyztoCamera: returns the "XYZ D50 -> camera RGB"
// matrix from ColorMatrix1/ColorMatrix2 (or their temperature mix).
//   - preferred_illuminant == 1 selects ColorMatrix1, == 2 selects
//     ColorMatrix2 when available; any other value is ART's automatic mode.
//   - ColorMatrix2 is active only when metadata.calibration_illuminant_2 is
//     present and not 0xFFFF (ART signed-short -1 sentinel); when active but
//     tag 50722 is absent, ColorMatrix1 is used as the second matrix.
//   - automatic mixing uses wbtemp when > 0; otherwise the DNG reference
//     xyCoordToTemperature(white_xy). The mix factor uses the reciprocal
//     temperature formula of ART with temperature_1/temperature_2
//     (metadata.temperature_1/2; lower temperature selects ColorMatrix1,
//     higher selects ColorMatrix2, in either stored order).
// Errors (out untouched): NoColorMatrix for the all-zero default
// color_matrix_1; InvalidInput for non-finite white_xy/wbtemp or non-finite
// color_matrix_1 or active ColorMatrix2; InvalidInterpolation when negative
// or non-finite active temperatures are used, the xy -> temperature
// conversion fails, or the mix factor is non-finite. For valid metadata the
// arithmetic matches ART's findXyztoCamera.
DcpColorStatus findXyztoCamera(const DcpMetadata& metadata,
                               const std::array<double, 2>& white_xy,
                               int preferred_illuminant, double wbtemp,
                               ColorMatrix3& out) noexcept;

// ART DCPProfile::neutralToXy: fixed-point iteration (at most 30 passes,
// starting from D50 {0.3457, 0.3585}) that finds the xy chromaticity whose
// inverse camera matrix maps to the given camera-space neutral. Mirrors
// ART's 1e-7 |dx|+|dy| convergence test and its "average the last two
// estimates if 30 passes did not converge" fallback.
// neutral and wbtemp must be finite (else InvalidInput), and every iterated
// next_xyz = inverse(camera matrix) * neutral must be finite: a finite but
// huge neutral whose product overflows to inf/NaN returns InvalidInput
// instead of letting xyzToXy() substitute the D50 default (which could look
// like immediate convergence). Metadata, interpolation and inversion errors
// from findXyztoCamera/invert3x3 are propagated as statuses instead of ART's
// verbose-only non-inverted-matrix fallback. On Ok, out is written.
DcpColorStatus neutralToXy(const DcpMetadata& metadata,
                           const ColorTriple& neutral,
                           int preferred_illuminant, double wbtemp,
                           std::array<double, 2>& out) noexcept;

// Outputs of makeXyzCam().
struct DcpXyzCamResult {
    // ART's makeXyzCam() return value ("mXYZCAM"/xyz_cam): the camera RGB ->
    // XYZ D50 matrix. ART's DCPProfile::apply() multiplies this on the left
    // by the working-space inverse matrix for the direct path, or by
    // prophoto_xyz for the DCP HueSatMap/LookTable path. This module stops at
    // this matrix; it does not touch ICC profiles or pixels.
    ColorMatrix3 camera_to_xyz{};
    // Camera-space neutral (from computeCameraNeutral) and the white xy
    // chromaticity derived from it (from neutralToXy) for this call.
    ColorTriple neutral{};
    std::array<double, 2> white_xy{};
};

// ART DCPProfile::makeXyzCam adapted to parsed DcpMetadata and explicit
// inputs, with no DCPProfile/ColorTemp/Imagefloat/ICCStore:
//   - white_balance.temperature/multipliers stand for ColorTemp's
//     getTemp()/getMultipliers().
//   - pre_mul and cam_wb_matrix have the same meaning as in
//     DCPProfile::apply() (see computeCameraNeutral()).
//   - preferred_illuminant: 1 = first, 2 = second, any other value =
//     automatic, exactly as ART (only 1 and 2 are special-cased).
//   - use_forward_matrix is ART's use_fwd_matrix argument (DCPProfile::apply
//     passes apply_hue_sat_map || apply_look_table). When true and at least
//     one ForwardMatrix survives the preferred-illuminant filtering, the
//     forward-matrix path is taken: the selected/interpolated ForwardMatrix
//     and ColorMatrix (used only for camera_white = ColorMatrix * white_xyz)
//     give cam_xyz = inverse(fwd * inverse(diag(camera_white))). Otherwise
//     the selected/mixed ColorMatrix is Bradford-adapted with
//     mapWhiteMatrix(D50 {0.3457,0.3585,0.2958}, white_xyz).
//   - Illuminant gating mirrors ART's constructor: ColorMatrix2 is active
//     only when tag 50779 is present and not 0xFFFF (falling back to
//     ColorMatrix1 when 50722 is missing); ForwardMatrix1/2 are active
//     whenever tags 50964/50965 are present, independent of illuminant 2.
//     metadata.will_interpolate is NOT consulted; like ART, every branch is
//     decided from the actual matrix presence/values and the temperature.
//   - The final result converts cam_xyz (XYZ D50 -> camera) through
//     xyz_sRGB: cam_rgb = cam_xyz * xyz_sRGB, each row is normalised to sum
//     to 1 (making camera_to_xyz * (1,1,1) equal xyz_sRGB * (1,1,1), the
//     D50 white of ART's sRGB matrix), rgb_cam = inverse(cam_rgb) using the
//     RawImageSource::inverse33 arithmetic, and camera_to_xyz =
//     xyz_sRGB * rgb_cam.
// Errors (out untouched):
//   NoColorMatrix        metadata.color_matrix_1 is all zero.
//   InvalidInput         non-finite white_balance/pre_mul/cam_wb_matrix or
//                        used metadata matrix, zero pre_mul, non-positive
//                        neutral normalisation, or a non-finite intermediate
//                        / final result from finite-but-huge operands
//                        (cam_xyz/cam_rgb overflow, non-finite row sum or
//                        row scale in the row normalisation, non-finite
//                        rgb_cam or final camera_to_xyz).
//   SingularMatrix       an inversion required by the selected path fails
//                        (|det| < 1e-10 or non-finite determinant), or a
//                        finite normalisation row sum is numerically zero
//                        (|sum| <= 1e-12 * max |entry| of that row, with
//                        both sum and row scale finite).
//   InvalidInterpolation negative/non-finite temperature_1/temperature_2
//                        when a dual-matrix mix is required, failed white
//                        xy -> temperature conversion, or non-finite mix.
// Differences from ART are limited to these explicit safety errors: ART's
// invert3x3 logs and returns the input matrix on |det| < 1e-10 only when
// settings->verbose is true, and otherwise divides by the sub-threshold
// determinant; its inverse33 divides by a possibly zero determinant; and
// zero row sums or invalid temperatures yield inf/NaN. Those cases return a
// status here. temperature_1 or temperature_2 == 0 (unknown illuminant) is
// accepted as in ART; the NaN-producing combination (temperature_2 == 0
// with 0 < wbtemp < temperature_1) returns InvalidInterpolation.
DcpColorStatus makeXyzCam(const DcpMetadata& metadata,
                          const DcpWhiteBalance& white_balance,
                          const ColorTriple& pre_mul,
                          const ColorMatrix3& cam_wb_matrix,
                          int preferred_illuminant, bool use_forward_matrix,
                          DcpXyzCamResult& out) noexcept;

} // namespace dcp
} // namespace captraw

#endif // CAPTRAW_DCP_COLOR_HPP
