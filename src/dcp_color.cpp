// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
// Copyright (c) 2012 Oliver Duis <www.oliverduis.de>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) at commit
// 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b. Main changes:
//   - invert3x3, multiply3x3, multiply3x3_v3, mix3x3, mapWhiteMatrix, xyzToXy,
//     xyToXyz and xyCoordToTemperature from src/engine/dcp.cc are kept as
//     pure functions in captraw::dcp over std::array matrices/triples. The
//     Bradford matrix and the xy/temperature table are copied verbatim.
//   - DCPProfile::findXyztoCamera, DCPProfile::neutralToXy and
//     DCPProfile::makeXyzCam are rewritten as free functions taking the
//     parsed DcpMetadata plus explicit white-balance/pre_mul/cam_wb_matrix
//     inputs. DCPProfile, ColorTemp, ICCStore, Imagefloat, ART settings and
//     logging, DCPStore and the rendering/apply loops are removed.
//   - ColorTemp::getMultipliers()/getTemp() in makeXyzCam are replaced by the
//     two fields of DcpWhiteBalance; the same neutral/pre_mul arithmetic is
//     kept in computeCameraNeutral().
//   - The final rgb_cam inversion keeps the arithmetic of
//     RawImageSource::inverse33 (src/engine/rawimagesource.cc).
//   - ART's singular-matrix fallback (taken only when settings->verbose is
//     true; otherwise ART divides by the tiny determinant), division by zero
//     and NaN propagation are replaced by DcpColorStatus errors. Non-finite
//     intermediate or final values (including row-normalisation overflow from
//     finite-but-huge operands) return InvalidInput. Out parameters are left
//     untouched on failure. See dcp_color.hpp for the exact contract.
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

