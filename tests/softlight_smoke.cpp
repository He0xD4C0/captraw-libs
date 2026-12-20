// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/softlight.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(condition)) {                                                     \
            ++g_failures;                                                       \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__,        \
                         #condition);                                           \
        }                                                                       \
    } while (false)

constexpr int kTableSize = 65536;
constexpr float kMaxValue = 65535.0f;

std::uint32_t bitsOf(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

double refGamma2(double x) {
    return x <= 0.003040 ? x * 12.92310
                         : 1.055 * std::exp(std::log(x) / 2.4) - 0.055;
}

double refIgamma2(double x) {
    return x <= 0.039286 ? x / 12.92310
                         : std::exp(std::log((x + 0.055) / 1.055) * 2.4);
}

float refLookupUnclipped(const std::vector<float>& table, float index) {
    int idx = 0;
    if (index < 0.0f || !(index == index)) {
        idx = 0;
    } else if (index > 65534.0f) {
        idx = 65534;
    } else {
        idx = static_cast<int>(index);
    }
    const float diff = index - static_cast<float>(idx);
    const float p1 = table[static_cast<std::size_t>(idx)];
    const float p2 = table[static_cast<std::size_t>(idx) + 1u] - p1;
    return p1 + p2 * diff;
}

float refLookupClipped(const std::vector<float>& table, float index) {
    if (index < 0.0f || !(index == index)) {
        return table[0];
    }
    if (index > 65534.0f) {
        return table[65535];
    }
    const int idx = static_cast<int>(index);
    const float diff = index - static_cast<float>(idx);
    const float p1 = table[static_cast<std::size_t>(idx)];
    const float p2 = table[static_cast<std::size_t>(idx) + 1u] - p1;
    return p1 + p2 * diff;
}

std::vector<float> referenceCurve(float strength) {
    std::vector<float> encode(static_cast<std::size_t>(kTableSize));
    std::vector<float> decode(static_cast<std::size_t>(kTableSize));
    for (int i = 0; i < kTableSize; ++i) {
        const double x = static_cast<double>(i) / 65535.0;
        encode[static_cast<std::size_t>(i)] =
            static_cast<float>(refGamma2(x)) * kMaxValue;
        decode[static_cast<std::size_t>(i)] =
            static_cast<float>(refIgamma2(x)) * kMaxValue;
    }
    const float blend = strength / 100.0f;
    std::vector<float> curve(static_cast<std::size_t>(kTableSize));
    for (int i = 0; i < kTableSize; ++i) {
        const float x = static_cast<float>(i);
        float v = refLookupUnclipped(encode, x) / kMaxValue;
        const float v2 = v * v;
        const float v22 = v2 * 2.0f;
        v = v2 + v22 - v22 * v;
        const float low = refLookupUnclipped(decode, v * kMaxValue);
        curve[static_cast<std::size_t>(i)] =
            blend * low + (1.0f - blend) * x;
    }
    return curve;
}

void testInvalidArgumentsAndIdentity() {
    float pixel[6] = {0.0f, 1234.5f, 65535.0f, -10.0f, 70000.0f, 32768.25f};
    float original[6] = {};
    std::memcpy(original, pixel, sizeof(pixel));

    CHECK(captraw::softlight::applyRgb(nullptr, 1, 50.0f) ==
          captraw::softlight::SoftLightStatus::InvalidArgument);
    CHECK(captraw::softlight::applyRgb(nullptr, 0, 50.0f) ==
          captraw::softlight::SoftLightStatus::Ok);
    CHECK(captraw::softlight::applyRgb(
              pixel, std::numeric_limits<std::size_t>::max() / 3u + 1u, 50.0f) ==
          captraw::softlight::SoftLightStatus::InvalidArgument);
    CHECK(std::memcmp(pixel, original, sizeof(pixel)) == 0);

    for (const float bad : {-1.0f, 100.001f, std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity(),
                            -std::numeric_limits<float>::infinity()}) {
        CHECK(captraw::softlight::applyRgb(pixel, 2, bad) ==
              captraw::softlight::SoftLightStatus::InvalidArgument);
        CHECK(std::memcmp(pixel, original, sizeof(pixel)) == 0);
    }
    CHECK(captraw::softlight::applyRgb(pixel, 0, 50.0f) ==
          captraw::softlight::SoftLightStatus::Ok);
    CHECK(std::memcmp(pixel, original, sizeof(pixel)) == 0);

    float edge[12] = {
        -1000.0f, 0.0f, 1.0f, 65535.0f, 65535.5f, 100000.0f,
        -std::numeric_limits<float>::infinity(), 0.0f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(), 32768.5f, -0.0f,
    };
    float saved[12] = {};
    std::memcpy(saved, edge, sizeof(edge));
    CHECK(captraw::softlight::applyRgb(edge, 4, 0.0f) ==
          captraw::softlight::SoftLightStatus::Ok);
    CHECK(std::memcmp(edge, saved, sizeof(edge)) == 0);
}

void testExhaustiveReferenceParity() {
    for (const float strength : {25.0f, 50.0f, 75.0f}) {
        const std::vector<float> curve = referenceCurve(strength);
        std::vector<float> rgb(static_cast<std::size_t>(kTableSize) * 3u);
        for (int i = 0; i < kTableSize; ++i) {
            rgb[static_cast<std::size_t>(i) * 3u] = static_cast<float>(i);
            rgb[static_cast<std::size_t>(i) * 3u + 1u] = static_cast<float>(i);
            rgb[static_cast<std::size_t>(i) * 3u + 2u] = static_cast<float>(i);
        }
        CHECK(captraw::softlight::applyRgb(
                  rgb.data(), static_cast<std::size_t>(kTableSize), strength) ==
              captraw::softlight::SoftLightStatus::Ok);
        std::size_t mismatches = 0;
        for (int i = 0; i < kTableSize; ++i) {
            const float expected = curve[static_cast<std::size_t>(i)];
            for (std::size_t channel = 0; channel < 3u; ++channel) {
                if (bitsOf(rgb[static_cast<std::size_t>(i) * 3u + channel]) !=
                    bitsOf(expected)) {
                    ++mismatches;
                    if (mismatches == 1) {
                        std::fprintf(stderr,
                                     "  first mismatch strength=%.1f i=%d ch=%zu "
                                     "got=%.9g expected=%.9g\n",
                                     static_cast<double>(strength), i, channel,
                                     static_cast<double>(
                                         rgb[static_cast<std::size_t>(i) * 3u + channel]),
                                     static_cast<double>(expected));
                    }
                }
            }
        }
        CHECK(mismatches == 0);
    }
}

void testFrozenSamples() {
    struct Sample {
        int x;
        double e25;
        double e50;
        double e75;
    };
    // Independently generated with Python float32 arithmetic from the fixed
    // ART formula (gamma2/igamma2 + LUT interpolation + Pegtop blend).
    const Sample samples[] = {
        {0, 0.0, 0.0, 0.0},
        {1, 0.750148, 0.500296, 0.250444},
        {123, 94.451332, 65.902657, 37.353989},
        {1000, 808.857910, 617.715759, 426.573669},
        {4096, 3555.354004, 3014.707764, 2474.061768},
        {16384, 16697.011719, 17010.023438, 17323.033203},
        {32768, 35234.425781, 37700.851562, 40167.281250},
        {50000, 52605.636719, 55211.273438, 57816.914062},
        {60000, 61226.136719, 62452.273438, 63678.406250},
        {65535, 65535.0, 65535.0, 65535.0},
    };
    for (const Sample& sample : samples) {
        for (int variant = 0; variant < 3; ++variant) {
            const float strength =
                variant == 0 ? 25.0f : (variant == 1 ? 50.0f : 75.0f);
            const double expected =
                variant == 0 ? sample.e25
                             : (variant == 1 ? sample.e50 : sample.e75);
            float pixel[3] = {static_cast<float>(sample.x),
                              static_cast<float>(sample.x),
                              static_cast<float>(sample.x)};
            CHECK(captraw::softlight::applyRgb(pixel, 1, strength) ==
                  captraw::softlight::SoftLightStatus::Ok);
            for (const float got : pixel) {
                const bool near = std::fabs(static_cast<double>(got) - expected) <= 0.05;
                CHECK(near);
                if (!near) {
                    std::fprintf(stderr,
                                 "  frozen mismatch x=%d strength=%.0f got=%.9g "
                                 "expected=%.9f\n",
                                 sample.x, static_cast<double>(strength),
                                 static_cast<double>(got), expected);
                }
            }
        }
    }
}

void testChannelIndependenceAndFractionalLookup() {
    const float strength = 50.0f;
    const std::vector<float> curve = referenceCurve(strength);
    float buffer[8] = {0.25f, 100.5f, 32767.75f, 65534.25f, 65534.75f, 100000.0f,
                       12345.0f, 54321.0f}; // last two are out-of-range guards
    const float guard0 = buffer[6];
    const float guard1 = buffer[7];
    float expected[6] = {};
    for (std::size_t i = 0; i < 6u; ++i) {
        expected[i] = buffer[i] <= 65535.0f ? refLookupClipped(curve, buffer[i])
                                           : buffer[i];
    }
    CHECK(captraw::softlight::applyRgb(buffer, 2, strength) ==
          captraw::softlight::SoftLightStatus::Ok);
    for (std::size_t i = 0; i < 6u; ++i) {
        CHECK(bitsOf(buffer[i]) == bitsOf(expected[i]));
    }
    CHECK(bitsOf(buffer[6]) == bitsOf(guard0));
    CHECK(bitsOf(buffer[7]) == bitsOf(guard1));
}

void testDomainEdges() {
    const float strength = 50.0f;
    const std::vector<float> curve = referenceCurve(strength);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    float pixel[15] = {-1.0f, -0.5f, -1000.0f,
                       0.0f, 65535.0f, 65535.5f,
                       100000.0f, inf, -inf,
                       nan, 1.0f, 1e30f,
                       65534.0f, 65534.999f, 65535.001f};
    CHECK(captraw::softlight::applyRgb(pixel, 5, strength) ==
          captraw::softlight::SoftLightStatus::Ok);
    CHECK(bitsOf(pixel[0]) == 0u);
    CHECK(bitsOf(pixel[1]) == 0u);
    CHECK(bitsOf(pixel[2]) == 0u);
    CHECK(bitsOf(pixel[3]) == 0u);
    CHECK(bitsOf(pixel[4]) == bitsOf(curve[65535]));
    CHECK(bitsOf(pixel[5]) == bitsOf(65535.5f));
    CHECK(bitsOf(pixel[6]) == bitsOf(100000.0f));
    CHECK(bitsOf(pixel[7]) == bitsOf(inf));
    CHECK(bitsOf(pixel[8]) == 0u);
    CHECK(bitsOf(pixel[9]) == bitsOf(nan));
    CHECK(bitsOf(pixel[10]) == bitsOf(refLookupClipped(curve, 1.0f)));
    CHECK(bitsOf(pixel[11]) == bitsOf(1e30f));
    CHECK(bitsOf(pixel[12]) == bitsOf(curve[65534]));
    CHECK(bitsOf(pixel[13]) == bitsOf(curve[65535]));
    CHECK(bitsOf(pixel[14]) == bitsOf(65535.001f));
}

} // namespace

int main() {
    testInvalidArgumentsAndIdentity();
    testExhaustiveReferenceParity();
    testFrozenSamples();
    testChannelIndependenceAndFractionalLookup();
    testDomainEdges();
    std::printf("captraw_softlight_smoke: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
