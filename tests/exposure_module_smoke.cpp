// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/kernel.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(condition)) {                                                     \
            ++g_failures;                                                       \
            std::fprintf(                                                        \
                stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);     \
        }                                                                       \
    } while (false)

#if defined(__GNUC__) || defined(__clang__)
#define CAPTRAW_TEST_NO_ENUM_UBSAN __attribute__((no_sanitize("enum")))
#else
#define CAPTRAW_TEST_NO_ENUM_UBSAN
#endif

template <typename Enum>
CAPTRAW_TEST_NO_ENUM_UBSAN Enum enum_from_bits(std::uint32_t bits) {
    static_assert(sizeof(Enum) == 4, "ABI enum must be 32-bit");
    Enum value = static_cast<Enum>(0);
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

const captraw_module_identity kExposureIdentity = {
    "captraw.modules.exposure",
    {1u, 0u, 0u},
};

// Documented operator parameter payload: one native IEEE-754 float EV.
struct exposure_params {
    float ev;
};

static_assert(sizeof(exposure_params) == sizeof(float),
              "captraw.exposure params must be a single 32-bit float EV");

captraw_buffer_view make_rgb_view(
    void *data, std::uint64_t size_bytes, int32_t width, int32_t height,
    std::uint64_t row_stride_bytes) {
    captraw_buffer_view view = {};
    view.data = data;
    view.size_bytes = size_bytes;
    view.width = width;
    view.height = height;
    view.row_stride_bytes = row_stride_bytes;
    view.format = CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR;
    return view;
}

captraw_buffer_view make_rgba_view(
    void *data, std::uint64_t size_bytes, int32_t width, int32_t height,
    std::uint64_t row_stride_bytes) {
    captraw_buffer_view view = make_rgb_view(
        data, size_bytes, width, height, row_stride_bytes);
    view.format = CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR;
    return view;
}

std::vector<float> make_values(
    std::size_t count, float seed, float step) {
    std::vector<float> values(count);
    for (std::size_t index = 0u; index < count; ++index) {
        values[index] =
            seed + step * static_cast<float>(index);
    }
    return values;
}

bool ev_is_integer(float ev) {
    const double value = static_cast<double>(ev);
    return std::floor(value) == value;
}

// Reference formula: exact power-of-two scaling via ldexp for integer EV, and
// the double-precision 2**ev formula rounded once to float otherwise.
float reference_exposure(float value, float ev) {
    const double exponent = static_cast<double>(ev);
    if (std::floor(exponent) == exponent) {
        return std::ldexp(value, static_cast<int>(exponent));
    }
    return static_cast<float>(
        static_cast<double>(value) * std::exp2(exponent));
}

void check_pixel_value(
    float got, float expected, bool exact, const char *label,
    std::size_t index) {
    ++g_checks;
    bool ok = false;
    if (exact) {
        ok = got == expected &&
             std::signbit(got) == std::signbit(expected);
    } else {
        const double difference = std::fabs(
            static_cast<double>(got) - static_cast<double>(expected));
        const double tolerance =
            8.0 * static_cast<double>(std::numeric_limits<float>::epsilon()) *
            std::fabs(static_cast<double>(expected));
        ok = difference <= tolerance;
    }
    if (!ok) {
        ++g_failures;
        std::fprintf(
            stderr,
            "FAIL %s: float %zu got %.9g expected %.9g (exact=%d)\n", label,
            index, static_cast<double>(got), static_cast<double>(expected),
            exact ? 1 : 0);
    }
}

bool roi_contains_pixel(
    const captraw_rect &roi, std::size_t column, std::size_t row) {
    if (roi.width <= 0 || roi.height <= 0) {
        return false;
    }
    const std::int64_t x = static_cast<std::int64_t>(column);
    const std::int64_t y = static_cast<std::int64_t>(row);
    const std::int64_t left = static_cast<std::int64_t>(roi.x);
    const std::int64_t top = static_cast<std::int64_t>(roi.y);
    const std::int64_t right =
        left + static_cast<std::int64_t>(roi.width);
    const std::int64_t bottom =
        top + static_cast<std::int64_t>(roi.height);
    return x >= left && x < right && y >= top && y < bottom;
}

void expect_storage_equal(
    const std::vector<float> &actual, const std::vector<float> &expected,
    const char *label) {
    ++g_checks;
    bool equal = actual.size() == expected.size();
    if (equal) {
        equal = std::memcmp(
                    actual.data(), expected.data(),
                    actual.size() * sizeof(float)) == 0;
    }
    if (!equal) {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s: storage bytes differ\n", label);
    }
}

// Verifies every float of the output storage: channels inside processed_roi
// must equal the exposure reference applied to the matching input channel;
// everything else (other pixels and row padding) must be bit-identical to
// output_before.
void verify_exposure_output(
    const std::vector<float> &input_values,
    std::size_t input_stride_floats,
    const std::vector<float> &output_before,
    const std::vector<float> &output_after,
    std::size_t output_stride_floats, int32_t output_width,
    const captraw_rect &processed_roi, float ev, const char *label) {
    const bool exact = ev_is_integer(ev);
    for (std::size_t index = 0u; index < output_after.size(); ++index) {
        const std::size_t row = index / output_stride_floats;
        const std::size_t within = index % output_stride_floats;
        const bool is_pixel_channel =
            within < static_cast<std::size_t>(output_width) * 3u;
        if (is_pixel_channel) {
            const std::size_t column = within / 3u;
            const std::size_t channel = within % 3u;
            if (roi_contains_pixel(processed_roi, column, row)) {
                const std::size_t input_index =
                    row * input_stride_floats + column * 3u + channel;
                check_pixel_value(
                    output_after[index],
                    reference_exposure(input_values[input_index], ev), exact,
                    label, index);
                continue;
            }
        }
        ++g_checks;
        if (std::memcmp(
                &output_after[index], &output_before[index],
                sizeof(float)) != 0) {
            ++g_failures;
            std::fprintf(
                stderr, "FAIL %s: float %zu outside processed ROI changed\n",
                label, index);
        }
    }
}

void test_descriptor(const captraw_module_descriptor *descriptor) {
    CHECK(descriptor != nullptr);
    if (descriptor == nullptr) {
        return;
    }
    CHECK(captraw_module_manifest_validate(&descriptor->manifest) ==
          CAPTRAW_OK);
    CHECK(descriptor->manifest.id != nullptr &&
          std::strcmp(descriptor->manifest.id, "captraw.modules.exposure") ==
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
          std::strcmp(
              descriptor->manifest.license, "GPL-3.0-or-later") == 0);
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
    CHECK(op.id != nullptr && std::strcmp(op.id, "captraw.exposure") == 0);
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
        {0, 0, 6, 5},
        {2, 1, 3, 2},
        {-2, -1, 4, 4},
        {5, 4, 4, 4},
        {10, 10, 2, 2},
        {0, 0, 0, 4},
        {3, 2, 0, 0},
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
              mapped.width == expected.width && mapped.height == expected.height);
    }

    captraw_halo halo = {-1, -1, -1, -1};
    captraw_rect mapped = {9, 9, 9, 9};
    CHECK(captraw_operator_map_input_roi(
              &op, nullptr, 6, 5, &halo, &mapped) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(halo.left == 0 && halo.top == 0 && halo.right == 0 &&
          halo.bottom == 0);
    CHECK(mapped.x == 0 && mapped.y == 0 && mapped.width == 0 &&
          mapped.height == 0);

    const captraw_rect valid_request = {1, 1, 2, 2};
    halo = {-1, -1, -1, -1};
    mapped = {9, 9, 9, 9};
    CHECK(captraw_operator_map_input_roi(
              &op, &valid_request, 0, 5, &halo, &mapped) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(halo.left == 0 && halo.top == 0 && halo.right == 0 &&
          halo.bottom == 0);
    CHECK(mapped.x == 0 && mapped.y == 0 && mapped.width == 0 &&
          mapped.height == 0);
}

void test_ev_cases(const captraw_operator_descriptor &op) {
    const int32_t width = 7;
    const int32_t height = 5;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    const std::size_t count =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3u;
    std::vector<float> input = make_values(count, -3.0f, 0.5f);
    input[0] = -0.0f;
    input[1] = 0.0f;
    input[2] = 1.0f;
    input[3] = -1.0f;
    input[4] = 1000.0f;
    input[5] = -0.0001f;
    const std::vector<float> input_original = input;
    captraw_buffer_view input_view = make_rgb_view(
        input.data(), static_cast<std::uint64_t>(input.size() * sizeof(float)),
        width, height, stride_bytes);

    const float evs[] = {
        0.0f, 1.0f, -1.0f, 2.5f, -0.75f, 3.3f, 16.0f, -16.0f,
    };
    for (const float ev : evs) {
        std::vector<float> output = make_values(count, 5000.0f, -7.0f);
        const std::vector<float> output_before = output;
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height, stride_bytes);
        exposure_params params = {ev};
        captraw_execute_options options = {};
        options.params = &params;
        options.params_size = static_cast<std::uint64_t>(sizeof(params));
        char label[64] = {};
        std::snprintf(label, sizeof(label), "ev=%.2f", static_cast<double>(ev));
        CHECK(captraw_execute_serial(
                  &op, &input_view, &output_view, &options) == CAPTRAW_OK);
        const captraw_rect full_roi = {0, 0, width, height};
        verify_exposure_output(
            input, stride_floats, output_before, output, stride_floats, width,
            full_roi, ev, label);
        if (ev == 1.0f) {
            // 1000 is a finite HDR value above 1.0; it must not be clipped.
            CHECK(output[4] == 2000.0f);
        }
        expect_storage_equal(input, input_original, "input unchanged in EV loop");
    }
}