#include "captraw/dcp_color.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace captraw {
namespace dcp {
namespace {

constexpr double kDetEpsilon = 1.0e-10;
constexpr double kRowSumRelativeEpsilon = 1.0e-12;
constexpr std::array<double, 2> kD50Xy = {0.3457, 0.3585};

bool finite(const ColorTriple& v) noexcept
{
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool finite(const ColorMatrix3& m) noexcept
{
    return finite(m[0]) && finite(m[1]) && finite(m[2]);
}

ColorMatrix3 toColorMatrix(const DcpMatrix3& m) noexcept
{
    return ColorMatrix3{{{m.values[0], m.values[1], m.values[2]},
                         {m.values[3], m.values[4], m.values[5]},
                         {m.values[6], m.values[7], m.values[8]}}};
}

bool isZeroMatrix(const ColorMatrix3& m) noexcept
{
    for (const ColorTriple& row : m) {
        for (double value : row) {
            if (value != 0.0) {
                return false;
            }
        }
    }
    return true;
}

// ART stores CalibrationIlluminant2 in a signed short: raw SHORT 0xFFFF
// becomes short(-1), the same sentinel as a missing tag. A second colour
// matrix is active only when the tag exists and is not that sentinel.
bool secondIlluminantActive(const DcpMetadata& metadata) noexcept
{
    return metadata.calibration_illuminant_2.has_value() &&
           *metadata.calibration_illuminant_2 != 0xFFFFu;
}

// Error precedence for ColorMatrix1: malformed (non-finite) beats missing.
DcpColorStatus checkColorMatrix1(const DcpMetadata& metadata) noexcept
{
    const ColorMatrix3 color_matrix_1 = toColorMatrix(metadata.color_matrix_1);
    if (!finite(color_matrix_1)) {
        return DcpColorStatus::InvalidInput;
    }
    if (isZeroMatrix(color_matrix_1)) {
        return DcpColorStatus::NoColorMatrix;
    }
    return DcpColorStatus::Ok;
}

// Effective second colour matrix: tag 50722 when present, otherwise
// ColorMatrix1 (ART's constructor copies ColorMatrix1 into color_matrix_2).
ColorMatrix3 effectiveColorMatrix2(const DcpMetadata& metadata) noexcept
{
    if (metadata.color_matrix_2.has_value()) {
        return toColorMatrix(*metadata.color_matrix_2);
    }
    return toColorMatrix(metadata.color_matrix_1);
}

bool illuminantTemperaturesUsable(double temperature_1,
                                  double temperature_2) noexcept
{
    return std::isfinite(temperature_1) && std::isfinite(temperature_2) &&
           temperature_1 >= 0.0 && temperature_2 >= 0.0;
}

// ART's reciprocal-temperature blend factor for findXyztoCamera and
// makeXyzCam. Returns false when the factor is non-finite (ART would carry
// NaN into mix3x3 and the output matrix).
bool temperatureMixFactor(double temperature_1, double temperature_2,
                          double wbtemp, double& mix) noexcept
{
    const bool lt = temperature_1 < temperature_2;
    if (lt ? wbtemp <= temperature_1 : wbtemp >= temperature_1) {
        mix = 1.0;
    } else if (lt ? wbtemp >= temperature_2 : wbtemp <= temperature_2) {
        mix = 0.0;
    } else {
        const double invT = 1.0 / wbtemp;
        mix = (invT - (1.0 / temperature_2)) /
              ((1.0 / temperature_1) - (1.0 / temperature_2));
    }
    return std::isfinite(mix);
}

// ART dcp.cc xyCoordToTemperature table (from dng_color_spec; r is the
// reciprocal colour temperature scaled by 1e6, u/v the CIE 1960 UCS
// coordinates of the black-body locus, t the slope of the iso-temperature
// line).
struct Ruvt {
    double r;
    double u;
    double v;
    double t;
};

constexpr Ruvt kTemperatureTable[] = {
    {0, 0.18006, 0.26352, -0.24341},   {10, 0.18066, 0.26589, -0.25479},
    {20, 0.18133, 0.26846, -0.26876},  {30, 0.18208, 0.27119, -0.28539},
    {40, 0.18293, 0.27407, -0.30470},  {50, 0.18388, 0.27709, -0.32675},
    {60, 0.18494, 0.28021, -0.35156},  {70, 0.18611, 0.28342, -0.37915},
    {80, 0.18740, 0.28668, -0.40955},  {90, 0.18880, 0.28997, -0.44278},
    {100, 0.19032, 0.29326, -0.47888}, {125, 0.19462, 0.30141, -0.58204},
    {150, 0.19962, 0.30921, -0.70471}, {175, 0.20525, 0.31647, -0.84901},
    {200, 0.21142, 0.32312, -1.0182},  {225, 0.21807, 0.32909, -1.2168},
    {250, 0.22511, 0.33439, -1.4512},  {275, 0.23247, 0.33904, -1.7298},
    {300, 0.24010, 0.34308, -2.0637},  {325, 0.24702, 0.34655, -2.4681},
    {350, 0.25591, 0.34951, -2.9641},  {375, 0.26400, 0.35200, -3.5814},
    {400, 0.27218, 0.35407, -4.3633},  {425, 0.28039, 0.35577, -5.3762},
    {450, 0.28863, 0.35714, -6.7262},  {475, 0.29685, 0.35823, -8.5955},
    {500, 0.30505, 0.35907, -11.324},  {525, 0.31320, 0.35968, -15.628},
    {550, 0.32129, 0.36011, -23.325},  {575, 0.32931, 0.36038, -40.770},
    {600, 0.33724, 0.36051, -116.45}};

constexpr std::size_t kTemperatureTableSize =
    sizeof(kTemperatureTable) / sizeof(kTemperatureTable[0]);

// ART's xyCoordToTemperature loop. Returns false where ART would produce a
// non-finite temperature; the public wrapper maps that to 0.0.
bool temperatureFromXy(const std::array<double, 2>& white_xy,
                       double& temperature) noexcept
{
    if (!std::isfinite(white_xy[0]) || !std::isfinite(white_xy[1])) {
        return false;
    }

    // Convert to uv space.
    const double denominator = 1.5 - white_xy[0] + 6.0 * white_xy[1];
    if (denominator == 0.0 || !std::isfinite(denominator)) {
        return false;
    }
    const double u = 2.0 * white_xy[0] / denominator;
    const double v = 3.0 * white_xy[1] / denominator;
    if (!std::isfinite(u) || !std::isfinite(v)) {
        return false;
    }

    double res = 0.0;

    // Search for the line pair between which the coordinate lies.
    double last_dt = 0.0;

    for (std::uint32_t index = 1; index < kTemperatureTableSize; ++index) {
        // Convert slope to delta-u and delta-v, with length 1.
        double du = 1.0;
        double dv = kTemperatureTable[index].t;
        double len = std::sqrt(1.0 + dv * dv);
        du /= len;
        dv /= len;

        // Find delta from black body point to test coordinate.
        double uu = u - kTemperatureTable[index].u;
        double vv = v - kTemperatureTable[index].v;

        // Find distance above or below line.
        double dt = -uu * dv + vv * du;

        // If below line, we have found the line pair.
        if (dt <= 0.0 || index == kTemperatureTableSize - 1) {
            // Find fractional weight of the two lines.
            if (dt > 0.0) {
                dt = 0.0;
            }

            dt = -dt;

            double f;
            if (index == 1) {
                f = 0.0;
            } else {
                f = dt / (last_dt + dt);
            }

            // Interpolate the temperature.
            const double r = kTemperatureTable[index - 1].r * f +
                             kTemperatureTable[index].r * (1.0 - f);
            if (!(r > 0.0) || !std::isfinite(r)) {
                return false;
            }
            res = 1.0e6 / r;
            break;
        }

        // Try the next line pair.
        last_dt = dt;
    }

    if (!std::isfinite(res) || !(res > 0.0)) {
        return false;
    }
    temperature = res;
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// Status text
// ---------------------------------------------------------------------------

const char* dcpColorStatusMessage(DcpColorStatus status) noexcept
{
    switch (status) {
    case DcpColorStatus::Ok:
        return "success";
    case DcpColorStatus::NoColorMatrix:
        return "DCP metadata has no usable ColorMatrix1 (all-zero default)";
    case DcpColorStatus::SingularMatrix:
        return "DCP colour matrix is singular or its normalisation row sum is zero";
    case DcpColorStatus::InvalidInput:
        return "DCP colour input is non-finite or has a zero pre_mul/neutral scale";
    case DcpColorStatus::InvalidInterpolation:
        return "DCP illuminant-temperature interpolation is undefined for these inputs";
    default:
        return "unknown DCP colour status";
    }
}

// ---------------------------------------------------------------------------
// 3x3 linear algebra
// ---------------------------------------------------------------------------

bool invert3x3(const ColorMatrix3& a, ColorMatrix3& out) noexcept
{
    if (!finite(a)) {
        return false;
    }

    const double res00 = a[1][1] * a[2][2] - a[2][1] * a[1][2];
    const double res10 = a[2][0] * a[1][2] - a[1][0] * a[2][2];
    const double res20 = a[1][0] * a[2][1] - a[2][0] * a[1][1];

    const double det = a[0][0] * res00 + a[0][1] * res10 + a[0][2] * res20;

    // ART's threshold is |det| < 1e-10, but its reaction depends on
    // settings->verbose: only a verbose build logs and returns the input
    // matrix unchanged, while a normal build continues and divides by the
    // sub-threshold determinant (huge values / inf / NaN). This implementation
    // rejects the matrix unconditionally, independent of any logging mode.
    if (!std::isfinite(det) || std::fabs(det) < kDetEpsilon) {
        return false;
    }

    ColorMatrix3 res{};
    res[0][0] = res00 / det;
    res[0][1] = (a[2][1] * a[0][2] - a[0][1] * a[2][2]) / det;
    res[0][2] = (a[0][1] * a[1][2] - a[1][1] * a[0][2]) / det;
    res[1][0] = res10 / det;
    res[1][1] = (a[0][0] * a[2][2] - a[2][0] * a[0][2]) / det;
    res[1][2] = (a[1][0] * a[0][2] - a[0][0] * a[1][2]) / det;
    res[2][0] = res20 / det;
    res[2][1] = (a[2][0] * a[0][1] - a[0][0] * a[2][1]) / det;
    res[2][2] = (a[0][0] * a[1][1] - a[1][0] * a[0][1]) / det;
    if (!finite(res)) {
        return false;
    }
    out = res;
    return true;
}

ColorMatrix3 multiply3x3(const ColorMatrix3& a,
                         const ColorMatrix3& b) noexcept
{
    ColorMatrix3 res{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            for (int k = 0; k < 3; ++k) {
                res[i][j] += a[i][k] * b[k][j];
            }
        }
    }
    return res;
}

ColorTriple multiply3x3v3(const ColorMatrix3& a,
                          const ColorTriple& b) noexcept
{
    ColorTriple res = {};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            res[i] += a[i][j] * b[j];
        }
    }
    return res;
}

ColorMatrix3 mix3x3(const ColorMatrix3& a, double mul_a,
                    const ColorMatrix3& b, double mul_b) noexcept
{
    ColorMatrix3 res{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            res[i][j] = a[i][j] * mul_a + b[i][j] * mul_b;
        }
    }
    return res;
}

