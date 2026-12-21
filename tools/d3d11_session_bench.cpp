// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
// End-to-end persistent-session benchmark: upload + dispatch + readback.
#include "captraw/d3d11.hpp"
#include "captraw/saturation.hpp"
#include "captraw/chmixer.hpp"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {
double percentile(std::vector<double> v, double f) {
    std::sort(v.begin(), v.end());
    std::size_t n = static_cast<std::size_t>(std::ceil(f * v.size()));
    return v[n == 0u ? 0u : n - 1u];
}
bool number(const char* s, std::uint32_t& out) {
    if (!s || !*s) return false;
    char* end = nullptr;
    unsigned long v = std::strtoul(s, &end, 10);
    if (end == s || *end || v > 0xfffffffful) return false;
    out = static_cast<std::uint32_t>(v);
    return true;
}
} // namespace

int main(int argc, char** argv) {
    std::uint32_t pixels = 4096u, iterations = 1u;
    bool require = false, json = false, chain = false, exposure = false, chmixer = false, chainChmixer = false, tripleChain = false;
    for (int i = 1; i < argc; ++i) {
        const std::string a(argv[i]);
        if (a == "--json") json = true;
        else if (a == "--chain") chain = true;
        else if (a == "--exposure") exposure = true;
        else if (a == "--chmixer") chmixer = true;
        else if (a == "--chain-chmixer") chainChmixer = true;
        else if (a == "--triple-chain") tripleChain = true;
        else if (a == "--require-threshold") require = true;
        else if (a == "--elements" || a == "--iterations") {
            if (i + 1 >= argc) return 2;
            std::uint32_t v = 0u;
            if (!number(argv[++i], v)) return 2;
            (a == "--elements" ? pixels : iterations) = v;
        } else return 2;
    }
    if (pixels < 1u || pixels > 16777216u || iterations < 1u ||
        iterations > 200u || (require && iterations < 20u) ||
        static_cast<int>(chain) + static_cast<int>(exposure) +
            static_cast<int>(chmixer) + static_cast<int>(chainChmixer) +
            static_cast<int>(tripleChain) > 1) return 2;
    captraw::d3d11::Session* session = nullptr;
    auto st = captraw::d3d11::createSession(&session);
    if (st != captraw::d3d11::Status::Ok) return 3;
    std::vector<float> input(static_cast<std::size_t>(pixels) * 4u);
    std::vector<float> cpu(static_cast<std::size_t>(pixels) * 4u);
    std::vector<float> gpu(cpu.size(), 777.0f);
    for (std::uint32_t i = 0u; i < pixels; ++i) {
        const int raw = static_cast<int>((i * 37u + 11u) % 4001u) - 1000;
        input[i * 4u] = static_cast<float>(raw) * 16.0f;
        input[i * 4u + 1u] = static_cast<float>(i % 65536u);
        input[i * 4u + 2u] = static_cast<float>((i * 13u) % 65536u);
        input[i * 4u + 3u] = 0.25f + static_cast<float>(i % 7u);
    }
    const captraw::sat::Settings settings{50.0f, 20.0f};
    const float benchMatrix[9] = {0.5f, 0.25f, 0.25f,
                                  0.25f, 0.5f, 0.25f,
                                  0.25f, 0.25f, 0.5f};
    captraw::chmixer::Matrix3f benchMat{};
    for (int r = 0; r < 3; ++r) for (int c = 0; c < 3; ++c) benchMat.m[r][c] = benchMatrix[r * 3 + c];
    auto cpuRun = [&] {
        for (std::uint32_t i = 0u; i < pixels; ++i) {
            cpu[i * 4u] = input[i * 4u];
            cpu[i * 4u + 1u] = input[i * 4u + 1u];
            cpu[i * 4u + 2u] = input[i * 4u + 2u];
            cpu[i * 4u + 3u] = input[i * 4u + 3u];
            if (exposure) {
                cpu[i * 4u] = static_cast<float>(static_cast<double>(cpu[i * 4u]) * 2.0);
                cpu[i * 4u + 1u] = static_cast<float>(static_cast<double>(cpu[i * 4u + 1u]) * 2.0);
                cpu[i * 4u + 2u] = static_cast<float>(static_cast<double>(cpu[i * 4u + 2u]) * 2.0);
                continue;
            }
            if (chmixer) {
                captraw::chmixer::applyChannelMixerRgb(
                    benchMat, cpu[i * 4u], cpu[i * 4u + 1u], cpu[i * 4u + 2u]);
                continue;
            }
            (void)captraw::sat::apply(cpu[i * 4u], cpu[i * 4u + 1u],
                                      cpu[i * 4u + 2u],
                                      captraw::sat::kSrgbDefaultLuminance,
                                      settings);
            if (chain) {
                cpu[i * 4u] *= 2.0f;
                cpu[i * 4u + 1u] *= 2.0f;
                cpu[i * 4u + 2u] *= 2.0f;
            }
            if (chainChmixer || tripleChain) {
                captraw::chmixer::applyChannelMixerRgb(
                    benchMat, cpu[i * 4u], cpu[i * 4u + 1u], cpu[i * 4u + 2u]);
            }
            if (tripleChain) {
                cpu[i * 4u] = static_cast<float>(static_cast<double>(cpu[i * 4u]) * 2.0);
                cpu[i * 4u + 1u] = static_cast<float>(static_cast<double>(cpu[i * 4u + 1u]) * 2.0);
                cpu[i * 4u + 2u] = static_cast<float>(static_cast<double>(cpu[i * 4u + 2u]) * 2.0);
            }
        }
    };
    auto gpuRun = [&]() -> captraw::d3d11::Status {
        if (exposure) {
            return captraw::d3d11::exposureSession(
                session, input.data(), gpu.data(), pixels, 1.0f);
        }
        if (chmixer) {
            return captraw::d3d11::chmixerSession(session, benchMatrix, input.data(),
                                                   gpu.data(), pixels);
        }
        if (chainChmixer) {
            return captraw::d3d11::saturationChmixerSession(
                session, input.data(), gpu.data(), pixels, settings,
                captraw::sat::kSrgbDefaultLuminance, benchMatrix);
        }
        if (tripleChain) {
            return captraw::d3d11::saturationChmixerExposureSession(
                session, input.data(), gpu.data(), pixels, settings,
                captraw::sat::kSrgbDefaultLuminance, benchMatrix, 1.0f);
        }
        if (chain) {
            return captraw::d3d11::saturationExposureSession(
                session, input.data(), gpu.data(), pixels, settings,
                captraw::sat::kSrgbDefaultLuminance, 1.0f);
        }
        return captraw::d3d11::saturationSession(session, input.data(),
                                                  gpu.data(), pixels, settings);
    };
    cpuRun();
    if (gpuRun() != captraw::d3d11::Status::Ok) {
        captraw::d3d11::destroySession(session);
        return 4;
    }
    std::vector<double> cpuMs, gpuMs;
    for (std::uint32_t n = 0u; n < iterations; ++n) {
        auto t0 = std::chrono::steady_clock::now();
        cpuRun();
        auto t1 = std::chrono::steady_clock::now();
        cpuMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        t0 = std::chrono::steady_clock::now();
        const auto result = gpuRun();
        t1 = std::chrono::steady_clock::now();
        if (result != captraw::d3d11::Status::Ok) {
            captraw::d3d11::destroySession(session);
            return 5;
        }
        gpuMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
    }
    std::uint64_t mismatches = 0u;
    double maxError = 0.0;
    for (std::uint32_t i = 0u; i < pixels; ++i) {
        if (gpu[i * 4u + 3u] != cpu[i * 4u + 3u]) ++mismatches;
        for (std::uint32_t c = 0u; c < 3u; ++c) {
            const double diff = std::fabs(
                static_cast<double>(gpu[i * 4u + c]) -
                static_cast<double>(cpu[i * 4u + c]));
            maxError = (std::max)(maxError, diff);
            if (!std::isfinite(diff) || diff > 0.25) ++mismatches;
        }
    }
    const double c50 = percentile(cpuMs, 0.5), c95 = percentile(cpuMs, 0.95);
    const double g50 = percentile(gpuMs, 0.5), g95 = percentile(gpuMs, 0.95);
    const double sp50 = c50 / g50, sp95 = c95 / g95;
    const bool passed = sp50 >= 1.5 && sp95 >= 1.5;
    const bool ok = mismatches == 0u &&
        captraw::d3d11::sessionCapacityPixels(session) >= pixels;
    if (json) {
        std::printf(
            "{\"backend\":\"d3d11\",\"implementation\":\"%s\","
            "\"shaderModel\":\"cs_5_0\",\"elements\":%u,\"iterations\":%u,"
            "\"capacityPixels\":%u,\"mismatches\":%llu,"
            "\"maxAbsoluteError\":%.9g,\"cpuP50Milliseconds\":%.9g,"
            "\"cpuP95Milliseconds\":%.9g,\"gpuP50Milliseconds\":%.9g,"
            "\"gpuP95Milliseconds\":%.9g,\"speedupP50\":%.9g,"
            "\"speedupP95\":%.9g,\"requiredSpeedup\":1.5,"
            "\"thresholdPassed\":%s,\"ok\":%s}\n",
            exposure ? "session-exposure-e2e" :
                (chmixer ? "session-chmixer-e2e" :
                    (chainChmixer ? "session-chain-chmixer-e2e" :
                        (tripleChain ? "session-triple-chain-e2e" :
                            (chain ? "session-chain-e2e" : "session-e2e")))),
            pixels, iterations, captraw::d3d11::sessionCapacityPixels(session),
            static_cast<unsigned long long>(mismatches), maxError, c50, c95,
            g50, g95, sp50, sp95, passed ? "true" : "false",
            ok ? "true" : "false");
    } else {
        std::printf(
            "d3d11 session pixels=%u iterations=%u capacity=%u "
            "mismatches=%llu maxErr=%.9g cpuP50=%.6f cpuP95=%.6f "
            "gpuP50=%.6f gpuP95=%.6f speedupP50=%.6f speedupP95=%.6f "
            "thresholdPassed=%s\n",
            pixels, iterations, captraw::d3d11::sessionCapacityPixels(session),
            static_cast<unsigned long long>(mismatches), maxError, c50, c95,
            g50, g95, sp50, sp95, passed ? "true" : "false");
    }
    captraw::d3d11::destroySession(session);
    if (!ok) return 6;
    return require && !passed ? 8 : 0;
}
