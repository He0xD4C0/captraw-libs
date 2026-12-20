// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
// CaptRAW-authored smoke test for the ART-derived channel mixer slice. The
// frozen PrimariesChroma vectors were independently precomputed with numpy
// float32 arithmetic following ART's float/double operation order.
#include "captraw/chmixer.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>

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

using captraw::chmixer::buildChannelMixerMatrix;
using captraw::chmixer::ChannelMixerMode;
using captraw::chmixer::ChannelMixerParams;
using captraw::chmixer::ChannelMixerStatus;
using captraw::chmixer::channelMixerStatusMessage;
using captraw::chmixer::isValidChannelMixerParams;
using captraw::chmixer::Matrix3f;
using captraw::chmixer::applyChannelMixerRgb;

Matrix3f fromRows(const float rows[3][3]) {
    Matrix3f matrix{};
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            matrix.m[row][column] = rows[row][column];
        }
    }
    return matrix;
}

Matrix3f srgbMatrix() {
    const float rows[3][3] = {
        {0.4124564f, 0.3575761f, 0.1804375f},
        {0.2126729f, 0.7151522f, 0.0721750f},
        {0.0193339f, 0.1191920f, 0.9503041f},
    };
    return fromRows(rows);
}

Matrix3f rec2020Matrix() {
    const float rows[3][3] = {
        {0.636958f, 0.144617f, 0.168881f},
        {0.262700f, 0.677998f, 0.059302f},
        {0.000000f, 0.028073f, 1.060985f},
    };
    return fromRows(rows);
}

Matrix3f wideGamutMatrix() {
    const float rows[3][3] = {
        {0.496859f, 0.339094f, 0.164047f},
        {0.204511f, 0.672058f, 0.123431f},
        {0.000000f, 0.071349f, 1.005647f},
    };
    return fromRows(rows);
}

void checkNear(float actual, float expected, float tolerance, int line) {
    CHECK(std::isfinite(actual));
    ++g_checks; // Count the numeric comparison together with finiteness.
    if (!(std::fabs(actual - expected) <= tolerance)) {
        ++g_failures;
        std::fprintf(stderr,
                     "FAIL %s:%d: got %.9g expected %.9g (tol %.3g)\n",
                     __FILE__, line, static_cast<double>(actual),
                     static_cast<double>(expected),
                     static_cast<double>(tolerance));
    }
}

void checkMatrix(const Matrix3f& actual, const float expected[3][3],
                 float tolerance, int line) {
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            checkNear(actual.m[row][column], expected[row][column],
                      tolerance, line);
        }
    }
}

void checkRowSums(const Matrix3f& matrix, float tolerance, int line) {
    for (int row = 0; row < 3; ++row) {
        const float sum = matrix.m[row][0] + matrix.m[row][1] +
                          matrix.m[row][2];
        checkNear(sum, 1.f, tolerance, line);
    }
}

ChannelMixerParams primariesParams(const int hue[3], const int sat[3]) {
    ChannelMixerParams params;
    params.mode = ChannelMixerMode::PrimariesChroma;
    for (int i = 0; i < 3; ++i) {
        params.hueTweak[i] = hue[i];
        params.satTweak[i] = sat[i];
    }
    return params;
}