ColorMatrix3 mapWhiteMatrix(const ColorTriple& white1,
                            const ColorTriple& white2) noexcept
{
    // ART comment: code adapted from dng_color_spec::MapWhiteMatrix. Use the
    // linearized Bradford adaptation matrix.
    const ColorMatrix3 mb = {{{0.8951, 0.2664, -0.1614},
                              {-0.7502, 1.7135, 0.0367},
                              {0.0389, -0.0685, 1.0296}}};

    ColorTriple w1 = multiply3x3v3(mb, white1);
    ColorTriple w2 = multiply3x3v3(mb, white2);

    // Negative white coordinates are kind of meaningless. The argument order
    // (std::max(value, 0.0)) is ART's and absorbs NaN into 0.0.
    w1[0] = std::max(w1[0], 0.0);
    w1[1] = std::max(w1[1], 0.0);
    w1[2] = std::max(w1[2], 0.0);
    w2[0] = std::max(w2[0], 0.0);
    w2[1] = std::max(w2[1], 0.0);
    w2[2] = std::max(w2[2], 0.0);

    // Limit scaling to something reasonable.
    ColorMatrix3 a = {};
    a[0][0] = std::max(0.1, std::min(w1[0] > 0.0 ? w2[0] / w1[0] : 10.0, 10.0));
    a[1][1] = std::max(0.1, std::min(w1[1] > 0.0 ? w2[1] / w1[1] : 10.0, 10.0));
    a[2][2] = std::max(0.1, std::min(w1[2] > 0.0 ? w2[2] / w1[2] : 10.0, 10.0));

    ColorMatrix3 mb_inverse{};
    if (!invert3x3(mb, mb_inverse)) {
        // Unreachable: mb is the fixed, well-conditioned Bradford matrix.
        return ColorMatrix3{{{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}}};
    }
    return multiply3x3(multiply3x3(mb_inverse, a), mb);
}

