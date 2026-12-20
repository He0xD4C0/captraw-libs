// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
// CaptRAW-authored smoke test for the ART-derived channel-mixer module.
#include "captraw/kernel.h"

#include "captraw/chmixer.hpp"

#include <algorithm>
#include <array>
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

using captraw::chmixer::buildChannelMixerMatrix;
using captraw::chmixer::ChannelMixerMode;
using captraw::chmixer::ChannelMixerParams;
using captraw::chmixer::ChannelMixerStatus;
using captraw::chmixer::Matrix3f;
using captraw::chmixer::applyChannelMixerRgb;

const captraw_module_identity kChmixerIdentity = {
    "captraw.modules.chmixer",
    {1u, 0u, 0u},
};

captraw_buffer_view make_view(
    void *data, std::uint64_t size_bytes, int32_t width, int32_t height,
    std::uint64_t stride_bytes, captraw_pixel_format format) {
    captraw_buffer_view view = {};
    view.data = data;
    view.size_bytes = size_bytes;
    view.width = width;
    view.height = height;
    view.row_stride_bytes = stride_bytes;
    view.format = format;
    return view;
}

ChannelMixerParams rgbParams() {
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
    return params;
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

Matrix3f srgbMatrix() {
    Matrix3f matrix{};
    const float rows[3][3] = {
        {0.4124564f, 0.3575761f, 0.1804375f},
        {0.2126729f, 0.7151522f, 0.0721750f},
        {0.0193339f, 0.1191920f, 0.9503041f},
    };
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            matrix.m[row][column] = rows[row][column];
        }
    }
    return matrix;
}

void pack_u32(std::uint32_t value, std::uint8_t *bytes) {
    bytes[0] = static_cast<std::uint8_t>(value & 0xFFu);
    bytes[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
    bytes[2] = static_cast<std::uint8_t>((value >> 16u) & 0xFFu);
    bytes[3] = static_cast<std::uint8_t>((value >> 24u) & 0xFFu);
}

void pack_i32(std::int32_t value, std::uint8_t *bytes) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    pack_u32(bits, bytes);
}

void pack_f32(float value, std::uint8_t *bytes) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    pack_u32(bits, bytes);
}

std::array<std::uint8_t, 40> packRgbPayload(const ChannelMixerParams &params) {
    std::array<std::uint8_t, 40> bytes = {};
    pack_i32(0, bytes.data());
    for (int channel = 0; channel < 3; ++channel) {
        pack_i32(params.red[channel], bytes.data() + 4 + channel * 4);
        pack_i32(params.green[channel], bytes.data() + 16 + channel * 4);
        pack_i32(params.blue[channel], bytes.data() + 28 + channel * 4);
    }
    return bytes;
}

std::array<std::uint8_t, 64> packPrimariesPayload(
    const Matrix3f &rgbToXyz, const int hue[3], const int sat[3]) {
    std::array<std::uint8_t, 64> bytes = {};
    pack_i32(1, bytes.data());
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            pack_f32(rgbToXyz.m[row][column],
                     bytes.data() + 4 + (row * 3 + column) * 4);
        }
    }
    for (int channel = 0; channel < 3; ++channel) {
        pack_i32(hue[channel], bytes.data() + 40 + channel * 4);
        pack_i32(sat[channel], bytes.data() + 52 + channel * 4);
    }
    return bytes;
}

std::vector<float> make_pattern(std::size_t floats, std::size_t offset = 0u) {
    const float specials[] = {
        -100.0f, -0.0f, 0.0f, 0.25f, 1.0f, 123.0f, 4096.0f, 65535.0f,
        100000.0f, std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::quiet_NaN(),
    };
    std::vector<float> values(floats);
    for (std::size_t index = 0u; index < floats; ++index) {
        values[index] = specials[(index * 5u + offset) % 12u];
    }
    return values;
}

