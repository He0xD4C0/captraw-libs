// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Smoke test for the loadable captraw.tonecurve module. Every call goes
// through the public C ABI (module loader, descriptor, captraw_execute_serial
// or the loaded operator's execute callback); no kernel-private symbol and no
// internal module function is called directly. The frozen pixel expectations in
// kCurveCCases were produced by an independent Python program implementing the
// natural cubic spline, the 65536-entry float LUT and the ART AdobeToneCurve
// RGBTone branch algebra (not by running ART and not by calling the module or
// AdobeToneCurve to generate its own expected values). They lock this slice's
// specified behavior, not ART runtime pixel parity.
#include "captraw/kernel.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(condition)) {                                                     \
            ++g_failures;                                                       \
            std::fprintf(                                                \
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

const captraw_module_identity kTonecurveIdentity = {
    "captraw.modules.tonecurve",
    {1u, 0u, 0u},
};

constexpr std::uint32_t kParamsMagic = 0x31505443u; // "CTP1"
constexpr std::size_t kHeaderSize = 16u;

struct TonePoint {
    double x;
    double y;
};

// Frozen non-identity N=5 DCP-style tone curve with a lifted toe and rolled
// shoulder, so clamping at both ends is distinguishable from the LUT endpoints.
const TonePoint kCurveC[] = {
    {0.0, 0.05},
    {0.20, 0.16},
    {0.55, 0.60},
    {0.82, 0.86},
    {1.0, 0.96},
};

std::vector<TonePoint> tone_curve_c() {
    return std::vector<TonePoint>(
        kCurveC, kCurveC + sizeof(kCurveC) / sizeof(kCurveC[0]));
}

std::vector<TonePoint> tone_curve_identity() {
    return {
        {0.0, 0.0}, {0.25, 0.25}, {0.5, 0.5}, {0.75, 0.75}, {1.0, 1.0},
    };
}

// Two-point linear curve: f(t) = 0.25 + 0.5*t. Used with the test-local
// independent reference in verify_linear_output.
std::vector<TonePoint> tone_curve_linear() {
    return {{0.0, 0.25}, {1.0, 0.75}};
}

// Small independent helpers for the parameter binary format.
void append_u16_le(std::vector<std::uint8_t> &bytes, std::uint16_t value) {
    bytes.push_back(static_cast<std::uint8_t>(value & 0xffu));
    bytes.push_back(static_cast<std::uint8_t>((value >> 8u) & 0xffu));
}

void append_u32_le(std::vector<std::uint8_t> &bytes, std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        bytes.push_back(
            static_cast<std::uint8_t>((value >> shift) & 0xffu));
    }
}

void append_f64_le(std::vector<std::uint8_t> &bytes, double value) {
    std::uint64_t bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    for (int shift = 0; shift < 64; shift += 8) {
        bytes.push_back(
            static_cast<std::uint8_t>((bits >> shift) & 0xffu));
    }
}

std::vector<std::uint8_t> make_header(
    std::uint32_t magic, std::uint16_t version, std::uint16_t flags,
    std::uint32_t count, std::uint32_t reserved) {
    std::vector<std::uint8_t> bytes;
    bytes.reserve(kHeaderSize);
    append_u32_le(bytes, magic);
    append_u16_le(bytes, version);
    append_u16_le(bytes, flags);
    append_u32_le(bytes, count);
    append_u32_le(bytes, reserved);
    return bytes;
}

std::vector<std::uint8_t> make_params(
    const std::vector<TonePoint> &points, std::uint32_t magic = kParamsMagic,
    std::uint16_t version = 1u, std::uint16_t flags = 0u,
    std::uint32_t reserved = 0u) {
    std::vector<std::uint8_t> bytes = make_header(
        magic, version, flags, static_cast<std::uint32_t>(points.size()),
        reserved);
    bytes.reserve(kHeaderSize + points.size() * 16u);
    for (const TonePoint &point : points) {
        append_f64_le(bytes, point.x);
        append_f64_le(bytes, point.y);
    }
    return bytes;
}

void mutate_u16_le(
    std::vector<std::uint8_t> &bytes, std::size_t offset,
    std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xffu);
    bytes[offset + 1u] =
        static_cast<std::uint8_t>((value >> 8u) & 0xffu);
}

void mutate_u32_le(
    std::vector<std::uint8_t> &bytes, std::size_t offset,
    std::uint32_t value) {
    for (int shift = 0; shift < 32; shift += 8) {
        bytes[offset + static_cast<std::size_t>(shift / 8)] =
            static_cast<std::uint8_t>((value >> shift) & 0xffu);
    }
}

float float_from_bits(std::uint32_t bits) {
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

std::uint32_t bits_of_float(float value) {
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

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
        values[index] = seed + step * static_cast<float>(index);
    }
    return values;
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

void check_close(
    float got, float expected, float tolerance, const char *label,
    int index) {
    ++g_checks;
    const double difference = std::fabs(
        static_cast<double>(got) - static_cast<double>(expected));
    if (!(difference <= static_cast<double>(tolerance))) {
        ++g_failures;
        std::fprintf(
            stderr,
            "FAIL %s: float/channel %d got %.6f expected %.6f tol %.3f\n",
            label, index, static_cast<double>(got),
            static_cast<double>(expected), static_cast<double>(tolerance));
    }
}

// ---------------------------------------------------------------------------
// Frozen vector for kCurveC: outputs computed independently (see file header).
// ---------------------------------------------------------------------------
struct ToneCase {
    float input[3];
    float expected[3];
    const char *name;
};

const ToneCase kCurveCCases[] = {
    {{32768.0f, 32768.0f, 32768.0f}, {35036.402344f, 35036.402344f, 35036.402344f},
     "gray 32768"},
    {{60000.0f, 30000.0f, 10000.0f}, {60101.988281f, 28924.000000f, 8138.676270f},
     "case1 r>=g>b"},
    {{30000.0f, 10000.0f, 50000.0f}, {30873.365234f, 8138.676270f, 53608.054688f},
     "case2 b>r>=g"},
    {{60000.0f, 10000.0f, 40000.0f}, {60101.988281f, 8138.676270f, 39316.664062f},
     "case3 r>=b>g"},
    {{60000.0f, 20000.0f, 20000.0f}, {60101.988281f, 17793.216797f, 17793.216797f},
     "case4 r>=g==b"},
    {{20000.0f, 60000.0f, 10000.0f}, {18531.337891f, 60101.988281f, 8138.676270f},
     "case5 g>r>=b"},
    {{10000.0f, 30000.0f, 60000.0f}, {8138.676270f, 28924.000000f, 60101.988281f},
     "case6 b>g>r"},
    {{10000.0f, 60000.0f, 30000.0f}, {8138.676270f, 60101.988281f, 28924.000000f},
     "case7 g>=b>r"},
    {{-200.0f, 100000.0f, 32768.0f}, {3276.750000f, 62913.597656f, 33095.628906f},
     "negative and >65535"},
    {{std::numeric_limits<float>::quiet_NaN(), 12345.0f, 40000.0f},
     {3276.750000f, 15854.965820f, 44032.410156f}, "NaN channel"},
    {{std::numeric_limits<float>::infinity(), 1000.0f,
      -std::numeric_limits<float>::infinity()},
     {62913.597656f, 4186.750000f, 3276.750000f}, "+/-Inf channels"},
    {{-100.0f, -1.0f, -0.5f}, {3276.750000f, 3276.750000f, 3276.750000f},
     "all negative"},
    {{65535.0f, 0.0f, 0.0f}, {62913.597656f, 3276.750000f, 3276.750000f},
     "pure red"},
    {{65535.0f, 65535.0f, 65535.0f}, {62913.597656f, 62913.597656f, 62913.597656f},
     "white"},
    {{0.0f, 0.0f, 0.0f}, {3276.750000f, 3276.750000f, 3276.750000f},
     "black"},
};
const std::size_t kCurveCCaseCount =
    sizeof(kCurveCCases) / sizeof(kCurveCCases[0]);

bool case_input_matches(const ToneCase &tone_case, const float *input) {
    return bits_of_float(tone_case.input[0]) == bits_of_float(input[0]) &&
           bits_of_float(tone_case.input[1]) == bits_of_float(input[1]) &&
           bits_of_float(tone_case.input[2]) == bits_of_float(input[2]);
}

void fill_case_grid(
    std::vector<float> &storage, std::size_t stride_floats, int32_t width,
    int32_t height) {
    for (int32_t row = 0; row < height; ++row) {
        for (int32_t column = 0; column < width; ++column) {
            const std::size_t pixel =
                static_cast<std::size_t>(row) *
                    static_cast<std::size_t>(width) +
                static_cast<std::size_t>(column);
            const ToneCase &tone_case =
                kCurveCCases[pixel % kCurveCCaseCount];
            const std::size_t base =
                static_cast<std::size_t>(row) * stride_floats +
                static_cast<std::size_t>(column) * 3u;
            storage[base + 0u] = tone_case.input[0];
            storage[base + 1u] = tone_case.input[1];
            storage[base + 2u] = tone_case.input[2];
        }
    }
}

// Every float of output_after is checked: inside processed_roi the pixel must
// be one of the frozen kCurveC input vectors and each output channel must
// match its frozen expected value (absolute tolerance 0.25 on the 0..65535
// scale); outside the ROI (other pixels and row padding) output must be
// bit-identical to output_before.
void verify_curve_c_output(
    const std::vector<float> &input_values, std::size_t input_stride_floats,
    const std::vector<float> &output_before,
    const std::vector<float> &output_after, std::size_t output_stride_floats,
    int32_t output_width, const captraw_rect &processed_roi,
    const char *label) {
    for (std::size_t index = 0u; index < output_after.size(); ++index) {
        const std::size_t row = index / output_stride_floats;
        const std::size_t within = index % output_stride_floats;
        bool checked_inside = false;
        if (within < static_cast<std::size_t>(output_width) * 3u) {
            const std::size_t column = within / 3u;
            const std::size_t channel = within % 3u;
            if (roi_contains_pixel(processed_roi, column, row)) {
                const std::size_t input_index =
                    row * input_stride_floats + column * 3u;
                const ToneCase *found = nullptr;
                for (std::size_t case_index = 0u;
                     case_index < kCurveCCaseCount; ++case_index) {
                    if (case_input_matches(
                            kCurveCCases[case_index],
                            &input_values[input_index])) {
                        found = &kCurveCCases[case_index];
                        break;
                    }
                }
                ++g_checks;
                if (found == nullptr) {
                    ++g_failures;
                    std::fprintf(
                        stderr,
                        "FAIL %s: input pixel (%zu,%zu) is not a frozen case\n",
                        label, column, row);
                } else {
                    check_close(
                        output_after[index],
                        found->expected[channel], 0.25f, label,
                        static_cast<int>(index));
                }
                checked_inside = true;
            }
        }
        if (!checked_inside) {
            ++g_checks;
            if (std::memcmp(
                    &output_after[index], &output_before[index],
                    sizeof(float)) != 0) {
                ++g_failures;
                std::fprintf(
                    stderr,
                    "FAIL %s: float %zu outside processed ROI changed\n",
                    label, index);
            }
        }
    }
}

void verify_identity_output(
    const std::vector<float> &input_values, std::size_t input_stride_floats,
    const std::vector<float> &output_before,
    const std::vector<float> &output_after, std::size_t output_stride_floats,
    int32_t output_width, const captraw_rect &processed_roi,
    const char *label) {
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
                ++g_checks;
                if (std::memcmp(
                        &output_after[index], &input_values[input_index],
                        sizeof(float)) != 0) {
                    ++g_failures;
                    std::fprintf(
                        stderr,
                        "FAIL %s: identity float %zu differs from input\n",
                        label, index);
                }
                continue;
            }
        }
        ++g_checks;
        if (std::memcmp(
                &output_after[index], &output_before[index],
                sizeof(float)) != 0) {
            ++g_failures;
            std::fprintf(
                stderr,
                "FAIL %s: float %zu outside processed ROI changed\n",
                label, index);
        }
    }
}