// ---------------------------------------------------------------------------
// xy / XYZ helpers
// ---------------------------------------------------------------------------

std::array<double, 2> xyzToXy(const ColorTriple& xyz) noexcept
{
    if (!finite(xyz)) {
        // CaptRAW safety addition: ART would compute inf/inf for an infinite
        // component. Non-finite XYZ has no meaningful chromaticity here.
        return kD50Xy;
    }
    const double total = xyz[0] + xyz[1] + xyz[2];
    return total > 0.0
               ? std::array<double, 2>{xyz[0] / total, xyz[1] / total}
               : kD50Xy;
}

ColorTriple xyToXyz(std::array<double, 2> xy) noexcept
{
    if (!std::isfinite(xy[0]) || !std::isfinite(xy[1])) {
        // CaptRAW safety addition: ART would propagate NaN.
        xy = kD50Xy;
    }

    // Restrict xy coordinates to someplace inside the range of real xy
    // coordinates (ART comment): prevents strange results for extreme
    // temperature/tint coordinates.
    xy[0] = std::max(0.000001, std::min(xy[0], 0.999999));
    xy[1] = std::max(0.000001, std::min(xy[1], 0.999999));

    const double sum = xy[0] + xy[1];
    if (sum > 0.999999) {
        const double scale = 0.999999 / sum;
        xy[0] *= scale;
        xy[1] *= scale;
    }

    return {xy[0] / xy[1], 1.0, (1.0 - xy[0] - xy[1]) / xy[1]};
}

double xyCoordToTemperature(const std::array<double, 2>& white_xy) noexcept
{
    double temperature = 0.0;
    if (!temperatureFromXy(white_xy, temperature)) {
        return 0.0;
    }
    return temperature;
}

// ---------------------------------------------------------------------------
// White-balance / pre_mul neutral
// ---------------------------------------------------------------------------