std::vector<float> expected_storage(
    const std::vector<float> &input, const std::vector<float> &output_before,
    int32_t input_width, int32_t input_height, int32_t output_width,
    int32_t output_height, std::size_t input_stride_floats,
    std::size_t output_stride_floats, const captraw_rect &output_roi,
    const captraw_rect &input_roi, const Matrix3f &matrix) {
    (void)input_width;
    (void)input_height;
    (void)output_width;
    (void)output_height;
    (void)output_roi;
    std::vector<float> result = output_before;
    if (input_roi.width <= 0 || input_roi.height <= 0) {
        return result;
    }
    for (int row = 0; row < input_roi.height; ++row) {
        for (int column = 0; column < input_roi.width; ++column) {
            const std::size_t source =
                static_cast<std::size_t>(input_roi.y + row) *
                    input_stride_floats +
                static_cast<std::size_t>(input_roi.x + column) * 3u;
            const std::size_t target =
                static_cast<std::size_t>(input_roi.y + row) *
                    output_stride_floats +
                static_cast<std::size_t>(input_roi.x + column) * 3u;
            float r = input[source];
            float g = input[source + 1u];
            float b = input[source + 2u];
            applyChannelMixerRgb(matrix, r, g, b);
            result[target] = r;
            result[target + 1u] = g;
            result[target + 2u] = b;
        }
    }
    return result;
}

