// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/d3d11.hpp"
#include "captraw/chmixer.hpp"
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <chrono>
#include <thread>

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
    bool usedGpu = true;
    float fallbackOut[4] = {777.0f, 777.0f, 777.0f, 777.0f};
    if (captraw::d3d11::saturationRgbaf32WithFallback(
            in, fallbackOut, 1u, settings, captraw::sat::kSrgbDefaultLuminance,
            0u, nullptr, nullptr, &usedGpu) != S::Ok || usedGpu) return 9;
    float rr = in[0], rg = in[1], rb = in[2];
    if (captraw::sat::apply(rr, rg, rb, captraw::sat::kSrgbDefaultLuminance,
                            settings) != captraw::sat::Status::Ok ||
        fallbackOut[0] != rr || fallbackOut[1] != rg || fallbackOut[2] != rb ||
        fallbackOut[3] != in[3]) return 10;
    usedGpu = true;
    if (captraw::d3d11::exposureRgbaf32WithFallback(
            in, fallbackOut, 1u, 1.0f, 0u, nullptr, nullptr, &usedGpu) != S::Ok ||
        usedGpu || fallbackOut[0] != in[0] * 2.0f ||
        fallbackOut[1] != in[1] * 2.0f || fallbackOut[2] != in[2] * 2.0f ||
        fallbackOut[3] != in[3]) return 11;
    for (float &value : fallbackOut) value = 777.0f;
    calls = 0;
    usedGpu = true;
    if (captraw::d3d11::saturationRgbaf32WithFallback(
            in, fallbackOut, 1u, settings, captraw::sat::kSrgbDefaultLuminance,
            0u, cancel, &calls, &usedGpu) != S::Cancelled ||
        usedGpu || calls != 1 || fallbackOut[0] != 777.0f) return 12;
    usedGpu = true;
    if (captraw::d3d11::exposureRgbaf32WithFallback(
            in, fallbackOut, 1u, 16.1f, 0u, nullptr, nullptr, &usedGpu) !=
            S::InvalidArgument || usedGpu || fallbackOut[0] != 777.0f) return 13;
    usedGpu = true;
    if (captraw::d3d11::saturationExposureWithFallback(
            in, fallbackOut, 1u, settings, captraw::sat::kSrgbDefaultLuminance,
            1.0f, 0u, nullptr, nullptr, &usedGpu) != S::Ok || usedGpu ||
        fallbackOut[0] != rr * 2.0f || fallbackOut[1] != rg * 2.0f ||
        fallbackOut[2] != rb * 2.0f || fallbackOut[3] != in[3]) return 14;
    for (float &value : fallbackOut) value = 777.0f;
    calls = 0; usedGpu = true;
    if (captraw::d3d11::saturationExposureWithFallback(
            in, fallbackOut, 1u, settings, captraw::sat::kSrgbDefaultLuminance,
            1.0f, 0u, cancel, &calls, &usedGpu) != S::Cancelled ||
        usedGpu || calls != 1 || fallbackOut[0] != 777.0f) return 15;
    const float identityMatrix[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float mixIn[4] = {-100.0f, 200.0f, -300.0f, 1.0f};
    usedGpu = true;
    if (captraw::d3d11::chmixerRgbaf32WithFallback(
            identityMatrix, mixIn, fallbackOut, 1u, 0u, nullptr, nullptr,
            &usedGpu) != S::Ok || usedGpu || fallbackOut[0] != 0.0f ||
        fallbackOut[1] != 200.0f || fallbackOut[2] != 0.0f ||
        fallbackOut[3] != 1.0f) return 16;
    for (float &value : fallbackOut) value = 777.0f;
    calls = 0; usedGpu = true;
    if (captraw::d3d11::chmixerRgbaf32WithFallback(
            identityMatrix, mixIn, fallbackOut, 1u, 0u, cancel, &calls,
            &usedGpu) != S::Cancelled || usedGpu || calls != 1 ||
        fallbackOut[0] != 777.0f) return 17;
    const float badMatrix[9] = {1, 0, 0, 0, std::numeric_limits<float>::quiet_NaN(), 0, 0, 0, 1};
    usedGpu = true;
    if (captraw::d3d11::chmixerRgbaf32WithFallback(
            badMatrix, mixIn, fallbackOut, 1u, 0u, nullptr, nullptr,
            &usedGpu) != S::InvalidArgument || usedGpu || fallbackOut[0] != 777.0f) return 18;
    const float chainMatrix[9] = {0.5f, 0.25f, 0.25f, 0.25f, 0.5f, 0.25f, 0.25f, 0.25f, 0.5f};
    usedGpu = true;
    if (captraw::d3d11::saturationChmixerWithFallback(
            in, fallbackOut, 1u, settings, captraw::sat::kSrgbDefaultLuminance,
            chainMatrix, 0u, nullptr, nullptr, &usedGpu) != S::Ok ||
        usedGpu) return 19;
    captraw::chmixer::Matrix3f chainM{};
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) chainM.m[r][c] = chainMatrix[r * 3 + c];
    float er = rr, eg = rg, eb = rb;
    captraw::chmixer::applyChannelMixerRgb(chainM, er, eg, eb);
    if (fallbackOut[0] != er || fallbackOut[1] != eg || fallbackOut[2] != eb ||
        fallbackOut[3] != in[3]) return 20;
    usedGpu = true;
    if (captraw::d3d11::saturationChmixerWithFallback(
            in, fallbackOut, 1u, settings, captraw::sat::kSrgbDefaultLuminance,
            badMatrix, 0u, nullptr, nullptr, &usedGpu) != S::InvalidArgument ||
        usedGpu || fallbackOut[0] != er) return 21;
    auto slowCancel = [](void*) -> std::int32_t {
        std::this_thread::sleep_for(std::chrono::milliseconds(5)); return 0;
    };
    for (float &value : fallbackOut) value = 777.0f;
    usedGpu = true;
    if (captraw::d3d11::chmixerRgbaf32WithFallback(
            identityMatrix, mixIn, fallbackOut, 1u, 1u, slowCancel, nullptr,
            &usedGpu) != S::Timeout || usedGpu || fallbackOut[0] != 777.0f) return 22;
    usedGpu = true;
    if (captraw::d3d11::saturationChmixerWithFallback(
            in, fallbackOut, 1u, settings, captraw::sat::kSrgbDefaultLuminance,
            chainMatrix, 1u, slowCancel, nullptr, &usedGpu) != S::Timeout ||
        usedGpu || fallbackOut[0] != 777.0f) return 23;
    usedGpu = true;
    if (captraw::d3d11::saturationChmixerExposureWithFallback(
            in, fallbackOut, 1u, settings, captraw::sat::kSrgbDefaultLuminance,
            chainMatrix, 1.0f, 0u, nullptr, nullptr, &usedGpu) != S::Ok ||
        usedGpu) return 24;
    const float er2 = static_cast<float>(static_cast<double>(er) * 2.0);
    const float eg2 = static_cast<float>(static_cast<double>(eg) * 2.0);
    const float eb2 = static_cast<float>(static_cast<double>(eb) * 2.0);
    if (fallbackOut[0] != er2 || fallbackOut[1] != eg2 ||
        fallbackOut[2] != eb2 || fallbackOut[3] != in[3]) return 25;
    usedGpu = true;
    if (captraw::d3d11::saturationChmixerExposureWithFallback(
            in, fallbackOut, 1u, settings, captraw::sat::kSrgbDefaultLuminance,
            chainMatrix, 16.1f, 0u, nullptr, nullptr, &usedGpu) !=
            S::InvalidArgument || usedGpu || fallbackOut[0] != er2) return 26;
    std::printf("captraw_d3d11_saturation_stub_smoke: ok\n");
    return 0;
}
