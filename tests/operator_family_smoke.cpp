// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// First operator-family chain smoke: exposure (EV +0.5) -> channel mixer
// (ART RGB matrix) -> white balance (3200 K, green/equal 1) -> soft-light
// (strength 50) -> tone curve (two-point linear (0,0.25)-(1,0.75)) ->
// saturation/vibrance (20-byte params: +30%, +20%, luminance row
// {0.20,0.70,0.10}) on an RGB32F_LINEAR image with padding stride and a
// contained ROI. All execution goes through the public kernel C ABI and six
// dynamically loaded modules;
// this file includes no
// kernel-private header.
//
// The STAGE1..STAGE5 frozen pixel arrays were independently precomputed
// with numpy float32 (float64 exp2 for exposure; ART's operation order for
// the RGB matrix; white-balance double multipliers from the existing
// independent Python snapshot; 65536-entry encode/decode tables and
// lookup/clamp rules for soft-light; ART LIM and hue-preserving RGBTone
// formula for the two-point linear tone curve). They are a frozen mathematical
// oracle, not an ART runtime or renderer output. Stages 1-3 use tolerance
// 0.01, stage 4 tolerance 0.05 and stage 5 tolerance 0.25 for libm/table
// rounding differences; the negative channel clamped by the mixer is also
// checked as exactly zero.
#include "captraw/kernel.h"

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

constexpr int32_t kWidth = 4;
constexpr int32_t kHeight = 3;
constexpr std::size_t kStrideFloats = 14u;
constexpr std::size_t kStorageFloats = kStrideFloats * 3u;
constexpr float kSentinel = -555.0f;
const captraw_rect kRoi = {1, 1, 2, 2};

constexpr float kStage1[4][3] = {
    {4242.64062f, 141.421356f, 707.106812f},
    {141.421356f, 282.842712f, 70.7106781f},
    {169.705627f, 339.411255f, 509.116882f},
    {989.949524f, 707.106812f, 424.264069f},
};

constexpr float kStage2[4][3] = {
    {5112.38232f, 0.0f, 629.325012f},
    {144.956894f, 233.345245f, 42.4264069f},
    {195.161469f, 322.440674f, 369.109711f},
    {1138.44202f, 480.832581f, 307.591461f},
};

constexpr float kStage3[4][3] = {
    {9915.50488f, 0.0f, 236.841583f},
    {281.14502f, 233.345245f, 15.9668484f},
    {378.517181f, 322.440674f, 138.911575f},
    {2208.01709f, 480.832581f, 115.759659f},
};

constexpr float kStage4[4][3] = {
    {9058.62207f, 0.0f, 134.245346f},
    {161.828644f, 132.079102f, 8.05868435f},
    {223.025238f, 187.709274f, 75.0592804f},
    {1462.7395f, 287.752228f, 61.7832451f},
};

constexpr float kStage5[4][3] = {
    {20913.0605f, 16383.75f, 16450.873f},
    {16464.6641f, 16449.7891f, 16387.7793f},
    {16495.2617f, 16477.6035f, 16421.2793f},
    {17115.1191f, 16527.627f, 16414.6426f},
};

// Stage 6 independently precomputed with numpy float32 from kStage5 using
// sign*|d/65535|^(1-20/1000)*65535 above 2^-16, factor 1+30/100, floor 2^-16.
constexpr float kStage6[4][3] = {
    {22278.55f, 16004.11f, 16097.32f},
    {16474.29f, 16451.68f, 16358.63f},
    {16505.71f, 16478.86f, 16394.26f},
    {17324.12f, 16476.84f, 16314.48f},
};

const float kRoiInput[4][3] = {
    {3000.0f, 100.0f, 500.0f},
    {100.0f, 200.0f, 50.0f},
    {120.0f, 240.0f, 360.0f},
    {700.0f, 500.0f, 300.0f},
};

