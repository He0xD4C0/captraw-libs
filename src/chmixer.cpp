// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2019 Alberto Griggio <alberto.griggio@gmail.com>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART at commit 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b:
// src/engine/ipchmixer.cc (get_mixer_matrix, channelMixer),
// src/engine/coord.h + coord.cc (CoordD/PolarCoord), src/engine/linalgebra.h
// (Mat33/Vec3f, inverse, dot_product), src/engine/rt_math.h (RT_PI).
// This standalone rewrite is distributed under GPL-3.0-or-later; see the
// header for the retained upstream notice and summary of changes.
#include "captraw/chmixer.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace captraw {
namespace chmixer {

namespace {

constexpr int kMinCoefficient = -5000;
constexpr int kMaxCoefficient = 5000;
constexpr int kMinTweak = -100;
constexpr int kMaxTweak = 100;
constexpr double kPi = 3.14159265358979323846;

struct Vec3f {
    float v[3] = {};
};

bool finiteMatrix(const Matrix3f& matrix) noexcept {
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            if (!std::isfinite(matrix.m[row][column])) return false;
        }
    }
    return true;
}

struct Mat33f {
    float m[3][3] = {};
};

bool finiteMat33(const Mat33f& matrix) noexcept {
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            if (!std::isfinite(matrix.m[row][column])) return false;
        }
    }
    return true;
}

Mat33f inverse(const Mat33f& m) noexcept {
    const float res00 = m.m[1][1] * m.m[2][2] - m.m[2][1] * m.m[1][2];
    const float res10 = m.m[2][0] * m.m[1][2] - m.m[1][0] * m.m[2][2];
    const float res20 = m.m[1][0] * m.m[2][1] - m.m[2][0] * m.m[1][1];
    const float det =
        m.m[0][0] * res00 + m.m[0][1] * res10 + m.m[0][2] * res20;
    Mat33f out{};
    if (std::abs(det) >= 1.0e-10) {
        out.m[0][0] = res00 / det;
        out.m[0][1] = (m.m[2][1] * m.m[0][2] - m.m[0][1] * m.m[2][2]) / det;
        out.m[0][2] = (m.m[0][1] * m.m[1][2] - m.m[1][1] * m.m[0][2]) / det;
        out.m[1][0] = res10 / det;
        out.m[1][1] = (m.m[0][0] * m.m[2][2] - m.m[2][0] * m.m[0][2]) / det;
        out.m[1][2] = (m.m[1][0] * m.m[0][2] - m.m[0][0] * m.m[1][2]) / det;
        out.m[2][0] = res20 / det;
        out.m[2][1] = (m.m[2][0] * m.m[0][1] - m.m[0][0] * m.m[2][1]) / det;
        out.m[2][2] = (m.m[0][0] * m.m[1][1] - m.m[1][0] * m.m[0][1]) / det;
    }
    return out;
}

Vec3f dot(const Mat33f& a, const Vec3f& b) noexcept {
    Vec3f res{};
    for (int row = 0; row < 3; ++row) {
        res.v[row] = 0.f;
        for (int k = 0; k < 3; ++k) {
            res.v[row] += a.m[row][k] * b.v[k];
        }
    }
    return res;
}

Mat33f dot(const Mat33f& a, const Mat33f& b) noexcept {
    Mat33f res{};
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            res.m[row][column] = 0.f;
            for (int k = 0; k < 3; ++k) {
                res.m[row][column] += a.m[row][k] * b.m[k][column];
            }
        }
    }
    return res;
}

Vec3f rgbToXy(const Matrix3f& rgbToXyz, const Vec3f& rgb,
              const Vec3f& white) noexcept {
    Vec3f xyz{};
    for (int row = 0; row < 3; ++row) {
        float value = 0.f;
        for (int k = 0; k < 3; ++k) {
            value += rgbToXyz.m[row][k] * rgb.v[k];
        }
        xyz.v[row] = value;
    }
    const float sum = xyz.v[0] + xyz.v[1] + xyz.v[2];
    if (!std::isfinite(sum) || sum == 0.f) return white;
    const float x = xyz.v[0] / sum;
    const float y = xyz.v[1] / sum;
    Vec3f out{};
    out.v[0] = x;
    out.v[1] = y;
    out.v[2] = 1.f - x - y;
    return out;
}

// ART get_mixer_matrix::get_matrix: build a matrix whose columns are the
// primary xyY chromaticities, normalize it to the white point and return it.
Mat33f primaryMatrix(const Vec3f& r, const Vec3f& g, const Vec3f& b,
                     const Vec3f& white) noexcept {
    Mat33f m{};
    for (int row = 0; row < 3; ++row) {
        m.m[row][0] = r.v[row];
        m.m[row][1] = g.v[row];
        m.m[row][2] = b.v[row];
    }
    const Mat33f mi = inverse(m);
    const Vec3f kr = dot(mi, white);
    Mat33f out{};
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            out.m[row][column] = m.m[row][column] * kr.v[column];
        }
    }
    return out;
}

// ART get_mixer_matrix::tweak: rotate and scale one primary around D65 in
// xy chromaticity using PolarCoord/CoordD double conversions.
Vec3f tweakPrimary(const Vec3f& primary, int hue, int sat, float hueRange,
                   float satRange, float whiteX, float whiteY) noexcept {
    const float x = primary.v[0];
    const float y = primary.v[1];
    const double offsetX = static_cast<double>(x) - static_cast<double>(whiteX);
    const double offsetY = static_cast<double>(y) - static_cast<double>(whiteY);
    const double radius = std::sqrt(offsetX * offsetX + offsetY * offsetY);
    const double angle = std::atan2(offsetY, offsetX) * 180.0 / kPi;
    const float dh = static_cast<float>(hue) / 100.f * 360.f * hueRange;
    const float ds =
        1.f + (static_cast<float>(sat) / 100.f * satRange);
    const double tweakedRadius = radius * static_cast<double>(ds);
    const double tweakedAngle = angle + static_cast<double>(dh);
    const double radians = tweakedAngle / 180.0 * kPi;
    const double dx = tweakedRadius * std::cos(radians) +
                      static_cast<double>(whiteX);
    const double dy = tweakedRadius * std::sin(radians) +
                      static_cast<double>(whiteY);
    Vec3f out{};
    out.v[0] = static_cast<float>(dx);
    out.v[1] = static_cast<float>(dy);
    out.v[2] = static_cast<float>(1.0 - dx - dy);
    return out;
}