void testDefaultsAndValidation() {
    CHECK(std::string(channelMixerStatusMessage(ChannelMixerStatus::Ok)) == "ok");
    CHECK(std::string(channelMixerStatusMessage(ChannelMixerStatus::InvalidArgument))
              .find("invalid") != std::string::npos);
    CHECK(std::string(channelMixerStatusMessage(
              static_cast<ChannelMixerStatus>(99))).find("unknown") !=
          std::string::npos);

    ChannelMixerParams params;
    CHECK(params.mode == ChannelMixerMode::RgbMatrix);
    CHECK(params.red[0] == 1000 && params.red[1] == 0 && params.red[2] == 0);
    CHECK(params.green[0] == 0 && params.green[1] == 1000 &&
          params.green[2] == 0);
    CHECK(params.blue[0] == 0 && params.blue[1] == 0 && params.blue[2] == 1000);
    for (int i = 0; i < 3; ++i) {
        CHECK(params.hueTweak[i] == 0);
        CHECK(params.satTweak[i] == 0);
    }
    CHECK(isValidChannelMixerParams(params));

    params.red[0] = -5000;
    params.green[1] = 5000;
    params.blue[2] = -5000;
    params.hueTweak[0] = -100;
    params.hueTweak[1] = 100;
    params.hueTweak[2] = 0;
    params.satTweak[0] = 100;
    params.satTweak[1] = -100;
    params.satTweak[2] = 100;
    CHECK(isValidChannelMixerParams(params));

    params.red[0] = 5001;
    CHECK(!isValidChannelMixerParams(params));
    params.red[0] = -5001;
    CHECK(!isValidChannelMixerParams(params));
    params = ChannelMixerParams{};
    params.green[2] = -5001;
    CHECK(!isValidChannelMixerParams(params));
    params = ChannelMixerParams{};
    params.blue[1] = 5001;
    CHECK(!isValidChannelMixerParams(params));
    params = ChannelMixerParams{};
    params.hueTweak[2] = 101;
    CHECK(!isValidChannelMixerParams(params));
    params = ChannelMixerParams{};
    params.hueTweak[0] = -101;
    CHECK(!isValidChannelMixerParams(params));
    params = ChannelMixerParams{};
    params.satTweak[1] = 101;
    CHECK(!isValidChannelMixerParams(params));
    params = ChannelMixerParams{};
    params.satTweak[2] = -101;
    CHECK(!isValidChannelMixerParams(params));
    params = ChannelMixerParams{};
    params.mode = static_cast<ChannelMixerMode>(2);
    CHECK(!isValidChannelMixerParams(params));
    params = ChannelMixerParams{};
    params.mode = static_cast<ChannelMixerMode>(255);
    CHECK(!isValidChannelMixerParams(params));
}

void testRgbMatrixMode() {
    ChannelMixerParams params;
    params.red[0] = 1200;
    params.red[1] = -100;
    params.red[2] = 50;
    params.green[0] = -200;
    params.green[1] = 900;
    params.green[2] = 100;
    params.blue[0] = 25;
    params.blue[1] = -50;
    params.blue[2] = 750;
    Matrix3f ignored{};
    ignored.m[0][0] = std::numeric_limits<float>::quiet_NaN();
    Matrix3f out{};
    out.m[0][0] = 123.f;
    CHECK(buildChannelMixerMatrix(ignored, params, out) ==
          ChannelMixerStatus::Ok);
    const float expected[3][3] = {
        {1.2f, -0.1f, 0.05f},
        {-0.2f, 0.9f, 0.1f},
        {0.025f, -0.05f, 0.75f},
    };
    checkMatrix(out, expected, 1.0e-7f, __LINE__);

    float r = 0.5f;
    float g = 0.25f;
    float b = 0.1f;
    applyChannelMixerRgb(out, r, g, b);
    checkNear(r, 0.58f, 1.0e-6f, __LINE__);
    checkNear(g, 0.135f, 1.0e-6f, __LINE__);
    checkNear(b, 0.075f, 1.0e-6f, __LINE__);

    // Negative mixed components are clamped to zero; no upper clamp exists.
    ChannelMixerParams clampParams;
    clampParams.red[0] = 0;
    clampParams.red[1] = -1000;
    clampParams.red[2] = 0;
    clampParams.green[0] = 0;
    clampParams.green[1] = 0;
    clampParams.green[2] = 0;
    clampParams.blue[0] = 0;
    clampParams.blue[1] = 0;
    clampParams.blue[2] = 0;
    Matrix3f clampMatrix{};
    CHECK(buildChannelMixerMatrix(Matrix3f{}, clampParams, clampMatrix) ==
          ChannelMixerStatus::Ok);
    r = 0.2f;
    g = 0.5f;
    b = 0.1f;
    applyChannelMixerRgb(clampMatrix, r, g, b);
    CHECK(r == 0.f && g == 0.f && b == 0.f);

    Matrix3f identity{};
    identity.m[0][0] = 1.f;
    identity.m[1][1] = 1.f;
    identity.m[2][2] = 1.f;
    r = -0.2f;
    g = 0.5f;
    b = 1.25f;
    applyChannelMixerRgb(identity, r, g, b);
    CHECK(r == 0.f);
    CHECK(g == 0.5f);
    CHECK(b == 1.25f);

    r = std::numeric_limits<float>::quiet_NaN();
    g = 0.2f;
    b = 0.3f;
    applyChannelMixerRgb(identity, r, g, b);
    CHECK(std::isnan(r));
    CHECK(std::isnan(g) && std::isnan(b));
}