DcpColorStatus computeCameraNeutral(const DcpWhiteBalance& white_balance,
                                    const ColorTriple& pre_mul,
                                    const ColorMatrix3& cam_wb_matrix,
                                    ColorTriple& out) noexcept
{
    if (!finite(white_balance.multipliers) ||
        !std::isfinite(white_balance.temperature) || !finite(pre_mul) ||
        !finite(cam_wb_matrix)) {
        return DcpColorStatus::InvalidInput;
    }
    for (double value : pre_mul) {
        if (value == 0.0) {
            return DcpColorStatus::InvalidInput;
        }
    }

    ColorMatrix3 cam_wb_inverse{};
    if (!invert3x3(cam_wb_matrix, cam_wb_inverse)) {
        return DcpColorStatus::SingularMatrix;
    }

    ColorMatrix3 xyz_srgb = {};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            xyz_srgb[i][j] = static_cast<double>(xyz_sRGB[i][j]);
        }
    }
    const ColorMatrix3 cam_rgb = multiply3x3(cam_wb_inverse, xyz_srgb);

    // ART calls white_balance.getMultipliers(r, g, b) here and computes the
    // camera response to that sRGB-space white, then compensates the raw
    // pre-multiplier and normalises so the largest neutral entry is 1.
    ColorTriple neutral = {};
    for (int i = 0; i < 3; ++i) {
        const double camwb = cam_rgb[i][0] * white_balance.multipliers[0] +
                             cam_rgb[i][1] * white_balance.multipliers[1] +
                             cam_rgb[i][2] * white_balance.multipliers[2];
        neutral[i] = camwb / pre_mul[i];
    }
    if (!finite(neutral)) {
        return DcpColorStatus::InvalidInput;
    }

    const double maxentry = std::max({neutral[0], neutral[1], neutral[2]});
    if (!(maxentry > 0.0) || !std::isfinite(maxentry)) {
        return DcpColorStatus::InvalidInput;
    }
    for (double& value : neutral) {
        value /= maxentry;
    }
    if (!finite(neutral)) {
        return DcpColorStatus::InvalidInput;
    }

    out = neutral;
    return DcpColorStatus::Ok;
}

// ---------------------------------------------------------------------------
// findXyztoCamera / neutralToXy / makeXyzCam
// ---------------------------------------------------------------------------

DcpColorStatus findXyztoCamera(const DcpMetadata& metadata,
                               const std::array<double, 2>& white_xy,
                               int preferred_illuminant, double wbtemp,
                               ColorMatrix3& out) noexcept
{
    const DcpColorStatus base_status = checkColorMatrix1(metadata);
    if (base_status != DcpColorStatus::Ok) {
        return base_status;
    }
    if (!std::isfinite(white_xy[0]) || !std::isfinite(white_xy[1]) ||
        !std::isfinite(wbtemp)) {
        return DcpColorStatus::InvalidInput;
    }

    const ColorMatrix3 color_matrix_1 = toColorMatrix(metadata.color_matrix_1);
    bool has_col_1 = true;
    bool has_col_2 = secondIlluminantActive(metadata);

    if (preferred_illuminant == 1) {
        if (has_col_1) {
            has_col_2 = false;
        }
    } else if (preferred_illuminant == 2) {
        if (has_col_2) {
            has_col_1 = false;
        }
    }

    ColorMatrix3 color_matrix_2{};
    if (has_col_2) {
        color_matrix_2 = effectiveColorMatrix2(metadata);
        if (!finite(color_matrix_2)) {
            return DcpColorStatus::InvalidInput;
        }
    }

    // Mix if we have two matrices.
    if (has_col_1 && has_col_2) {
        double mix_temperature = wbtemp;
        if (mix_temperature <= 0.0) {
            // ART: const double wbtemp = xyCoordToTemperature(white_xy).
            if (!temperatureFromXy(white_xy, mix_temperature)) {
                return DcpColorStatus::InvalidInterpolation;
            }
        }
        const double temperature_1 = metadata.temperature_1;
        const double temperature_2 = metadata.temperature_2;
        if (!illuminantTemperaturesUsable(temperature_1, temperature_2)) {
            return DcpColorStatus::InvalidInterpolation;
        }
        double mix = 1.0;
        if (!temperatureMixFactor(temperature_1, temperature_2,
                                  mix_temperature, mix)) {
            return DcpColorStatus::InvalidInterpolation;
        }
        if (mix >= 1.0) {
            out = color_matrix_1;
        } else if (mix <= 0.0) {
            out = color_matrix_2;
        } else {
            out = mix3x3(color_matrix_1, mix, color_matrix_2, 1.0 - mix);
        }
        return DcpColorStatus::Ok;
    }
    if (has_col_1) {
        out = color_matrix_1;
    } else {
        out = color_matrix_2;
    }
    return DcpColorStatus::Ok;
}