// Independent test-local reference for the two-point linear curve
// (0,0.25)-(1,0.75): after ART LIM clamping, f(v) = 16383.75 + 0.5*v, with the
// ART RGBTone channel ordering/middle-channel formula in float arithmetic.
float ref_lim(float value) {
    if (value < 0.0f) {
        return 0.0f;
    }
    if (value > 65535.0f) {
        return 65535.0f;
    }
    return value;
}

float ref_linear_lut(float value) {
    return 16383.75f + 0.5f * value;
}

void ref_rgb_tone(float &rr, float &gg, float &bb) {
    const float rold = rr;
    const float gold = gg;
    const float bold = bb;
    rr = ref_linear_lut(rr);
    bb = ref_linear_lut(bb);
    gg = bb + (rr - bb) * (gold - bold) / (rold - bold);
}

void ref_linear_apply(float &r, float &g, float &b) {
    r = ref_lim(r);
    g = ref_lim(g);
    b = ref_lim(b);
    if (r >= g) {
        if (g > b) {
            ref_rgb_tone(r, g, b);
        } else if (b > r) {
            ref_rgb_tone(b, r, g);
        } else if (b > g) {
            ref_rgb_tone(r, b, g);
        } else {
            r = ref_linear_lut(r);
            g = ref_linear_lut(g);
            b = g;
        }
    } else {
        if (r >= b) {
            ref_rgb_tone(g, r, b);
        } else if (b > g) {
            ref_rgb_tone(b, g, r);
        } else {
            ref_rgb_tone(g, b, r);
        }
    }
}

