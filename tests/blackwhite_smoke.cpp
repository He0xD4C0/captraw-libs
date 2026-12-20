// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/blackwhite.hpp"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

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

bool closeTo(double actual, double expected, double tolerance) {
    return std::isfinite(actual) && std::fabs(actual - expected) <= tolerance;
}

struct Case {
    const char* setting;
    const char* filter;
    float inputRed;
    float inputGreen;
    float inputBlue;
    float red;
    float green;
    float blue;
    float filterCorrection;
    float kcorec;
    double rawRed;
    double rawGreen;
    double rawBlue;
    float pixels[3][3];
    float expectedPixels[3];
};

constexpr Case kCases[] = {
    {"NormalContrast", "None", 0.f, 0.f, 0.f,
     0.405660391f, 0.311320752f, 0.283018857f, 1.f, 1.f,
     43.0, 33.0, 30.0,
     {{1000.f, 2000.f, 4000.f}, {-100.f, 0.f, 500.f}, {65535.f, 65535.f, 65535.f}},
     {2160.37744f, 100.94339f, 65535.f}},
    {"Panchromatic", "Red", 10.f, 20.f, 30.f,
     1.02857137f, 0.0172209591f, 0.f, 1.08f, 1.f,
     33.29999923706055, 33.29999923706055, 33.29999923706055,
     {{1000.f, 2000.f, 4000.f}, {-100.f, 0.f, 500.f}, {65535.f, 65535.f, 65535.f}},
     {1063.01331f, -102.85714f, 68536.f}},
    {"RGB-Abs", "Yellow", 20.f, 30.f, 50.f,
     0.468571454f, 0.464986503f, 0.0320794396f, 1.23000002f, 1.f,
     20.0, 30.0, 50.0,
     {{1000.f, 2000.f, 4000.f}, {-100.f, 0.f, 500.f}, {65535.f, 65535.f, 65535.f}},
     {1526.86218f, -30.8174267f, 63283.0469f}},
    {"RGB-Abs", "Blue", 100.f, 0.f, 0.f,
     1.20000005f, 0.f, 0.f, 1.20000005f, 1.20000005f,
     100.0, 0.0, 0.0,
     {{1000.f, 2000.f, 4000.f}, {-100.f, 0.f, 500.f}, {65535.f, 65535.f, 65535.f}},
     {1440.f, -144.000015f, 94370.4062f}},
    {"ROYGCBPM-Abs", "None", -0.2f, -0.2f, -0.2f,
     0.333333313f, 0.272727281f, 0.248120308f, 1.f, -0.00999999978f,
     -0.20000000298023224, -0.20000000298023224, -0.20000000298023224,
     {{1000.f, 2000.f, 4000.f}, {-100.f, 0.f, 500.f}, {65535.f, 65535.f, 65535.f}},
     {-18.7126904f, -0.907268226f, -559.787415f}},
    {"InfraRed", "Purple", 10.f, 20.f, 30.f,
     1.04680848f, 0.0861986727f, -0.144186988f, 1.23000002f, 1.f,
     -40.0, 200.0, -17.0,
     {{1000.f, 2000.f, 4000.f}, {-100.f, 0.f, 500.f}, {65535.f, 65535.f, 65535.f}},
     {642.457886f, -176.774338f, 64802.332f}},
    {"unknown", "unknown", 30.f, 40.f, 50.f,
     0.25f, 0.333333343f, 0.416666657f, 1.f, 1.f,
     30.0, 40.0, 50.0,
     {{1000.f, 2000.f, 4000.f}, {-100.f, 0.f, 500.f}, {65535.f, 65535.f, 65535.f}},
     {2583.33325f, 183.333328f, 65535.f}},
};

void testFrozenCases() {
    for (std::size_t index = 0; index < sizeof(kCases) / sizeof(kCases[0]);
         ++index) {
        const Case& test = kCases[index];
        captraw::bw::MixerConstants c;
        const captraw::bw::Status status = captraw::bw::computeMixerConstants(
            test.setting, test.filter, test.inputRed, test.inputGreen,
            test.inputBlue, c);
        CHECK(status == captraw::bw::Status::Ok);
        CHECK(closeTo(c.red, test.red, 1.0e-5));
        CHECK(closeTo(c.green, test.green, 1.0e-5));
        CHECK(closeTo(c.blue, test.blue, 1.0e-5));
        CHECK(closeTo(c.filterCorrection, test.filterCorrection, 1.0e-5));
        CHECK(closeTo(c.kcorec, test.kcorec, 1.0e-5));
        CHECK(closeTo(c.rawRed, test.rawRed, 1.0e-6));
        CHECK(closeTo(c.rawGreen, test.rawGreen, 1.0e-6));
        CHECK(closeTo(c.rawBlue, test.rawBlue, 1.0e-6));
        for (int pixel = 0; pixel < 3; ++pixel) {
            float r = test.pixels[pixel][0];
            float g = test.pixels[pixel][1];
            float b = test.pixels[pixel][2];
            CHECK(captraw::bw::applyMixer(c, r, g, b) ==
                  captraw::bw::Status::Ok);
            const double tolerance =
                std::max(1.0e-4, std::fabs(test.expectedPixels[pixel]) *
                                     2.0e-5);
            CHECK(closeTo(r, test.expectedPixels[pixel], tolerance));
            CHECK(r == g && g == b);
        }
    }
}

