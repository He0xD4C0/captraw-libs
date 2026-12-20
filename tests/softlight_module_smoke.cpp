// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/kernel.h"

#include "captraw/softlight.hpp"

#include <algorithm>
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

const captraw_module_identity kSoftlightIdentity = {
    "captraw.modules.softlight",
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

void pack_strength(float strength, std::uint8_t bytes[4]) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &strength, sizeof(bits));
    bytes[0] = static_cast<std::uint8_t>(bits & 0xFFu);
    bytes[1] = static_cast<std::uint8_t>((bits >> 8u) & 0xFFu);
    bytes[2] = static_cast<std::uint8_t>((bits >> 16u) & 0xFFu);
    bytes[3] = static_cast<std::uint8_t>((bits >> 24u) & 0xFFu);
}

std::vector<float> make_pattern(std::size_t floats) {
    const float specials[] = {
        -100.0f, -0.0f, 0.0f, 0.25f, 1.0f, 123.0f, 4096.0f, 32768.0f,
        65534.25f, 65534.75f, 65535.0f, 65535.5f, 100000.0f,
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::quiet_NaN(),
    };
    std::vector<float> values(floats);
    for (std::size_t index = 0u; index < floats; ++index) {
        values[index] = specials[(index * 7u + 3u) % 16u];
    }
    return values;
}