void verify_linear_output(
    const std::vector<float> &input_values, std::size_t input_stride_floats,
    const std::vector<float> &output_before,
    const std::vector<float> &output_after, std::size_t output_stride_floats,
    int32_t output_width, const captraw_rect &processed_roi,
    const char *label) {
    for (std::size_t index = 0u; index < output_after.size(); ++index) {
        const std::size_t row = index / output_stride_floats;
        const std::size_t within = index % output_stride_floats;
        if (within >= static_cast<std::size_t>(output_width) * 3u) {
            continue;
        }
        const std::size_t column = within / 3u;
        const std::size_t channel = within % 3u;
        if (!roi_contains_pixel(processed_roi, column, row)) {
            continue;
        }
        const std::size_t input_index =
            row * input_stride_floats + column * 3u;
        float r = input_values[input_index + 0u];
        float g = input_values[input_index + 1u];
        float b = input_values[input_index + 2u];
        ref_linear_apply(r, g, b);
        const float expected_channel =
            channel == 0u ? r : (channel == 1u ? g : b);
        check_close(
            output_after[index], expected_channel, 0.25f, label,
            static_cast<int>(index));
    }
    for (std::size_t index = 0u; index < output_after.size(); ++index) {
        const std::size_t row = index / output_stride_floats;
        const std::size_t within = index % output_stride_floats;
        bool inside = false;
        if (within < static_cast<std::size_t>(output_width) * 3u) {
            inside = roi_contains_pixel(
                processed_roi, within / 3u, row);
        }
        if (!inside) {
            ++g_checks;
            if (std::memcmp(
                    &output_after[index], &output_before[index],
                    sizeof(float)) != 0) {
                ++g_failures;
                std::fprintf(
                    stderr,
                    "FAIL %s: float %zu outside processed ROI changed\n",
                    label, index);
            }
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
          std::strcmp(descriptor->manifest.id, "captraw.modules.tonecurve") ==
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
    CHECK(op.id != nullptr && std::strcmp(op.id, "captraw.tonecurve") == 0);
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
              mapped.width == expected.width &&
              mapped.height == expected.height);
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

void test_identity_modes(const captraw_operator_descriptor &op) {
    const int32_t width = 6;
    const int32_t height = 4;
    const std::size_t input_stride_floats =
        static_cast<std::size_t>(width) * 3u + 2u;
    const std::size_t output_stride_floats =
        static_cast<std::size_t>(width) * 3u + 5u;
    const std::uint64_t input_stride_bytes =
        static_cast<std::uint64_t>(input_stride_floats) * sizeof(float);
    const std::uint64_t output_stride_bytes =
        static_cast<std::uint64_t>(output_stride_floats) * sizeof(float);

    // Arbitrary bit patterns: negative, HDR, subnormal, signed zero, NaN with
    // a payload, +/-Inf. Identity mode must copy all of them bit for bit.
    const std::uint32_t patterns[] = {
        0x00000000u, 0x80000000u, 0x3F800000u, 0xBF800000u,
        0x7F800000u, 0xFF800000u, 0x7FC00000u, 0x7FC12345u,
        0x7F7FFFFFu, 0xFF7FFFFFu, 0x00000001u, 0x80000001u,
        0xC7C35000u, 0x47C35000u, 0x3F000000u, 0xBF000000u,
    };
    const std::size_t pattern_count =
        sizeof(patterns) / sizeof(patterns[0]);
    std::vector<float> input(input_stride_floats * height);
    for (std::size_t index = 0u; index < input.size(); ++index) {
        input[index] = float_from_bits(patterns[index % pattern_count]);
    }
    const std::vector<float> input_original = input;
    const std::vector<float> sentinel = make_values(
        output_stride_floats * static_cast<std::size_t>(height), 4321.0f,
        -2.5f);
    captraw_buffer_view input_view = make_rgb_view(
        input.data(),
        static_cast<std::uint64_t>(input.size() * sizeof(float)), width,
        height, input_stride_bytes);

    auto run_identity = [&](const void *params, std::uint64_t params_size,
                            const captraw_rect *roi, const char *label) {
        std::vector<float> output = sentinel;
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height, output_stride_bytes);
        captraw_execute_options options = {};
        options.output_roi = roi;
        options.params = params;
        options.params_size = params_size;
        CHECK(captraw_execute_serial(
                  &op, &input_view, &output_view, &options) == CAPTRAW_OK);
        const captraw_rect full_roi = {0, 0, width, height};
        const captraw_rect effective_roi =
            roi != nullptr ? *roi : full_roi;
        verify_identity_output(
            input, input_stride_floats, sentinel, output,
            output_stride_floats, width, effective_roi, label);
        expect_storage_equal(input, input_original, label);
    };

    // Empty params: NULL pointer and non-NULL ignored pointer.
    run_identity(nullptr, 0u, nullptr, "empty params NULL full");
    const float ignored = 123.0f;
    run_identity(&ignored, 0u, nullptr, "empty params ignored pointer");
    const captraw_rect partial_roi = {1, 1, 4, 2};
    run_identity(nullptr, 0u, &partial_roi, "empty params partial ROI");

    // Explicit all-x==y curves.
    const std::vector<std::uint8_t> identity =
        make_params(tone_curve_identity());
    run_identity(identity.data(), identity.size(), nullptr,
                 "explicit all-equal curve");

    // ART all-x==y shortcut: (0,0),(1,1) is accepted as an identity no-op even
    // though one might expect a linear ramp from its points.
    const std::vector<std::uint8_t> two_point_identity =
        make_params({{0.0, 0.0}, {1.0, 1.0}});
    run_identity(two_point_identity.data(), two_point_identity.size(),
                 nullptr, "two-point all-equal shortcut");

    // The shortcut runs before validation: out-of-range, duplicated x and
    // non-finite coordinates with x == y are accepted and apply is a no-op.
    const std::vector<std::uint8_t> out_of_range_identity = make_params(
        {{2.0, 2.0}, {2.0, 2.0}, {-3.0, -3.0}});
    run_identity(
        out_of_range_identity.data(), out_of_range_identity.size(), nullptr,
        "out-of-range duplicate x==y shortcut");
    const std::vector<std::uint8_t> duplicate_identity =
        make_params({{0.3, 0.3}, {0.3, 0.3}});
    run_identity(duplicate_identity.data(), duplicate_identity.size(),
                 nullptr, "duplicate x==y shortcut");
    const std::vector<std::uint8_t> inf_identity =
        make_params({{std::numeric_limits<double>::infinity(),
                      std::numeric_limits<double>::infinity()}});
    run_identity(inf_identity.data(), inf_identity.size(), nullptr,
                 "single (+inf,+inf) shortcut");
    const std::vector<std::uint8_t> single_point_identity =
        make_params({{0.5, 0.5}});
    run_identity(single_point_identity.data(), single_point_identity.size(),
                 nullptr, "single x==y point shortcut");

    expect_storage_equal(input, input_original, "identity input end");
}

void test_fixed_curve_vectors(const captraw_operator_descriptor &op) {
    const std::vector<std::uint8_t> curve_params =
        make_params(tone_curve_c());
    const std::size_t width = kCurveCCaseCount;
    const int32_t output_width = static_cast<int32_t>(width);
    const std::size_t stride_floats = width * 3u + 3u;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    std::vector<float> input =
        make_values(stride_floats, 777.0f, -0.5f);
    for (std::size_t case_index = 0u; case_index < kCurveCCaseCount;
         ++case_index) {
        for (std::size_t channel = 0u; channel < 3u; ++channel) {
            input[case_index * 3u + channel] =
                kCurveCCases[case_index].input[channel];
        }
    }
    const std::vector<float> input_original = input;
    std::vector<float> output =
        make_values(stride_floats, 12345.0f, -7.5f);
    const std::vector<float> output_before = output;
    captraw_buffer_view input_view = make_rgb_view(
        input.data(),
        static_cast<std::uint64_t>(input.size() * sizeof(float)),
        output_width, 1, stride_bytes);
    captraw_buffer_view output_view = make_rgb_view(
        output.data(),
        static_cast<std::uint64_t>(output.size() * sizeof(float)),
        output_width, 1, stride_bytes);
    captraw_execute_options options = {};
    options.params = curve_params.data();
    options.params_size =
        static_cast<std::uint64_t>(curve_params.size());
    CHECK(captraw_execute_serial(
              &op, &input_view, &output_view, &options) == CAPTRAW_OK);
    const captraw_rect full_roi = {0, 0, output_width, 1};
    verify_curve_c_output(
        input, stride_floats, output_before, output, stride_floats,
        output_width, full_roi, "frozen curve C vector");
    expect_storage_equal(input, input_original, "frozen curve input unchanged");

    // Explicit spot checks on the frozen numbers and the hue-preserving ratio
    // of the middle channel for case 1: (g'-b')/(r'-b') == (g-b)/(r-b) == 0.4.
    CHECK(std::fabs(output[0] - 35036.402344f) <= 0.25f);
    CHECK(std::fabs(output[3] - 60101.988281f) <= 0.25f);
    CHECK(std::fabs(output[4] - 28924.000000f) <= 0.25f);
    CHECK(std::fabs(output[5] - 8138.676270f) <= 0.25f);
    const double preserved_ratio =
        (static_cast<double>(output[4]) - static_cast<double>(output[5])) /
        (static_cast<double>(output[3]) - static_cast<double>(output[5]));
    CHECK(std::fabs(preserved_ratio - 0.4) <= 1.0e-4);
    // Clamping of the negative channel and of the >65535 channel to the LUT
    // endpoints f(0)*65535 and f(1)*65535, with the middle channel still
    // hue-preserving after clamping.
    CHECK(std::fabs(output[24] - 3276.75f) <= 0.25f);
    CHECK(std::fabs(output[25] - 62913.597656f) <= 0.25f);
    // NaN channel becomes 0 after LIM and maps through LUT[0].
    CHECK(std::fabs(output[27] - 3276.75f) <= 0.25f);
    // Input pixels with NaN bits are not a parameter error and only write
    // the module output; the input buffer keeps its exact NaN payload.
    expect_storage_equal(input, input_original, "NaN input payload unchanged");

    // A valid payload at an unaligned address is decoded byte by byte.
    std::vector<std::uint8_t> misaligned_storage(curve_params.size() + 1u);
    std::memcpy(
        misaligned_storage.data() + 1, curve_params.data(),
        curve_params.size());
    const void *const misaligned_ptr = misaligned_storage.data() + 1;
    CHECK(reinterpret_cast<std::uintptr_t>(misaligned_ptr) %
              alignof(double) !=
          0u);
    const std::size_t two_pixel_stride = 2u * 3u + 1u;
    std::vector<float> pair_input(two_pixel_stride, 0.0f);
    for (std::size_t channel = 0u; channel < 3u; ++channel) {
        pair_input[channel] = kCurveCCases[0].input[channel];
        pair_input[3u + channel] = kCurveCCases[1].input[channel];
    }
    std::vector<float> aligned_output(pair_input.size(), -50.0f);
    std::vector<float> misaligned_output(pair_input.size(), -50.0f);
    captraw_buffer_view pair_input_view = make_rgb_view(
        pair_input.data(),
        static_cast<std::uint64_t>(pair_input.size() * sizeof(float)), 2, 1,
        static_cast<std::uint64_t>(two_pixel_stride) * sizeof(float));
    captraw_buffer_view aligned_view = make_rgb_view(
        aligned_output.data(),
        static_cast<std::uint64_t>(aligned_output.size() * sizeof(float)), 2,
        1, static_cast<std::uint64_t>(two_pixel_stride) * sizeof(float));
    captraw_buffer_view misaligned_view = make_rgb_view(
        misaligned_output.data(),
        static_cast<std::uint64_t>(misaligned_output.size() * sizeof(float)),
        2, 1, static_cast<std::uint64_t>(two_pixel_stride) * sizeof(float));
    captraw_execute_options aligned_options = {};
    aligned_options.params = curve_params.data();
    aligned_options.params_size =
        static_cast<std::uint64_t>(curve_params.size());
    captraw_execute_options misaligned_options = aligned_options;
    misaligned_options.params = misaligned_ptr;
    CHECK(captraw_execute_serial(
              &op, &pair_input_view, &aligned_view, &aligned_options) ==
          CAPTRAW_OK);
    CHECK(captraw_execute_serial(
              &op, &pair_input_view, &misaligned_view, &misaligned_options) ==
          CAPTRAW_OK);
    expect_storage_equal(
        aligned_output, misaligned_output,
        "misaligned params equal aligned output");

    // Two-point linear curve checked against the independent reference.
    const std::vector<std::uint8_t> linear_params =
        make_params(tone_curve_linear());
    const int32_t lin_width = 4;
    const std::size_t lin_stride = static_cast<std::size_t>(lin_width) * 3u;
    std::vector<float> lin_input(lin_stride, 0.0f);
    const float lin_pixels[4][3] = {
        {32768.0f, 32768.0f, 32768.0f},
        {60000.0f, 30000.0f, 10000.0f},
        {65535.0f, 0.0f, 0.0f},
        {-100.0f, 70000.0f, 32768.0f},
    };
    for (int32_t pixel = 0; pixel < lin_width; ++pixel) {
        for (std::size_t channel = 0u; channel < 3u; ++channel) {
            lin_input[static_cast<std::size_t>(pixel) * 3u + channel] =
                lin_pixels[pixel][channel];
        }
    }
    const std::vector<float> lin_input_original = lin_input;
    const std::vector<float> lin_sentinel =
        make_values(lin_stride, 9000.0f, -1.5f);
    std::vector<float> lin_output = lin_sentinel;
    captraw_buffer_view lin_input_view = make_rgb_view(
        lin_input.data(),
        static_cast<std::uint64_t>(lin_input.size() * sizeof(float)),
        lin_width, 1, static_cast<std::uint64_t>(lin_stride) * sizeof(float));
    captraw_buffer_view lin_output_view = make_rgb_view(
        lin_output.data(),
        static_cast<std::uint64_t>(lin_output.size() * sizeof(float)),
        lin_width, 1, static_cast<std::uint64_t>(lin_stride) * sizeof(float));
    captraw_execute_options lin_options = {};
    lin_options.params = linear_params.data();
    lin_options.params_size =
        static_cast<std::uint64_t>(linear_params.size());
    CHECK(captraw_execute_serial(
              &op, &lin_input_view, &lin_output_view, &lin_options) ==
          CAPTRAW_OK);
    const captraw_rect lin_roi = {0, 0, lin_width, 1};
    verify_linear_output(
        lin_input, lin_stride, lin_sentinel, lin_output, lin_stride,
        lin_width, lin_roi, "linear two-point curve reference");
    // Hand-computed values: gray 32768 -> 0.25*65535 + 0.5*32768 = 32767.75;
    // case (60000,30000,10000) -> (46383.75, 31383.75, 21383.75);
    // pure red -> (49151.25, 16383.75, 16383.75).
    CHECK(std::fabs(lin_output[0] - 32767.75f) <= 0.25f);
    CHECK(std::fabs(lin_output[3] - 46383.75f) <= 0.25f);
    CHECK(std::fabs(lin_output[4] - 31383.75f) <= 0.25f);
    CHECK(std::fabs(lin_output[5] - 21383.75f) <= 0.25f);
    CHECK(std::fabs(lin_output[6] - 49151.25f) <= 0.25f);
    CHECK(std::fabs(lin_output[7] - 16383.75f) <= 0.25f);
    CHECK(std::fabs(lin_output[8] - 16383.75f) <= 0.25f);
    expect_storage_equal(
        lin_input, lin_input_original, "linear curve input unchanged");

    // Near-identity N=3 spline: not all x==y, so ART's DiagonalCurve
    // near-identity path is still ready and apply() clamps with LIM, unlike
    // the identity no-op above.
    const std::vector<std::uint8_t> near_params =
        make_params({{0.0, 0.0}, {0.5, 0.500004}, {1.0, 1.0}});
    const int32_t near_width = 2;
    const std::size_t near_stride = 7u;
    std::vector<float> near_input(near_stride, 0.0f);
    near_input[0] = -10.0f;
    near_input[1] = 5.0f;
    near_input[2] = 70000.0f;
    near_input[3] = std::numeric_limits<float>::quiet_NaN();
    near_input[4] = 32768.0f;
    near_input[5] = 0.0f;
    const std::vector<float> near_input_original = near_input;
    std::vector<float> near_output(near_stride, 4242.0f);
    const std::vector<float> near_sentinel = near_output;
    captraw_buffer_view near_input_view = make_rgb_view(
        near_input.data(),
        static_cast<std::uint64_t>(near_input.size() * sizeof(float)),
        near_width, 1,
        static_cast<std::uint64_t>(near_stride) * sizeof(float));
    captraw_buffer_view near_output_view = make_rgb_view(
        near_output.data(),
        static_cast<std::uint64_t>(near_output.size() * sizeof(float)),
        near_width, 1,
        static_cast<std::uint64_t>(near_stride) * sizeof(float));
    captraw_execute_options near_options = {};
    near_options.params = near_params.data();
    near_options.params_size =
        static_cast<std::uint64_t>(near_params.size());
    CHECK(captraw_execute_serial(
              &op, &near_input_view, &near_output_view, &near_options) ==
          CAPTRAW_OK);
    check_close(near_output[0], 0.0f, 0.25f, "near-identity clamp low", 0);
    check_close(near_output[1], 5.0f, 0.25f, "near-identity middle", 1);
    check_close(near_output[2], 65535.0f, 0.25f, "near-identity clamp high", 2);
    check_close(near_output[3], 0.0f, 0.25f, "near-identity NaN->0", 3);
    // DiagonalCurve's near-identity shortcut makes getVal(t) == t, so this
    // non-all-x==y curve is still "ready" (clamps) but maps 32768 to 32768.
    check_close(near_output[4], 32768.0f, 0.25f, "near-identity gray", 4);
    check_close(near_output[5], 0.0f, 0.25f, "near-identity zero", 5);
    CHECK(std::memcmp(
              &near_output[6], &near_sentinel[6], sizeof(float)) == 0);
    expect_storage_equal(
        near_input, near_input_original, "near-identity input unchanged");
}

void test_roi_padding_stride(const captraw_operator_descriptor &op) {
    const std::vector<std::uint8_t> curve_params =
        make_params(tone_curve_c());

    // Padded rows with different input/output strides and an interior ROI.
    {
        const int32_t width = 8;
        const int32_t height = 6;
        const std::size_t input_stride_floats =
            static_cast<std::size_t>(width) * 3u + 2u;
        const std::size_t output_stride_floats =
            static_cast<std::size_t>(width) * 3u + 4u;
        std::vector<float> input = make_values(
            input_stride_floats * static_cast<std::size_t>(height), -9.0f,
            0.75f);
        fill_case_grid(input, input_stride_floats, width, height);
        const std::vector<float> input_original = input;
        const std::vector<float> sentinel = make_values(
            output_stride_floats * static_cast<std::size_t>(height),
            40000.0f, 1.25f);
        captraw_buffer_view input_view = make_rgb_view(
            input.data(),
            static_cast<std::uint64_t>(input.size() * sizeof(float)), width,
            height,
            static_cast<std::uint64_t>(input_stride_floats) * sizeof(float));

        const captraw_rect requested_roi = {2, 1, 3, 4};
        std::vector<float> output = sentinel;
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height,
            static_cast<std::uint64_t>(output_stride_floats) * sizeof(float));
        captraw_execute_options options = {};
        options.output_roi = &requested_roi;
        options.params = curve_params.data();
        options.params_size =
            static_cast<std::uint64_t>(curve_params.size());
        CHECK(captraw_execute_serial(
                  &op, &input_view, &output_view, &options) == CAPTRAW_OK);
        verify_curve_c_output(
            input, input_stride_floats, sentinel, output,
            output_stride_floats, width, requested_roi,
            "interior ROI different strides");
        expect_storage_equal(
            input, input_original, "interior ROI input unchanged");
    }

    // Requested ROI crossing the right/bottom output bounds is clipped by the
    // executor; only the clipped region is processed.
    {
        const int32_t width = 8;
        const int32_t height = 6;
        const std::size_t input_stride_floats =
            static_cast<std::size_t>(width) * 3u + 1u;
        const std::size_t output_stride_floats =
            static_cast<std::size_t>(width) * 3u + 3u;
        std::vector<float> input = make_values(
            input_stride_floats * static_cast<std::size_t>(height), 20.0f,
            -0.125f);
        fill_case_grid(input, input_stride_floats, width, height);
        const std::vector<float> input_original = input;
        const std::vector<float> sentinel = make_values(
            output_stride_floats * static_cast<std::size_t>(height),
            -12000.0f, 2.0f);
        std::vector<float> output = sentinel;
        captraw_buffer_view input_view = make_rgb_view(
            input.data(),
            static_cast<std::uint64_t>(input.size() * sizeof(float)), width,
            height,
            static_cast<std::uint64_t>(input_stride_floats) * sizeof(float));
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height,
            static_cast<std::uint64_t>(output_stride_floats) * sizeof(float));
        const captraw_rect requested_roi = {5, 2, 10, 10};
        const captraw_rect clipped_roi = {5, 2, 3, 4};
        captraw_execute_options options = {};
        options.output_roi = &requested_roi;
        options.params = curve_params.data();
        options.params_size =
            static_cast<std::uint64_t>(curve_params.size());
        CHECK(captraw_execute_serial(
                  &op, &input_view, &output_view, &options) == CAPTRAW_OK);
        verify_curve_c_output(
            input, input_stride_floats, sentinel, output,
            output_stride_floats, width, clipped_roi,
            "clipped ROI padded");
        expect_storage_equal(input, input_original, "clipped ROI input");
    }

    // Small input and larger output: zero halo maps the full output ROI to
    // {0,0,4,3}; only that top-left region is written in the output.
    {
        const int32_t small_width = 4;
        const int32_t small_height = 3;
        const int32_t large_width = 6;
        const int32_t large_height = 4;
        const std::size_t small_stride_floats =
            static_cast<std::size_t>(small_width) * 3u + 1u;
        const std::size_t large_stride_floats =
            static_cast<std::size_t>(large_width) * 3u + 3u;
        std::vector<float> small_input = make_values(
            small_stride_floats * static_cast<std::size_t>(small_height),
            -2.5f, 0.625f);
        fill_case_grid(
            small_input, small_stride_floats, small_width, small_height);
        const std::vector<float> small_original = small_input;
        const std::vector<float> large_sentinel = make_values(
            large_stride_floats * static_cast<std::size_t>(large_height),
            -8000.0f, 2.5f);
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
        captraw_execute_options options = {};
        options.params = curve_params.data();
        options.params_size =
            static_cast<std::uint64_t>(curve_params.size());
        CHECK(captraw_execute_serial(
                  &op, &small_view, &large_view, &options) == CAPTRAW_OK);
        const captraw_rect mapped_roi = {0, 0, small_width, small_height};
        verify_curve_c_output(
            small_input, small_stride_floats, large_sentinel, large_output,
            large_stride_floats, large_width, mapped_roi,
            "small input large output");
        expect_storage_equal(
            small_input, small_original, "small input unchanged");
    }

    // Input larger than output: only output_roi (clipped to output bounds)
    // is processed; extra input pixels are never read/written.
    {
        const int32_t input_width = 6;
        const int32_t input_height = 4;
        const int32_t output_width = 4;
        const int32_t output_height = 3;
        const std::size_t input_stride_floats =
            static_cast<std::size_t>(input_width) * 3u + 2u;
        const std::size_t output_stride_floats =
            static_cast<std::size_t>(output_width) * 3u + 3u;
        std::vector<float> input = make_values(
            input_stride_floats * static_cast<std::size_t>(input_height),
            -11.0f, 0.5f);
        fill_case_grid(input, input_stride_floats, input_width, input_height);
        const std::vector<float> input_original = input;
        const std::vector<float> sentinel = make_values(
            output_stride_floats * static_cast<std::size_t>(output_height),
            32000.0f, -1.0f);
        std::vector<float> output = sentinel;
        captraw_buffer_view input_view = make_rgb_view(
            input.data(),
            static_cast<std::uint64_t>(input.size() * sizeof(float)),
            input_width, input_height,
            static_cast<std::uint64_t>(input_stride_floats) * sizeof(float));
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)),
            output_width, output_height,
            static_cast<std::uint64_t>(output_stride_floats) * sizeof(float));
        captraw_execute_options options = {};
        options.params = curve_params.data();
        options.params_size =
            static_cast<std::uint64_t>(curve_params.size());
        CHECK(captraw_execute_serial(
                  &op, &input_view, &output_view, &options) == CAPTRAW_OK);
        const captraw_rect processed_roi = {0, 0, output_width, output_height};
        verify_curve_c_output(
            input, input_stride_floats, sentinel, output,
            output_stride_floats, output_width, processed_roi,
            "large input small output");
        expect_storage_equal(input, input_original, "large input unchanged");
    }
}