captraw_status run_executor(
    const captraw_operator_descriptor &op, std::vector<float> &input,
    std::vector<float> &output, int32_t width, int32_t height,
    std::size_t stride_floats, const captraw_rect &roi, const void *params,
    std::uint64_t params_size, const captraw_cancel_token *cancel = nullptr) {
    captraw_buffer_view input_view = make_view(
        input.data(), static_cast<std::uint64_t>(input.size() * sizeof(float)),
        width, height, static_cast<std::uint64_t>(stride_floats * sizeof(float)),
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    captraw_buffer_view output_view = make_view(
        output.data(), static_cast<std::uint64_t>(output.size() * sizeof(float)),
        width, height, static_cast<std::uint64_t>(stride_floats * sizeof(float)),
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    captraw_execute_options options = {};
    options.output_roi = &roi;
    options.params = params;
    options.params_size = params_size;
    options.cancel = cancel;
    return captraw_execute_serial(&op, &input_view, &output_view, &options);
}

bool storage_equal(const std::vector<float> &a, const std::vector<float> &b) {
    return a.size() == b.size() &&
           (a.empty() || std::memcmp(a.data(), b.data(),
                                     a.size() * sizeof(float)) == 0);
}

void test_descriptor(const captraw_module_descriptor *descriptor) {
    CHECK(descriptor != nullptr);
    if (descriptor == nullptr) {
        return;
    }
    CHECK(captraw_module_manifest_validate(&descriptor->manifest) ==
          CAPTRAW_OK);
    CHECK(descriptor->manifest.id != nullptr &&
          std::strcmp(descriptor->manifest.id, "captraw.modules.chmixer") == 0);
    CHECK(descriptor->manifest.version.major == 1u &&
          descriptor->manifest.version.minor == 0u &&
          descriptor->manifest.version.patch == 0u);
    CHECK(descriptor->manifest.abi_version.major ==
          CAPTRAW_KERNEL_ABI_MAJOR);
    CHECK(descriptor->manifest.abi_version.minor ==
          CAPTRAW_KERNEL_ABI_MINOR);
    CHECK(descriptor->manifest.abi_version.patch ==
          CAPTRAW_KERNEL_ABI_PATCH);
    CHECK(descriptor->manifest.backend_mask == CAPTRAW_BACKEND_FLAG_CPU);
    CHECK(descriptor->manifest.license != nullptr &&
          std::strcmp(descriptor->manifest.license, "GPL-3.0-or-later") == 0);
    CHECK(descriptor->manifest.origin != nullptr &&
          std::strcmp(descriptor->manifest.origin, "CaptRAW Contributors") == 0);
    CHECK(descriptor->operator_count == 1u);
    CHECK(descriptor->operators != nullptr);
    if (descriptor->operator_count != 1u || descriptor->operators == nullptr) {
        return;
    }
    const captraw_operator_descriptor &op = descriptor->operators[0];
    CHECK(captraw_operator_descriptor_validate(&op) == CAPTRAW_OK);
    CHECK(op.id != nullptr && std::strcmp(op.id, "captraw.chmixer") == 0);
    CHECK(op.version.major == 1u && op.version.minor == 0u &&
          op.version.patch == 0u);
    CHECK(op.backend == CAPTRAW_BACKEND_CPU);
    CHECK(op.input_format == CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    CHECK(op.output_format == CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    CHECK(op.map_input_roi != nullptr && op.execute != nullptr);
    CHECK(op.state == nullptr);
}

void test_roi_mapping(const captraw_operator_descriptor &op) {
    const captraw_rect requests[] = {
        {0, 0, 6, 5}, {2, 1, 3, 2}, {-2, -1, 4, 4}, {5, 4, 4, 4},
        {10, 10, 2, 2}, {0, 0, 0, 4}, {3, 2, 0, 0},
        {std::numeric_limits<std::int32_t>::max() - 1,
         std::numeric_limits<std::int32_t>::max() - 1, 1, 1},
    };
    const captraw_halo zero_halo = {0, 0, 0, 0};
    for (const captraw_rect &request : requests) {
        captraw_rect expected = {9, 9, 9, 9};
        CHECK(captraw_roi_map_input(&request, &zero_halo, 6, 5, &expected) ==
              CAPTRAW_OK);
        captraw_halo halo = {-1, -1, -1, -1};
        captraw_rect mapped = {9, 9, 9, 9};
        CHECK(captraw_operator_map_input_roi(
                  &op, &request, 6, 5, &halo, &mapped) == CAPTRAW_OK);
        CHECK(halo.left == 0 && halo.top == 0 && halo.right == 0 &&
              halo.bottom == 0);
        CHECK(mapped.x == expected.x && mapped.y == expected.y &&
              mapped.width == expected.width &&
              mapped.height == expected.height);
    }
}

void test_params_and_identity(const captraw_operator_descriptor &op) {
    const int32_t width = 2;
    const int32_t height = 2;
    const std::size_t stride = 6u;
    const std::vector<float> input = make_pattern(stride * 2u);
    const captraw_rect full = {0, 0, width, height};
    const ChannelMixerParams defaults;
    Matrix3f identity{};
    CHECK(buildChannelMixerMatrix(Matrix3f{}, defaults, identity) ==
          ChannelMixerStatus::Ok);
    std::vector<float> output(stride * 2u, 54321.0f);
    const std::vector<float> untouched = output;

    // Empty payload: neutral RGB matrix, but ART still clamps negative mixes.
    const std::vector<float> signedInput = {
        -0.5f, 0.0f, 0.25f, -1.0f, -2.0f, -3.0f,
        0.75f, 0.5f, 0.25f, 2.0f, 3.0f, 4.0f,
    };
    CHECK(run_executor(op, const_cast<std::vector<float> &>(signedInput), output,
                       width, height, stride, full, nullptr, 0u) == CAPTRAW_OK);
    std::vector<float> signedExpected = signedInput;
    for (auto &value : signedExpected) {
        value = std::max(value, 0.0f);
    }
    CHECK(storage_equal(output, signedExpected));

    // Pattern includes negative/HDR/NaN payloads: match the reference operator.
    std::fill(output.begin(), output.end(), 54321.0f);
    CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                       width, height, stride, full, nullptr, 0u) == CAPTRAW_OK);
    CHECK(storage_equal(
        output, expected_storage(input, untouched, width, height, width, height,
                                 stride, stride, full, full, identity)));

    // Invalid sizes/modes/coefficients/non-finite values leave output untouched.
    std::vector<std::vector<std::uint8_t>> invalidPayloads;
    auto addPayload = [&](std::vector<std::uint8_t> bytes) {
        invalidPayloads.push_back(std::move(bytes));
    };
    for (std::uint64_t size : {1u, 3u, 4u, 39u, 41u, 63u, 65u, 80u}) {
        addPayload(std::vector<std::uint8_t>(
            static_cast<std::size_t>(size), 0u));
    }
    const auto validRgb = packRgbPayload(rgbParams());
    for (const std::int32_t mode : {1, 2, -1}) {
        auto bytes = validRgb;
        pack_i32(mode, bytes.data());
        addPayload(std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
    }
    for (std::size_t coefficient = 0u; coefficient < 9u; ++coefficient) {
        auto bytes = validRgb;
        pack_i32(coefficient == 0u ? 5001 : -5001,
                 bytes.data() + 4 + coefficient * 4u);
        addPayload(std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
    }
    const int zeroTweaks[3] = {0, 0, 0};
    const auto validPrimaries =
        packPrimariesPayload(srgbMatrix(), zeroTweaks, zeroTweaks);
    for (const std::int32_t mode : {0, 2, -1}) {
        auto bytes = validPrimaries;
        pack_i32(mode, bytes.data());
        addPayload(std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
    }
    const float nonFinite[] = {
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };
    for (std::size_t index = 0u; index < 9u; ++index) {
        for (const float bad : nonFinite) {
            auto bytes = validPrimaries;
            pack_f32(bad, bytes.data() + 4 + index * 4u);
            addPayload(std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
        }
    }
    for (std::size_t index = 0u; index < 6u; ++index) {
        for (const std::int32_t bad : {101, -101, 100000, -100000}) {
            auto bytes = validPrimaries;
            pack_i32(bad, bytes.data() + 40 + index * 4u);
            addPayload(std::vector<std::uint8_t>(bytes.begin(), bytes.end()));
        }
    }
    for (const auto &bytes : invalidPayloads) {
        output = untouched;
        CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                           width, height, stride, full, bytes.data(),
                           bytes.size()) == CAPTRAW_ERR_INVALID_ARGUMENT);
        CHECK(storage_equal(output, untouched));
    }
    output = untouched;
    CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                       width, height, stride, full, nullptr, 40u) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(storage_equal(output, untouched));
}

void test_rgb_primaries_absolute_and_layout(
    const captraw_operator_descriptor &op) {
    // Frozen sRGB mixed-tweak vector: 1x1 absolute check.
    const int hue[3] = {20, -35, 50};
    const int sat[3] = {40, -25, 75};
    const auto primariesPayload =
        packPrimariesPayload(srgbMatrix(), hue, sat);
    {
        std::vector<float> one = {0.8f, 0.4f, 0.2f};
        std::vector<float> out = {0.0f, 0.0f, 0.0f};
        const captraw_rect oneRoi = {0, 0, 1, 1};
        CHECK(run_executor(op, one, out, 1, 1, 3u, oneRoi,
                           primariesPayload.data(), primariesPayload.size()) ==
              CAPTRAW_OK);
        const float expected[3] = {
            0.242389873f, 0.0861514881f, 0.14837575f};
        for (int channel = 0; channel < 3; ++channel) {
            CHECK(std::fabs(out[channel] - expected[channel]) <= 5.0e-5f);
        }
    }
    {
        const auto rgbPayload = packRgbPayload(rgbParams());
        std::vector<float> one = {0.8f, 0.4f, 0.2f};
        std::vector<float> out = {0.0f, 0.0f, 0.0f};
        const captraw_rect oneRoi = {0, 0, 1, 1};
        CHECK(run_executor(op, one, out, 1, 1, 3u, oneRoi,
                           rgbPayload.data(), rgbPayload.size()) ==
              CAPTRAW_OK);
        const float expected[3] = {0.93f, 0.22f, 0.15f};
        for (int channel = 0; channel < 3; ++channel) {
            CHECK(std::fabs(out[channel] - expected[channel]) <= 1.0e-6f);
        }
    }

    // Padding stride, ROI and untouched pixels, both parameter modes.
    const int32_t width = 4;
    const int32_t height = 3;
    const std::size_t stride = 14u;
    const std::vector<float> input = make_pattern(stride * 3u);
    const captraw_rect roi = {1, 1, 2, 2};
    const auto rgbPayload = packRgbPayload(rgbParams());
    Matrix3f rgbMatrix{};
    CHECK(buildChannelMixerMatrix(Matrix3f{}, rgbParams(), rgbMatrix) ==
          ChannelMixerStatus::Ok);
    Matrix3f primariesMatrix{};
    CHECK(buildChannelMixerMatrix(
              srgbMatrix(), primariesParams(hue, sat), primariesMatrix) ==
          ChannelMixerStatus::Ok);

    struct PayloadCase {
        const std::uint8_t *bytes;
        std::size_t size;
        const Matrix3f *matrix;
    };
    const PayloadCase payloads[] = {
        {rgbPayload.data(), rgbPayload.size(), &rgbMatrix},
        {primariesPayload.data(), primariesPayload.size(), &primariesMatrix},
    };
    for (const PayloadCase &item : payloads) {
        std::vector<float> output(stride * 3u, 54321.0f);
        const std::vector<float> untouched = output;
        CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                           width, height, stride, roi, item.bytes, item.size) ==
              CAPTRAW_OK);
        CHECK(storage_equal(
            output, expected_storage(input, untouched, width, height, width,
                                     height, stride, stride, roi, roi,
                                     *item.matrix)));

        // Identical input/output view supports in-place with padding.
        std::vector<float> inplace = input;
        captraw_buffer_view view = make_view(
            inplace.data(),
            static_cast<std::uint64_t>(inplace.size() * sizeof(float)), width,
            height, static_cast<std::uint64_t>(stride * sizeof(float)),
            CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
        captraw_execute_options options = {};
        options.output_roi = &roi;
        options.params = item.bytes;
        options.params_size = item.size;
        CHECK(captraw_execute_serial(&op, &view, &view, &options) ==
              CAPTRAW_OK);
        CHECK(storage_equal(
            inplace, expected_storage(input, input, width, height, width,
                                      height, stride, stride, roi, roi,
                                      *item.matrix)));
    }
}

captraw_execute_request make_direct_request(
    const captraw_buffer_view *input, captraw_buffer_view *output,
    captraw_rect output_roi, captraw_rect input_roi, const void *params,
    std::uint64_t params_size, const captraw_cancel_token *cancel = nullptr) {
    captraw_execute_request request = {};
    request.input = input;
    request.output = output;
    request.output_roi = output_roi;
    request.input_roi = input_roi;
    request.input_halo = {0, 0, 0, 0};
    request.params = params;
    request.params_size = params_size;
    request.cancel = cancel;
    return request;
}

void test_direct_validation_and_different_strides(
    const captraw_operator_descriptor &op) {
    std::vector<float> input(16u, 100.0f);
    std::vector<float> output(16u, 54321.0f);
    const std::vector<float> untouched = output;
    const std::vector<float> inputUntouched = input;
    const auto payload = packRgbPayload(rgbParams());
    captraw_buffer_view input_view = make_view(
        input.data(), 64u, 2, 2, 32u, CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    captraw_buffer_view output_view = make_view(
        output.data(), 64u, 2, 2, 32u, CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    const captraw_rect full = {0, 0, 2, 2};

    // Valid params are checked before an empty input ROI returns OK.
    captraw_execute_request request = make_direct_request(
        &input_view, &output_view, full, {0, 0, 0, 0}, payload.data(),
        payload.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_OK);
    CHECK(storage_equal(output, untouched));
    const std::uint8_t shortParam[3] = {0, 0, 0};
    request = make_direct_request(
        &input_view, &output_view, full, {0, 0, 0, 0}, shortParam, 3u);
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(storage_equal(output, untouched));

    // Malformed request/view/ROI/halo/containment/overlap.
    CHECK(op.execute(op.state, nullptr) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request = make_direct_request(
        nullptr, &output_view, full, full, payload.data(), payload.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request = make_direct_request(
        &input_view, nullptr, full, full, payload.data(), payload.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request = make_direct_request(
        &input_view, &output_view, {0, 0, 1, 1}, {0, 0, 2, 1}, payload.data(),
        payload.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request = make_direct_request(
        &input_view, &output_view, full, full, payload.data(), payload.size());
    request.input_halo = {0, 0, 0, 1};
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request = make_direct_request(
        &input_view, &output_view, {-1, 0, 1, 1}, {0, 0, 1, 1}, payload.data(),
        payload.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(storage_equal(output, untouched));

    captraw_buffer_view rgba_view = make_view(
        input.data(), 128u, 2, 2, 64u, CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR);
    request = make_direct_request(
        &rgba_view, &output_view, full, full, payload.data(), payload.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_UNSUPPORTED_FORMAT);
    CHECK(storage_equal(output, untouched));

    captraw_buffer_view overlap_output = make_view(
        static_cast<std::uint8_t *>(static_cast<void *>(input.data())) + 16u,
        48u, 1, 2, 32u, CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    request = make_direct_request(
        &input_view, &overlap_output, {0, 0, 1, 1}, {0, 0, 1, 1},
        payload.data(), payload.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(storage_equal(input, inputUntouched));

    // Different input/output strides and contained input ROI.
    const int32_t width = 3;
    const int32_t height = 2;
    const std::size_t inputStride = 11u;
    const std::size_t outputStride = 15u;
    std::vector<float> wideInput = make_pattern(inputStride * height, 2u);
    std::vector<float> wideOutput(outputStride * height, 777.0f);
    const std::vector<float> wideUntouched = wideOutput;
    captraw_buffer_view wideIn = make_view(
        wideInput.data(),
        static_cast<std::uint64_t>(wideInput.size() * sizeof(float)), width,
        height, static_cast<std::uint64_t>(inputStride * sizeof(float)),
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    captraw_buffer_view wideOut = make_view(
        wideOutput.data(),
        static_cast<std::uint64_t>(wideOutput.size() * sizeof(float)), width,
        height, static_cast<std::uint64_t>(outputStride * sizeof(float)),
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    const captraw_rect outRoi = {0, 0, 3, 2};
    const captraw_rect inRoi = {1, 0, 2, 1};
    request = make_direct_request(
        &wideIn, &wideOut, outRoi, inRoi, payload.data(), payload.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_OK);
    Matrix3f rgbMatrix{};
    CHECK(buildChannelMixerMatrix(Matrix3f{}, rgbParams(), rgbMatrix) ==
          ChannelMixerStatus::Ok);
    CHECK(storage_equal(
        wideOutput,
        expected_storage(wideInput, wideUntouched, width, height, width, height,
                         inputStride, outputStride, outRoi, inRoi, rgbMatrix)));
    // Output pixels outside the contained input ROI stay untouched.
    CHECK(wideOutput[0] == wideUntouched[0] &&
          wideOutput[0 + outputStride] == wideUntouched[0 + outputStride]);
}

struct CancelProbe {
    std::int32_t calls;
    std::int32_t cancel_at;
};

std::int32_t probe_cancel(void *user_data) {
    CancelProbe *const probe = static_cast<CancelProbe *>(user_data);
    ++probe->calls;
    return (probe->cancel_at != 0 && probe->calls >= probe->cancel_at) ? 1 : 0;
}

void test_cancellation(const captraw_operator_descriptor &op) {
    const int32_t width = 2;
    const int32_t height = 2;
    const std::size_t stride = 6u;
    const std::vector<float> input = make_pattern(stride * 2u);
    const captraw_rect full = {0, 0, width, height};
    const auto payload = packRgbPayload(rgbParams());
    Matrix3f matrix{};
    CHECK(buildChannelMixerMatrix(Matrix3f{}, rgbParams(), matrix) ==
          ChannelMixerStatus::Ok);

    {
        CancelProbe probe = {0, 1};
        captraw_cancel_token token = {&probe, &probe_cancel};
        std::vector<float> output(stride * 2u, 54321.0f);
        const std::vector<float> untouched = output;
        CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                           width, height, stride, full, payload.data(),
                           payload.size(), &token) == CAPTRAW_ERR_CANCELLED);
        CHECK(probe.calls == 1);
        CHECK(storage_equal(output, untouched));
    }
    {
        // Entry consumes calls 1-2; row 0 polls 3; row 1 polls 4.
        CancelProbe probe = {0, 4};
        captraw_cancel_token token = {&probe, &probe_cancel};
        std::vector<float> output(stride * 2u, 54321.0f);
        const std::vector<float> untouched = output;
        CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                           width, height, stride, full, payload.data(),
                           payload.size(), &token) == CAPTRAW_ERR_CANCELLED);
        CHECK(probe.calls == 4);
        const captraw_rect firstRow = {0, 0, 2, 1};
        CHECK(storage_equal(
            output, expected_storage(input, untouched, width, height, width,
                                     height, stride, stride, full, firstRow,
                                     matrix)));
    }
    {
        // Both rows complete; the executor's post-execute poll cancels.
        CancelProbe probe = {0, 5};
        captraw_cancel_token token = {&probe, &probe_cancel};
        std::vector<float> output(stride * 2u, 54321.0f);
        const std::vector<float> untouched = output;
        CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                           width, height, stride, full, payload.data(),
                           payload.size(), &token) == CAPTRAW_ERR_CANCELLED);
        CHECK(probe.calls >= 5);
        CHECK(storage_equal(
            output, expected_storage(input, untouched, width, height, width,
                                     height, stride, stride, full, full,
                                     matrix)));
    }
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 2 || argv[1] == nullptr) {
        std::fprintf(stderr, "usage: %s <captraw-chmixer-module>\n",
                     argc > 0 && argv[0] != nullptr ? argv[0]
                                                     : "chmixer_module_smoke");
        return 2;
    }
    const char *const modulePath = argv[1];
    captraw_module_identity wrongId = kChmixerIdentity;
    wrongId.id = "captraw.modules.other";
    captraw_module_handle *handle = nullptr;
    CHECK(captraw_module_load(modulePath, &wrongId, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);
    captraw_module_identity wrongVersion = kChmixerIdentity;
    wrongVersion.version = {1u, 0u, 1u};
    handle = nullptr;
    CHECK(captraw_module_load(modulePath, &wrongVersion, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);

    handle = nullptr;
    const captraw_module_load_status loadStatus =
        captraw_module_load(modulePath, &kChmixerIdentity, &handle);
    CHECK(loadStatus == CAPTRAW_MODULE_LOAD_OK);
    CHECK(handle != nullptr);
    if (handle == nullptr) {
        std::fprintf(stderr, "captraw_chmixer_module_smoke: load failed: %s\n",
                     captraw_module_load_error_message(loadStatus));
        std::printf("captraw_chmixer_module_smoke: %d checks, %d failures\n",
                    g_checks, g_failures);
        return 1;
    }
    const captraw_module_descriptor *const descriptor =
        captraw_module_handle_descriptor(handle);
    test_descriptor(descriptor);
    if (descriptor != nullptr && descriptor->operator_count == 1u &&
        descriptor->operators != nullptr) {
        const captraw_operator_descriptor &op = descriptor->operators[0];
        test_roi_mapping(op);
        test_params_and_identity(op);
        test_rgb_primaries_absolute_and_layout(op);
        test_direct_validation_and_different_strides(op);
        test_cancellation(op);
    } else {
        CHECK(false);
    }
    captraw_module_unload(&handle);
    CHECK(handle == nullptr);
    captraw_module_unload(&handle);
    CHECK(handle == nullptr);
    captraw_module_unload(nullptr);
    captraw_module_handle *reloaded = nullptr;
    CHECK(captraw_module_load(modulePath, &kChmixerIdentity, &reloaded) ==
          CAPTRAW_MODULE_LOAD_OK);
    CHECK(reloaded != nullptr);
    captraw_module_unload(&reloaded);
    CHECK(reloaded == nullptr);
    std::printf("captraw_chmixer_module_smoke: %d checks, %d failures\n",
                g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