DcpColorStatus neutralToXy(const DcpMetadata& metadata,
                           const ColorTriple& neutral,
                           int preferred_illuminant, double wbtemp,
                           std::array<double, 2>& out) noexcept
{
    if (!finite(neutral) || !std::isfinite(wbtemp)) {
        return DcpColorStatus::InvalidInput;
    }

    constexpr unsigned int kMaxPasses = 30;

    std::array<double, 2> last_xy = kD50Xy; // D50

    for (unsigned int pass = 0; pass < kMaxPasses; ++pass) {
        ColorMatrix3 xyz_to_camera{};
        const DcpColorStatus status =
            findXyztoCamera(metadata, last_xy, preferred_illuminant, wbtemp,
                            xyz_to_camera);
        if (status != DcpColorStatus::Ok) {
            return status;
        }
        ColorMatrix3 inv_m{};
        if (!invert3x3(xyz_to_camera, inv_m)) {
            return DcpColorStatus::SingularMatrix;
        }
        const ColorTriple next_xyz = multiply3x3v3(inv_m, neutral);
        // A finite but huge neutral can overflow inv_m * neutral to inf/NaN.
        // Report that instead of letting xyzToXy() turn non-finite components
        // into the D50 default, which could look like immediate convergence.
        if (!finite(next_xyz)) {
            return DcpColorStatus::InvalidInput;
        }

        std::array<double, 2> next_xy = xyzToXy(next_xyz);
        if (!std::isfinite(next_xy[0]) || !std::isfinite(next_xy[1])) {
            return DcpColorStatus::InvalidInput;
        }

        if (std::fabs(next_xy[0] - last_xy[0]) +
                std::fabs(next_xy[1] - last_xy[1]) <
            0.0000001) {
            out = next_xy;
            return DcpColorStatus::Ok;
        }

        // If we reach the limit without converging, we are most likely in a
        // two-value oscillation. Take the average of the last two estimates
        // and give up (ART).
        if (pass == kMaxPasses - 1) {
            next_xy[0] = (last_xy[0] + next_xy[0]) * 0.5;
            next_xy[1] = (last_xy[1] + next_xy[1]) * 0.5;
        }

        last_xy = next_xy;
    }

    out = last_xy;
    return DcpColorStatus::Ok;
}

