// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/d3d11.hpp"
#include <cstdint>
#include <cstdio>

int main() {
    using S = captraw::d3d11::Status;
    const float in[4] = {100.0f, 200.0f, 300.0f, 1.0f};
    float out[4] = {777.0f, 777.0f, 777.0f, 777.0f};
    const captraw::sat::Settings settings{50.0f, 20.0f};
    if (captraw::d3d11::saturationRgbaf32(nullptr, out, 1u, settings) != S::InvalidArgument) return 1;
    if (captraw::d3d11::saturationRgbaf32(in, out, 0u, settings) != S::InvalidArgument) return 2;
    if (captraw::d3d11::saturationRgbaf32(in, out, 1u, settings) != S::UnsupportedPlatform) return 3;
    if (out[0] != 777.0f) return 4;
    const float identity[8] = {-5.0f, 0.0f, 1.0f / 131072.0f, -300.0f,
                               7.0f, 8.0f, 0.0f, 2.0f};
    float identityOut[8] = {};
    if (captraw::d3d11::saturationRgbaf32(identity, identityOut, 2u,
                                          {0.0f, 0.0f}) != S::Ok) return 7;
    for (int i = 0; i < 8; ++i) {
        if (identityOut[i] != identity[i]) return 8;
    }
    int calls = 0;
    auto cancel = [](void* data) -> std::int32_t {
        ++*static_cast<int*>(data);
        return 1;
    };
    if (captraw::d3d11::saturationRgbaf32Ex(in, out, 1u, settings, 0u,
                                             cancel, &calls) != S::Cancelled) return 5;
    if (calls != 1 || out[0] != 777.0f) return 6;
    std::printf("captraw_d3d11_saturation_stub_smoke: ok\n");
    return 0;
}