// Computes expected output storage by transforming only the ROI pixels through
// the separately tested captraw_softlight library; output_before supplies the
// untouched pixels/padding.
std::vector<float> expected_storage(
    const std::vector<float> &input, const std::vector<float> &output_before,
    std::size_t width, std::size_t height, std::size_t stride_floats,
    const captraw_rect &roi, float strength) {
    (void)width;
    (void)height;
    std::vector<float> result = output_before;
    if (roi.width <= 0 || roi.height <= 0) {
        return result;
    }
    std::vector<float> packed(
        static_cast<std::size_t>(roi.width) *
        static_cast<std::size_t>(roi.height) * 3u);
    for (int row = 0; row < roi.height; ++row) {
        for (int column = 0; column < roi.width; ++column) {
            const std::size_t source =
                static_cast<std::size_t>(roi.y + row) * stride_floats +
                static_cast<std::size_t>(roi.x + column) * 3u;
            const std::size_t target =
                (static_cast<std::size_t>(row) *
                     static_cast<std::size_t>(roi.width) +
                 static_cast<std::size_t>(column)) * 3u;
            for (std::size_t channel = 0u; channel < 3u; ++channel) {
                packed[target + channel] = input[source + channel];
            }
        }
    }
    CHECK(captraw::softlight::applyRgb(
              packed.data(),
              static_cast<std::size_t>(roi.width) *
                  static_cast<std::size_t>(roi.height),
              strength) == captraw::softlight::SoftLightStatus::Ok);
    for (int row = 0; row < roi.height; ++row) {
        for (int column = 0; column < roi.width; ++column) {
            const std::size_t source =
                (static_cast<std::size_t>(row) *
                     static_cast<std::size_t>(roi.width) +
                 static_cast<std::size_t>(column)) * 3u;
            const std::size_t target =
                static_cast<std::size_t>(roi.y + row) * stride_floats +
                static_cast<std::size_t>(roi.x + column) * 3u;
            for (std::size_t channel = 0u; channel < 3u; ++channel) {
                result[target + channel] = packed[source + channel];
            }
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
          std::strcmp(descriptor->manifest.id, "captraw.modules.softlight") ==
              0);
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
          std::strcmp(descriptor->manifest.origin, "CaptRAW Contributors") ==
              0);
    CHECK(descriptor->operator_count == 1u);
    CHECK(descriptor->operators != nullptr);
    if (descriptor->operator_count != 1u || descriptor->operators == nullptr) {
        return;
    }
    const captraw_operator_descriptor &op = descriptor->operators[0];
    CHECK(captraw_operator_descriptor_validate(&op) == CAPTRAW_OK);
    CHECK(op.id != nullptr && std::strcmp(op.id, "captraw.softlight") == 0);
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

void test_identity_params_and_errors(const captraw_operator_descriptor &op) {
    const int32_t width = 2;
    const int32_t height = 2;
    const std::size_t stride_floats = 6u;
    const std::vector<float> input = make_pattern(stride_floats * 2u);
    std::vector<float> output(stride_floats * 2u, 54321.0f);
    const std::vector<float> untouched = output;
    const captraw_rect full = {0, 0, width, height};

    // Empty params: bit-exact identity including negative/HDR/Inf/NaN payloads.
    CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                       width, height, stride_floats, full, nullptr, 0u) ==
          CAPTRAW_OK);
    CHECK(storage_equal(
        output, expected_storage(input, untouched, width, height,
                                 stride_floats, full, 0.0f)));
    CHECK(output[6] == input[6] && output[7] == input[7] && output[8] == input[8]);

    // Explicit strength 0 is the same identity.
    std::fill(output.begin(), output.end(), 54321.0f);
    std::uint8_t zero_param[4] = {0, 0, 0, 0};
    CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                       width, height, stride_floats, full, zero_param, 4u) ==
          CAPTRAW_OK);
    CHECK(storage_equal(
        output, expected_storage(input, untouched, width, height,
                                 stride_floats, full, 0.0f)));

    // Malformed parameter payloads return INVALID_ARGUMENT and do not touch
    // the output buffer.
    const std::uint8_t short_param[3] = {0, 0, 0};
    const std::uint8_t long_param[5] = {0, 0, 0, 0, 0};
    const float invalid_strengths[] = {
        -1.0f, 100.001f, std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };
    std::vector<float> guarded = untouched;
    CHECK(run_executor(op, const_cast<std::vector<float> &>(input), guarded,
                       width, height, stride_floats, full, short_param, 3u) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(storage_equal(guarded, untouched));
    CHECK(run_executor(op, const_cast<std::vector<float> &>(input), guarded,
                       width, height, stride_floats, full, long_param, 5u) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(storage_equal(guarded, untouched));
    for (const float strength : invalid_strengths) {
        std::uint8_t bytes[4] = {};
        pack_strength(strength, bytes);
        CHECK(run_executor(op, const_cast<std::vector<float> &>(input), guarded,
                           width, height, stride_floats, full, bytes, 4u) ==
              CAPTRAW_ERR_INVALID_ARGUMENT);
        CHECK(storage_equal(guarded, untouched));
    }

    // A frozen 1x1 sample checks absolute values, not only adapter parity.
    std::vector<float> one = {123.0f, 123.0f, 123.0f};
    std::vector<float> out_one = {0.0f, 0.0f, 0.0f};
    const captraw_rect one_roi = {0, 0, 1, 1};
    std::uint8_t param50[4] = {};
    pack_strength(50.0f, param50);
    CHECK(run_executor(op, one, out_one, 1, 1, 3u, one_roi, param50, 4u) ==
          CAPTRAW_OK);
    for (const float got : out_one) {
        CHECK(std::fabs(static_cast<double>(got) - 65.902657) <= 0.05);
    }
}

void test_roi_stride_and_inplace(const captraw_operator_descriptor &op) {
    const int32_t width = 4;
    const int32_t height = 3;
    const std::size_t stride_floats = 14u; // 12 RGB floats + 2 padding floats
    const std::vector<float> input = make_pattern(stride_floats * 3u);
    const captraw_rect roi = {1, 1, 2, 2};
    for (const float strength : {25.0f, 50.0f, 75.0f, 100.0f}) {
        std::uint8_t param[4] = {};
        pack_strength(strength, param);
        std::vector<float> output(stride_floats * 3u, 54321.0f);
        const std::vector<float> untouched = output;
        CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                           width, height, stride_floats, roi, param, 4u) ==
              CAPTRAW_OK);
        CHECK(storage_equal(
            output, expected_storage(input, untouched, width, height,
                                     stride_floats, roi, strength)));
    }

    // Identical input/output views support in-place processing with stride.
    std::uint8_t param50[4] = {};
    pack_strength(50.0f, param50);
    const captraw_rect full = {0, 0, width, height};
    std::vector<float> inplace = input;
    std::vector<float> expected = expected_storage(
        input, input, width, height, stride_floats, full, 50.0f);
    captraw_buffer_view view = make_view(
        inplace.data(), static_cast<std::uint64_t>(inplace.size() * sizeof(float)),
        width, height, static_cast<std::uint64_t>(stride_floats * sizeof(float)),
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    captraw_execute_options options = {};
    options.output_roi = &full;
    options.params = param50;
    options.params_size = 4u;
    CHECK(captraw_execute_serial(&op, &view, &view, &options) == CAPTRAW_OK);
    CHECK(storage_equal(inplace, expected));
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

void test_direct_validation(const captraw_operator_descriptor &op) {
    std::vector<float> input(12u, 100.0f);
    std::vector<float> output(12u, 54321.0f);
    const std::vector<float> untouched = output;
    captraw_buffer_view input_view = make_view(
        input.data(), 48u, 2, 2, 24u, CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    captraw_buffer_view output_view = make_view(
        output.data(), 48u, 2, 2, 24u, CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    const captraw_rect full = {0, 0, 2, 2};
    std::uint8_t param50[4] = {};
    pack_strength(50.0f, param50);

    // Valid params are checked before an empty input ROI returns OK.
    captraw_execute_request request = make_direct_request(
        &input_view, &output_view, full, {0, 0, 0, 0}, param50, 4u);
    CHECK(op.execute(op.state, &request) == CAPTRAW_OK);
    CHECK(storage_equal(output, untouched));

    // Malformed params are still rejected with an empty ROI.
    const std::uint8_t short_param[3] = {0, 0, 0};
    request = make_direct_request(
        &input_view, &output_view, full, {0, 0, 0, 0}, short_param, 3u);
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(storage_equal(output, untouched));

    // input_roi must lie inside output_roi; nonzero halo is rejected.
    request = make_direct_request(
        &input_view, &output_view, {0, 0, 1, 1}, {0, 0, 2, 1}, param50, 4u);
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request = make_direct_request(
        &input_view, &output_view, full, full, param50, 4u);
    request.input_halo = {0, 0, 0, 1};
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(storage_equal(output, untouched));

    // Wrong format is rejected.
    captraw_buffer_view rgba_view = make_view(
        input.data(), 64u, 2, 2, 32u, CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR);
    request = make_direct_request(
        &rgba_view, &output_view, full, full, param50, 4u);
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_UNSUPPORTED_FORMAT);
    CHECK(storage_equal(output, untouched));

    // Partially overlapping distinct views are rejected.
    captraw_buffer_view overlap_output = make_view(
        input.data() + 3u, 36u, 1, 2, 24u,
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    request = make_direct_request(
        &input_view, &overlap_output, {0, 0, 1, 1}, {0, 0, 1, 1}, param50, 4u);
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(op.execute(op.state, nullptr) == CAPTRAW_ERR_INVALID_ARGUMENT);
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
    const std::size_t stride_floats = 6u;
    const std::vector<float> input = make_pattern(stride_floats * 2u);
    const captraw_rect full = {0, 0, width, height};
    std::uint8_t param50[4] = {};
    pack_strength(50.0f, param50);

    {
        CancelProbe probe = {0, 1};
        captraw_cancel_token token = {&probe, &probe_cancel};
        std::vector<float> output(stride_floats * 2u, 54321.0f);
        const std::vector<float> untouched = output;
        CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                           width, height, stride_floats, full, param50, 4u,
                           &token) == CAPTRAW_ERR_CANCELLED);
        CHECK(probe.calls == 1);
        CHECK(storage_equal(output, untouched));
    }
    {
        // Entry checks consume calls 1-2; row 0 polls call 3; row 1 polls call 4.
        CancelProbe probe = {0, 4};
        captraw_cancel_token token = {&probe, &probe_cancel};
        std::vector<float> output(stride_floats * 2u, 54321.0f);
        const std::vector<float> untouched = output;
        CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                           width, height, stride_floats, full, param50, 4u,
                           &token) == CAPTRAW_ERR_CANCELLED);
        CHECK(probe.calls == 4);
        std::vector<float> expected = expected_storage(
            input, untouched, width, height, stride_floats, {0, 0, 2, 1}, 50.0f);
        CHECK(storage_equal(output, expected));
    }
    {
        // Exhausted rows completed; executor's post-execute poll cancels.
        CancelProbe probe = {0, 5};
        captraw_cancel_token token = {&probe, &probe_cancel};
        std::vector<float> output(stride_floats * 2u, 54321.0f);
        const std::vector<float> untouched = output;
        CHECK(run_executor(op, const_cast<std::vector<float> &>(input), output,
                           width, height, stride_floats, full, param50, 4u,
                           &token) == CAPTRAW_ERR_CANCELLED);
        CHECK(probe.calls >= 5);
        CHECK(storage_equal(
            output, expected_storage(input, untouched, width, height,
                                     stride_floats, full, 50.0f)));
    }
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 2 || argv[1] == nullptr) {
        std::fprintf(
            stderr, "usage: %s <captraw-softlight-module>\n",
            argc > 0 && argv[0] != nullptr ? argv[0] : "softlight_module_smoke");
        return 2;
    }
    const char *const module_path = argv[1];
    captraw_module_identity wrong_id = kSoftlightIdentity;
    wrong_id.id = "captraw.modules.other";
    captraw_module_handle *handle = nullptr;
    CHECK(captraw_module_load(module_path, &wrong_id, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);
    captraw_module_identity wrong_version = kSoftlightIdentity;
    wrong_version.version = {1u, 0u, 1u};
    handle = nullptr;
    CHECK(captraw_module_load(module_path, &wrong_version, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);

    handle = nullptr;
    const captraw_module_load_status load_status =
        captraw_module_load(module_path, &kSoftlightIdentity, &handle);
    CHECK(load_status == CAPTRAW_MODULE_LOAD_OK);
    CHECK(handle != nullptr);
    if (handle == nullptr) {
        std::fprintf(stderr, "captraw_softlight_module_smoke: load failed: %s\n",
                     captraw_module_load_error_message(load_status));
        std::printf(
            "captraw_softlight_module_smoke: %d checks, %d failures\n",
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
        test_identity_params_and_errors(op);
        test_roi_stride_and_inplace(op);
        test_direct_validation(op);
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
    CHECK(captraw_module_load(module_path, &kSoftlightIdentity, &reloaded) ==
          CAPTRAW_MODULE_LOAD_OK);
    CHECK(reloaded != nullptr);
    captraw_module_unload(&reloaded);
    CHECK(reloaded == nullptr);
    std::printf("captraw_softlight_module_smoke: %d checks, %d failures\n",
                g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