void testInvalidMixerInputs() {
    captraw::bw::MixerConstants sentinel;
    sentinel.red = 123.f;
    sentinel.green = 456.f;
    sentinel.blue = 789.f;
    sentinel.kcorec = 0.5f;
    const float invalid[] = {
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        -100.5f,
        200.5f,
    };
    for (const float bad : invalid) {
        captraw::bw::MixerConstants c = sentinel;
        CHECK(captraw::bw::computeMixerConstants("unknown", "None", bad, 10.f,
                                                 20.f, c) ==
              captraw::bw::Status::InvalidArgument);
        CHECK(c.red == 123.f && c.green == 456.f && c.blue == 789.f &&
              c.kcorec == 0.5f);
        c = sentinel;
        CHECK(captraw::bw::computeMixerConstants("unknown", "None", 10.f, bad,
                                                 20.f, c) ==
              captraw::bw::Status::InvalidArgument);
        CHECK(c.red == 123.f && c.green == 456.f && c.blue == 789.f);
        c = sentinel;
        CHECK(captraw::bw::computeMixerConstants("unknown", "None", 10.f, 20.f,
                                                 bad, c) ==
              captraw::bw::Status::InvalidArgument);
        CHECK(c.red == 123.f && c.green == 456.f && c.blue == 789.f);
    }
}

void testApplyEdgesAndInvalidConstants() {
    captraw::bw::MixerConstants c;
    CHECK(captraw::bw::computeMixerConstants("RGB-Abs", "None", 20.f, 30.f,
                                             50.f, c) ==
          captraw::bw::Status::Ok);
    float nan = std::numeric_limits<float>::quiet_NaN();
    float inf = std::numeric_limits<float>::infinity();
    float r = nan, g = 1.f, b = 2.f;
    CHECK(captraw::bw::applyMixer(c, r, g, b) == captraw::bw::Status::Ok);
    CHECK(std::isnan(r) && std::isnan(g) && std::isnan(b));
    r = 1.f; g = inf; b = 2.f;
    CHECK(captraw::bw::applyMixer(c, r, g, b) == captraw::bw::Status::Ok);
    CHECK(std::isinf(r) && r > 0.f && r == g && g == b);

    const float badValues[] = {
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };
    for (const float bad : badValues) {
        captraw::bw::MixerConstants invalid = c;
        r = 11.f; g = 22.f; b = 33.f;
        invalid.red = bad;
        CHECK(captraw::bw::applyMixer(invalid, r, g, b) ==
              captraw::bw::Status::InvalidArgument);
        CHECK(r == 11.f && g == 22.f && b == 33.f);
        invalid = c;
        invalid.green = bad;
        CHECK(captraw::bw::applyMixer(invalid, r, g, b) ==
              captraw::bw::Status::InvalidArgument);
        CHECK(r == 11.f && g == 22.f && b == 33.f);
        invalid = c;
        invalid.blue = bad;
        CHECK(captraw::bw::applyMixer(invalid, r, g, b) ==
              captraw::bw::Status::InvalidArgument);
        CHECK(r == 11.f && g == 22.f && b == 33.f);
        invalid = c;
        invalid.kcorec = bad;
        CHECK(captraw::bw::applyMixer(invalid, r, g, b) ==
              captraw::bw::Status::InvalidArgument);
        CHECK(r == 11.f && g == 22.f && b == 33.f);
        invalid = c;
        invalid.filterCorrection = bad;
        CHECK(captraw::bw::applyMixer(invalid, r, g, b) ==
              captraw::bw::Status::InvalidArgument);
        CHECK(r == 11.f && g == 22.f && b == 33.f);
    }
}

void testStatusMessagesAndDefaultOutput() {
    const char* ok = captraw::bw::statusMessage(captraw::bw::Status::Ok);
    const char* bad = captraw::bw::statusMessage(
        static_cast<captraw::bw::Status>(99));
    CHECK(ok != nullptr && std::strcmp(ok, "Ok") == 0);
    CHECK(bad != nullptr && std::strlen(bad) > 0u);
    CHECK(captraw::bw::statusMessage(captraw::bw::Status::InvalidArgument) !=
          nullptr);
    captraw::bw::MixerConstants defaults;
    CHECK(defaults.kcorec == 1.f && defaults.filterCorrection == 1.f);

    captraw::bw::MixerConstants c;
    CHECK(captraw::bw::computeMixerConstants("BG-Color", "", 0.f, 0.f, 0.f,
                                             c) ==
          captraw::bw::Status::Ok);
    // Unknown filter behaves as identity: no filter correction or scaling.
    CHECK(c.filterCorrection == 1.f && c.kcorec == 1.f);
}

}  // namespace

int main() {
    testFrozenCases();
    testInvalidMixerInputs();
    testApplyEdgesAndInvalidConstants();
    testStatusMessagesAndDefaultOutput();
    std::printf("captraw_blackwhite_smoke: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
