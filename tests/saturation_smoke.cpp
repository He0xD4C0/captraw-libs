// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/saturation.hpp"

#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string_view>

namespace {
using captraw::sat::Settings;
using captraw::sat::Status;
constexpr float kNoise = 1.0f / 65536.0f;
int g_checks = 0;
int g_failures = 0;
#define CHECK(c) do { ++g_checks; if (!(c)) { ++g_failures; std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
bool near(float a, float b, float tol = 0.05f) { return std::fabs(a - b) <= tol; }

struct RGB { float r, g, b; };
const std::array<float, 3> row{0.25f, 0.5f, 0.25f};
Status run(RGB& c, float sat, float vib, const std::array<float,3>& l=row) {
    return captraw::sat::apply(c.r, c.g, c.b, l, Settings{sat, vib});
}

void testIdentityAndStatus() {
    CHECK(std::string_view(captraw::sat::statusMessage(Status::Ok)) == "Ok");
    CHECK(std::string_view(captraw::sat::statusMessage(Status::InvalidArgument)) == "InvalidArgument");
    RGB zero{0.f, 0.f, 0.f};
    CHECK(run(zero, 0.f, 0.f) == Status::Ok);
    CHECK(zero.r == 0.f && zero.g == 0.f && zero.b == 0.f);
    RGB negatives{-123.f, 0.f, 50000.f};
    CHECK(run(negatives, 0.f, 0.f) == Status::Ok);
    CHECK(negatives.r == -123.f && negatives.g == 0.f && negatives.b == 50000.f);
    const RGB original{13107.f, 26214.f, 39321.f};
    for (float bad : {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        RGB c = original;
        CHECK(run(c, bad, 0.f) == Status::InvalidArgument);
        CHECK(c.r == original.r && c.g == original.g && c.b == original.b);
        c = original;
        CHECK(run(c, 0.f, bad) == Status::InvalidArgument);
        CHECK(c.r == original.r && c.g == original.g && c.b == original.b);
        c = original;
        c.r = bad;
        CHECK(run(c, 10.f, 0.f) == Status::InvalidArgument);
        CHECK(std::isnan(c.r) || std::isinf(c.r));
        c = original;
        CHECK(captraw::sat::apply(c.r, c.g, c.b, {bad, 0.5f, 0.25f}, Settings{10.f, 0.f}) == Status::InvalidArgument);
        CHECK(c.r == original.r && c.g == original.g && c.b == original.b);
    }
    CHECK(captraw::sat::kSrgbDefaultLuminance[0] == 0.2126729f);
    CHECK(captraw::sat::kSrgbDefaultLuminance[1] == 0.7151521f);
    CHECK(captraw::sat::kSrgbDefaultLuminance[2] == 0.0721750f);
}

void testSaturation() {
    RGB c{13107.f, 26214.f, 39321.f};
    CHECK(run(c, 50.f, 0.f) == Status::Ok);
    CHECK(near(c.r, 6553.5f) && near(c.g, 26214.f) && near(c.b, 45874.5f));
    c = {13107.f, 26214.f, 39321.f};
    CHECK(run(c, -100.f, 0.f) == Status::Ok);
    CHECK(near(c.r, 26214.f) && near(c.g, 26214.f) && near(c.b, 26214.f));
    // Noise floor applies only with nonzero settings, even to negative deltas.
    c = {0.f, 0.f, 1.f};
    CHECK(run(c, 100.f, 0.f) == Status::Ok);
    CHECK(c.r == kNoise && c.g == kNoise && near(c.b, 1.75f, 0.00001f));
    // Negative channels are floored too.
    c = {-5.f, -5.f, 15.f};
    CHECK(run(c, 100.f, 0.f) == Status::Ok);
    CHECK(c.r == kNoise && c.g == kNoise && near(c.b, 30.f, 0.0001f));
    // No upper clip / no gamma.
    c = {0.f, 65535.f, 65535.f};
    CHECK(run(c, 20.f, 0.f) == Status::Ok);
    CHECK(c.b > 65535.f && c.g > 65535.f);
}

void testVibranceAndOrder() {
    RGB c{13107.f, 26214.f, 39321.f};
    CHECK(run(c, 0.f, 500.f) == Status::Ok);
    CHECK(c.r == kNoise && near(c.g, 26214.f, 0.01f) &&
          near(c.b, 55522.143f, 0.05f));
    c = {13107.f, 26214.f, 39321.f};
    CHECK(run(c, 0.f, -100.f) == Status::Ok);
    CHECK(near(c.r, 15055.488f, 0.05f) && near(c.g, 26214.f, 0.01f) &&
          near(c.b, 37372.512f, 0.05f));
    // Vibrance applies to the original deltas before saturation scaling.
    c = {13107.f, 26214.f, 39321.f};
    CHECK(run(c, 50.f, 500.f) == Status::Ok);
    CHECK(c.r == kNoise && near(c.g, 26214.f, 0.01f) &&
          near(c.b, 70176.21f, 0.1f));
    // Below the normalized-noise threshold deltas pass through unchanged.
    RGB tiny{100.f, 100.f, 100.f};
    CHECK(run(tiny, 0.f, 500.f) == Status::Ok);
    CHECK(tiny.r == 100.f && tiny.g == 100.f && tiny.b == 100.f);
    RGB smallDelta{100.f, 100.5f, 100.f};
    const RGB before = smallDelta;
    CHECK(run(smallDelta, 0.f, 500.f) == Status::Ok);
    CHECK(near(smallDelta.r, before.r, 0.002f) &&
          near(smallDelta.g, before.g, 0.002f) &&
          near(smallDelta.b, before.b, 0.002f));
    // Explicit luminance row changes l, not just default coefficients.
    RGB custom{100.f, 200.f, 400.f};
    CHECK(run(custom, -100.f, 0.f, {0.f, 1.f, 0.f}) == Status::Ok);
    CHECK(near(custom.r, 200.f, 0.001f) && near(custom.g, 200.f, 0.001f) &&
          near(custom.b, 200.f, 0.001f));
}
} // namespace

int main() {
    testIdentityAndStatus();
    testSaturation();
    testVibranceAndOrder();
    std::printf("captraw_saturation_smoke: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
