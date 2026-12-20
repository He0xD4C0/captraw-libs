// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2019 Alberto Griggio <alberto.griggio@gmail.com>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) src/engine/ipsaturation.cc and
// src/engine/color.h at commit 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b.
// See saturation.hpp for the retained arithmetic and deliberate std::pow
// substitution for ART pow_F / ICCStore removal.

#include "captraw/saturation.hpp"

#include <algorithm>
#include <cmath>

namespace captraw::sat {
namespace {

constexpr float kMaxChannel = 65535.0f;
constexpr float kNoise = 1.0f / 65536.0f;

float applyVibrance(float x, float factor) noexcept {
    const float ax = std::abs(x / kMaxChannel);
    if (ax > kNoise) {
        const float sign = static_cast<float>((0.0f < x) - (x < 0.0f));
        return sign * std::pow(ax, factor) * kMaxChannel;
    }
    return x;
}

}  // namespace

const char* statusMessage(Status status) noexcept {
    switch (status) {
    case Status::Ok:
        return "Ok";
    case Status::InvalidArgument:
        return "InvalidArgument";
    }
    return "InvalidArgument";
}

Status apply(float& r, float& g, float& b,
             const std::array<float, 3>& luminanceRow,
             const Settings& settings) noexcept {
    if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b) ||
        !std::isfinite(luminanceRow[0]) ||
        !std::isfinite(luminanceRow[1]) ||
        !std::isfinite(luminanceRow[2]) ||
        !std::isfinite(settings.saturation) ||
        !std::isfinite(settings.vibrance)) {
        return Status::InvalidArgument;
    }
    if (settings.saturation == 0.0f && settings.vibrance == 0.0f) {
        return Status::Ok;
    }
    const float saturation = 1.0f + settings.saturation / 100.0f;
    const float vibrance = 1.0f - settings.vibrance / 1000.0f;
    const bool useVibrance = settings.vibrance != 0.0f;
    const float l =
        r * luminanceRow[0] + g * luminanceRow[1] + b * luminanceRow[2];
    float rl = r - l;
    float gl = g - l;
    float bl = b - l;
    if (useVibrance) {
        rl = applyVibrance(rl, vibrance);
        gl = applyVibrance(gl, vibrance);
        bl = applyVibrance(bl, vibrance);
    }
    const float nr = l + saturation * rl;
    const float ng = l + saturation * gl;
    const float nb = l + saturation * bl;
    r = std::max(nr, kNoise);
    g = std::max(ng, kNoise);
    b = std::max(nb, kNoise);
    return Status::Ok;
}

}  // namespace captraw::sat