void test_bad_params(const captraw_operator_descriptor &op) {
    const int32_t width = 4;
    const int32_t height = 3;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    std::vector<float> input =
        make_values(stride_floats * static_cast<std::size_t>(height), 1.0f,
                    0.5f);
    fill_case_grid(input, stride_floats, width, height);
    const std::vector<float> input_original = input;
    const std::vector<float> sentinel = make_values(
        stride_floats * static_cast<std::size_t>(height), 8000.0f, 3.5f);
    captraw_buffer_view input_view = make_rgb_view(
        input.data(),
        static_cast<std::uint64_t>(input.size() * sizeof(float)), width,
        height, stride_bytes);

    auto rejected = [&](const void *params, std::uint64_t params_size,
                        const char *label) -> bool {
        std::vector<float> output = sentinel;
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height, stride_bytes);
        captraw_execute_options options = {};
        options.params = params;
        options.params_size = params_size;
        const captraw_status status = captraw_execute_serial(
            &op, &input_view, &output_view, &options);
        const bool status_ok = status == CAPTRAW_ERR_INVALID_ARGUMENT;
        const bool unchanged = std::memcmp(
                                   output.data(), sentinel.data(),
                                   sentinel.size() * sizeof(float)) == 0;
        if (!status_ok || !unchanged) {
            std::fprintf(
                stderr,
                "bad params detail: %s size=%llu status=%d unchanged=%d\n",
                label, static_cast<unsigned long long>(params_size),
                static_cast<int>(status), unchanged ? 1 : 0);
        }
        return status_ok && unchanged;
    };

    const std::vector<std::uint8_t> valid = make_params(tone_curve_c());

    // NULL params with nonzero size (executor-level check).
    CHECK(rejected(nullptr, 1u, "NULL params size 1"));
    CHECK(rejected(nullptr, 16u, "NULL params size 16"));
    CHECK(rejected(nullptr, static_cast<std::uint64_t>(valid.size()),
                    "NULL params valid size"));

    // Remaining checks use exact header/size mutations.
    std::vector<std::uint8_t> bytes = valid;
    mutate_u32_le(bytes, 0u, 0x31505444u);
    CHECK(rejected(bytes.data(), bytes.size(), "wrong magic"));
    bytes = valid;
    mutate_u16_le(bytes, 4u, 0u);
    CHECK(rejected(bytes.data(), bytes.size(), "version 0"));
    bytes = valid;
    mutate_u16_le(bytes, 4u, 2u);
    CHECK(rejected(bytes.data(), bytes.size(), "version 2"));
    bytes = valid;
    mutate_u16_le(bytes, 6u, 1u);
    CHECK(rejected(bytes.data(), bytes.size(), "flags 1"));
    bytes = valid;
    mutate_u16_le(bytes, 6u, 0x8000u);
    CHECK(rejected(bytes.data(), bytes.size(), "flags 0x8000"));
    bytes = valid;
    mutate_u32_le(bytes, 12u, 1u);
    CHECK(rejected(bytes.data(), bytes.size(), "reserved 1"));

    // Point count limits: 0 and above 65536 are rejected; count 0xFFFFFFFF
    // cannot wrap the size arithmetic.
    const std::vector<std::uint8_t> header_only =
        make_header(kParamsMagic, 1u, 0u, 0u, 0u);
    CHECK(rejected(header_only.data(), header_only.size(), "count 0"));
    std::vector<std::uint8_t> header_only_extra(header_only);
    header_only_extra.resize(32u, 0u);
    CHECK(rejected(header_only_extra.data(), header_only_extra.size(),
                   "count 0 with trailing bytes"));
    const std::vector<std::uint8_t> huge_count_header =
        make_header(kParamsMagic, 1u, 0u, 0xFFFFFFFFu, 0u);
    CHECK(rejected(huge_count_header.data(), huge_count_header.size(),
                   "count 0xFFFFFFFF short size"));
    std::vector<std::uint8_t> too_many_points(
        kHeaderSize + 65537u * 16u, 0u);
    std::vector<std::uint8_t> too_many_header = make_header(
        kParamsMagic, 1u, 0u, 65537u, 0u);
    std::copy(
        too_many_header.begin(), too_many_header.end(),
        too_many_points.begin());
    CHECK(rejected(too_many_points.data(), too_many_points.size(),
                   "count 65537"));

    // Exact size requirement and truncations.
    // (params_size == 0 is identity mode and is not a malformed header.)
    for (std::size_t short_size = 1u; short_size < kHeaderSize;
         ++short_size) {
        CHECK(rejected(valid.data(), short_size, "short header"));
    }
    bytes = valid;
    for (int removed = 0; removed < 4; ++removed) {
        bytes.pop_back();
        CHECK(rejected(bytes.data(), bytes.size(), "truncated payload"));
    }
    bytes = valid;
    bytes.resize(kHeaderSize + 3u * 16u);
    mutate_u32_le(bytes, 8u, 4u);
    CHECK(rejected(bytes.data(), bytes.size(), "header says 4 points, 3 present"));
    bytes = valid;
    mutate_u32_le(bytes, 8u, 4u);
    bytes.resize(valid.size() + 16u, 0u);
    CHECK(rejected(bytes.data(), bytes.size(), "header says 4 points, 5 bytes present"));
    bytes = valid;
    mutate_u32_le(bytes, 8u, 3u);
    CHECK(rejected(bytes.data(), bytes.size(), "header says 3 points, 4 present"));
    bytes = valid;
    bytes.push_back(0u);
    CHECK(rejected(bytes.data(), bytes.size(), "one trailing byte"));
    bytes = valid;
    bytes[0] = static_cast<std::uint8_t>(bytes[0] + 1u);
    CHECK(rejected(bytes.data(), bytes.size(), "first header byte changed"));

    // Curves rejected by AdobeToneCurve::build (non-identity malformed).
    const std::vector<std::vector<TonePoint>> malformed_curves = {
        {{0.5, 0.4}},
        {{0.8, 0.2}, {0.2, 0.8}},
        {{0.5, 0.2}, {0.5, 0.8}},
        {{-0.1, 0.0}, {1.0, 1.0}},
        {{0.0, 0.0}, {1.0, 1.2}},
        {{0.0, 0.0}, {0.5, 0.5}, {1.0, -0.1}},
        {{std::numeric_limits<double>::quiet_NaN(), 0.2}, {1.0, 1.0}},
        {{0.0, 0.0}, {1.0, std::numeric_limits<double>::infinity()}},
        {{0.0, 0.0}, {0.5, 0.4}, {0.5, 0.8}},
        {{0.25, 0.3}, {0.25, 0.2}, {0.75, 0.8}},
        {{0.0, 0.0}, {0.5, 0.2}, {0.4, 0.8}, {1.0, 1.0}},
    };
    for (const std::vector<TonePoint> &points : malformed_curves) {
        const std::vector<std::uint8_t> malformed = make_params(points);
        CHECK(rejected(
            malformed.data(), malformed.size(), "malformed non-identity curve"));
    }
    expect_storage_equal(
        input, input_original, "input unchanged after rejected params");

    // Re-running with valid params after all rejected cases succeeds and
    // produces the frozen outputs.
    std::vector<float> output = sentinel;
    captraw_buffer_view output_view = make_rgb_view(
        output.data(),
        static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
        height, stride_bytes);
    captraw_execute_options options = {};
    options.params = valid.data();
    options.params_size = static_cast<std::uint64_t>(valid.size());
    CHECK(captraw_execute_serial(
              &op, &input_view, &output_view, &options) == CAPTRAW_OK);
    const captraw_rect full_roi = {0, 0, width, height};
    verify_curve_c_output(
        input, stride_floats, sentinel, output, stride_floats, width,
        full_roi, "valid params after rejected cases");
    expect_storage_equal(input, input_original, "input unchanged final valid");
}

