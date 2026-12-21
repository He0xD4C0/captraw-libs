// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/d3d11.hpp"
#include "captraw/saturation.hpp"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

int main() {
    constexpr std::uint32_t count = 4097u;
    std::vector<float> in(count * 4u), out(count * 4u, 12345.0f), ref;
    for (std::uint32_t i = 0; i < count; ++i) {
        const int raw = static_cast<int>((i * 37u + 11u) % 4001u) - 1000;
        in[i * 4u] = static_cast<float>(raw) * 16.0f;
        in[i * 4u + 1] = static_cast<float>(i % 65536u);
        in[i * 4u + 2] = static_cast<float>((i * 13u) % 65536u);
        in[i * 4u + 3] = 0.25f + static_cast<float>(i % 7u);
    }
    ref = in;
    const captraw::sat::Settings settings{50.0f, 20.0f};
    for (std::uint32_t i = 0; i < count; ++i) {
        if (captraw::sat::apply(ref[i * 4u], ref[i * 4u + 1],
                                ref[i * 4u + 2],
                                captraw::sat::kSrgbDefaultLuminance,
                                settings) != captraw::sat::Status::Ok) return 9;
    }
    using S = captraw::d3d11::Status;
    if (captraw::d3d11::saturationRgbaf32(nullptr, out.data(), count, settings) != S::InvalidArgument) return 1;
    if (captraw::d3d11::saturationRgbaf32(in.data(), out.data(), 0u, settings) != S::InvalidArgument) return 2;
    if (captraw::d3d11::saturationRgbaf32(in.data(), in.data() + 1, count - 1u, settings) != S::InvalidArgument) return 3;
    if (captraw::d3d11::saturationRgbaf32(in.data(), out.data(), count,
            {std::numeric_limits<float>::quiet_NaN(), 20.0f}) != S::InvalidArgument) return 4;
    if (captraw::d3d11::saturationRgbaf32(in.data(), out.data(), count, settings) != S::Ok) return 5;
    int bad = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (out[i * 4u + 3] != ref[i * 4u + 3]) return 6;
        for (std::uint32_t c = 0; c < 3u; ++c) {
            const float a = out[i * 4u + c], e = ref[i * 4u + c];
            if (!std::isfinite(a) || std::fabs(a - e) > 0.25f) ++bad;
        }
    }
    std::printf("captraw_d3d11_saturation_provider_smoke: pixels=%u bad=%d\n", count, bad);
    return bad == 0 ? 0 : 7;
}