DcpColorStatus makeXyzCam(const DcpMetadata& metadata,
                          const DcpWhiteBalance& white_balance,
                          const ColorTriple& pre_mul,
                          const ColorMatrix3& cam_wb_matrix,
                          int preferred_illuminant, bool use_forward_matrix,
                          DcpXyzCamResult& out) noexcept
{
    const DcpColorStatus base_status = checkColorMatrix1(metadata);
    if (base_status != DcpColorStatus::Ok) {
        return base_status;
    }

    // ART: neutral from ColorTemp multipliers, pre_mul and cam_wb_matrix.
    ColorTriple neutral{};
    DcpColorStatus status = computeCameraNeutral(white_balance, pre_mul,
                                                 cam_wb_matrix, neutral);
    if (status != DcpColorStatus::Ok) {
        return status;
    }

    // ART: wbtemp = white_balance.getTemp(), white_xy = neutralToXy(...).
    std::array<double, 2> white_xy{};
    status = neutralToXy(metadata, neutral, preferred_illuminant,
                         white_balance.temperature, white_xy);
    if (status != DcpColorStatus::Ok) {
        return status;
    }

    bool has_fwd_1 =
        use_forward_matrix && metadata.forward_matrix_1.has_value();
    bool has_fwd_2 =
        use_forward_matrix && metadata.forward_matrix_2.has_value();
    bool has_col_1 = true;
    bool has_col_2 = secondIlluminantActive(metadata);

    if (preferred_illuminant == 1) {
        if (has_fwd_1) {
            has_fwd_2 = false;
        }
        if (has_col_1) {
            has_col_2 = false;
        }
    } else if (preferred_illuminant == 2) {
        if (has_fwd_2) {
            has_fwd_1 = false;
        }
        if (has_col_2) {
            has_col_1 = false;
        }
    }

    // Only matrices that survive the preferred-illuminant filtering are
    // inspected; unused optional metadata (e.g. a ForwardMatrix when
    // use_forward_matrix is false) is ignored, as in ART.
    ColorMatrix3 forward_matrix_1{};
    ColorMatrix3 forward_matrix_2{};
    if (has_fwd_1) {
        forward_matrix_1 = toColorMatrix(*metadata.forward_matrix_1);
        if (!finite(forward_matrix_1)) {
            return DcpColorStatus::InvalidInput;
        }
    }
    if (has_fwd_2) {
        forward_matrix_2 = toColorMatrix(*metadata.forward_matrix_2);
        if (!finite(forward_matrix_2)) {
            return DcpColorStatus::InvalidInput;
        }
    }

    const ColorMatrix3 color_matrix_1 = toColorMatrix(metadata.color_matrix_1);
    ColorMatrix3 color_matrix_2{};
    if (has_col_2) {
        color_matrix_2 = effectiveColorMatrix2(metadata);
        if (!finite(color_matrix_2)) {
            return DcpColorStatus::InvalidInput;
        }
    }

    // Mix if we have two matrices (colour and/or forward).
    double mix = 1.0;
    const double wbtemp = white_balance.temperature;
    if ((has_col_1 && has_col_2) || (has_fwd_1 && has_fwd_2)) {
        const double temperature_1 = metadata.temperature_1;
        const double temperature_2 = metadata.temperature_2;
        if (!illuminantTemperaturesUsable(temperature_1, temperature_2)) {
            return DcpColorStatus::InvalidInterpolation;
        }
        if (!temperatureMixFactor(temperature_1, temperature_2, wbtemp,
                                  mix)) {
            return DcpColorStatus::InvalidInterpolation;
        }
    }

    // Select/interpolate the ColorMatrix.
    ColorMatrix3 color_matrix{};
    if (has_col_1 && has_col_2) {
        if (mix >= 1.0) {
            color_matrix = color_matrix_1;
        } else if (mix <= 0.0) {
            color_matrix = color_matrix_2;
        } else {
            color_matrix =
                mix3x3(color_matrix_1, mix, color_matrix_2, 1.0 - mix);
        }
    } else if (has_col_1) {
        color_matrix = color_matrix_1;
    } else {
        color_matrix = color_matrix_2;
    }

    const ColorTriple white_xyz = xyToXyz(white_xy);

    // cam_xyz maps XYZ D50 -> camera RGB (ART's comment: "PCS to Camera").
    ColorMatrix3 cam_xyz{};
    if (has_fwd_1 || has_fwd_2) {
        // Always prefer ForwardMatrix to ColorMatrix (ART).
        ColorMatrix3 fwd{};
        if (has_fwd_1 && has_fwd_2) {
            if (mix >= 1.0) {
                fwd = forward_matrix_1;
            } else if (mix <= 0.0) {
                fwd = forward_matrix_2;
            } else {
                fwd = mix3x3(forward_matrix_1, mix, forward_matrix_2,
                             1.0 - mix);
            }
        } else if (has_fwd_1) {
            fwd = forward_matrix_1;
        } else {
            fwd = forward_matrix_2;
        }

        // Adapted from dng_color_spec::SetWhiteXY.
        const ColorTriple camera_white = multiply3x3v3(color_matrix, white_xyz);
        const ColorMatrix3 white_diag = {
            {ColorTriple{camera_white[0], 0.0, 0.0},
             ColorTriple{0.0, camera_white[1], 0.0},
             ColorTriple{0.0, 0.0, camera_white[2]}}};
        ColorMatrix3 white_diag_inverse{};
        if (!invert3x3(white_diag, white_diag_inverse)) {
            return DcpColorStatus::SingularMatrix;
        }
        const ColorMatrix3 product = multiply3x3(fwd, white_diag_inverse);
        if (!invert3x3(product, cam_xyz)) {
            return DcpColorStatus::SingularMatrix;
        }
    } else {
        constexpr ColorTriple white_d50 = {0.3457, 0.3585, 0.2958}; // D50
        cam_xyz = multiply3x3(color_matrix,
                              mapWhiteMatrix(white_d50, white_xyz));
    }

    // Convert cam_xyz (XYZ D50 -> camera RGB) to camera_to_xyz (camera RGB ->
    // XYZ D50), ART's "mXYZCAM", through the xyz_sRGB round trip.
    ColorMatrix3 cam_rgb = {};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            for (int k = 0; k < 3; ++k) {
                cam_rgb[i][j] += cam_xyz[i][k] *
                                 static_cast<double>(xyz_sRGB[k][j]);
            }
        }
    }

    // Normalise cam_rgb so that cam_rgb * (1,1,1) is (1,1,1) (ART comment).
    // ART divides by num unconditionally. A non-finite row sum or row scale
    // (overflow from finite-but-huge operands) is an InvalidInput overflow,
    // not a singular matrix; a finite but numerically zero row sum is
    // reported as SingularMatrix instead of producing inf/NaN or an
    // ill-conditioned row.
    for (int i = 0; i < 3; ++i) {
        double num = 0.0;
        double scale = 0.0;
        for (int j = 0; j < 3; ++j) {
            num += cam_rgb[i][j];
            scale = std::max(scale, std::fabs(cam_rgb[i][j]));
        }
        if (!std::isfinite(num) || !std::isfinite(scale)) {
            return DcpColorStatus::InvalidInput;
        }
        if (!(std::fabs(num) > kRowSumRelativeEpsilon * scale)) {
            return DcpColorStatus::SingularMatrix;
        }
        for (int j = 0; j < 3; ++j) {
            cam_rgb[i][j] /= num;
        }
    }

    // RawImageSource::inverse33 arithmetic (ART rawimagesource.cc), with an
    // explicit determinant guard instead of dividing by zero.
    const double nom =
        (cam_rgb[0][2] * cam_rgb[1][1] * cam_rgb[2][0] -
         cam_rgb[0][1] * cam_rgb[1][2] * cam_rgb[2][0] -
         cam_rgb[0][2] * cam_rgb[1][0] * cam_rgb[2][1] +
         cam_rgb[0][0] * cam_rgb[1][2] * cam_rgb[2][1] +
         cam_rgb[0][1] * cam_rgb[1][0] * cam_rgb[2][2] -
         cam_rgb[0][0] * cam_rgb[1][1] * cam_rgb[2][2]);
    // A non-finite determinant from finite overflow stays classified as
    // SingularMatrix ("non-finite determinant"), as documented in the header.
    if (!std::isfinite(nom) || std::fabs(nom) < kDetEpsilon) {
        return DcpColorStatus::SingularMatrix;
    }

    ColorMatrix3 rgb_cam{};
    rgb_cam[0][0] =
        (cam_rgb[1][2] * cam_rgb[2][1] - cam_rgb[1][1] * cam_rgb[2][2]) / nom;
    rgb_cam[0][1] =
        -(cam_rgb[0][2] * cam_rgb[2][1] - cam_rgb[0][1] * cam_rgb[2][2]) / nom;
    rgb_cam[0][2] =
        (cam_rgb[0][2] * cam_rgb[1][1] - cam_rgb[0][1] * cam_rgb[1][2]) / nom;
    rgb_cam[1][0] =
        -(cam_rgb[1][2] * cam_rgb[2][0] - cam_rgb[1][0] * cam_rgb[2][2]) / nom;
    rgb_cam[1][1] =
        (cam_rgb[0][2] * cam_rgb[2][0] - cam_rgb[0][0] * cam_rgb[2][2]) / nom;
    rgb_cam[1][2] =
        -(cam_rgb[0][2] * cam_rgb[1][0] - cam_rgb[0][0] * cam_rgb[1][2]) / nom;
    rgb_cam[2][0] =
        (cam_rgb[1][1] * cam_rgb[2][0] - cam_rgb[1][0] * cam_rgb[2][1]) / nom;
    rgb_cam[2][1] =
        -(cam_rgb[0][1] * cam_rgb[2][0] - cam_rgb[0][0] * cam_rgb[2][1]) / nom;
    rgb_cam[2][2] =
        (cam_rgb[0][1] * cam_rgb[1][0] - cam_rgb[0][0] * cam_rgb[1][1]) / nom;
    if (!finite(rgb_cam)) {
        return DcpColorStatus::InvalidInput;
    }

    ColorMatrix3 res = {};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) {
            for (int k = 0; k < 3; ++k) {
                res[i][j] += static_cast<double>(xyz_sRGB[i][k]) *
                             rgb_cam[k][j];
            }
        }
    }
    if (!finite(res)) {
        return DcpColorStatus::InvalidInput;
    }

    out.camera_to_xyz = res;
    out.neutral = neutral;
    out.white_xy = white_xy;
    return DcpColorStatus::Ok;
}

} // namespace dcp
} // namespace captraw
