// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) at commit
// 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b: src/engine/ipsoftlight.cc,
// src/engine/color.cc, src/engine/color.h, src/engine/LUT.h and
// src/engine/rt_math.h. See include/captraw/softlight.hpp for the summary.
#include "captraw/softlight.hpp"

#include <cmath>
#include <cstddef>
#include <limits>
#include <new>
#include <stdexcept>
#include <vector>

namespace captraw {
namespace softlight {
namespace {

constexpr std::size_t kTableSize = 65536u;
constexpr int kMaxIndex = 65534;
constexpr int kUpperIndex = 65535;

// ART Color::gamma2 / igamma2 (double arithmetic, sRGBGammaCurve = 2.4).
double gamma2(double x) noexcept {
    return x <= 0.003040 ? x * 12.92310
                         : 1.055 * std::exp(std::log(x) / 2.4) - 0.055;
}

double igamma2(double x) noexcept {
    return x <= 0.039286 ? x / 12.92310
                         : std::exp(std::log((x + 0.055) / 1.055) * 2.4);
}

// LUTf::operator[](float) with flags == 0: no clipping of the result; indexes
// are clamped to [0, kMaxIndex] and the result is linearly interpolated (or
// extrapolated) from data[index] and data[index+1].
float lookupUnclipped(const std::vector<float>& table, float index) noexcept {
    int idx = 0;
    if (index < 0.0f || !(index == index)) {
        idx = 0;
    } else if (index > static_cast<float>(kMaxIndex)) {
        idx = kMaxIndex;
    } else {
        idx = static_cast<int>(index);
    }
    const float diff = index - static_cast<float>(idx);
    const float p1 = table[static_cast<std::size_t>(idx)];
    const float p2 = table[static_cast<std::size_t>(idx) + 1u] - p1;
    return p1 + p2 * diff;
}

// LUTf::operator[](float) with LUT_CLIP_BELOW | LUT_CLIP_ABOVE (the default
// used by the per-call output curve in softLight).
float lookupClipped(const std::vector<float>& table, float index) noexcept {
    if (index < 0.0f || !(index == index)) {
        return table[0];
    }
    if (index > static_cast<float>(kMaxIndex)) {
        return table[static_cast<std::size_t>(kUpperIndex)];
    }
    const int idx = static_cast<int>(index);
    const float diff = index - static_cast<float>(idx);
    const float p1 = table[static_cast<std::size_t>(idx)];
    const float p2 = table[static_cast<std::size_t>(idx) + 1u] - p1;
    return p1 + p2 * diff;
}

// ART sl(): Pegtop's soft-light formula in sRGB-encoded space, then linear
// interpolation with the original value at blend.
float softLightValue(float blend, const std::vector<float>& encode,
                     const std::vector<float>& decode, float x) noexcept {
    float v = lookupUnclipped(encode, x) / kArtMaxValue;
    const float v2 = v * v;
    const float v22 = v2 * 2.0f;
    v = v2 + v22 - v22 * v;
    const float low = lookupUnclipped(decode, v * kArtMaxValue);
    return blend * low + (1.0f - blend) * x;
}

} // namespace

SoftLightCurve::SoftLightCurve(float strength) : strength_(strength) {
    if (!std::isfinite(strength) || strength < 0.0f || strength > 100.0f) {
        throw std::invalid_argument(
            "soft-light strength must be finite and in [0, 100]");
    }
    if (strength == 0.0f) {
        return;
    }

    std::vector<float> encode(kTableSize);
    std::vector<float> decode(kTableSize);
    for (std::size_t index = 0u; index < kTableSize; ++index) {
        const double x = static_cast<double>(index) / 65535.0;
        encode[index] = static_cast<float>(gamma2(x)) * kArtMaxValue;
        decode[index] = static_cast<float>(igamma2(x)) * kArtMaxValue;
    }
    const float blend = strength / 100.0f;
    curve_.resize(kTableSize);
    for (std::size_t index = 0u; index < kTableSize; ++index) {
        curve_[index] = softLightValue(blend, encode, decode,
                                       static_cast<float>(index));
    }
}

SoftLightStatus SoftLightCurve::apply(float* interleaved_rgb,
                                      std::size_t pixel_count) const noexcept {
    if (pixel_count > std::numeric_limits<std::size_t>::max() / 3u) {
        return SoftLightStatus::InvalidArgument;
    }
    if (pixel_count != 0u && interleaved_rgb == nullptr) {
        return SoftLightStatus::InvalidArgument;
    }
    if (pixel_count == 0u || curve_.empty()) {
        return SoftLightStatus::Ok;
    }
    const std::size_t value_count = pixel_count * 3u;
    for (std::size_t index = 0u; index < value_count; ++index) {
        float& value = interleaved_rgb[index];
        if (value <= kArtMaxValue) {
            value = lookupClipped(curve_, value);
        }
    }
    return SoftLightStatus::Ok;
}

SoftLightStatus applyRgb(float* interleaved_rgb, std::size_t pixel_count,
                         float strength) noexcept {
    if (pixel_count > std::numeric_limits<std::size_t>::max() / 3u) {
        return SoftLightStatus::InvalidArgument;
    }
    if (pixel_count != 0u && interleaved_rgb == nullptr) {
        return SoftLightStatus::InvalidArgument;
    }
    if (!std::isfinite(strength) || strength < 0.0f || strength > 100.0f) {
        return SoftLightStatus::InvalidArgument;
    }
    if (pixel_count == 0u || strength == 0.0f) {
        return SoftLightStatus::Ok;
    }
    try {
        const SoftLightCurve curve(strength);
        return curve.apply(interleaved_rgb, pixel_count);
    } catch (const std::bad_alloc&) {
        return SoftLightStatus::AllocationFailed;
    }
}

} // namespace softlight
} // namespace captraw