void test_count_bounds(const captraw_operator_descriptor &op) {
    // Upper bound 65536 points is accepted: curve f(t) = t^2 sampled at all
    // 65536 coordinates (x_i = i/65535, y_i = x_i^2), natural cubic spline.
    const std::uint32_t count = 65536u;
    std::vector<TonePoint> points(count);
    for (std::uint32_t index = 0u; index < count; ++index) {
        const double x = static_cast<double>(index) / 65535.0;
        points[index].x = x;
        points[index].y = x * x;
    }
    const std::vector<std::uint8_t> curve_params = make_params(points);
    CHECK(curve_params.size() == kHeaderSize + count * 16u);

    const int32_t width = 2;
    const std::size_t stride_floats = 7u;
    std::vector<float> input(stride_floats, 0.0f);
    input[0] = 32768.0f;
    input[1] = 32768.0f;
    input[2] = 32768.0f;
    input[3] = 65535.0f;
    input[4] = 0.0f;
    input[5] = 0.0f;
    const std::vector<float> input_original = input;
    std::vector<float> output(stride_floats, 5555.0f);
    const std::vector<float> sentinel = output;
    captraw_buffer_view input_view = make_rgb_view(
        input.data(),
        static_cast<std::uint64_t>(input.size() * sizeof(float)), width, 1,
        static_cast<std::uint64_t>(stride_floats) * sizeof(float));
    captraw_buffer_view output_view = make_rgb_view(
        output.data(),
        static_cast<std::uint64_t>(output.size() * sizeof(float)), width, 1,
        static_cast<std::uint64_t>(stride_floats) * sizeof(float));
    captraw_execute_options options = {};
    options.params = curve_params.data();
    options.params_size =
        static_cast<std::uint64_t>(curve_params.size());
    CHECK(captraw_execute_serial(
              &op, &input_view, &output_view, &options) == CAPTRAW_OK);
    const float gray_expected =
        static_cast<float>((32768.0 / 65535.0) * (32768.0 / 65535.0) * 65535.0);
    check_close(output[0], gray_expected, 0.5f, "65536-point curve gray", 0);
    check_close(output[1], gray_expected, 0.5f, "65536-point curve gray", 1);
    check_close(output[2], gray_expected, 0.5f, "65536-point curve gray", 2);
    check_close(output[3], 65535.0f, 0.5f, "65536-point curve red max", 3);
    check_close(output[4], 0.0f, 0.5f, "65536-point curve red min", 4);
    check_close(output[5], 0.0f, 0.5f, "65536-point curve red min", 5);
    CHECK(std::memcmp(&output[6], &sentinel[6], sizeof(float)) == 0);
    expect_storage_equal(input, input_original, "count bound input");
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
    const std::vector<std::uint8_t> valid = make_params(tone_curve_c());

    auto exec_with = [&](const captraw_buffer_view *candidate_input,
                         captraw_buffer_view *candidate_output,
                         const captraw_rect *candidate_roi,
                         captraw_status expected) -> bool {
        captraw_execute_options options = {};
        options.output_roi = candidate_roi;
        options.params = valid.data();
        options.params_size =
            static_cast<std::uint64_t>(valid.size());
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
    void *const misaligned = static_cast<void*>(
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
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) *
            4u,
        -3.0f);
    const std::vector<float> rgba_original = rgba_storage;
    captraw_buffer_view rgba_input = make_rgba_view(
        rgba_storage.data(),
        static_cast<std::uint64_t>(rgba_storage.size() * sizeof(float)), width,
        height, 64u);
    std::vector<float> rgba_output_storage(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) *
            4u,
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
    CHECK(std::memcmp(
              output_storage.data(), output_original.data(),
              output_original.size() * sizeof(float)) == 0);
}

