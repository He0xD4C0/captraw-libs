// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/d3d11.hpp"
#include "captraw/saturation.hpp"
#include "captraw/chmixer.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <thread>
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
    std::vector<float> badInput = in;
    badInput[17u] = std::numeric_limits<float>::infinity();
    std::fill(out.begin(), out.end(), 777.0f);
    if (captraw::d3d11::saturationRgbaf32(badInput.data(), out.data(), count, settings) != S::InvalidArgument) return 16;
    if (out[0] != 777.0f) return 17;
    std::vector<float> identityInput(count * 4u);
    for (std::uint32_t i = 0; i < count; ++i) {
        identityInput[i * 4u] = -5.0f - static_cast<float>(i % 3u);
        identityInput[i * 4u + 1u] = 0.0f;
        identityInput[i * 4u + 2u] = 1.0f / 131072.0f;
        identityInput[i * 4u + 3u] = -300.0f;
    }
    std::vector<float> identityOutput(count * 4u, 777.0f);
    if (captraw::d3d11::saturationRgbaf32(identityInput.data(), identityOutput.data(),
            count, {0.0f, 0.0f}) != S::Ok) return 18;
    for (std::size_t i = 0; i < identityInput.size(); ++i) {
        if (identityOutput[i] != identityInput[i]) return 19;
    }
    if (captraw::d3d11::saturationRgbaf32(in.data(), out.data(), count, settings) != S::Ok) return 5;
    int cancelCalls = 0;
    auto preCancel = [](void* data) -> std::int32_t {
        ++*static_cast<int*>(data);
        return 1;
    };
    std::fill(out.begin(), out.end(), 777.0f);
    if (captraw::d3d11::saturationRgbaf32Ex(in.data(), out.data(), count,
            settings, 0u, preCancel, &cancelCalls) != S::Cancelled) return 10;
    if (cancelCalls != 1 || out[0] != 777.0f) return 11;
    cancelCalls = 0;
    if (captraw::d3d11::saturationRgbaf32Ex(in.data(), out.data(), count,
            settings, 0u, preCancel, &cancelCalls) != S::Cancelled) return 12;
    std::fill(out.begin(), out.end(), 777.0f);
    auto slowCancel = [](void* data) -> std::int32_t {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        ++*static_cast<int*>(data);
        return 0;
    };
    cancelCalls = 0;
    if (captraw::d3d11::saturationRgbaf32Ex(in.data(), out.data(), count,
            settings, 1u, slowCancel, &cancelCalls) != S::Timeout) return 13;
    if (out[0] != 777.0f) return 14;
    if (captraw::d3d11::saturationRgbaf32(in.data(), out.data(), count, settings) != S::Ok) return 15;
    int bad = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (out[i * 4u + 3] != ref[i * 4u + 3]) return 6;
        for (std::uint32_t c = 0; c < 3u; ++c) {
            const float a = out[i * 4u + c], e = ref[i * 4u + c];
            if (!std::isfinite(a) || std::fabs(a - e) > 0.25f) ++bad;
        }
    }
    using captraw::d3d11::Session;
    using captraw::d3d11::SessionOptions;
    if (captraw::d3d11::createSession(nullptr) != S::InvalidArgument) return 20;
    Session* probe = reinterpret_cast<Session*>(1);
    if (captraw::d3d11::createSession(&probe, SessionOptions{1u}) != S::InvalidArgument ||
        probe != nullptr) return 21;
    if (captraw::d3d11::createSession(&probe, SessionOptions{1025u}) != S::InvalidArgument) return 22;
    if (captraw::d3d11::createSession(&probe, SessionOptions{(1ull << 30) + 16u}) != S::InvalidArgument) return 23;
    Session* session = nullptr;
    if (captraw::d3d11::createSession(&session) != S::Ok || session == nullptr) return 24;
    if (captraw::d3d11::sessionDeviceBufferBytes(session) != 0u ||
        captraw::d3d11::sessionStagingBufferBytes(session) != 0u) return 90;
    if (captraw::d3d11::sessionCapacityPixels(session) != 0u) return 25;
    std::vector<float> tinyOut(100u * 4u, 777.0f);
    if (captraw::d3d11::saturationSession(session, in.data(), tinyOut.data(),
                                           100u, settings) != S::Ok) return 26;
    const std::uint32_t cap1 = captraw::d3d11::sessionCapacityPixels(session);
    if (cap1 < 100u) return 27;
    std::fill(out.begin(), out.end(), 777.0f);
    if (captraw::d3d11::saturationSession(session, in.data(), out.data(),
                                           count, settings) != S::Ok) return 28;
    const std::uint32_t cap2 = captraw::d3d11::sessionCapacityPixels(session);
    if (cap2 < count || cap2 < cap1) return 29;
    if (cap2 != 65536u ||
        captraw::d3d11::sessionDeviceBufferBytes(session) != 3145856ull ||
        captraw::d3d11::sessionStagingBufferBytes(session) != 1048576ull) return 93;
    for (std::uint32_t i = 0; i < count; ++i) {
        for (std::uint32_t c = 0; c < 3u; ++c) {
            if (std::fabs(out[i * 4u + c] - ref[i * 4u + c]) > 0.25f) return 30;
        }
        if (out[i * 4u + 3u] != ref[i * 4u + 3u]) return 31;
    }
    std::fill(out.begin(), out.end(), 777.0f);
    cancelCalls = 0;
    if (captraw::d3d11::saturationSession(session, in.data(), out.data(),
                                           count, settings, 0u, preCancel, &cancelCalls) != S::Cancelled ||
        cancelCalls != 1 || out[0] != 777.0f) return 32;
    {
        std::vector<float> rowOut(count * 4u, 777.0f);
        const std::array<float, 3> row{0.0f, 1.0f, 0.0f};
        if (captraw::d3d11::saturationSessionRow(session, in.data(),
                rowOut.data(), count, {-100.0f, 0.0f}, row) != S::Ok)
            return 42;
        for (std::uint32_t i = 0; i < count; ++i) {
            const float gray = (std::max)(in[i * 4u + 1u], 1.0f / 65536.0f);
            for (std::uint32_t c = 0; c < 3u; ++c) {
                if (std::fabs(rowOut[i * 4u + c] - gray) > 0.25f) return 43;
            }
            if (rowOut[i * 4u + 3u] != in[i * 4u + 3u]) return 44;
        }
        std::fill(rowOut.begin(), rowOut.end(), 777.0f);
        if (captraw::d3d11::saturationSessionRow(session, in.data(),
                rowOut.data(), count, settings,
                {0.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f}) !=
            S::InvalidArgument || rowOut[0] != 777.0f)
            return 45;
    }
    {
        std::vector<float> expOut(count * 4u, 777.0f);
        for (const float ev : {2.0f, -1.5f, 0.0f}) {
            if (captraw::d3d11::exposureSession(session, in.data(),
                    expOut.data(), count, ev) != S::Ok) return 46;
            const double factor = std::exp2(static_cast<double>(ev));
            const bool integer = std::floor(ev) == ev;
            for (std::uint32_t i = 0; i < count; ++i) {
                for (std::uint32_t c = 0; c < 3u; ++c) {
                    const float value = in[i * 4u + c];
                    const float expected = ev == 0.0f ? value :
                        static_cast<float>(static_cast<double>(value) * factor);
                    const float got = expOut[i * 4u + c];
                    if (integer || ev == 0.0f) {
                        if (got != expected || std::signbit(got) != std::signbit(expected)) return 47;
                    } else {
                        const double tolerance = 8.0 * std::numeric_limits<float>::epsilon() *
                            std::fabs(static_cast<double>(expected));
                        if (std::fabs(static_cast<double>(got) - expected) > tolerance) return 48;
                    }
                }
                if (expOut[i * 4u + 3u] != in[i * 4u + 3u]) return 49;
            }
        }
        std::fill(expOut.begin(), expOut.end(), 777.0f);
        for (const float badEv : {16.1f, -16.1f,
                std::numeric_limits<float>::quiet_NaN(),
                std::numeric_limits<float>::infinity()}) {
            if (captraw::d3d11::exposureSession(session, in.data(),
                    expOut.data(), count, badEv) != S::InvalidArgument ||
                expOut[0] != 777.0f) return 50;
        }
        cancelCalls = 0;
        if (captraw::d3d11::exposureSession(session, in.data(), expOut.data(),
                count, 1.0f, 0u, preCancel, &cancelCalls) != S::Cancelled ||
            cancelCalls != 1 || expOut[0] != 777.0f) return 51;
        if (captraw::d3d11::exposureRgbaf32(in.data(), expOut.data(), count, 1.0f) != S::Ok)
            return 52;
        for (std::uint32_t i = 0; i < count * 4u; ++i) {
            if (expOut[i] != in[i] * 2.0f && !(i % 4u == 3u && expOut[i] == in[i])) return 53;
        }
    }
    {
        std::vector<float> chainOut(count * 4u, 777.0f);
        if (captraw::d3d11::saturationExposureSession(session, in.data(),
                chainOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, 1.0f) != S::Ok) return 54;
        for (std::uint32_t i = 0; i < count; ++i) {
            for (std::uint32_t c = 0; c < 3u; ++c) {
                if (std::fabs(chainOut[i * 4u + c] - ref[i * 4u + c] * 2.0f) > 0.1f)
                    return 55;
            }
            if (chainOut[i * 4u + 3u] != ref[i * 4u + 3u]) return 56;
        }
        std::fill(chainOut.begin(), chainOut.end(), 777.0f);
        if (captraw::d3d11::saturationExposureSession(session, in.data(),
                chainOut.data(), count, settings, captraw::sat::kSrgbDefaultLuminance,
                16.1f) != S::InvalidArgument || chainOut[0] != 777.0f) return 57;
        if (captraw::d3d11::saturationExposureSession(session, in.data(),
                chainOut.data(), count, settings,
                {0.0f, std::numeric_limits<float>::quiet_NaN(), 0.0f}, 1.0f) !=
            S::InvalidArgument || chainOut[0] != 777.0f) return 58;
        cancelCalls = 0;
        if (captraw::d3d11::saturationExposureSession(session, in.data(),
                chainOut.data(), count, settings, captraw::sat::kSrgbDefaultLuminance,
                1.0f, 0u, preCancel, &cancelCalls) != S::Cancelled ||
            cancelCalls != 1 || chainOut[0] != 777.0f) return 59;
    }
    {
        const float m[9] = {0.5f, 0.25f, 0.25f,
                            0.25f, 0.5f, 0.25f,
                            0.25f, 0.25f, 0.5f};
        const float mixIn[16] = {1.0f, 2.0f, 3.0f, 0.5f,
                                 -4.0f, 2.0f, 0.5f, 1.0f,
                                 1.0f, -2.0f, 3.0f, 0.0f,
                                 std::numeric_limits<float>::quiet_NaN(), 1.0f, 1.0f, 0.25f};
        float mixOut[16];
        std::fill(std::begin(mixOut), std::end(mixOut), 777.0f);
        if (captraw::d3d11::chmixerSession(session, m, mixIn, mixOut, 4u) != S::Ok)
            return 69;
        for (std::uint32_t i = 0; i < 4u; ++i) {
            const float r = mixIn[i * 4u] * m[0] + mixIn[i * 4u + 1u] * m[1] + mixIn[i * 4u + 2u] * m[2];
            const float g = mixIn[i * 4u] * m[3] + mixIn[i * 4u + 1u] * m[4] + mixIn[i * 4u + 2u] * m[5];
            const float b = mixIn[i * 4u] * m[6] + mixIn[i * 4u + 1u] * m[7] + mixIn[i * 4u + 2u] * m[8];
            const float expect[3] = {r < 0.0f ? 0.0f : r, g < 0.0f ? 0.0f : g,
                                     b < 0.0f ? 0.0f : b};
            for (std::uint32_t c = 0; c < 3u; ++c) {
                if (std::isnan(expect[c])) {
                    if (!std::isnan(mixOut[i * 4u + c])) return 70;
                } else if (mixOut[i * 4u + c] != expect[c]) return 71;
            }
            if (mixOut[i * 4u + 3u] != mixIn[i * 4u + 3u]) return 72;
        }
        const float badM[9] = {1.0f, 0.0f, 0.0f, 0.0f, std::numeric_limits<float>::infinity(), 0.0f, 0.0f, 0.0f, 1.0f};
        std::fill(std::begin(mixOut), std::end(mixOut), 777.0f);
        if (captraw::d3d11::chmixerSession(session, badM, mixIn, mixOut, 4u) !=
            S::InvalidArgument || mixOut[0] != 777.0f) return 73;
        if (captraw::d3d11::chmixerRgbaf32(m, mixIn, mixOut, 4u) != S::Ok ||
            mixOut[0] != 1.75f || mixOut[3] != mixIn[3]) return 74;
        const std::vector<float> direct(mixOut, mixOut + 16);
        std::fill(std::begin(mixOut), std::end(mixOut), 777.0f);
        bool usedGpu = false;
        if (captraw::d3d11::chmixerRgbaf32WithFallback(
                m, mixIn, mixOut, 4u, 0u, nullptr, nullptr, &usedGpu) != S::Ok ||
            !usedGpu) return 75;
        for (std::uint32_t i = 0; i < 16u; ++i) {
            if (std::isnan(direct[i])) {
                if (!std::isnan(mixOut[i])) return 76;
            } else if (mixOut[i] != direct[i]) return 77;
        }
        std::fill(std::begin(mixOut), std::end(mixOut), 777.0f);
        usedGpu = true;
        if (captraw::d3d11::chmixerRgbaf32WithFallback(
                badM, mixIn, mixOut, 4u, 0u, nullptr, nullptr, &usedGpu) !=
                S::InvalidArgument || usedGpu || mixOut[0] != 777.0f) return 78;
    }
    {
        const float matrix[9] = {0.5f, 0.25f, 0.25f,
                                 0.25f, 0.5f, 0.25f,
                                 0.25f, 0.25f, 0.5f};
        captraw::chmixer::Matrix3f m{};
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) m.m[r][c] = matrix[r * 3 + c];
        std::vector<float> chainOut(count * 4u, 777.0f);
        if (captraw::d3d11::saturationChmixerSession(
                session, in.data(), chainOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, matrix) != S::Ok) return 79;
        for (std::uint32_t i = 0; i < count; ++i) {
            float r = ref[i * 4u], g = ref[i * 4u + 1u], b = ref[i * 4u + 2u];
            captraw::chmixer::applyChannelMixerRgb(m, r, g, b);
            if (std::fabs(chainOut[i * 4u] - r) > 0.1f ||
                std::fabs(chainOut[i * 4u + 1u] - g) > 0.1f ||
                std::fabs(chainOut[i * 4u + 2u] - b) > 0.1f) return 80;
            if (chainOut[i * 4u + 3u] != ref[i * 4u + 3u]) return 81;
        }
        const float badMatrix[9] = {1, 0, 0, 0, std::numeric_limits<float>::quiet_NaN(), 0, 0, 0, 1};
        std::fill(chainOut.begin(), chainOut.end(), 777.0f);
        if (captraw::d3d11::saturationChmixerSession(
                session, in.data(), chainOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, badMatrix) !=
                S::InvalidArgument || chainOut[0] != 777.0f) return 82;
        bool usedGpu = false;
        std::fill(chainOut.begin(), chainOut.end(), 777.0f);
        if (captraw::d3d11::saturationChmixerWithFallback(
                in.data(), chainOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, matrix, 0u, nullptr,
                nullptr, &usedGpu) != S::Ok || !usedGpu) return 83;
        for (std::uint32_t i = 0; i < count; ++i) {
            const float refR = ref[i * 4u], refG = ref[i * 4u + 1u], refB = ref[i * 4u + 2u];
            float r = refR, g = refG, b = refB;
            captraw::chmixer::applyChannelMixerRgb(m, r, g, b);
            if (std::fabs(chainOut[i * 4u] - r) > 0.1f ||
                std::fabs(chainOut[i * 4u + 1u] - g) > 0.1f ||
                std::fabs(chainOut[i * 4u + 2u] - b) > 0.1f) return 84;
            if (chainOut[i * 4u + 3u] != ref[i * 4u + 3u]) return 85;
        }
        std::fill(chainOut.begin(), chainOut.end(), 777.0f);
        usedGpu = true;
        if (captraw::d3d11::saturationChmixerWithFallback(
                in.data(), chainOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, badMatrix, 0u, nullptr,
                nullptr, &usedGpu) != S::InvalidArgument || usedGpu ||
            chainOut[0] != 777.0f) return 86;
    }
    {
        const float matrix[9] = {0.5f, 0.25f, 0.25f,
                                 0.25f, 0.5f, 0.25f,
                                 0.25f, 0.25f, 0.5f};
        captraw::chmixer::Matrix3f m{};
        for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) m.m[r][c] = matrix[r * 3 + c];
        std::vector<float> tripleOut(count * 4u, 777.0f);
        if (captraw::d3d11::saturationChmixerExposureSession(
                session, in.data(), tripleOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, matrix, 1.0f) != S::Ok) return 87;
        for (std::uint32_t i = 0; i < count; ++i) {
            float r = ref[i * 4u], g = ref[i * 4u + 1u], b = ref[i * 4u + 2u];
            captraw::chmixer::applyChannelMixerRgb(m, r, g, b);
            r *= 2.0f; g *= 2.0f; b *= 2.0f;
            if (std::fabs(tripleOut[i * 4u] - r) > 0.1f ||
                std::fabs(tripleOut[i * 4u + 1u] - g) > 0.1f ||
                std::fabs(tripleOut[i * 4u + 2u] - b) > 0.1f) return 88;
            if (tripleOut[i * 4u + 3u] != ref[i * 4u + 3u]) return 89;
        }
        std::fill(tripleOut.begin(), tripleOut.end(), 777.0f);
        if (captraw::d3d11::saturationChmixerExposureSession(
                session, in.data(), tripleOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, matrix, 16.1f) !=
                S::InvalidArgument || tripleOut[0] != 777.0f) return 110;
        bool usedGpu = false;
        std::fill(tripleOut.begin(), tripleOut.end(), 777.0f);
        if (captraw::d3d11::saturationChmixerExposureWithFallback(
                in.data(), tripleOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, matrix, 1.0f, 0u, nullptr,
                nullptr, &usedGpu) != S::Ok || !usedGpu) return 111;
        for (std::uint32_t i = 0; i < count; ++i) {
            float r = ref[i * 4u], g = ref[i * 4u + 1u], b = ref[i * 4u + 2u];
            captraw::chmixer::applyChannelMixerRgb(m, r, g, b);
            r *= 2.0f; g *= 2.0f; b *= 2.0f;
            if (std::fabs(tripleOut[i * 4u] - r) > 0.1f ||
                std::fabs(tripleOut[i * 4u + 1u] - g) > 0.1f ||
                std::fabs(tripleOut[i * 4u + 2u] - b) > 0.1f) return 112;
            if (tripleOut[i * 4u + 3u] != ref[i * 4u + 3u]) return 113;
        }
        std::fill(tripleOut.begin(), tripleOut.end(), 777.0f);
        usedGpu = true;
        if (captraw::d3d11::saturationChmixerExposureWithFallback(
                in.data(), tripleOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, matrix, 16.1f, 0u, nullptr,
                nullptr, &usedGpu) != S::InvalidArgument || usedGpu ||
            tripleOut[0] != 777.0f) return 114;
    }
    Session* budget = nullptr;
    if (captraw::d3d11::createSession(&budget, SessionOptions{64u * 16u}) != S::Ok ||
        budget == nullptr) return 33;
    std::vector<float> budgetOut(65u * 4u, 777.0f);
    if (captraw::d3d11::saturationSession(budget, in.data(), budgetOut.data(),
                                           64u, settings) != S::Ok) return 34;
    if (captraw::d3d11::sessionCapacityPixels(budget) != 64u) return 35;
    if (captraw::d3d11::sessionDeviceBufferBytes(budget) != 3200ull ||
        captraw::d3d11::sessionStagingBufferBytes(budget) != 1024ull) return 91;
    std::fill(budgetOut.begin(), budgetOut.end(), 777.0f);
    if (captraw::d3d11::saturationSession(budget, in.data(), budgetOut.data(),
                                           65u, settings) != S::BudgetExceeded) return 36;
    if (captraw::d3d11::sessionCapacityPixels(budget) != 64u ||
        budgetOut[0] != 777.0f) return 37;
    if (captraw::d3d11::saturationSession(budget, identityInput.data(),
            budgetOut.data(), 65u, {0.0f, 0.0f}) != S::Ok) return 38;
    for (std::uint32_t i = 0; i < 65u * 4u; ++i) {
        if (budgetOut[i] != identityInput[i]) return 39;
    }
    captraw::d3d11::destroySession(budget);
    {
        Session* totals = nullptr;
        if (captraw::d3d11::createSession(&totals, SessionOptions{2u * 1024u * 1024u,
                3145856ull, 1048576ull}) != S::Ok || totals == nullptr) return 94;
        std::vector<float> totalOut(count * 4u, 777.0f);
        if (captraw::d3d11::saturationSession(totals, in.data(), totalOut.data(),
                                              1u, settings) != S::Ok ||
            captraw::d3d11::sessionCapacityPixels(totals) != 65536u) return 95;
        std::vector<float> growthIn(70000u * 4u, 1.0f);
        std::vector<float> growthOut(70000u * 4u, 777.0f);
        const auto growth = captraw::d3d11::saturationSession(
            totals, growthIn.data(), growthOut.data(), 70000u, settings);
        if (growth != S::BudgetExceeded) return 101;
        if (captraw::d3d11::sessionCapacityPixels(totals) != 65536u) return 102;
        if (growthOut[0] != 777.0f) return 103;
        captraw::d3d11::destroySession(totals);
        Session* tooSmallDevice = nullptr;
        if (captraw::d3d11::createSession(&tooSmallDevice, SessionOptions{1024u * 16u, 1000ull, 0u}) != S::Ok ||
            tooSmallDevice == nullptr) return 97;
        if (captraw::d3d11::saturationSession(tooSmallDevice, in.data(), totalOut.data(),
                                              1u, settings) != S::BudgetExceeded ||
            captraw::d3d11::sessionCapacityPixels(tooSmallDevice) != 0u) return 98;
        captraw::d3d11::destroySession(tooSmallDevice);
        Session* tooSmallHost = nullptr;
        if (captraw::d3d11::createSession(&tooSmallHost, SessionOptions{1024u * 16u, 0u, 1000ull}) != S::Ok ||
            tooSmallHost == nullptr) return 99;
        if (captraw::d3d11::saturationSession(tooSmallHost, in.data(), totalOut.data(),
                                              1u, settings) != S::BudgetExceeded ||
            captraw::d3d11::sessionCapacityPixels(tooSmallHost) != 0u) return 100;
        captraw::d3d11::destroySession(tooSmallHost);
    }
    captraw::d3d11::destroySession(session);
    captraw::d3d11::destroySession(nullptr);
    if (captraw::d3d11::sessionCapacityPixels(nullptr) != 0u) return 40;
    if (captraw::d3d11::sessionDeviceBufferBytes(nullptr) != 0u ||
        captraw::d3d11::sessionStagingBufferBytes(nullptr) != 0u) return 92;
    if (captraw::d3d11::saturationSession(nullptr, in.data(), out.data(),
                                           count, settings) != S::InvalidArgument) return 41;
    {
        std::vector<float> autoOut(count * 4u, 777.0f);
        bool usedGpu = false;
        if (captraw::d3d11::saturationRgbaf32WithFallback(
                in.data(), autoOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, 0u, nullptr, nullptr,
                &usedGpu) != S::Ok || !usedGpu) return 60;
        for (std::uint32_t i = 0; i < count; ++i) {
            for (std::uint32_t c = 0; c < 3u; ++c) {
                if (std::fabs(autoOut[i * 4u + c] - ref[i * 4u + c]) > 0.25f)
                    return 61;
            }
            if (autoOut[i * 4u + 3u] != ref[i * 4u + 3u]) return 62;
        }
        usedGpu = false;
        if (captraw::d3d11::exposureRgbaf32WithFallback(
                in.data(), autoOut.data(), count, 1.0f, 0u, nullptr, nullptr,
                &usedGpu) != S::Ok || !usedGpu) return 63;
        for (std::uint32_t i = 0; i < count * 4u; ++i) {
            const float want = i % 4u == 3u ? in[i] : in[i] * 2.0f;
            const double tolerance = i % 4u == 3u ? 0.0 :
                std::fabs(static_cast<double>(want)) * 2e-6 + 1e-6;
            if (std::fabs(static_cast<double>(autoOut[i]) - want) > tolerance) return 64;
        }
        std::fill(autoOut.begin(), autoOut.end(), 777.0f);
        usedGpu = true;
        cancelCalls = 0;
        if (captraw::d3d11::saturationRgbaf32WithFallback(
                in.data(), autoOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, 0u, preCancel,
                &cancelCalls, &usedGpu) != S::Cancelled || usedGpu ||
            cancelCalls != 1 || autoOut[0] != 777.0f) return 65;
        usedGpu = false;
        if (captraw::d3d11::saturationExposureWithFallback(
                in.data(), autoOut.data(), count, settings,
                captraw::sat::kSrgbDefaultLuminance, 1.0f, 0u, nullptr,
                nullptr, &usedGpu) != S::Ok || !usedGpu) return 66;
        for (std::uint32_t i = 0; i < count; ++i) {
            for (std::uint32_t c = 0; c < 3u; ++c) {
                if (std::fabs(autoOut[i * 4u + c] - ref[i * 4u + c] * 2.0f) > 0.1f)
                    return 67;
            }
            if (autoOut[i * 4u + 3u] != ref[i * 4u + 3u]) return 68;
        }
    }
    std::printf("captraw_d3d11_saturation_provider_smoke: pixels=%u bad=%d\n", count, bad);
    return bad == 0 ? 0 : 7;
}