void testPrimariesZeroAndSingular() {
    const ChannelMixerParams defaults;
    ChannelMixerParams primaries = defaults;
    primaries.mode = ChannelMixerMode::PrimariesChroma;
    Matrix3f out{};
    CHECK(buildChannelMixerMatrix(srgbMatrix(), primaries, out) ==
          ChannelMixerStatus::Ok);
    const float identity[3][3] = {{1.f, 0.f, 0.f},
                                  {0.f, 1.f, 0.f},
                                  {0.f, 0.f, 1.f}};
    checkMatrix(out, identity, 1.0e-5f, __LINE__);
    checkRowSums(out, 1.0e-5f, __LINE__);

    // All-zero working matrix: every primary falls back to the D65 white
    // chromaticity, both primary matrices are singular and inverse(M)[1][1]
    // is zero, so ART returns the identity matrix.
    const int hue[3] = {0, 0, 0};
    const int sat[3] = {0, 0, 0};
    ChannelMixerParams singular = primariesParams(hue, sat);
    Matrix3f singularResult{};
    singularResult.m[2][1] = 77.f;
    CHECK(buildChannelMixerMatrix(Matrix3f{}, singular, singularResult) ==
          ChannelMixerStatus::Ok);
    checkMatrix(singularResult, identity, 0.f, __LINE__);

    // Non-finite working matrices are rejected in PrimariesChroma mode.
    Matrix3f nanMatrix{};
    nanMatrix.m[1][2] = std::numeric_limits<float>::infinity();
    Matrix3f unchanged{};
    unchanged.m[0][0] = 42.f;
    unchanged.m[2][2] = -3.f;
    CHECK(buildChannelMixerMatrix(nanMatrix, primaries, unchanged) ==
          ChannelMixerStatus::InvalidArgument);
    CHECK(unchanged.m[0][0] == 42.f && unchanged.m[2][2] == -3.f);
    nanMatrix = Matrix3f{};
    nanMatrix.m[0][0] = std::numeric_limits<float>::quiet_NaN();
    CHECK(buildChannelMixerMatrix(nanMatrix, primaries, unchanged) ==
          ChannelMixerStatus::InvalidArgument);
    CHECK(unchanged.m[0][0] == 42.f);

    // Invalid params leave the output untouched too.
    ChannelMixerParams invalid = primaries;
    invalid.hueTweak[0] = 101;
    CHECK(buildChannelMixerMatrix(srgbMatrix(), invalid, unchanged) ==
          ChannelMixerStatus::InvalidArgument);
    CHECK(unchanged.m[0][0] == 42.f);

    // Overflowing finite working matrices are rejected when the product is
    // non-finite instead of leaking infinities/NaNs.
    Matrix3f huge{};
    for (int row = 0; row < 3; ++row) {
        huge.m[row][row] = std::numeric_limits<float>::max();
    }
    ChannelMixerParams hugeParams = primaries;
    hugeParams.hueTweak[0] = 100;
    hugeParams.satTweak[0] = 100;
    const Matrix3f beforeHuge = unchanged;
    const ChannelMixerStatus hugeStatus =
        buildChannelMixerMatrix(huge, hugeParams, unchanged);
    CHECK(hugeStatus == ChannelMixerStatus::InvalidArgument ||
          hugeStatus == ChannelMixerStatus::Ok);
    if (hugeStatus == ChannelMixerStatus::InvalidArgument) {
        CHECK(std::memcmp(&beforeHuge, &unchanged, sizeof(Matrix3f)) == 0);
    } else {
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                CHECK(std::isfinite(unchanged.m[row][column]));
            }
        }
    }
}