void test_overlapping_views(const captraw_operator_descriptor &op) {
    const int32_t width = 4;
    const int32_t height = 3;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::size_t count = stride_floats * static_cast<std::size_t>(height);
    const std::uint64_t size_bytes =
        static_cast<std::uint64_t>(count) * sizeof(float);
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    const std::vector<std::uint8_t> curve_params =
        make_params(tone_curve_c());
    const captraw_rect full_roi = {0, 0, width, height};

    // Exact same view is allowed in place and must match an out-of-place run
    // bit for bit.
    {
        std::vector<float> storage = make_values(count, 12.0f, -0.5f);
        fill_case_grid(storage, stride_floats, width, height);
        const std::vector<float> original = storage;
        captraw_buffer_view view = make_rgb_view(
            storage.data(), size_bytes, width, height, stride_bytes);
        captraw_execute_options options = {};
        options.params = curve_params.data();
        options.params_size =
            static_cast<std::uint64_t>(curve_params.size());
        CHECK(captraw_execute_serial(&op, &view, &view, &options) ==
              CAPTRAW_OK);
        verify_curve_c_output(
            original, stride_floats, original, storage, stride_floats, width,
            full_roi, "in-place curve output");

        std::vector<float> separate_input = original;
        std::vector<float> separate_output = make_values(count, 6000.0f, 2.0f);
        captraw_buffer_view separate_in_view = make_rgb_view(
            separate_input.data(), size_bytes, width, height, stride_bytes);
        captraw_buffer_view separate_out_view = make_rgb_view(
            separate_output.data(), size_bytes, width, height, stride_bytes);
        CHECK(captraw_execute_serial(
                  &op, &separate_in_view, &separate_out_view, &options) ==
              CAPTRAW_OK);
        expect_storage_equal(
            storage, separate_output, "in-place equals out-of-place");
        expect_storage_equal(
            separate_input, original, "out-of-place input unchanged");
    }

    // Exact same view with empty params leaves every bit unchanged.
    {
        const std::uint32_t patterns[] = {
            0x7FC12345u, 0xBF800000u, 0x7F800000u, 0x00000001u,
            0xFF800000u, 0x80000000u,
        };
        std::vector<float> storage(count);
        for (std::size_t index = 0u; index < storage.size(); ++index) {
            storage[index] = float_from_bits(
                patterns[index % (sizeof(patterns) / sizeof(patterns[0]))]);
        }
        const std::vector<float> original = storage;
        captraw_buffer_view view = make_rgb_view(
            storage.data(), size_bytes, width, height, stride_bytes);
        const captraw_execute_options options = {};
        CHECK(captraw_execute_serial(&op, &view, &view, &options) ==
              CAPTRAW_OK);
        expect_storage_equal(
            storage, original, "in-place empty params identity");
    }

    // Partially overlapping distinct views are rejected without writing.
    {
        std::vector<float> storage = make_values(80u, 100.0f, 0.25f);
        fill_case_grid(storage, stride_floats, width, height);
        const std::vector<float> original = storage;
        captraw_buffer_view in_view = make_rgb_view(
            storage.data(), size_bytes, width, height, stride_bytes);
        captraw_buffer_view out_view = make_rgb_view(
            static_cast<void*>(storage.data() + 4u), size_bytes, width,
            height, stride_bytes);
        captraw_execute_options options = {};
        options.params = curve_params.data();
        options.params_size =
            static_cast<std::uint64_t>(curve_params.size());
        CHECK(captraw_execute_serial(&op, &in_view, &out_view, &options) ==
              CAPTRAW_ERR_INVALID_ARGUMENT);
        expect_storage_equal(storage, original, "partial overlap unchanged");
        CHECK(captraw_execute_serial(&op, &out_view, &in_view, &options) ==
              CAPTRAW_ERR_INVALID_ARGUMENT);
        expect_storage_equal(
            storage, original, "partial overlap reversed unchanged");
    }

    // Same base pointer with different strides/sizes is not "identical" and
    // overlaps; it is rejected.
    {
        std::vector<float> storage = make_values(80u, -300.0f, 1.5f);
        fill_case_grid(storage, stride_floats, width, height);
        const std::vector<float> original = storage;
        captraw_buffer_view in_view = make_rgb_view(
            storage.data(), size_bytes, width, height, stride_bytes);
        captraw_buffer_view out_view = make_rgb_view(
            storage.data(), 13u * 3u * sizeof(float), width, height,
            13u * sizeof(float));
        captraw_execute_options options = {};
        options.params = curve_params.data();
        options.params_size =
            static_cast<std::uint64_t>(curve_params.size());
        CHECK(captraw_execute_serial(&op, &in_view, &out_view, &options) ==
              CAPTRAW_ERR_INVALID_ARGUMENT);
        expect_storage_equal(
            storage, original, "same base different stride unchanged");
    }

    // Adjacent but non-overlapping byte ranges in one allocation are allowed.
    {
        std::vector<float> storage(2u * count, 0.0f);
        for (std::size_t index = 0u; index < count; ++index) {
            storage[index] = 0.0f;
        }
        fill_case_grid(storage, stride_floats, width, height);
        std::vector<float> input_values(
            storage.begin(), storage.begin() + static_cast<std::ptrdiff_t>(count));
        const std::vector<float> input_original = input_values;
        const std::vector<float> sentinel = make_values(count, 31000.0f, -1.0f);
        std::copy(sentinel.begin(), sentinel.end(), storage.begin() + 36);
        captraw_buffer_view in_view = make_rgb_view(
            storage.data(), size_bytes, width, height, stride_bytes);
        captraw_buffer_view out_view = make_rgb_view(
            static_cast<void*>(storage.data() + count), size_bytes, width,
            height, stride_bytes);
        captraw_execute_options options = {};
        options.params = curve_params.data();
        options.params_size =
            static_cast<std::uint64_t>(curve_params.size());
        CHECK(captraw_execute_serial(&op, &in_view, &out_view, &options) ==
              CAPTRAW_OK);
        std::vector<float> output_after(storage.begin() + 36, storage.end());
        verify_curve_c_output(
            input_values, stride_floats, sentinel, output_after,
            stride_floats, width, full_roi, "adjacent non-overlapping views");
        for (std::size_t index = 0u; index < count; ++index) {
            ++g_checks;
            if (std::memcmp(
                    &storage[index], &input_original[index], sizeof(float)) !=
                0) {
                ++g_failures;
                std::fprintf(
                    stderr, "FAIL adjacent views: input float %zu changed\n",
                    index);
            }
        }
    }
}