void test_nonfinite_pixels(const captraw_operator_descriptor &op) {
    const int32_t width = 5;
    const int32_t height = 1;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(width) * 3u * sizeof(float);
    const float nan_value = std::numeric_limits<float>::quiet_NaN();
    const float positive_infinity = std::numeric_limits<float>::infinity();
    const float negative_infinity = -positive_infinity;
    const float max_float = std::numeric_limits<float>::max();
    std::vector<float> input(static_cast<std::size_t>(width) * 3u, 0.0f);
    input[0] = nan_value;
    input[1] = positive_infinity;
    input[2] = negative_infinity;
    input[3] = max_float;
    input[4] = -max_float;
    input[5] = -0.0f;
    input[6] = 1.0f;
    input[7] = -0.0f;
    const std::vector<float> input_original = input;
    std::vector<float> output(input.size(), 12345.0f);
    captraw_buffer_view input_view = make_rgb_view(
        input.data(), static_cast<std::uint64_t>(input.size() * sizeof(float)),
        width, height, stride_bytes);
    captraw_buffer_view output_view = make_rgb_view(
        output.data(), static_cast<std::uint64_t>(output.size() * sizeof(float)),
        width, height, stride_bytes);
    exposure_params params = {1.0f};
    captraw_execute_options options = {};
    options.params = &params;
    options.params_size = static_cast<std::uint64_t>(sizeof(params));
    CHECK(captraw_execute_serial(&op, &input_view, &output_view, &options) ==
          CAPTRAW_OK);
    CHECK(std::isnan(output[0]));
    CHECK(std::isinf(output[1]) && !std::signbit(output[1]));
    CHECK(std::isinf(output[2]) && std::signbit(output[2]));
    CHECK(std::isinf(output[3]) && !std::signbit(output[3]));
    CHECK(std::isinf(output[4]) && std::signbit(output[4]));
    CHECK(output[5] == 0.0f && std::signbit(output[5]));
    CHECK(output[6] == 2.0f);
    CHECK(output[7] == 0.0f && std::signbit(output[7]));
    bool zero_channels_ok = true;
    for (std::size_t index = 8u; index < output.size(); ++index) {
        if (output[index] != 0.0f) {
            zero_channels_ok = false;
        }
    }
    CHECK(zero_channels_ok);
    expect_storage_equal(input, input_original, "nonfinite input unchanged");
}