bool inRange(int value, int minimum, int maximum) noexcept {
    return value >= minimum && value <= maximum;
}

bool validTriple(const int values[3], int minimum, int maximum) noexcept {
    return inRange(values[0], minimum, maximum) &&
           inRange(values[1], minimum, maximum) &&
           inRange(values[2], minimum, maximum);
}

void assignMatrix(const Mat33f& source, Matrix3f& destination) noexcept {
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            destination.m[row][column] = source.m[row][column];
        }
    }
}

}  // namespace

const char* channelMixerStatusMessage(ChannelMixerStatus status) noexcept {
    switch (status) {
        case ChannelMixerStatus::Ok:
            return "ok";
        case ChannelMixerStatus::InvalidArgument:
            return "invalid channel mixer parameters or non-finite matrix";
        default:
            return "unknown channel mixer status";
    }
}

bool isValidChannelMixerParams(const ChannelMixerParams& params) noexcept {
    if (params.mode != ChannelMixerMode::RgbMatrix &&
        params.mode != ChannelMixerMode::PrimariesChroma) {
        return false;
    }
    return validTriple(params.red, kMinCoefficient, kMaxCoefficient) &&
           validTriple(params.green, kMinCoefficient, kMaxCoefficient) &&
           validTriple(params.blue, kMinCoefficient, kMaxCoefficient) &&
           validTriple(params.hueTweak, kMinTweak, kMaxTweak) &&
           validTriple(params.satTweak, kMinTweak, kMaxTweak);
}

ChannelMixerStatus buildChannelMixerMatrix(
    const Matrix3f& rgbToXyz,
    const ChannelMixerParams& params,
    Matrix3f& out) noexcept {
    if (!isValidChannelMixerParams(params)) {
        return ChannelMixerStatus::InvalidArgument;
    }
    Matrix3f result{};
    if (params.mode == ChannelMixerMode::RgbMatrix) {
        for (int column = 0; column < 3; ++column) {
            result.m[0][column] = static_cast<float>(params.red[column]) / 1000.f;
            result.m[1][column] = static_cast<float>(params.green[column]) / 1000.f;
            result.m[2][column] = static_cast<float>(params.blue[column]) / 1000.f;
        }
        out = result;
        return ChannelMixerStatus::Ok;
    }

    if (!finiteMatrix(rgbToXyz)) {
        return ChannelMixerStatus::InvalidArgument;
    }
    constexpr float kWhiteX = 0.3127f;
    constexpr float kWhiteY = 0.3290f;
    Vec3f white{};
    white.v[0] = kWhiteX;
    white.v[1] = kWhiteY;
    white.v[2] = 1.f - kWhiteX - kWhiteY;

    Vec3f red{};
    red.v[0] = 1.f;
    Vec3f green{};
    green.v[1] = 1.f;
    Vec3f blue{};
    blue.v[2] = 1.f;

    const Vec3f rxy = rgbToXy(rgbToXyz, red, white);
    const Vec3f gxy = rgbToXy(rgbToXyz, green, white);
    const Vec3f bxy = rgbToXy(rgbToXyz, blue, white);
    const Mat33f m = primaryMatrix(rxy, gxy, bxy, white);
    const Mat33f n = primaryMatrix(
        tweakPrimary(rxy, params.hueTweak[0], params.satTweak[0],
                     0.075f, 0.3f, kWhiteX, kWhiteY),
        tweakPrimary(gxy, params.hueTweak[1], params.satTweak[1],
                     0.1f, 0.5f, kWhiteX, kWhiteY),
        tweakPrimary(bxy, params.hueTweak[2], params.satTweak[2],
                     0.075f, 0.5f, kWhiteX, kWhiteY),
        white);
    const Mat33f minv = inverse(m);
    if (!(minv.m[1][1] != 0.f)) {
        for (int index = 0; index < 3; ++index) {
            result.m[index][index] = 1.f;
        }
        out = result;
        return ChannelMixerStatus::Ok;
    }
    const Mat33f res = dot(n, minv);
    if (!finiteMat33(res)) {
        return ChannelMixerStatus::InvalidArgument;
    }
    assignMatrix(res, result);
    out = result;
    return ChannelMixerStatus::Ok;
}

void applyChannelMixerRgb(const Matrix3f& matrix,
                          float& r, float& g, float& b) noexcept {
    const float sourceR = r;
    const float sourceG = g;
    const float sourceB = b;
    const float redMix = sourceR * matrix.m[0][0] +
                         sourceG * matrix.m[0][1] +
                         sourceB * matrix.m[0][2];
    const float greenMix = sourceR * matrix.m[1][0] +
                           sourceG * matrix.m[1][1] +
                           sourceB * matrix.m[1][2];
    const float blueMix = sourceR * matrix.m[2][0] +
                          sourceG * matrix.m[2][1] +
                          sourceB * matrix.m[2][2];
    r = std::max(redMix, 0.f);
    g = std::max(greenMix, 0.f);
    b = std::max(blueMix, 0.f);
}

}  // namespace chmixer
}  // namespace captraw