struct LoadedOperator {
    captraw_module_handle *handle = nullptr;
    const captraw_operator_descriptor *op = nullptr;
};

void pack_u32(std::uint32_t value, std::uint8_t *bytes) {
    bytes[0] = static_cast<std::uint8_t>(value & 0xFFu);
    bytes[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
    bytes[2] = static_cast<std::uint8_t>((value >> 16u) & 0xFFu);
    bytes[3] = static_cast<std::uint8_t>((value >> 24u) & 0xFFu);
}

void pack_f32(float value, std::uint8_t *bytes) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    pack_u32(bits, bytes);
}

void pack_u16(std::uint16_t value, std::uint8_t *bytes) {
    bytes[0] = static_cast<std::uint8_t>(value & 0xFFu);
    bytes[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
}

void pack_u64(std::uint64_t value, std::uint8_t *bytes) {
    for (int byte = 0; byte < 8; ++byte) {
        bytes[byte] = static_cast<std::uint8_t>((value >> (byte * 8)) & 0xFFu);
    }
}

void pack_f64(double value, std::uint8_t *bytes) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    pack_u64(bits, bytes);
}

void pack_i32(std::int32_t value, std::uint8_t *bytes) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    pack_u32(bits, bytes);
}

bool loadOperator(const char *path, const char *moduleId, const char *operatorId,
                  LoadedOperator &loaded) {
    const captraw_module_identity identity = {moduleId, {1u, 0u, 0u}};
    const captraw_module_load_status status =
        captraw_module_load(path, &identity, &loaded.handle);
    CHECK(status == CAPTRAW_MODULE_LOAD_OK);
    CHECK(loaded.handle != nullptr);
    if (status != CAPTRAW_MODULE_LOAD_OK || loaded.handle == nullptr) {
        std::fprintf(stderr,
                     "operator_family_smoke: cannot load %s (%s): %s\n",
                     path, moduleId,
                     captraw_module_load_error_message(status));
        return false;
    }
    const captraw_module_descriptor *const descriptor =
        captraw_module_handle_descriptor(loaded.handle);
    CHECK(descriptor != nullptr);
    if (descriptor == nullptr || descriptor->operator_count != 1u ||
        descriptor->operators == nullptr) {
        std::fprintf(stderr, "operator_family_smoke: invalid descriptor for %s\n",
                     moduleId);
        return false;
    }
    CHECK(captraw_module_manifest_validate(&descriptor->manifest) ==
          CAPTRAW_OK);
    CHECK(std::strcmp(descriptor->manifest.id, moduleId) == 0);
    CHECK(descriptor->manifest.backend_mask == CAPTRAW_BACKEND_FLAG_CPU);
    const captraw_operator_descriptor *const op = &descriptor->operators[0];
    CHECK(captraw_operator_descriptor_validate(op) == CAPTRAW_OK);
    CHECK(std::strcmp(op->id, operatorId) == 0);
    CHECK(op->input_format == CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    CHECK(op->output_format == CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    loaded.op = op;
    return true;
}

void unloadOperator(LoadedOperator &loaded) {
    captraw_module_unload(&loaded.handle);
    CHECK(loaded.handle == nullptr);
    loaded.op = nullptr;
}

captraw_buffer_view makeView(std::vector<float> &buffer) {
    captraw_buffer_view view = {};
    view.data = buffer.data();
    view.size_bytes =
        static_cast<std::uint64_t>(buffer.size() * sizeof(float));
    view.width = kWidth;
    view.height = kHeight;
    view.row_stride_bytes =
        static_cast<std::uint64_t>(kStrideFloats * sizeof(float));
    view.format = CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR;
    return view;
}

std::size_t roiPixelOffset(std::size_t roiIndex) {
    const std::size_t row = roiIndex / 2u;
    const std::size_t column = roiIndex % 2u;
    return (static_cast<std::size_t>(kRoi.y) + row) * kStrideFloats +
           (static_cast<std::size_t>(kRoi.x) + column) * 3u;
}

bool isRoiFloat(std::size_t index) {
    if (index >= kStorageFloats) {
        return false;
    }
    const std::size_t row = index / kStrideFloats;
    const std::size_t within = index % kStrideFloats;
    if (row < 1u || row > 2u || within >= 9u) {
        return false;
    }
    const std::size_t x = within / 3u;
    return x == 1u || x == 2u;
}

bool stageMatches(const std::vector<float> &actual,
                  const float expected[4][3], float tolerance) {
    for (std::size_t index = 0u; index < kStorageFloats; ++index) {
        if (!isRoiFloat(index)) {
            if (actual[index] != kSentinel) {
                return false;
            }
        }
    }
    for (std::size_t pixel = 0u; pixel < 4u; ++pixel) {
        const std::size_t offset = roiPixelOffset(pixel);
        for (std::size_t channel = 0u; channel < 3u; ++channel) {
            const float got = actual[offset + channel];
            if (!std::isfinite(got) ||
                std::fabs(got - expected[pixel][channel]) > tolerance) {
                return false;
            }
        }
    }
    return true;
}

captraw_status runStage(const captraw_operator_descriptor &op,
                        std::vector<float> &input, std::vector<float> &output,
                        const void *params, std::uint64_t paramsSize,
                        const captraw_cancel_token *cancel = nullptr) {
    captraw_buffer_view inputView = makeView(input);
    captraw_buffer_view outputView = makeView(output);
    captraw_execute_options options = {};
    options.output_roi = &kRoi;
    options.params = params;
    options.params_size = paramsSize;
    options.cancel = cancel;
    return captraw_execute_serial(&op, &inputView, &outputView, &options);
}

struct CancelProbe {
    std::int32_t calls;
    std::int32_t cancel_at;
};

std::int32_t probeCancel(void *userData) {
    CancelProbe *const probe = static_cast<CancelProbe *>(userData);
    ++probe->calls;
    return (probe->cancel_at != 0 && probe->calls >= probe->cancel_at) ? 1 : 0;
}

void runChain(const LoadedOperator &exposure,
              const LoadedOperator &chmixer,
              const LoadedOperator &whitebalance,
              const LoadedOperator &softlight,
              const LoadedOperator &tonecurve,
              const LoadedOperator &saturation,
              const std::uint8_t *exposureParams,
              const std::uint8_t *chmixerParams,
              const std::uint8_t *whitebalanceParams,
              const std::uint8_t *softlightParams,
              const std::uint8_t *tonecurveParams,
              const std::uint8_t *saturationParams) {
    std::vector<float> input(kStorageFloats, 250.0f);
    // Padding floats are distinct from pixel data and must survive untouched.
    for (int32_t row = 0; row < kHeight; ++row) {
        input[static_cast<std::size_t>(row) * kStrideFloats + 12u] = 777.0f;
        input[static_cast<std::size_t>(row) * kStrideFloats + 13u] = 888.0f;
    }
    for (std::size_t pixel = 0u; pixel < 4u; ++pixel) {
        const std::size_t offset = roiPixelOffset(pixel);
        for (std::size_t channel = 0u; channel < 3u; ++channel) {
            input[offset + channel] = kRoiInput[pixel][channel];
        }
    }
    const std::vector<float> inputBefore = input;
    std::vector<float> stage1(kStorageFloats, kSentinel);
    std::vector<float> stage2(kStorageFloats, kSentinel);
    std::vector<float> stage3(kStorageFloats, kSentinel);
    std::vector<float> stage4(kStorageFloats, kSentinel);
    std::vector<float> stage5(kStorageFloats, kSentinel);
    std::vector<float> stage6(kStorageFloats, kSentinel);

    CHECK(runStage(*exposure.op, input, stage1, exposureParams, 4u) ==
          CAPTRAW_OK);
    CHECK(input == inputBefore);
    CHECK(stageMatches(stage1, kStage1, 0.01f));
    CHECK(runStage(*chmixer.op, stage1, stage2, chmixerParams, 40u) ==
          CAPTRAW_OK);
    CHECK(stageMatches(stage2, kStage2, 0.01f));
    CHECK(stage2[roiPixelOffset(0u) + 1u] == 0.0f);
    CHECK(runStage(*whitebalance.op, stage2, stage3, whitebalanceParams, 36u) ==
          CAPTRAW_OK);
    CHECK(stageMatches(stage3, kStage3, 0.01f));
    CHECK(stage3[roiPixelOffset(0u) + 1u] == 0.0f);
    CHECK(stageMatches(stage2, kStage2, 0.01f));
    CHECK(runStage(*softlight.op, stage3, stage4, softlightParams, 4u) ==
          CAPTRAW_OK);
    CHECK(stageMatches(stage4, kStage4, 0.05f));
    CHECK(stage4[roiPixelOffset(0u) + 1u] == 0.0f);
    CHECK(stageMatches(stage3, kStage3, 0.01f));
    CHECK(runStage(*tonecurve.op, stage4, stage5, tonecurveParams, 48u) ==
          CAPTRAW_OK);
    CHECK(stageMatches(stage5, kStage5, 0.25f));
    CHECK(stageMatches(stage4, kStage4, 0.05f));
    CHECK(runStage(*saturation.op, stage5, stage6, saturationParams, 20u) ==
          CAPTRAW_OK);
    CHECK(stageMatches(stage6, kStage6, 0.5f));
    CHECK(stageMatches(stage5, kStage5, 0.25f));

    // A presented display-sized summary line of the final ROI for human log
    // review; numeric checks above are authoritative.
    std::printf("operator_family final ROI:");
    for (std::size_t pixel = 0u; pixel < 4u; ++pixel) {
        const std::size_t offset = roiPixelOffset(pixel);
        std::printf(" (%.3f,%.3f,%.3f)", static_cast<double>(stage6[offset]),
                    static_cast<double>(stage6[offset + 1u]),
                    static_cast<double>(stage6[offset + 2u]));
    }
    std::printf("\n");
}

void testCancelMidChain(const LoadedOperator &exposure,
                        const LoadedOperator &chmixer,
                        const LoadedOperator &whitebalance,
                        const LoadedOperator &softlight,
                        const LoadedOperator &tonecurve,
                        const LoadedOperator &saturation,
                        const std::uint8_t *exposureParams,
                        const std::uint8_t *chmixerParams,
                        const std::uint8_t *whitebalanceParams,
                        const std::uint8_t *softlightParams,
                        const std::uint8_t *tonecurveParams,
                        const std::uint8_t *saturationParams) {
    std::vector<float> input(kStorageFloats, 250.0f);
    for (std::size_t pixel = 0u; pixel < 4u; ++pixel) {
        const std::size_t offset = roiPixelOffset(pixel);
        for (std::size_t channel = 0u; channel < 3u; ++channel) {
            input[offset + channel] = kRoiInput[pixel][channel];
        }
    }
    std::vector<float> stage1(kStorageFloats, kSentinel);
    CHECK(runStage(*exposure.op, input, stage1, exposureParams, 4u) ==
          CAPTRAW_OK);
    std::vector<float> stage2(kStorageFloats, kSentinel);
    CancelProbe probe = {0, 1};
    captraw_cancel_token token = {&probe, &probeCancel};
    CHECK(runStage(*chmixer.op, stage1, stage2, chmixerParams, 40u, &token) ==
          CAPTRAW_ERR_CANCELLED);
    CHECK(probe.calls == 1);
    CHECK(stage2 == std::vector<float>(kStorageFloats, kSentinel));
    CHECK(stageMatches(stage1, kStage1, 0.01f));
    (void)softlightParams;

    // A second chain prefix: finish mixer, then cancel white balance at its
    // first row poll; the partial stage remains untouched and equals stage2.
    std::vector<float> stage2Valid(kStorageFloats, kSentinel);
    CHECK(runStage(*chmixer.op, stage1, stage2Valid, chmixerParams, 40u) ==
          CAPTRAW_OK);
    CHECK(stageMatches(stage2Valid, kStage2, 0.01f));
    CancelProbe wbProbe = {0, 1};
    captraw_cancel_token wbToken = {&wbProbe, &probeCancel};
    std::vector<float> stage3Cancelled(kStorageFloats, kSentinel);
    CHECK(runStage(*whitebalance.op, stage2Valid, stage3Cancelled,
                   whitebalanceParams, 36u, &wbToken) ==
          CAPTRAW_ERR_CANCELLED);
    CHECK(wbProbe.calls == 1);
    CHECK(stage3Cancelled ==
          std::vector<float>(kStorageFloats, kSentinel));
    CHECK(stageMatches(stage2Valid, kStage2, 0.01f));

    // Bad soft-light strength is rejected before writing the last stage.
    const float badStrength = std::numeric_limits<float>::quiet_NaN();
    std::uint8_t badParam[4] = {};
    pack_f32(badStrength, badParam);
    std::vector<float> guarded(kStorageFloats, kSentinel);
    CHECK(runStage(*softlight.op, stage2, guarded, badParam, 4u) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(guarded == std::vector<float>(kStorageFloats, kSentinel));

    // Malformed tone-curve container is rejected before touching stage4.
    std::uint8_t badCurve[48] = {};
    std::memcpy(badCurve, tonecurveParams, sizeof(badCurve));
    badCurve[0] = 0u;
    std::vector<float> guardedCurve(kStorageFloats, kSentinel);
    CHECK(runStage(*tonecurve.op, stage2Valid, guardedCurve, badCurve, 48u) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(guardedCurve == std::vector<float>(kStorageFloats, kSentinel));

    // Saturation cancels before its first row, and malformed params reject.
    CancelProbe satProbe = {0, 1};
    captraw_cancel_token satToken = {&satProbe, &probeCancel};
    std::vector<float> cancelledStage6(kStorageFloats, kSentinel);
    CHECK(runStage(*saturation.op, stage2Valid, cancelledStage6,
                   saturationParams, 20u, &satToken) ==
          CAPTRAW_ERR_CANCELLED);
    CHECK(satProbe.calls == 1);
    CHECK(cancelledStage6 ==
          std::vector<float>(kStorageFloats, kSentinel));
    std::vector<float> badStage6(kStorageFloats, kSentinel);
    CHECK(runStage(*saturation.op, stage2Valid, badStage6,
                   saturationParams, 12u) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(badStage6 == std::vector<float>(kStorageFloats, kSentinel));
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 7 || argv[1] == nullptr || argv[2] == nullptr ||
        argv[3] == nullptr || argv[4] == nullptr || argv[5] == nullptr ||
        argv[6] == nullptr) {
        std::fprintf(stderr,
                     "usage: %s <exposure-module> <chmixer-module> "
                     "<whitebalance-module> <softlight-module> "
                     "<tonecurve-module> <saturation-module>\n",
                     argc > 0 && argv[0] != nullptr ? argv[0]
                                                     : "operator_family_smoke");
        return 2;
    }
    LoadedOperator exposure;
    LoadedOperator chmixer;
    LoadedOperator whitebalance;
    LoadedOperator softlight;
    LoadedOperator tonecurve;
    LoadedOperator saturation;
    const bool exposureOk = loadOperator(
        argv[1], "captraw.modules.exposure", "captraw.exposure", exposure);
    const bool chmixerOk = loadOperator(
        argv[2], "captraw.modules.chmixer", "captraw.chmixer", chmixer);
    const bool whitebalanceOk = loadOperator(
        argv[3], "captraw.modules.whitebalance", "captraw.whitebalance",
        whitebalance);
    const bool softlightOk = loadOperator(
        argv[4], "captraw.modules.softlight", "captraw.softlight", softlight);
    const bool tonecurveOk = loadOperator(
        argv[5], "captraw.modules.tonecurve", "captraw.tonecurve", tonecurve);
    const bool saturationOk = loadOperator(
        argv[6], "captraw.modules.saturation", "captraw.saturation", saturation);
    if (!exposureOk || !chmixerOk || !whitebalanceOk || !softlightOk ||
        !tonecurveOk || !saturationOk) {
        unloadOperator(exposure);
        unloadOperator(chmixer);
        unloadOperator(whitebalance);
        unloadOperator(softlight);
        unloadOperator(tonecurve);
        unloadOperator(saturation);
        std::printf("captraw_operator_family_smoke: %d checks, %d failures\n",
                    g_checks, g_failures);
        return 1;
    }

    std::uint8_t exposureParams[4] = {};
    pack_f32(0.5f, exposureParams);
    std::uint8_t chmixerParams[40] = {};
    pack_i32(0, chmixerParams);
    const int32_t coefficients[9] = {1200, -100, 50, -200, 900, 100,
                                     25, -50, 750};
    for (std::size_t index = 0u; index < 9u; ++index) {
        pack_i32(coefficients[index], chmixerParams + 4u + index * 4u);
    }
    std::uint8_t whitebalanceParams[36] = {};
    pack_u32(0x31425743u, whitebalanceParams);      // "CWB1"
    pack_u16(1u, whitebalanceParams + 4u);          // version
    pack_u16(0u, whitebalanceParams + 6u);          // flags
    pack_u32(0u, whitebalanceParams + 8u);          // reserved
    pack_f64(3200.0, whitebalanceParams + 12u);     // temperature K
    pack_f64(1.0, whitebalanceParams + 20u);        // green
    pack_f64(1.0, whitebalanceParams + 28u);        // equal
    std::uint8_t softlightParams[4] = {};
    pack_f32(50.0f, softlightParams);
    std::uint8_t tonecurveParams[48] = {};
    pack_u32(0x31505443u, tonecurveParams);      // "CTP1"
    pack_u16(1u, tonecurveParams + 4u);          // version
    pack_u16(0u, tonecurveParams + 6u);          // flags
    pack_u32(2u, tonecurveParams + 8u);          // point_count
    pack_u32(0u, tonecurveParams + 12u);         // reserved
    pack_f64(0.0, tonecurveParams + 16u);        // point 0 x
    pack_f64(0.25, tonecurveParams + 24u);       // point 0 y
    pack_f64(1.0, tonecurveParams + 32u);        // point 1 x
    pack_f64(0.75, tonecurveParams + 40u);       // point 1 y
    std::uint8_t saturationParams[20] = {};
    pack_f32(30.0f, saturationParams);
    pack_f32(20.0f, saturationParams + 4u);
    pack_f32(0.20f, saturationParams + 8u);
    pack_f32(0.70f, saturationParams + 12u);
    pack_f32(0.10f, saturationParams + 16u);

    runChain(exposure, chmixer, whitebalance, softlight, tonecurve, saturation,
             exposureParams, chmixerParams, whitebalanceParams,
             softlightParams, tonecurveParams, saturationParams);
    testCancelMidChain(exposure, chmixer, whitebalance, softlight, tonecurve,
                       saturation,
                       exposureParams, chmixerParams, whitebalanceParams,
                       softlightParams, tonecurveParams, saturationParams);

    unloadOperator(tonecurve);
    unloadOperator(saturation);
    unloadOperator(softlight);
    unloadOperator(whitebalance);
    unloadOperator(chmixer);
    unloadOperator(exposure);
    std::printf("captraw_operator_family_smoke: %d checks, %d failures\n",
                g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