void test_default_params(const captraw_operator_descriptor &op) {
    const int32_t width = 5;
    const int32_t height = 3;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    const std::size_t count =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3u;
    std::vector<float> input = make_values(count, -2.0f, 0.25f);
    input[0] = -0.0f;
    const std::vector<float> input_original = input;
    captraw_buffer_view input_view = make_rgb_view(
        input.data(), static_cast<std::uint64_t>(input.size() * sizeof(float)),
        width, height, stride_bytes);
    const captraw_rect full_roi = {0, 0, width, height};

    for (int variant = 0; variant < 2; ++variant) {
        std::vector<float> output = make_values(count, 3000.0f, 5.0f);
        const std::vector<float> output_before = output;
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height, stride_bytes);
        const captraw_execute_options zero_options = {};
        const captraw_execute_options *const options =
            variant == 0 ? nullptr : &zero_options;
        CHECK(captraw_execute_serial(
                  &op, &input_view, &output_view, options) == CAPTRAW_OK);
        verify_exposure_output(
            input, stride_floats, output_before, output, stride_floats, width,
            full_roi, 0.0f, "default params ev=0");
        expect_storage_equal(
            output, input_original, "default params identity output");
        expect_storage_equal(input, input_original, "input unchanged default");
    }
}

void test_padded_roi(const captraw_operator_descriptor &op) {
    const int32_t width = 8;
    const int32_t height = 6;
    const std::size_t input_stride_floats =
        static_cast<std::size_t>(width) * 3u + 2u;
    const std::size_t output_stride_floats =
        static_cast<std::size_t>(width) * 3u + 4u;
    const std::uint64_t input_stride_bytes =
        static_cast<std::uint64_t>(input_stride_floats) * sizeof(float);
    const std::uint64_t output_stride_bytes =
        static_cast<std::uint64_t>(output_stride_floats) * sizeof(float);
    const std::size_t input_count =
        input_stride_floats * static_cast<std::size_t>(height);
    const std::size_t output_count =
        output_stride_floats * static_cast<std::size_t>(height);
    std::vector<float> input = make_values(input_count, -1.75f, 0.3125f);
    const std::vector<float> input_original = input;
    const std::vector<float> output_sentinel =
        make_values(output_count, 40000.0f, 1.25f);
    captraw_buffer_view input_view = make_rgb_view(
        input.data(), static_cast<std::uint64_t>(input.size() * sizeof(float)),
        width, height, input_stride_bytes);

    // ROI fully inside the frame with both input and output row padding, and
    // with different input/output stride paddings.
    {
        const captraw_rect requested_roi = {2, 1, 3, 4};
        std::vector<float> output = output_sentinel;
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height, output_stride_bytes);
        exposure_params params = {0.75f};
        captraw_execute_options options = {};
        options.output_roi = &requested_roi;
        options.params = &params;
        options.params_size = static_cast<std::uint64_t>(sizeof(params));
        CHECK(captraw_execute_serial(
                  &op, &input_view, &output_view, &options) == CAPTRAW_OK);
        verify_exposure_output(
            input, input_stride_floats, output_sentinel, output,
            output_stride_floats, width, requested_roi, params.ev,
            "padded roi 0.75");
        expect_storage_equal(
            input, input_original, "input unchanged padded roi");
    }

    // Requested ROI crossing the right/bottom output bounds is clipped by the
    // executor; the module must only process the clipped mapped region.
    {
        const captraw_rect requested_roi = {5, 2, 10, 10};
        const captraw_rect clipped_roi = {5, 2, 3, 4};
        std::vector<float> output = output_sentinel;
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height, output_stride_bytes);
        exposure_params params = {-2.25f};
        captraw_execute_options options = {};
        options.output_roi = &requested_roi;
        options.params = &params;
        options.params_size = static_cast<std::uint64_t>(sizeof(params));
        CHECK(captraw_execute_serial(
                  &op, &input_view, &output_view, &options) == CAPTRAW_OK);
        verify_exposure_output(
            input, input_stride_floats, output_sentinel, output,
            output_stride_floats, width, clipped_roi, params.ev,
            "clipped padded roi -2.25");
        expect_storage_equal(
            input, input_original, "input unchanged clipped padded roi");
    }

    // A smaller input than output: zero halo maps the full output ROI to the
    // clipped input region {0,0,4,3}; only that region is scaled and written.
    {
        const int32_t small_width = 4;
        const int32_t small_height = 3;
        const int32_t large_width = 6;
        const int32_t large_height = 4;
        const std::size_t small_stride_floats =
            static_cast<std::size_t>(small_width) * 3u + 1u;
        const std::size_t large_stride_floats =
            static_cast<std::size_t>(large_width) * 3u + 3u;
        const std::size_t small_count =
            small_stride_floats * static_cast<std::size_t>(small_height);
        const std::size_t large_count =
            large_stride_floats * static_cast<std::size_t>(large_height);
        std::vector<float> small_input =
            make_values(small_count, -2.5f, 0.625f);
        const std::vector<float> small_original = small_input;
        const std::vector<float> large_sentinel =
            make_values(large_count, -8000.0f, 2.5f);
        std::vector<float> large_output = large_sentinel;
        captraw_buffer_view small_view = make_rgb_view(
            small_input.data(),
            static_cast<std::uint64_t>(small_input.size() * sizeof(float)),
            small_width, small_height,
            static_cast<std::uint64_t>(small_stride_floats) * sizeof(float));
        captraw_buffer_view large_view = make_rgb_view(
            large_output.data(),
            static_cast<std::uint64_t>(large_output.size() * sizeof(float)),
            large_width, large_height,
            static_cast<std::uint64_t>(large_stride_floats) * sizeof(float));
        exposure_params params = {2.0f};
        captraw_execute_options options = {};
        options.params = &params;
        options.params_size = static_cast<std::uint64_t>(sizeof(params));
        CHECK(captraw_execute_serial(
                  &op, &small_view, &large_view, &options) == CAPTRAW_OK);
        const captraw_rect mapped_roi = {0, 0, small_width, small_height};
        verify_exposure_output(
            small_input, small_stride_floats, large_sentinel, large_output,
            large_stride_floats, large_width, mapped_roi, params.ev,
            "small input large output padded");
        expect_storage_equal(
            small_input, small_original, "small input unchanged");
    }
}