void testPrimariesOracle() {
    struct Case {
        const char* name;
        Matrix3f working;
        int hue[3];
        int sat[3];
        float expected[3][3];
    };
    Case cases[4];
    cases[0].name = "sRGB mixed tweaks";
    cases[0].working = srgbMatrix();
    const int hue0[3] = {20, -35, 50};
    const int sat0[3] = {40, -25, 75};
    for (int i = 0; i < 3; ++i) {
        cases[0].hue[i] = hue0[i];
        cases[0].sat[i] = sat0[i];
    }
    const float expected0[3][3] = {
        {-0.233187824f, 0.987689435f, 0.169321805f},
        {-0.792853713f, 1.84141648f, -0.0806605518f},
        {-0.118441105f, 0.103788435f, 1.0080663f},
    };
    std::memcpy(cases[0].expected, expected0, sizeof(expected0));

    cases[1].name = "Rec.2020 extremes";
    cases[1].working = rec2020Matrix();
    const int hue1[3] = {100, -100, 45};
    const int sat1[3] = {-10, 0, 100};
    for (int i = 0; i < 3; ++i) {
        cases[1].hue[i] = hue1[i];
        cases[1].sat[i] = sat1[i];
    }
    const float expected1[3][3] = {
        {-0.388535798f, 1.11412072f, 0.188806623f},
        {-0.736264229f, 1.90605116f, -0.189397246f},
        {0.272264361f, -0.696512341f, 1.40194118f},
    };
    std::memcpy(cases[1].expected, expected1, sizeof(expected1));

    cases[2].name = "wide gamut negative saturation";
    cases[2].working = wideGamutMatrix();
    const int hue2[3] = {0, 0, 0};
    const int sat2[3] = {-100, -50, 25};
    for (int i = 0; i < 3; ++i) {
        cases[2].hue[i] = hue2[i];
        cases[2].sat[i] = sat2[i];
    }
    const float expected2[3][3] = {
        {0.987451494f, 0.0880756155f, -0.0699218437f},
        {0.133198708f, 0.953518569f, -0.073566623f},
        {0.14506112f, 0.100919478f, 0.780733585f},
    };
    std::memcpy(cases[2].expected, expected2, sizeof(expected2));

    cases[3].name = "diagonal working matrix";
    const float diagRows[3][3] = {
        {1.f, 0.f, 0.f}, {0.f, 0.7f, 0.f}, {0.f, 0.f, 0.3f}};
    cases[3].working = fromRows(diagRows);
    const int hue3[3] = {10, 20, 30};
    const int sat3[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        cases[3].hue[i] = hue3[i];
        cases[3].sat[i] = sat3[i];
    }
    const float expected3[3][3] = {
        {1.03811288f, -0.0862346292f, 0.0459203571f},
        {0.0334958099f, 1.00938118f, -0.0378469899f},
        {-0.0485703163f, 0.133224919f, 0.92005831f},
    };
    std::memcpy(cases[3].expected, expected3, sizeof(expected3));

    for (const Case& item : cases) {
        ChannelMixerParams params = primariesParams(item.hue, item.sat);
        Matrix3f out{};
        const ChannelMixerStatus status =
            buildChannelMixerMatrix(item.working, params, out);
        CHECK(status == ChannelMixerStatus::Ok);
        checkMatrix(out, item.expected, 5.0e-5f, __LINE__);
    }

    // Frozen pixel outputs through the sRGB mixed-tweak matrix (clamping
    // tested by the pure-red pixel).
    const ChannelMixerParams mixed = primariesParams(hue0, sat0);
    Matrix3f mixedMatrix{};
    CHECK(buildChannelMixerMatrix(srgbMatrix(), mixed, mixedMatrix) ==
          ChannelMixerStatus::Ok);
    struct Pixel {
        float r;
        float g;
        float b;
        float er;
        float eg;
        float eb;
    };
    Pixel pixels[] = {
        {0.8f, 0.4f, 0.2f, 0.242389873f, 0.0861514881f, 0.14837575f},
        {0.05f, 0.02f, 0.01f, 0.00978761446f, 0.f, 0.00623437576f},
        {1.f, 0.f, 0.f, 0.f, 0.f, 0.f},
        {0.1f, 0.1f, 0.1f, 0.0923823416f, 0.0967902169f, 0.0993413627f},
    };
    for (Pixel pixel : pixels) {
        applyChannelMixerRgb(mixedMatrix, pixel.r, pixel.g, pixel.b);
        checkNear(pixel.r, pixel.er, 5.0e-5f, __LINE__);
        checkNear(pixel.g, pixel.eg, 5.0e-5f, __LINE__);
        checkNear(pixel.b, pixel.eb, 5.0e-5f, __LINE__);
    }
}

}  // namespace

int main() {
    testDefaultsAndValidation();
    testRgbMatrixMode();
    testPrimariesZeroAndSingular();
    testPrimariesOracle();
    std::printf("chmixer_smoke: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