void test_direct_execute_validation(const captraw_operator_descriptor &op) {
    const int32_t width = 3;
    const int32_t height = 2;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    const std::size_t count = stride_floats * static_cast<std::size_t>(height);
    std::vector<float> input_values = make_values(count, -1.0f, 0.25f);
    fill_case_grid(input_values, stride_floats, width, height);
    const std::vector<float> input_original = input_values;
    std::vector<float> output_values = make_values(count, 4000.0f, 2.0f);
    const std::vector<float> output_original = output_values;
    captraw_buffer_view in_view = make_rgb_view(
        input_values.data(),
        static_cast<std::uint64_t>(input_values.size() * sizeof(float)), width,
        height, stride_bytes);
    captraw_buffer_view out_view = make_rgb_view(
        output_values.data(),
        static_cast<std::uint64_t>(output_values.size() * sizeof(float)),
        width, height, stride_bytes);
    const std::vector<std::uint8_t> valid = make_params(tone_curve_c());
    captraw_execute_request base = {};
    base.input = &in_view;
    base.output = &out_view;
    base.output_roi = {0, 0, width, height};
    base.input_roi = {0, 0, width, height};
    base.input_halo = {0, 0, 0, 0};
    base.params = valid.data();
    base.params_size = static_cast<std::uint64_t>(valid.size());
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
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) *
            4u,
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
    request.params_size = static_cast<std::uint64_t>(valid.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    std::vector<std::uint8_t> bad_params = valid;
    mutate_u32_le(bad_params, 0u, 0u);
    request = base;
    request.params = bad_params.data();
    request.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    // Bad params are rejected even for an empty ROI (module validates params
    // before the empty-ROI shortcut on a direct execute call).
    request = base;
    request.output_roi = {0, 0, 0, height};
    request.input_roi = {0, 0, 0, 0};
    request.params = bad_params.data();
    request.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    // Empty ROI with valid params (and with empty identity params) is OK and
    // writes nothing.
    request = base;
    request.output_roi = {0, 0, 0, height};
    request.input_roi = {0, 0, 0, 0};
    CHECK(op.execute(op.state, &request) == CAPTRAW_OK);
    request = base;
    request.output_roi = {0, 0, 0, height};
    request.input_roi = {0, 0, 0, 0};
    request.params = nullptr;
    request.params_size = 0u;
    CHECK(op.execute(op.state, &request) == CAPTRAW_OK);

    expect_storage_equal(
        input_values, input_original, "direct input unchanged after errors");
    expect_storage_equal(
        output_values, output_original,
        "direct output unchanged after rejected requests");

    CHECK(op.execute(op.state, &base) == CAPTRAW_OK);
    const captraw_rect full_roi = {0, 0, width, height};
    verify_curve_c_output(
        input_values, stride_floats, output_original, output_values,
        stride_floats, width, full_roi, "direct execute curve C");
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

    const std::vector<std::uint8_t> bad_params =
        make_header(0xBAD0BAD0u, 1u, 0u, 4u, 0u);
    const std::uint8_t short_payload[3] = {1u, 2u, 3u};
    const captraw_rect empty_output_roi = {0, 0, 0, height};
    captraw_execute_options options = {};
    options.output_roi = &empty_output_roi;
    options.params = bad_params.data();
    options.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(captraw_execute_serial(&op, &input_view, &output_view, &options) ==
          CAPTRAW_OK);
    expect_storage_equal(
        output, sentinel, "executor empty ROI skips bad curve params");

    options.params = short_payload;
    options.params_size = 3u;
    CHECK(captraw_execute_serial(&op, &input_view, &output_view, &options) ==
          CAPTRAW_OK);
    expect_storage_equal(
        output, sentinel, "executor empty ROI skips bad params size");

    options.params = nullptr;
    options.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(captraw_execute_serial(&op, &input_view, &output_view, &options) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    expect_storage_equal(
        output, sentinel, "executor rejects NULL params before empty ROI");

    std::vector<float> large_output = make_values(48u, -4.0f, 1.0f);
    const std::vector<float> large_sentinel = large_output;
    captraw_buffer_view large_output_view = make_rgb_view(
        large_output.data(),
        static_cast<std::uint64_t>(large_output.size() * sizeof(float)), 4, 4,
        48u);
    const captraw_rect disjoint_roi = {2, 2, 2, 2};
    options.output_roi = &disjoint_roi;
    options.params = bad_params.data();
    options.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(captraw_execute_serial(&op, &input_view, &large_output_view,
                                 &options) == CAPTRAW_OK);
    expect_storage_equal(
        large_output, large_sentinel,
        "executor empty mapped ROI skips bad curve params");

    captraw_execute_request request = {};
    request.input = &input_view;
    request.output = &output_view;
    request.output_roi = empty_output_roi;
    request.input_roi = {0, 0, 0, 0};
    request.input_halo = {0, 0, 0, 0};
    request.params = bad_params.data();
    request.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request.params = short_payload;
    request.params_size = 3u;
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request.params = nullptr;
    request.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request.params = nullptr;
    request.params_size = 0u;
    CHECK(op.execute(op.state, &request) == CAPTRAW_OK);
    expect_storage_equal(
        output, sentinel, "direct execute empty ROI with identity is OK");
    expect_storage_equal(input, input_original, "short-circuit input unchanged");
}

struct CancelProbe {
    std::int32_t calls;
    std::int32_t cancel_at;
};

std::int32_t probe_cancel(void *user_data) {
    CancelProbe *const probe = static_cast<CancelProbe *>(user_data);
    ++probe->calls;
    return (probe->cancel_at != 0 && probe->calls >= probe->cancel_at) ? 1
                                                                       : 0;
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
    const std::vector<std::uint8_t> linear_params =
        make_params(tone_curve_linear());
    const int32_t width = 3;
    const int32_t height = 4;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    const std::size_t count = stride_floats * static_cast<std::size_t>(height);
    std::vector<float> input = make_values(count, -1.5f, 0.5f);
    const std::vector<float> input_original = input;
    const std::vector<float> sentinel = make_values(count, 20000.0f, -3.0f);
    captraw_buffer_view input_view = make_rgb_view(
        input.data(), static_cast<std::uint64_t>(input.size() * sizeof(float)),
        width, height, stride_bytes);

    auto run = [&](std::int32_t cancel_at, const captraw_rect *roi,
                   const void *params, std::uint64_t params_size,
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
        options.params = params;
        options.params_size = params_size;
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
    const void *const params = linear_params.data();
    const std::uint64_t params_size =
        static_cast<std::uint64_t>(linear_params.size());

    // Complete run: entry + post-map + one poll per row + post-execute.
    std::vector<float> full_output;
    CancelRunResult result = run(0, nullptr, params, params_size, full_output);
    CHECK(result.status == CAPTRAW_OK);
    CHECK(result.calls == height + 3);
    verify_linear_output(
        input, stride_floats, sentinel, full_output, stride_floats, width,
        full_roi, "cancel complete run");
    expect_storage_equal(input, input_original, "input unchanged complete run");

    // Entry cancellation: no execute, no pixels written.
    std::vector<float> output;
    result = run(1, nullptr, params, params_size, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 1);
    verify_linear_output(
        input, stride_floats, sentinel, output, stride_floats, width, no_roi,
        "entry cancellation");
    expect_storage_equal(output, sentinel, "entry cancellation output");

    // First row poll (3rd call: executor entry, executor post-map, row 0).
    result = run(3, nullptr, params, params_size, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 3);
    verify_linear_output(
        input, stride_floats, sentinel, output, stride_floats, width, no_roi,
        "first row cancellation");
    expect_storage_equal(output, sentinel, "first row cancellation output");

    // Row 1 poll: row 0 was already written (partial writes are retained and
    // caller-discardable); rows 1..3 stay untouched.
    result = run(4, nullptr, params, params_size, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 4);
    verify_linear_output(
        input, stride_floats, sentinel, output, stride_floats, width,
        first_row_roi, "mid-run cancellation");
    CHECK(std::memcmp(
              output.data(), full_output.data(),
              stride_floats * sizeof(float)) == 0);
    for (std::size_t index = stride_floats; index < output.size(); ++index) {
        ++g_checks;
        if (std::memcmp(&output[index], &sentinel[index], sizeof(float)) !=
            0) {
            ++g_failures;
            std::fprintf(
                stderr,
                "FAIL mid-run cancellation: row after cancel changed\n");
        }
    }

    // Post-execute poll: every row was processed, then cancellation wins.
    result = run(height + 3, nullptr, params, params_size, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == height + 3);
    verify_linear_output(
        input, stride_floats, sentinel, output, stride_floats, width,
        full_roi, "post-execute cancellation");
    expect_storage_equal(
        output, full_output, "post-execute cancel equals full output");

    // Empty output ROI: cancellation at entry still wins; without
    // cancellation the executor returns OK without calling execute.
    const captraw_rect empty_roi = {0, 0, 0, 2};
    result = run(1, &empty_roi, params, params_size, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 1);
    expect_storage_equal(output, sentinel, "cancelled empty ROI output");
    result = run(0, &empty_roi, params, params_size, output);
    CHECK(result.status == CAPTRAW_OK);
    CHECK(result.calls == 1);
    expect_storage_equal(output, sentinel, "empty ROI output");
    expect_storage_equal(
        input, input_original, "input unchanged cancellation cases");

    // Identity mode also polls the cancellation callback once per row.
    result = run(4, nullptr, nullptr, 0u, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 4);
    CHECK(std::memcmp(
              output.data(), input.data(), stride_floats * sizeof(float)) ==
          0);
    for (std::size_t index = stride_floats; index < output.size(); ++index) {
        ++g_checks;
        if (std::memcmp(&output[index], &sentinel[index], sizeof(float)) !=
            0) {
            ++g_failures;
            std::fprintf(
                stderr,
                "FAIL identity mid-run cancellation: later row changed\n");
        }
    }

    // A cancel callback that throws is treated as cancellation.
    std::vector<float> throw_output = sentinel;
    captraw_buffer_view throw_view = make_rgb_view(
        throw_output.data(),
        static_cast<std::uint64_t>(throw_output.size() * sizeof(float)),
        width, height, stride_bytes);
    captraw_cancel_token throw_token = {nullptr, &throwing_cancel};
    captraw_execute_options throw_options = {};
    throw_options.params = params;
    throw_options.params_size = params_size;
    throw_options.cancel = &throw_token;
    CHECK(captraw_execute_serial(
              &op, &input_view, &throw_view, &throw_options) ==
          CAPTRAW_ERR_CANCELLED);
    expect_storage_equal(
        throw_output, sentinel, "throwing cancel leaves output untouched");

    // Direct execute with a throwing cancel token polls before row 0 and
    // returns CANCELLED without writing.
    captraw_execute_request direct_request = {};
    direct_request.input = &input_view;
    captraw_buffer_view direct_output_view = throw_view;
    direct_request.output = &direct_output_view;
    direct_request.output_roi = full_roi;
    direct_request.input_roi = full_roi;
    direct_request.input_halo = {0, 0, 0, 0};
    direct_request.params = params;
    direct_request.params_size = params_size;
    direct_request.cancel = &throw_token;
    throw_output = sentinel;
    CHECK(op.execute(op.state, &direct_request) == CAPTRAW_ERR_CANCELLED);
    expect_storage_equal(
        throw_output, sentinel, "direct throwing cancel output untouched");
}

} // namespace

int main(int argc, char **argv) {
    if (argc != 2) {
        std::fprintf(
            stderr, "usage: %s <captraw-tonecurve-module>\n",
            argc > 0 && argv[0] != nullptr ? argv[0]
                                          : "tonecurve_module_smoke");
        return 2;
    }
    const char *const module_path = argv[1];

    captraw_module_identity wrong_id = kTonecurveIdentity;
    wrong_id.id = "captraw.modules.other";
    captraw_module_handle *handle = nullptr;
    CHECK(captraw_module_load(module_path, &wrong_id, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);
    captraw_module_identity wrong_version = kTonecurveIdentity;
    wrong_version.version = {1u, 0u, 1u};
    handle = nullptr;
    CHECK(captraw_module_load(module_path, &wrong_version, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);

    handle = nullptr;
    const captraw_module_load_status load_status =
        captraw_module_load(module_path, &kTonecurveIdentity, &handle);
    CHECK(load_status == CAPTRAW_MODULE_LOAD_OK);
    CHECK(handle != nullptr);
    if (handle == nullptr) {
        std::fprintf(
            stderr, "captraw_tonecurve_module_smoke: load failed: %s\n",
            captraw_module_load_error_message(load_status));
        std::printf(
            "captraw_tonecurve_module_smoke: %d checks, %d failures\n",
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
        test_identity_modes(op);
        test_fixed_curve_vectors(op);
        test_roi_padding_stride(op);
        test_bad_params(op);
        test_count_bounds(op);
        test_bad_views(op);
        test_overlapping_views(op);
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
    CHECK(captraw_module_load(module_path, &kTonecurveIdentity, &reloaded) ==
          CAPTRAW_MODULE_LOAD_OK);
    CHECK(reloaded != nullptr);
    captraw_module_unload(&reloaded);
    CHECK(reloaded == nullptr);

    std::printf(
        "captraw_tonecurve_module_smoke: %d checks, %d failures\n", g_checks,
        g_failures);
    return g_failures == 0 ? 0 : 1;
}