void test_bad_params(const captraw_operator_descriptor &op) {
    const int32_t width = 4;
    const int32_t height = 3;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    const std::size_t count =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3u;
    std::vector<float> input = make_values(count, -1.0f, 0.75f);
    const std::vector<float> input_original = input;
    const std::vector<float> sentinel = make_values(count, 10000.0f, 3.0f);
    captraw_buffer_view input_view = make_rgb_view(
        input.data(), static_cast<std::uint64_t>(input.size() * sizeof(float)),
        width, height, stride_bytes);

    auto rejected = [&](const void *params, std::uint64_t params_size,
                        const char *label) -> bool {
        std::vector<float> candidate_output = sentinel;
        captraw_buffer_view candidate_view = make_rgb_view(
            candidate_output.data(),
            static_cast<std::uint64_t>(
                candidate_output.size() * sizeof(float)),
            width, height, stride_bytes);
        captraw_execute_options candidate_options = {};
        candidate_options.params = params;
        candidate_options.params_size = params_size;
        const captraw_status candidate_status = captraw_execute_serial(
            &op, &input_view, &candidate_view, &candidate_options);
        const bool status_ok =
            candidate_status == CAPTRAW_ERR_INVALID_ARGUMENT;
        const bool unchanged = std::memcmp(
            candidate_output.data(), sentinel.data(),
            sentinel.size() * sizeof(float)) == 0;
        if (!status_ok || !unchanged) {
            std::fprintf(
                stderr,
                "bad params detail: %s size=%llu status=%d output_unchanged=%d\n",
                label, static_cast<unsigned long long>(params_size),
                static_cast<int>(candidate_status), unchanged ? 1 : 0);
        }
        return status_ok && unchanged;
    };

    const float valid_ev = 1.0f;
    const float pair[2] = {1.0f, 0.0f};
    CHECK(rejected(nullptr, 4u, "null params with nonzero size"));
    CHECK(rejected(&valid_ev, 1u, "params size 1"));
    CHECK(rejected(&valid_ev, 3u, "params size 3"));
    CHECK(rejected(&valid_ev, 5u, "params size 5"));
    CHECK(rejected(pair, 8u, "params size 8"));

    const float nan_ev = std::numeric_limits<float>::quiet_NaN();
    const float positive_infinity =
        std::numeric_limits<float>::infinity();
    const float negative_infinity =
        -std::numeric_limits<float>::infinity();
    const float max_float = std::numeric_limits<float>::max();
    const float above_max =
        std::nextafter(16.0f, positive_infinity);
    const float below_min =
        std::nextafter(-16.0f, negative_infinity);
    const float invalid_evs[] = {
        nan_ev,
        positive_infinity,
        negative_infinity,
        max_float,
        -max_float,
        17.0f,
        -17.0f,
        100.0f,
        -100.0f,
        above_max,
        below_min,
    };
    for (const float invalid_ev : invalid_evs) {
        CHECK(rejected(
            &invalid_ev, static_cast<std::uint64_t>(sizeof(float)),
            "non-finite or out-of-range EV"));
    }

    // A valid EV stored at an unaligned byte address is copied with memcpy by
    // the module and must scale correctly.
    alignas(8) std::uint8_t param_bytes[8] = {};
    const float expected_ev = 1.25f;
    std::memcpy(param_bytes + 1, &expected_ev, sizeof(float));
    std::vector<float> aligned_output = sentinel;
    captraw_buffer_view aligned_view = make_rgb_view(
        aligned_output.data(),
        static_cast<std::uint64_t>(aligned_output.size() * sizeof(float)),
        width, height, stride_bytes);
    captraw_execute_options aligned_options = {};
    aligned_options.params = param_bytes + 1;
    aligned_options.params_size = static_cast<std::uint64_t>(sizeof(float));
    CHECK(captraw_execute_serial(
              &op, &input_view, &aligned_view, &aligned_options) == CAPTRAW_OK);
    const captraw_rect full_roi = {0, 0, width, height};
    verify_exposure_output(
        input, stride_floats, sentinel, aligned_output, stride_floats, width,
        full_roi, expected_ev, "misaligned valid params");
    expect_storage_equal(input, input_original, "input unchanged bad params");

    // Re-running with a proper valid EV after the rejected cases must succeed
    // and scale every channel.
    std::vector<float> valid_output = sentinel;
    captraw_buffer_view valid_output_view = make_rgb_view(
        valid_output.data(),
        static_cast<std::uint64_t>(valid_output.size() * sizeof(float)), width,
        height, stride_bytes);
    exposure_params proper_params = {expected_ev};
    captraw_execute_options proper_options = {};
    proper_options.params = &proper_params;
    proper_options.params_size =
        static_cast<std::uint64_t>(sizeof(proper_params));
    CHECK(captraw_execute_serial(
              &op, &input_view, &valid_output_view, &proper_options) ==
          CAPTRAW_OK);
    verify_exposure_output(
        input, stride_floats, sentinel, valid_output, stride_floats, width,
        full_roi, expected_ev, "valid params after rejected cases");
}

void test_bad_views(const captraw_operator_descriptor &op) {
    const int32_t width = 4;
    const int32_t height = 3;
    const std::uint64_t stride_bytes = 48u;
    const std::size_t count = 36u;
    std::vector<float> input_storage = make_values(count, -2.0f, 0.5f);
    std::vector<float> output_storage = make_values(count, 9000.0f, 1.0f);
    const std::vector<float> input_original = input_storage;
    const std::vector<float> output_original = output_storage;
    const std::vector<float> error_sentinel = output_storage;
    captraw_buffer_view input = make_rgb_view(
        input_storage.data(),
        static_cast<std::uint64_t>(input_storage.size() * sizeof(float)), width,
        height, stride_bytes);
    captraw_buffer_view output = make_rgb_view(
        output_storage.data(),
        static_cast<std::uint64_t>(output_storage.size() * sizeof(float)),
        width, height, stride_bytes);

    auto exec_with = [&](const captraw_buffer_view *candidate_input,
                         captraw_buffer_view *candidate_output,
                         const captraw_rect *candidate_roi,
                         captraw_status expected) -> bool {
        exposure_params params = {1.0f};
        captraw_execute_options options = {};
        options.output_roi = candidate_roi;
        options.params = &params;
        options.params_size = static_cast<std::uint64_t>(sizeof(params));
        const captraw_status actual = captraw_execute_serial(
            &op, candidate_input, candidate_output, &options);
        if (actual != expected) {
            std::fprintf(
                stderr, "bad view detail: status=%d expected=%d\n",
                static_cast<int>(actual), static_cast<int>(expected));
        }
        return actual == expected;
    };

    std::vector<float> misaligned_backing(64u, 0.0f);
    void *const misaligned =
        static_cast<void*>(
            reinterpret_cast<std::uint8_t*>(misaligned_backing.data()) + 1u);
    CHECK(reinterpret_cast<std::uintptr_t>(misaligned) % alignof(float) != 0u);

    CHECK(exec_with(nullptr, &output, nullptr, CAPTRAW_ERR_INVALID_ARGUMENT));
    CHECK(exec_with(&input, nullptr, nullptr, CAPTRAW_ERR_INVALID_ARGUMENT));

    captraw_buffer_view bad = input;
    bad.data = nullptr;
    CHECK(exec_with(&bad, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    bad = input;
    bad.size_bytes = 0u;
    CHECK(exec_with(&bad, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    bad = input;
    bad.size_bytes = 143u;
    CHECK(exec_with(&bad, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    bad = input;
    bad.width = 0;
    CHECK(exec_with(&bad, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    bad = input;
    bad.height = 0;
    CHECK(exec_with(&bad, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    bad = input;
    bad.width = -4;
    CHECK(exec_with(&bad, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    bad = input;
    bad.height = -3;
    CHECK(exec_with(&bad, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    bad = input;
    bad.reserved = 1u;
    CHECK(exec_with(&bad, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    bad = input;
    bad.row_stride_bytes = 44u;
    CHECK(exec_with(&bad, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    bad = input;
    bad.row_stride_bytes = 50u;
    bad.size_bytes = 200u;
    CHECK(exec_with(&bad, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    bad = input;
    bad.data = misaligned;
    CHECK(exec_with(&bad, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    {
        captraw_buffer_view misaligned_output = output;
        misaligned_output.data = misaligned;
        CHECK(exec_with(
            &input, &misaligned_output, nullptr,
            CAPTRAW_ERR_INVALID_BUFFER));
    }
    {
        captraw_buffer_view overflow = input;
        overflow.width = std::numeric_limits<std::int32_t>::max();
        overflow.height = std::numeric_limits<std::int32_t>::max();
        overflow.row_stride_bytes =
            static_cast<std::uint64_t>(
                std::numeric_limits<std::int32_t>::max()) *
            12u;
        overflow.size_bytes = std::numeric_limits<std::uint64_t>::max();
        CHECK(exec_with(
            &overflow, &output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
    }
    {
        captraw_buffer_view unknown_format = input;
        unknown_format.format = enum_from_bits<captraw_pixel_format>(999u);
        CHECK(exec_with(
            &unknown_format, &output, nullptr,
            CAPTRAW_ERR_UNSUPPORTED_FORMAT));
        captraw_buffer_view unknown_output = output;
        unknown_output.format = enum_from_bits<captraw_pixel_format>(999u);
        CHECK(exec_with(
            &input, &unknown_output, nullptr,
            CAPTRAW_ERR_UNSUPPORTED_FORMAT));
    }
    std::vector<float> rgba_storage(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u,
        -3.0f);
    const std::vector<float> rgba_original = rgba_storage;
    captraw_buffer_view rgba_input = make_rgba_view(
        rgba_storage.data(),
        static_cast<std::uint64_t>(rgba_storage.size() * sizeof(float)), width,
        height, 64u);
    std::vector<float> rgba_output_storage(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u,
        12000.0f);
    captraw_buffer_view rgba_output = make_rgba_view(
        rgba_output_storage.data(),
        static_cast<std::uint64_t>(rgba_output_storage.size() * sizeof(float)),
        width, height, 64u);
    CHECK(exec_with(
        &rgba_input, &output, nullptr, CAPTRAW_ERR_UNSUPPORTED_FORMAT));
    CHECK(exec_with(
        &input, &rgba_output, nullptr, CAPTRAW_ERR_UNSUPPORTED_FORMAT));
    expect_storage_equal(
        rgba_storage, rgba_original, "rgba input not modified");

    const captraw_rect invalid_rois[] = {
        {0, 0, -1, 2},
        {0, 0, 2, -1},
        {std::numeric_limits<std::int32_t>::max(), 0, 1, 1},
        {0, std::numeric_limits<std::int32_t>::max(), 1, 1},
    };
    for (const captraw_rect &invalid_roi : invalid_rois) {
        CHECK(exec_with(
            &input, &output, &invalid_roi, CAPTRAW_ERR_INVALID_ARGUMENT));
    }

    const captraw_rect empty_or_disjoint_rois[] = {
        {0, 0, 0, 2},
        {2, 1, 0, 2},
        {20, 20, 2, 2},
        {-10, -10, 3, 3},
        {std::numeric_limits<std::int32_t>::max() - 1,
         std::numeric_limits<std::int32_t>::max() - 1, 1, 1},
    };
    for (const captraw_rect &empty_roi : empty_or_disjoint_rois) {
        CHECK(exec_with(&input, &output, &empty_roi, CAPTRAW_OK));
    }

    expect_storage_equal(
        input_storage, input_original, "input unchanged after bad views");
    expect_storage_equal(
        output_storage, error_sentinel,
        "output unchanged after rejected views and empty ROIs");
}

void test_direct_execute_validation(const captraw_operator_descriptor &op) {
    const int32_t width = 3;
    const int32_t height = 2;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    const std::size_t count =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3u;
    std::vector<float> input_values = make_values(count, -1.0f, 0.25f);
    std::vector<float> output_values = make_values(count, 4000.0f, 2.0f);
    const std::vector<float> input_original = input_values;
    const std::vector<float> output_original = output_values;
    captraw_buffer_view in_view = make_rgb_view(
        input_values.data(),
        static_cast<std::uint64_t>(input_values.size() * sizeof(float)), width,
        height, stride_bytes);
    captraw_buffer_view out_view = make_rgb_view(
        output_values.data(),
        static_cast<std::uint64_t>(output_values.size() * sizeof(float)), width,
        height, stride_bytes);
    exposure_params params = {1.0f};
    captraw_execute_request base = {};
    base.input = &in_view;
    base.output = &out_view;
    base.output_roi = {0, 0, width, height};
    base.input_roi = {0, 0, width, height};
    base.input_halo = {0, 0, 0, 0};
    base.params = &params;
    base.params_size = static_cast<std::uint64_t>(sizeof(params));
    base.allocator = nullptr;
    base.cancel = nullptr;

    CHECK(op.execute(op.state, nullptr) == CAPTRAW_ERR_INVALID_ARGUMENT);

    captraw_execute_request request = base;
    request.input = nullptr;
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request = base;
    request.output = nullptr;
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    captraw_buffer_view bad_view = in_view;
    bad_view.data = nullptr;
    request = base;
    request.input = &bad_view;
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_BUFFER);
    captraw_buffer_view bad_output = out_view;
    bad_output.row_stride_bytes = 20u;
    request = base;
    request.output = &bad_output;
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_BUFFER);

    std::vector<float> rgba_values(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4u,
        0.5f);
    captraw_buffer_view rgba_view = make_rgba_view(
        rgba_values.data(),
        static_cast<std::uint64_t>(rgba_values.size() * sizeof(float)), width,
        height, 48u);
    request = base;
    request.input = &rgba_view;
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_UNSUPPORTED_FORMAT);

    request = base;
    request.input_halo = {0, 0, 0, 1};
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request = base;
    request.input_halo = {-1, 0, 0, 0};
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    request = base;
    request.output_roi = {0, 0, width + 1, height};
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request = base;
    request.input_roi = {0, 0, width, height + 1};
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    request = base;
    request.output_roi = {0, 0, 2, 2};
    request.input_roi = {0, 0, 3, 2};
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    request = base;
    request.params = nullptr;
    request.params_size = static_cast<std::uint64_t>(sizeof(float));
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    float two_floats[2] = {1.0f, 0.0f};
    request = base;
    request.params = two_floats;
    request.params_size = static_cast<std::uint64_t>(sizeof(two_floats));
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    request = base;
    request.output_roi = {0, 0, 0, height};
    request.input_roi = {0, 0, 0, 0};
    CHECK(op.execute(op.state, &request) == CAPTRAW_OK);

    expect_storage_equal(
        input_values, input_original, "direct input unchanged after errors");
    expect_storage_equal(
        output_values, output_original,
        "direct output unchanged after rejected requests");

    CHECK(op.execute(op.state, &base) == CAPTRAW_OK);
    const captraw_rect full_roi = {0, 0, width, height};
    verify_exposure_output(
        input_values, stride_floats, output_original, output_values,
        stride_floats, width, full_roi, params.ev, "direct execute ev=1");
    expect_storage_equal(
        input_values, input_original, "direct input unchanged after success");
}

void test_executor_short_circuit_params(
    const captraw_operator_descriptor &op) {
    const int32_t width = 2;
    const int32_t height = 2;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(width) * 3u * sizeof(float);
    std::vector<float> input = make_values(12u, -1.0f, 0.25f);
    const std::vector<float> input_original = input;
    std::vector<float> output = make_values(12u, 4000.0f, 1.5f);
    const std::vector<float> sentinel = output;
    captraw_buffer_view input_view = make_rgb_view(
        input.data(), static_cast<std::uint64_t>(input.size() * sizeof(float)),
        width, height, stride_bytes);
    captraw_buffer_view output_view = make_rgb_view(
        output.data(), static_cast<std::uint64_t>(output.size() * sizeof(float)),
        width, height, stride_bytes);

    const float nan_ev = std::numeric_limits<float>::quiet_NaN();
    const std::uint8_t short_payload[3] = {1u, 2u, 3u};
    const captraw_rect empty_output_roi = {0, 0, 0, height};
    captraw_execute_options options = {};
    options.output_roi = &empty_output_roi;
    options.params = &nan_ev;
    options.params_size = static_cast<std::uint64_t>(sizeof(nan_ev));
    CHECK(captraw_execute_serial(&op, &input_view, &output_view, &options) ==
          CAPTRAW_OK);
    expect_storage_equal(output, sentinel, "executor empty ROI skips NaN EV");

    options.params = short_payload;
    options.params_size = 3u;
    CHECK(captraw_execute_serial(&op, &input_view, &output_view, &options) ==
          CAPTRAW_OK);
    expect_storage_equal(output, sentinel, "executor empty ROI skips bad size");

    options.params = nullptr;
    options.params_size = static_cast<std::uint64_t>(sizeof(float));
    CHECK(captraw_execute_serial(&op, &input_view, &output_view, &options) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    expect_storage_equal(
        output, sentinel, "executor rejects NULL params before empty ROI");

    std::vector<float> large_output = make_values(48u, -4.0f, 1.0f);
    const std::vector<float> large_sentinel = large_output;
    captraw_buffer_view large_output_view = make_rgb_view(
        large_output.data(),
        static_cast<std::uint64_t>(large_output.size() * sizeof(float)),
        4, 4, 48u);
    const captraw_rect disjoint_roi = {2, 2, 2, 2};
    options.output_roi = &disjoint_roi;
    options.params = &nan_ev;
    options.params_size = static_cast<std::uint64_t>(sizeof(nan_ev));
    CHECK(captraw_execute_serial(&op, &input_view, &large_output_view,
                                 &options) == CAPTRAW_OK);
    expect_storage_equal(
        large_output, large_sentinel, "executor empty mapped ROI skips NaN EV");

    captraw_execute_request request = {};
    request.input = &input_view;
    request.output = &output_view;
    request.output_roi = empty_output_roi;
    request.input_roi = {0, 0, 0, 0};
    request.input_halo = {0, 0, 0, 0};
    request.params = &nan_ev;
    request.params_size = static_cast<std::uint64_t>(sizeof(nan_ev));
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request.params = short_payload;
    request.params_size = 3u;
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request.params = nullptr;
    request.params_size = static_cast<std::uint64_t>(sizeof(float));
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    exposure_params valid_params = {1.0f};
    request.params = &valid_params;
    request.params_size = static_cast<std::uint64_t>(sizeof(valid_params));
    CHECK(op.execute(op.state, &request) == CAPTRAW_OK);
    expect_storage_equal(
        output, sentinel, "direct execute empty ROI with valid params is OK");
    expect_storage_equal(input, input_original, "short-circuit input unchanged");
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

std::int32_t throwing_cancel(void *user_data) {
    (void)user_data;
    throw std::runtime_error("cancel probe exception");
}

struct CancelRunResult {
    captraw_status status;
    std::int32_t calls;
};

void test_cancellation(const captraw_operator_descriptor &op) {
    const int32_t width = 3;
    const int32_t height = 4;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    const std::size_t count =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3u;
    std::vector<float> input = make_values(count, -1.5f, 0.5f);
    const std::vector<float> input_original = input;
    const std::vector<float> sentinel = make_values(count, 20000.0f, -3.0f);
    captraw_buffer_view input_view = make_rgb_view(
        input.data(), static_cast<std::uint64_t>(input.size() * sizeof(float)),
        width, height, stride_bytes);
    exposure_params params = {1.0f};

    auto run = [&](std::int32_t cancel_at, const captraw_rect *roi,
                   std::vector<float> &output) -> CancelRunResult {
        output = sentinel;
        captraw_buffer_view candidate_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height, stride_bytes);
        CancelProbe probe = {0, cancel_at};
        captraw_cancel_token token = {&probe, &probe_cancel};
        captraw_execute_options options = {};
        options.output_roi = roi;
        options.params = &params;
        options.params_size = static_cast<std::uint64_t>(sizeof(params));
        options.cancel = &token;
        CancelRunResult result = {};
        result.status = captraw_execute_serial(
            &op, &input_view, &candidate_view, &options);
        result.calls = probe.calls;
        return result;
    };

    const captraw_rect full_roi = {0, 0, width, height};
    const captraw_rect no_roi = {0, 0, 0, 0};
    const captraw_rect first_row_roi = {0, 0, width, 1};

    std::vector<float> output;
    CancelRunResult result = run(0, nullptr, output);
    CHECK(result.status == CAPTRAW_OK);
    CHECK(result.calls == height + 3);
    verify_exposure_output(
        input, stride_floats, sentinel, output, stride_floats, width, full_roi,
        params.ev, "cancel probe complete run");
    expect_storage_equal(input, input_original, "input unchanged complete run");

    result = run(1, nullptr, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 1);
    verify_exposure_output(
        input, stride_floats, sentinel, output, stride_floats, width, no_roi,
        params.ev, "entry cancellation");

    result = run(3, nullptr, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 3);
    verify_exposure_output(
        input, stride_floats, sentinel, output, stride_floats, width, no_roi,
        params.ev, "first row cancellation");

    result = run(4, nullptr, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 4);
    verify_exposure_output(
        input, stride_floats, sentinel, output, stride_floats, width,
        first_row_roi, params.ev, "mid-run cancellation");
    for (std::size_t index = stride_floats;
         index < output.size(); ++index) {
        ++g_checks;
        if (std::memcmp(
                &output[index], &sentinel[index], sizeof(float)) != 0) {
            ++g_failures;
            std::fprintf(
                stderr, "FAIL mid-run cancellation: row after cancel changed\n");
        }
    }

    result = run(height + 3, nullptr, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == height + 3);
    verify_exposure_output(
        input, stride_floats, sentinel, output, stride_floats, width, full_roi,
        params.ev, "post-execute cancellation");

    const captraw_rect empty_roi = {0, 0, 0, 2};
    result = run(1, &empty_roi, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 1);
    verify_exposure_output(
        input, stride_floats, sentinel, output, stride_floats, width, no_roi,
        params.ev, "cancelled empty roi");
    result = run(0, &empty_roi, output);
    CHECK(result.status == CAPTRAW_OK);
    CHECK(result.calls == 1);
    verify_exposure_output(
        input, stride_floats, sentinel, output, stride_floats, width, no_roi,
        params.ev, "empty roi");
    expect_storage_equal(
        input, input_original, "input unchanged cancellation cases");

    std::vector<float> throw_output = sentinel;
    captraw_buffer_view throw_view = make_rgb_view(
        throw_output.data(),
        static_cast<std::uint64_t>(throw_output.size() * sizeof(float)), width,
        height, stride_bytes);
    captraw_cancel_token throw_token = {nullptr, &throwing_cancel};
    captraw_execute_options throw_options = {};
    throw_options.params = &params;
    throw_options.params_size = static_cast<std::uint64_t>(sizeof(params));
    throw_options.cancel = &throw_token;
    CHECK(captraw_execute_serial(
              &op, &input_view, &throw_view, &throw_options) ==
          CAPTRAW_ERR_CANCELLED);
    expect_storage_equal(
        throw_output, sentinel, "throwing cancel leaves output untouched");
}

}  // namespace

int main(int argc, char **argv) {
    if (argc != 2) {
        std::fprintf(
            stderr, "usage: %s <captraw-exposure-module>\n",
            argc > 0 && argv[0] != nullptr ? argv[0]
                                          : "exposure_module_smoke");
        return 2;
    }
    const char *const module_path = argv[1];

    captraw_module_identity wrong_id = kExposureIdentity;
    wrong_id.id = "captraw.modules.other";
    captraw_module_handle *handle = nullptr;
    CHECK(captraw_module_load(module_path, &wrong_id, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);
    captraw_module_identity wrong_version = kExposureIdentity;
    wrong_version.version = {1u, 0u, 1u};
    handle = nullptr;
    CHECK(captraw_module_load(module_path, &wrong_version, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);

    handle = nullptr;
    const captraw_module_load_status load_status =
        captraw_module_load(module_path, &kExposureIdentity, &handle);
    CHECK(load_status == CAPTRAW_MODULE_LOAD_OK);
    CHECK(handle != nullptr);
    if (handle == nullptr) {
        std::fprintf(
            stderr, "captraw_exposure_module_smoke: load failed: %s\n",
            captraw_module_load_error_message(load_status));
        std::printf(
            "captraw_exposure_module_smoke: %d checks, %d failures\n",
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
        test_ev_cases(op);
        test_nonfinite_pixels(op);
        test_default_params(op);
        test_padded_roi(op);
        test_bad_params(op);
        test_bad_views(op);
        test_direct_execute_validation(op);
        test_executor_short_circuit_params(op);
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
    CHECK(captraw_module_load(module_path, &kExposureIdentity, &reloaded) ==
          CAPTRAW_MODULE_LOAD_OK);
    CHECK(reloaded != nullptr);
    captraw_module_unload(&reloaded);
    CHECK(reloaded == nullptr);

    std::printf(
        "captraw_exposure_module_smoke: %d checks, %d failures\n", g_checks,
        g_failures);
    return g_failures == 0 ? 0 : 1;
}
