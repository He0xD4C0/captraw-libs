// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Smoke test for the dynamically loadable white-balance module. All behaviour
// is exercised through the public C ABI on the actually loaded DSO; the
// expected multipliers are frozen constants taken from the independent Python
// snapshots in colortemp_smoke.cpp, never queried from the module or from
// ColorTemp::getMultipliers at run time.
#include "captraw/kernel.h"

#include <algorithm>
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

const captraw_module_identity kWhitebalanceIdentity = {
    "captraw.modules.whitebalance",
    {1u, 0u, 0u},
};

std::uint32_t float_bits(float value) {
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

float float_from_bits(std::uint32_t bits) {
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

void put_u16_le(std::uint8_t *bytes, std::uint16_t value) {
    bytes[0] = static_cast<std::uint8_t>(value & 0xFFu);
    bytes[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
}

void put_u32_le(std::uint8_t *bytes, std::uint32_t value) {
    bytes[0] = static_cast<std::uint8_t>(value & 0xFFu);
    bytes[1] = static_cast<std::uint8_t>((value >> 8u) & 0xFFu);
    bytes[2] = static_cast<std::uint8_t>((value >> 16u) & 0xFFu);
    bytes[3] = static_cast<std::uint8_t>((value >> 24u) & 0xFFu);
}

void put_u64_le(std::uint8_t *bytes, std::uint64_t value) {
    for (unsigned shift = 0u; shift < 64u; shift += 8u) {
        bytes[shift / 8u] =
            static_cast<std::uint8_t>((value >> shift) & 0xFFu);
    }
}

void put_f64_le(std::uint8_t *bytes, double value) {
    std::uint64_t bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    put_u64_le(bytes, bits);
}

// Documented operator parameter payload: little-endian header + 3 binary64.
std::vector<std::uint8_t> make_params(
    double temperature, double green, double equal) {
    std::vector<std::uint8_t> bytes(36u, 0u);
    put_u32_le(bytes.data() + 0u, 0x31425743u); // "CWB1"
    put_u16_le(bytes.data() + 4u, 1u);
    put_u16_le(bytes.data() + 6u, 0u);
    put_u32_le(bytes.data() + 8u, 0u);
    put_f64_le(bytes.data() + 12u, temperature);
    put_f64_le(bytes.data() + 20u, green);
    put_f64_le(bytes.data() + 28u, equal);
    return bytes;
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

// Exact bit comparison for finite values plus one-ULP comparison for the
// frozen snapshot-derived grid (the snapshots are independent Python doubles
// accurate to the last printed digit; libm exp differences can move the last
// bit of a multiplier, never the pixel scale).
bool float_matches(float got, float expected, std::uint32_t max_ulps) {
    if (std::isnan(got) || std::isnan(expected)) {
        return false;
    }
    if (got == expected) {
        if (got == 0.0f) {
            return std::signbit(got) == std::signbit(expected);
        }
        return true;
    }
    if (!std::isfinite(got) || !std::isfinite(expected)) {
        return false;
    }
    if (std::signbit(got) != std::signbit(expected)) {
        return false;
    }
    const std::uint32_t a = float_bits(got);
    const std::uint32_t b = float_bits(expected);
    return (a > b ? a - b : b - a) <= max_ulps;
}

// Verifies every float of the output storage: channels inside processed_roi
// must equal the frozen-multiplier reference applied to the matching input
// channel; everything else (other pixels and row padding) must be bit-identical
// to output_before.
void verify_wb_output(
    const std::vector<float> &input_values,
    std::size_t input_stride_floats,
    const std::vector<float> &output_before,
    const std::vector<float> &output_after,
    std::size_t output_stride_floats, int32_t output_width,
    const captraw_rect &processed_roi, double mul_r, double mul_g, double mul_b,
    const char *label) {
    const double multipliers[3] = {mul_r, mul_g, mul_b};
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
                const float expected = static_cast<float>(
                    static_cast<double>(input_values[input_index]) *
                    multipliers[channel]);
                ++g_checks;
                if (!float_matches(output_after[index], expected, 1u)) {
                    ++g_failures;
                    std::fprintf(
                        stderr,
                        "FAIL %s: float %zu got 0x%08X expected 0x%08X\n",
                        label, index, float_bits(output_after[index]),
                        float_bits(expected));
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
                stderr, "FAIL %s: float %zu outside processed ROI changed\n",
                label, index);
        }
    }
}

// Verifies a tightly packed RGB vector bit for bit against the frozen
// multipliers rounded once to float.
void verify_wb_exact(
    const std::vector<float> &input_values,
    const std::vector<float> &output_after, double mul_r, double mul_g,
    double mul_b, const char *label) {
    const double multipliers[3] = {mul_r, mul_g, mul_b};
    ++g_checks;
    if (input_values.size() != output_after.size()) {
        ++g_failures;
        std::fprintf(stderr, "FAIL %s: size mismatch\n", label);
        return;
    }
    for (std::size_t index = 0u; index < output_after.size(); ++index) {
        const float expected = static_cast<float>(
            static_cast<double>(input_values[index]) *
            multipliers[index % 3u]);
        const std::uint32_t got_bits = float_bits(output_after[index]);
        if (got_bits != float_bits(expected)) {
            ++g_failures;
            std::fprintf(
                stderr,
                "FAIL %s: channel %zu got 0x%08X expected 0x%08X\n", label,
                index, got_bits, float_bits(expected));
        }
    }
}

// Runs the operator through captraw_execute_serial over a tightly packed
// width x height RGB32F_LINEAR buffer, optionally with raw parameter bytes.
captraw_status run_full(
    const captraw_operator_descriptor &op, const std::vector<float> &input,
    std::vector<float> &output, int32_t width, int32_t height,
    const void *params, std::uint64_t params_size) {
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(width) * 3u * sizeof(float);
    captraw_buffer_view input_view = make_rgb_view(
        const_cast<float *>(input.data()),
        static_cast<std::uint64_t>(input.size() * sizeof(float)), width,
        height, stride_bytes);
    captraw_buffer_view output_view = make_rgb_view(
        output.data(),
        static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
        height, stride_bytes);
    captraw_execute_options options = {};
    options.params = params;
    options.params_size = params_size;
    return captraw_execute_serial(&op, &input_view, &output_view, &options);
}

// ---------------------------------------------------------------------------
// Frozen snapshots of getMultipliers() copied verbatim from colortemp_smoke.cpp
// (independent Python implementation of the fixed ART formulas, tolerance
// 1e-9 against the C++ class). They are the only source of expected gain
// values in this test.
// ---------------------------------------------------------------------------
struct Snapshot {
    double temp;
    double green;
    double equal;
    double r;
    double g;
    double b;
};

const Snapshot kSnapshots[] = {
    {6500.0, 1.0, 1.0, 0.99713787407592225, 1.0, 0.99959755100869474},
    {6504.0, 1.0, 1.0, 0.99676030366438029, 1.0, 1.0002016873807573},
    {6500.0, 1.0, 1.2, 0.62925977832769397, 1.0, 1.1221686719396493},
    {6500.0, 1.0, 0.8, 1.3540543951727493, 1.0, 0.90027241463578977},
    {6500.0, 1.25, 1.0, 1.2464223425949028, 1.0, 1.2494969387608683},
    {6500.0, 0.8, 1.0, 0.79771029926073789, 1.0, 0.79967804080695581},
    {3200.0, 1.0, 1.0, 1.9395076977249777, 1.0, 0.37634222768505771},
    {3200.0, 1.2, 1.0, 2.3274092372699733, 1.0, 0.45161067322206921},
    {3200.0, 0.8, 1.0, 1.5516061581799825, 1.0, 0.3010737821480462},
    {3200.0, 1.0, 0.9, 2.150267353221083, 1.0, 0.35385819286709352},
    {3200.0, 1.0, 1.1, 1.7274625300787694, 1.0, 0.40155191551361791},
    {3200.0, 0.85, 0.9, 1.82772725023792, 1.0, 0.30077946393702942},
    {1500.0, 1.0, 1.0, 7.5188121479676315, 1.0, 2.3035231343146637e-05},
    {2000.0, 1.0, 1.0, 3.8954566548285681, 1.0, 0.031577096798692465},
    {3999.5, 1.0, 1.0, 1.5301749345695084, 1.0, 0.57729026128037697},
    {4000.0, 1.0, 1.0, 1.5299920682946111, 1.0, 0.57740816074649093},
    {4001.0, 1.0, 1.0, 1.497092367334111, 1.0, 0.53058444079676359},
    {5000.0, 1.0, 1.0, 1.2073991499893941, 1.0, 0.73953272679338322},
    {7000.0, 1.0, 1.0, 0.95468043055131502, 1.0, 1.0716821883307917},
    {7001.0, 1.0, 1.0, 0.95460123512274397, 1.0, 1.0718249154515072},
    {25000.0, 1.0, 1.0, 0.67347952304662806, 1.0, 1.8961756318462748},
    {25001.0, 1.0, 1.0, 0.67347187966395017, 1.0, 1.8962110315397829},
    {60000.0, 1.0, 1.0, 0.46539461245780012, 1.0, 3.3754374263400471},
};

void test_descriptor(const captraw_module_descriptor *descriptor) {
    CHECK(descriptor != nullptr);
    if (descriptor == nullptr) {
        return;
    }
    CHECK(captraw_module_manifest_validate(&descriptor->manifest) ==
          CAPTRAW_OK);
    CHECK(descriptor->manifest.id != nullptr &&
          std::strcmp(
              descriptor->manifest.id, "captraw.modules.whitebalance") == 0);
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
    CHECK(op.id != nullptr &&
          std::strcmp(op.id, "captraw.whitebalance") == 0);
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

void test_identity_params(const captraw_operator_descriptor &op) {
    const int32_t width = 6;
    const int32_t height = 4;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    const std::size_t count =
        stride_floats * static_cast<std::size_t>(height);
    // Negative values, -0, >65535 HDR, subnormals, finite extremes, Inf and
    // several NaN payloads (including a signaling NaN pattern).
    const std::uint32_t patterns[] = {
        0x80000000u, // -0.0
        0x00000000u, // +0.0
        0x00000001u, // smallest subnormal
        0x7FC12345u, // quiet NaN with payload
        0xFFCABCDEu, // negative quiet NaN with payload
        0x7F800001u, // signaling NaN pattern
        0x7F800000u, // +Inf
        0xFF800000u, // -Inf
        0x7F7FFFFFu, // +FLT_MAX
        0xFF7FFFFFu, // -FLT_MAX
        0x477FFF00u, // 65535
        0x47800000u, // 65536
        0x47C35000u, // 100000
        0xBF800000u, // -1.0
        0xC2C80000u, // -100.0
        0x3DCCCCCDu, // 0.1
    };
    std::vector<float> input(count);
    for (std::size_t index = 0u; index < count; ++index) {
        input[index] = float_from_bits(
            patterns[index % (sizeof(patterns) / sizeof(patterns[0]))]);
    }
    const std::vector<float> input_original = input;
    const std::vector<float> sentinel =
        make_values(count, -8000.0f, 13.0f);

    {
        std::vector<float> output = sentinel;
        CHECK(run_full(op, input, output, width, height, nullptr, 0u) ==
              CAPTRAW_OK);
        expect_storage_equal(
            output, input_original, "empty params identity bitwise");
    }
    {
        std::vector<float> output = sentinel;
        captraw_buffer_view input_view = make_rgb_view(
            input.data(),
            static_cast<std::uint64_t>(input.size() * sizeof(float)), width,
            height, stride_bytes);
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height, stride_bytes);
        // NULL options are the all-default identity request.
        CHECK(captraw_execute_serial(&op, &input_view, &output_view,
                                     nullptr) == CAPTRAW_OK);
        expect_storage_equal(
            output, input_original, "NULL options identity bitwise");
    }
    {
        std::vector<float> output = sentinel;
        const std::uint8_t ignored_params[3] = {0xAAu, 0xBBu, 0xCCu};
        captraw_buffer_view input_view = make_rgb_view(
            input.data(),
            static_cast<std::uint64_t>(input.size() * sizeof(float)), width,
            height, stride_bytes);
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height, stride_bytes);
        captraw_execute_options options = {};
        // With params_size == 0 the params pointer is ignored, even when it is
        // non-NULL and points at non-parameter bytes.
        options.params = ignored_params;
        options.params_size = 0u;
        CHECK(captraw_execute_serial(&op, &input_view, &output_view,
                                     &options) == CAPTRAW_OK);
        expect_storage_equal(
            output, input_original, "nonzero ignored params identity bitwise");
    }
    expect_storage_equal(input, input_original, "identity input unchanged");
}

// ---------------------------------------------------------------------------
// Frozen float32 pixel results derived offline from the colortemp_smoke
// snapshots with double multiplication and a single round to float:
//   out = fround(f32(in) * snapshot_mul)
// Inputs and outputs are stored as exact bit patterns.
// ---------------------------------------------------------------------------
struct FrozenVector {
    std::uint32_t in[3];
    std::uint32_t out[3];
};

struct FrozenCase {
    const char *label;
    double temp;
    double green;
    double equal;
    const FrozenVector *vectors;
    std::size_t vector_count;
};

const FrozenVector kFrozen6500[] = {
    {{0x3F800000u, 0x3F000000u, 0x3E800000u},
     {0x3F7F446Du, 0x3F000000u, 0x3E7FE5A0u}},
    {{0x447A0000u, 0xBE000000u, 0x47800000u},
     {0x447948D3u, 0xBE000000u, 0x477FE5A0u}},
    {{0x80000000u, 0xBF800000u, 0x40400000u},
     {0x80000000u, 0xBF800000u, 0x403FEC38u}},
    {{0x7149F2CAu, 0x0DA24260u, 0x3A83126Fu},
     {0x71495ED2u, 0x0DA24260u, 0x3A8304EEu}},
};
const FrozenVector kFrozen3200[] = {
    {{0x3F800000u, 0x3F000000u, 0x3E800000u},
     {0x3FF841CAu, 0x3F000000u, 0x3DC0AFEEu}},
    {{0x447A0000u, 0x40000000u, 0x447A0000u},
     {0x44F2703Fu, 0x40000000u, 0x43BC2BCEu}},
    {{0xBF800000u, 0x80000000u, 0x47800000u},
     {0xBFF841CAu, 0x80000000u, 0x46C0AFEEu}},
    {{0x7149F2CAu, 0x0DA24260u, 0x501502F9u},
     {0x71C3D71Au, 0x0DA24260u, 0x4F605144u}},
};
const FrozenVector kFrozen6500Equal12[] = {
    {{0x3F800000u, 0x3F800000u, 0x3F800000u},
     {0x3F21172Bu, 0x3F800000u, 0x3F8FA339u}},
    {{0x447A0000u, 0x40000000u, 0x3E800000u},
     {0x441D50A0u, 0x40000000u, 0x3E8FA339u}},
};
const FrozenVector kFrozen6500Green125[] = {
    {{0x3F800000u, 0x3F800000u, 0x3F800000u},
     {0x3F9F8AC4u, 0x3F800000u, 0x3F9FEF84u}},
    {{0x447A0000u, 0x40000000u, 0x3E800000u},
     {0x449BCD84u, 0x40000000u, 0x3E9FEF84u}},
};
const FrozenVector kFrozen3200Green085Equal09[] = {
    {{0x3F800000u, 0x3F800000u, 0x3F800000u},
     {0x3FE9F2F7u, 0x3F800000u, 0x3E99FFC4u}},
    {{0x447A0000u, 0x40000000u, 0x3E800000u},
     {0x44E47746u, 0x40000000u, 0x3D99FFC4u}},
};
const FrozenVector kFrozen4000[] = {
    {{0x3F800000u, 0x3F000000u, 0x3E800000u},
     {0x3FC3D6C8u, 0x3F000000u, 0x3E13D105u}},
};
const FrozenVector kFrozen1500[] = {
    {{0x3F800000u, 0x3F800000u, 0x3F800000u},
     {0x40F09A1Cu, 0x3F800000u, 0x37C13BC8u}},
    {{0x3DCCCCCDu, 0x3F000000u, 0x447A0000u},
     {0x3F407B4Au, 0x3F000000u, 0x3CBCB462u}},
};
const FrozenVector kFrozen60000[] = {
    {{0x3F800000u, 0x3F800000u, 0x3F800000u},
     {0x3EEE4834u, 0x3F800000u, 0x4058072Bu}},
    {{0x447A0000u, 0x40000000u, 0x3E800000u},
     {0x43E8B283u, 0x40000000u, 0x3F58072Bu}},
};
const FrozenVector kFrozen6500EqualClamped08[] = {
    {{0x3F800000u, 0x3F800000u, 0x3F800000u},
     {0x3FAD51A8u, 0x3F800000u, 0x3F667841u}},
};

void test_frozen_vectors(const captraw_operator_descriptor &op) {
    const FrozenCase cases[] = {
        {"6500/1/1", 6500.0, 1.0, 1.0, kFrozen6500, 4u},
        {"3200/1/1", 3200.0, 1.0, 1.0, kFrozen3200, 4u},
        {"6500/1/1.2", 6500.0, 1.0, 1.2, kFrozen6500Equal12, 2u},
        {"6500/1.25/1", 6500.0, 1.25, 1.0, kFrozen6500Green125, 2u},
        {"3200/0.85/0.9", 3200.0, 0.85, 0.9,
         kFrozen3200Green085Equal09, 2u},
        {"4000/1/1", 4000.0, 1.0, 1.0, kFrozen4000, 1u},
        // Out-of-range finite temperature is clamped by ColorTemp to 1500 K.
        {"clamped temp 1000 -> 1500", 1000.0, 1.0, 1.0, kFrozen1500, 2u},
        // Out-of-range finite temperature is clamped by ColorTemp to 60000 K.
        {"clamped temp 70000 -> 60000", 70000.0, 1.0, 1.0, kFrozen60000, 2u},
        // Equal 0.5 is clamped by ColorTemp to 0.8.
        {"clamped equal 0.5 -> 0.8", 6500.0, 1.0, 0.5,
         kFrozen6500EqualClamped08, 1u},
    };
    for (const FrozenCase &c : cases) {
        const std::vector<std::uint8_t> params =
            make_params(c.temp, c.green, c.equal);
        const std::size_t count = c.vector_count * 3u;
        std::vector<float> input(count);
        for (std::size_t pixel = 0u; pixel < c.vector_count; ++pixel) {
            for (std::size_t channel = 0u; channel < 3u; ++channel) {
                input[pixel * 3u + channel] =
                    float_from_bits(c.vectors[pixel].in[channel]);
            }
        }
        const std::vector<float> input_original = input;
        std::vector<float> output(count, 12345.0f);
        const captraw_status status = run_full(
            op, input, output, static_cast<int32_t>(c.vector_count), 1,
            params.data(), static_cast<std::uint64_t>(params.size()));
        CHECK(status == CAPTRAW_OK);
        for (std::size_t pixel = 0u; pixel < c.vector_count; ++pixel) {
            for (std::size_t channel = 0u; channel < 3u; ++channel) {
                const std::size_t index = pixel * 3u + channel;
                const std::uint32_t got = float_bits(output[index]);
                const std::uint32_t expected =
                    c.vectors[pixel].out[channel];
                ++g_checks;
                if (got != expected) {
                    ++g_failures;
                    std::fprintf(
                        stderr,
                        "FAIL frozen %s pixel %zu channel %zu: got 0x%08X "
                        "expected 0x%08X\n",
                        c.label, pixel, channel, got, expected);
                }
            }
        }
        expect_storage_equal(input, input_original, c.label);
        // Re-running the same request is deterministic and stateless.
        std::vector<float> second(count, -999.0f);
        CHECK(run_full(
                  op, input, second, static_cast<int32_t>(c.vector_count), 1,
                  params.data(), static_cast<std::uint64_t>(params.size())) ==
              CAPTRAW_OK);
        expect_storage_equal(output, second, "frozen repeatability");
    }
}

void test_snapshot_grid(const captraw_operator_descriptor &op) {
    const int32_t width = 5;
    const int32_t height = 4;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::size_t count =
        stride_floats * static_cast<std::size_t>(height);
    const float pattern[] = {
        0.0f,     -0.0f,    1.0f,      -1.0f,    0.001f,   0.1f,
        0.25f,    0.5f,     2.0f,      3.0f,     100.0f,   1000.0f,
        65535.0f, 65536.0f, -123.456f, 1e-20f,   1e20f,    -2.5e10f,
        1e-38f,   7.0f,
    };
    const std::size_t pattern_count =
        sizeof(pattern) / sizeof(pattern[0]);
    for (std::size_t s = 0u; s < sizeof(kSnapshots) / sizeof(kSnapshots[0]);
         ++s) {
        const Snapshot &snapshot = kSnapshots[s];
        std::vector<float> input(count);
        for (std::size_t index = 0u; index < count; ++index) {
            input[index] =
                pattern[(index * 5u + s) % pattern_count];
        }
        const std::vector<float> input_original = input;
        std::vector<float> output(count, 9876.0f);
        const std::vector<std::uint8_t> params =
            make_params(snapshot.temp, snapshot.green, snapshot.equal);
        char label[96] = {};
        std::snprintf(
            label, sizeof(label), "snapshot %.4f/%.2f/%.2f", snapshot.temp,
            snapshot.green, snapshot.equal);
        CHECK(run_full(
                  op, input, output, width, height, params.data(),
                  static_cast<std::uint64_t>(params.size())) == CAPTRAW_OK);
        const captraw_rect full_roi = {0, 0, width, height};
        verify_wb_output(
            input, stride_floats, std::vector<float>(count, 9876.0f), output,
            stride_floats, width, full_roi, snapshot.r, snapshot.g, snapshot.b,
            label);
        expect_storage_equal(input, input_original, label);
    }
}

void test_nonfinite_pixels(const captraw_operator_descriptor &op) {
    const int32_t width = 5;
    const int32_t height = 1;
    const std::size_t count = static_cast<std::size_t>(width) * 3u;
    const std::uint32_t max_bits = 0x7F7FFFFFu; // FLT_MAX
    std::vector<float> input(count, 0.0f);
    // Pixel 0: quiet NaN, +Inf, -Inf.
    input[0] = std::numeric_limits<float>::quiet_NaN();
    input[1] = std::numeric_limits<float>::infinity();
    input[2] = -std::numeric_limits<float>::infinity();
    // Pixel 1: +FLT_MAX, -FLT_MAX, -0.
    input[3] = float_from_bits(max_bits);
    input[4] = float_from_bits(max_bits | 0x80000000u);
    input[5] = -0.0f;
    // Pixel 2: +0, 1, 1000 (HDR above 1.0 and well above 65535? no: 1000 > 1).
    input[6] = 0.0f;
    input[7] = 1.0f;
    input[8] = 1000.0f;
    // Pixel 3: NaN with payload, +Inf, -Inf.
    input[9] = float_from_bits(0x7FC12345u);
    input[10] = std::numeric_limits<float>::infinity();
    input[11] = -std::numeric_limits<float>::infinity();
    // Pixel 4: 65536, -1, -0.
    input[12] = 65536.0f;
    input[13] = -1.0f;
    input[14] = -0.0f;
    const std::vector<float> input_original = input;

    // 6500/1/1 frozen snapshot: r=0.99713787407592225, g=1, b=0.99959755100869474
    // Both r and b are < 1, so +/-FLT_MAX stay finite after scaling.
    {
        std::vector<float> output(count, 12345.0f);
        const std::vector<std::uint8_t> params =
            make_params(6500.0, 1.0, 1.0);
        CHECK(run_full(op, input, output, width, height, params.data(),
                       static_cast<std::uint64_t>(params.size())) ==
              CAPTRAW_OK);
        CHECK(std::isnan(output[0]));
        CHECK(std::isinf(output[1]) && !std::signbit(output[1]));
        CHECK(std::isinf(output[2]) && std::signbit(output[2]));
        CHECK(float_bits(output[3]) == 0x7F7F446Cu);
        // Channel 1 is green: its multiplier is exactly 1.0, so every input
        // value including -FLT_MAX is returned bit for bit.
        CHECK(float_bits(output[4]) == 0xFF7FFFFFu);
        CHECK(float_bits(output[5]) == 0x80000000u);
        CHECK(float_bits(output[6]) == 0x00000000u);
        CHECK(float_bits(output[7]) == 0x3F800000u);
        CHECK(float_bits(output[8]) == 0x4479E63Eu);
        CHECK(std::isnan(output[9]));
        CHECK(std::isinf(output[10]) && !std::signbit(output[10]));
        CHECK(std::isinf(output[11]) && std::signbit(output[11]));
        CHECK(float_bits(output[12]) == 0x477F446Du);
        CHECK(float_bits(output[13]) == 0xBF800000u);
        CHECK(float_bits(output[14]) == 0x80000000u);
    }
    // 3200/1/1 frozen snapshot: r=1.9395076977249777 (>1, FLT_MAX overflows),
    // g=1, b=0.37634222768505771 (<1, FLT_MAX stays finite).
    {
        std::vector<float> output(count, 12345.0f);
        const std::vector<std::uint8_t> params =
            make_params(3200.0, 1.0, 1.0);
        CHECK(run_full(op, input, output, width, height, params.data(),
                       static_cast<std::uint64_t>(params.size())) ==
              CAPTRAW_OK);
        CHECK(std::isnan(output[0]));
        CHECK(std::isinf(output[1]) && !std::signbit(output[1]));
        CHECK(std::isinf(output[2]) && std::signbit(output[2]));
        CHECK(float_bits(output[3]) == 0x7F800000u);
        CHECK(float_bits(output[4]) == 0xFF7FFFFFu);
        CHECK(float_bits(output[5]) == 0x80000000u);
        CHECK(float_bits(output[6]) == 0x00000000u);
        CHECK(float_bits(output[7]) == 0x3F800000u);
        CHECK(float_bits(output[8]) == 0x43BC2BCEu);
        CHECK(std::isnan(output[9]));
        CHECK(std::isinf(output[10]) && !std::signbit(output[10]));
        CHECK(std::isinf(output[11]) && std::signbit(output[11]));
        CHECK(float_bits(output[12]) == 0x47F841CAu);
        CHECK(float_bits(output[13]) == 0xBF800000u);
        CHECK(float_bits(output[14]) == 0x80000000u);
    }
    expect_storage_equal(input, input_original, "nonfinite input unchanged");
}

void test_param_clamping(const captraw_operator_descriptor &op) {
    const int32_t width = 4;
    const int32_t height = 1;
    const std::size_t count = 12u;
    const std::vector<float> probe = {
        1.0f,   0.5f,   0.25f,  1000.0f, 1.0f,    1.0f,
        65536.0f, -0.125f, 0.75f, -3.0f,  2.0f,    0.1f,
    };
    auto render = [&](double t, double g, double e,
                      std::vector<float> &out) -> captraw_status {
        out.assign(count, 4242.0f);
        const std::vector<std::uint8_t> params = make_params(t, g, e);
        return run_full(
            op, probe, out, width, height, params.data(),
            static_cast<std::uint64_t>(params.size()));
    };
    std::vector<float> base1500, base60000, baseG002, baseG10, baseE08,
        baseE15, baseE1, baseE12;

    CHECK(render(1500.0, 1.0, 1.0, base1500) == CAPTRAW_OK);
    verify_wb_exact(
        probe, base1500, 7.5188121479676315, 1.0,
        2.3035231343146637e-05, "1500 K frozen 1500 snapshot");
    CHECK(render(60000.0, 1.0, 1.0, base60000) == CAPTRAW_OK);
    verify_wb_exact(
        probe, base60000, 0.46539461245780012, 1.0, 3.3754374263400471,
        "60000 K frozen 60000 snapshot");
    CHECK(render(6500.0, 1.0, 0.8, baseE08) == CAPTRAW_OK);
    verify_wb_exact(
        probe, baseE08, 1.3540543951727493, 1.0, 0.90027241463578977,
        "equal 0.8 frozen snapshot");
    CHECK(render(6500.0, 1.0, 1.0, baseE1) == CAPTRAW_OK);
    verify_wb_exact(
        probe, baseE1, 0.99713787407592225, 1.0, 0.99959755100869474,
        "equal 1.0 frozen snapshot");
    CHECK(render(6500.0, 1.0, 1.2, baseE12) == CAPTRAW_OK);
    verify_wb_exact(
        probe, baseE12, 0.62925977832769397, 1.0, 1.1221686719396493,
        "equal 1.2 frozen snapshot");
    CHECK(render(6500.0, 0.02, 1.0, baseG002) == CAPTRAW_OK);
    CHECK(render(6500.0, 10.0, 1.0, baseG10) == CAPTRAW_OK);
    CHECK(render(6500.0, 1.0, 1.5, baseE15) == CAPTRAW_OK);
    CHECK(std::memcmp(base1500.data(), base60000.data(), count * sizeof(float)) !=
          0);
    CHECK(std::memcmp(baseG002.data(), baseG10.data(), count * sizeof(float)) !=
          0);
    CHECK(std::memcmp(baseG10.data(), baseE1.data(), count * sizeof(float)) !=
          0);
    CHECK(std::memcmp(baseE08.data(), baseE1.data(), count * sizeof(float)) !=
          0);
    CHECK(std::memcmp(baseE15.data(), baseE1.data(), count * sizeof(float)) !=
          0);
    CHECK(std::memcmp(baseE12.data(), baseE1.data(), count * sizeof(float)) !=
          0);
    CHECK(std::memcmp(baseE08.data(), baseE12.data(), count * sizeof(float)) !=
          0);

    // Temperature below MINTEMP (including zero, negative zero and huge
    // negative finite values) clamps to 1500 K; the module does not reject it.
    const double low_temps[] = {
        1500.0, 1499.999, -0.0, 0.0, -1.0, -1500.0, -1e300, -1e308,
        std::numeric_limits<double>::denorm_min(), 1e-300, 100.0,
    };
    for (const double t : low_temps) {
        std::vector<float> out;
        CHECK(render(t, 1.0, 1.0, out) == CAPTRAW_OK);
        expect_storage_equal(out, base1500, "low temperature clamps to 1500");
    }
    const double high_temps[] = {
        60000.0, 60000.5, 65000.0, 70000.0, 1e300, 1e308,
    };
    for (const double t : high_temps) {
        std::vector<float> out;
        CHECK(render(t, 1.0, 1.0, out) == CAPTRAW_OK);
        expect_storage_equal(
            out, base60000, "high temperature clamps to 60000");
    }
    const double low_greens[] = {
        0.02, 0.019999, 0.0, -0.0, -1.0, -1e308,
        std::numeric_limits<double>::denorm_min(), 1e-300,
    };
    for (const double g : low_greens) {
        std::vector<float> out;
        CHECK(render(6500.0, g, 1.0, out) == CAPTRAW_OK);
        expect_storage_equal(out, baseG002, "low green clamps to 0.02");
    }
    const double high_greens[] = {10.0, 10.0001, 10.5, 100.0, 1e308};
    for (const double g : high_greens) {
        std::vector<float> out;
        CHECK(render(6500.0, g, 1.0, out) == CAPTRAW_OK);
        expect_storage_equal(out, baseG10, "high green clamps to 10");
    }
    const double low_equals[] = {
        0.8, 0.799999, 0.5, 0.0, -0.0, -1.0, -1e308,
        std::numeric_limits<double>::denorm_min(),
    };
    for (const double e : low_equals) {
        std::vector<float> out;
        CHECK(render(6500.0, 1.0, e, out) == CAPTRAW_OK);
        expect_storage_equal(out, baseE08, "low equal clamps to 0.8");
    }
    const double high_equals[] = {1.5, 1.5001, 2.0, 100.0, 1e308};
    for (const double e : high_equals) {
        std::vector<float> out;
        CHECK(render(6500.0, 1.0, e, out) == CAPTRAW_OK);
        expect_storage_equal(out, baseE15, "high equal clamps to 1.5");
    }

    // Direction checks: lowering temperature raises the red gain and lowers
    // the blue gain; raising equal raises blue / lowers red; raising green
    // raises both red and blue relative to the fixed green channel.
    const double m6500[3] = {0.99713787407592225, 1.0, 0.99959755100869474};
    const double m3200[3] = {1.9395076977249777, 1.0, 0.37634222768505771};
    const double mEq12[3] = {0.62925977832769397, 1.0, 1.1221686719396493};
    const double mEq08[3] = {1.3540543951727493, 1.0, 0.90027241463578977};
    const double mG125[3] = {1.2464223425949028, 1.0, 1.2494969387608683};
    CHECK(m3200[0] > m6500[0] && m3200[2] < m6500[2]);
    CHECK(mEq12[0] < m6500[0] && mEq12[2] > m6500[2]);
    CHECK(mEq08[0] > m6500[0] && mEq08[2] < m6500[2]);
    CHECK(mG125[0] > m6500[0] && mG125[2] > m6500[2]);
}

void test_bad_params(const captraw_operator_descriptor &op) {
    const int32_t width = 4;
    const int32_t height = 3;
    const std::size_t count =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 3u;
    std::vector<float> input = make_values(count, -1.0f, 0.75f);
    const std::vector<float> input_original = input;
    const std::vector<float> sentinel = make_values(count, 10000.0f, 3.0f);
    const std::vector<std::uint8_t> valid = make_params(6500.0, 1.0, 1.0);

    auto rejected = [&](const void *params, std::uint64_t params_size,
                        const char *label) -> bool {
        std::vector<float> candidate = sentinel;
        const captraw_status status = run_full(
            op, input, candidate, width, height, params, params_size);
        const bool status_ok = status == CAPTRAW_ERR_INVALID_ARGUMENT;
        const bool unchanged = std::memcmp(
            candidate.data(), sentinel.data(), sentinel.size() * sizeof(float)) ==
            0;
        if (!status_ok || !unchanged) {
            std::fprintf(
                stderr,
                "bad params detail: %s size=%llu status=%d unchanged=%d\n",
                label, static_cast<unsigned long long>(params_size),
                static_cast<int>(status), unchanged ? 1 : 0);
        }
        return status_ok && unchanged;
    };

    // NULL with non-zero size.
    CHECK(rejected(nullptr, 1u, "null size 1"));
    CHECK(rejected(nullptr, 12u, "null size 12"));
    CHECK(rejected(nullptr, 35u, "null size 35"));
    CHECK(rejected(nullptr, 36u, "null size 36"));
    CHECK(rejected(nullptr, 37u, "null size 37"));

    // Truncated payload: every prefix 1..35 bytes is rejected.
    for (std::size_t size = 1u; size < valid.size(); ++size) {
        CHECK(rejected(valid.data(), static_cast<std::uint64_t>(size),
                       "truncated params"));
    }
    // Trailing extra bytes are rejected too (exact size required).
    for (const std::size_t size : {37u, 38u, 40u, 64u, 72u}) {
        std::vector<std::uint8_t> longer(size, 0u);
        std::memcpy(longer.data(), valid.data(), valid.size());
        CHECK(rejected(longer.data(), static_cast<std::uint64_t>(size),
                       "trailing bytes"));
    }
    // An all-zero buffer of the right size has bad magic.
    {
        const std::vector<std::uint8_t> zeros(36u, 0u);
        CHECK(rejected(zeros.data(), 36u, "all zero params"));
    }
    // Wrong magic: each magic byte changed.
    for (std::size_t offset = 0u; offset < 4u; ++offset) {
        std::vector<std::uint8_t> p = valid;
        p[offset] ^= 0x01u;
        CHECK(rejected(p.data(), p.size(), "bad magic byte"));
    }
    // Wrong version.
    const std::uint16_t bad_versions[] = {0u, 2u, 255u, 256u, 0xFFFFu};
    for (const std::uint16_t version : bad_versions) {
        std::vector<std::uint8_t> p = valid;
        put_u16_le(p.data() + 4u, version);
        CHECK(rejected(p.data(), p.size(), "bad version"));
    }
    // Non-zero flags.
    const std::uint16_t bad_flags[] = {1u, 0x0100u, 0xFFFFu};
    for (const std::uint16_t flags : bad_flags) {
        std::vector<std::uint8_t> p = valid;
        put_u16_le(p.data() + 6u, flags);
        CHECK(rejected(p.data(), p.size(), "nonzero flags"));
    }
    // Non-zero reserved.
    for (const std::uint32_t reserved :
         {1u, 0x00000100u, 0x80000000u, 0xFFFFFFFFu}) {
        std::vector<std::uint8_t> p = valid;
        put_u32_le(p.data() + 8u, reserved);
        CHECK(rejected(p.data(), p.size(), "nonzero reserved"));
    }
    // Non-finite temperature / green / equal are rejected before ColorTemp.
    const std::uint64_t nonfinite[] = {
        0x7FF8000000000000u, // quiet NaN
        0xFFF8000000000000u, // negative quiet NaN
        0x7FF0000000000001u, // signaling NaN
        0x7FF0000000000000u, // +Inf
        0xFFF0000000000000u, // -Inf
    };
    for (const std::size_t field : {12u, 20u, 28u}) {
        for (const std::uint64_t bits : nonfinite) {
            std::vector<std::uint8_t> p = valid;
            put_u64_le(p.data() + field, bits);
            CHECK(rejected(p.data(), p.size(), "non-finite parameter"));
        }
    }
    // The payload is little-endian: the big-endian byte sequence of 6500.0
    // (40 B9 94 00 00 00 00 00) decodes as a finite positive subnormal double
    // when read little-endian, so it is accepted and clamped to 1500 K. This
    // proves the decoder does not byte-swap according to host or payload use.
    {
        std::vector<std::uint8_t> p = valid;
        const std::uint8_t big_endian[8] = {0x40u, 0xB9u, 0x94u, 0x00u,
                                            0x00u, 0x00u, 0x00u, 0x00u};
        std::memcpy(p.data() + 12u, big_endian, sizeof(big_endian));
        std::vector<float> out = sentinel;
        CHECK(run_full(op, input, out, width, height, p.data(),
                       static_cast<std::uint64_t>(p.size())) == CAPTRAW_OK);
        verify_wb_exact(
            input, out, 7.5188121479676315, 1.0, 2.3035231343146637e-05,
            "big-endian bytes decode little-endian and clamp to 1500 K");
    }
    // Header errors are detected even if the doubles are non-finite.
    {
        std::vector<std::uint8_t> p = valid;
        p[0] = 0u;
        put_u64_le(p.data() + 12u, 0x7FF8000000000000u);
        CHECK(rejected(p.data(), p.size(), "bad magic and NaN"));
    }
    expect_storage_equal(input, input_original, "input unchanged bad params");

    // Unaligned but valid payload buffers are decoded byte by byte and give
    // exactly the aligned result.
    std::vector<float> aligned_output = sentinel;
    CHECK(run_full(op, input, aligned_output, width, height, valid.data(),
                   static_cast<std::uint64_t>(valid.size())) == CAPTRAW_OK);
    for (std::size_t offset = 1u; offset <= 7u; ++offset) {
        std::vector<std::uint8_t> shifted(valid.size() + 8u, 0u);
        std::memcpy(shifted.data() + offset, valid.data(), valid.size());
        std::vector<float> candidate = sentinel;
        CHECK(run_full(op, input, candidate, width, height,
                       shifted.data() + offset,
                       static_cast<std::uint64_t>(valid.size())) ==
              CAPTRAW_OK);
        expect_storage_equal(
            candidate, aligned_output, "unaligned params equal aligned");
    }
    // Recovery: a proper valid payload after all rejected cases succeeds.
    std::vector<float> valid_output = sentinel;
    CHECK(run_full(op, input, valid_output, width, height, valid.data(),
                   static_cast<std::uint64_t>(valid.size())) == CAPTRAW_OK);
    expect_storage_equal(
        aligned_output, valid_output, "valid params after rejected cases");
}

void test_roi_padding_stride(const captraw_operator_descriptor &op) {
    // Snapshot 3200/1/1: strong per-channel gain differences.
    const double mul_r = 1.9395076977249777;
    const double mul_g = 1.0;
    const double mul_b = 0.37634222768505771;
    const std::vector<std::uint8_t> params = make_params(3200.0, 1.0, 1.0);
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

    // ROI fully inside the frame with different input/output row padding.
    {
        const captraw_rect requested_roi = {2, 1, 3, 4};
        std::vector<float> output = output_sentinel;
        captraw_buffer_view output_view = make_rgb_view(
            output.data(),
            static_cast<std::uint64_t>(output.size() * sizeof(float)), width,
            height, output_stride_bytes);
        captraw_execute_options options = {};
        options.output_roi = &requested_roi;
        options.params = params.data();
        options.params_size =
            static_cast<std::uint64_t>(params.size());
        CHECK(captraw_execute_serial(&op, &input_view, &output_view,
                                     &options) == CAPTRAW_OK);
        verify_wb_output(
            input, input_stride_floats, output_sentinel, output,
            output_stride_floats, width, requested_roi, mul_r, mul_g, mul_b,
            "padded roi");
        expect_storage_equal(input, input_original, "input unchanged padded roi");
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
        captraw_execute_options options = {};
        options.output_roi = &requested_roi;
        options.params = params.data();
        options.params_size =
            static_cast<std::uint64_t>(params.size());
        CHECK(captraw_execute_serial(&op, &input_view, &output_view,
                                     &options) == CAPTRAW_OK);
        verify_wb_output(
            input, input_stride_floats, output_sentinel, output,
            output_stride_floats, width, clipped_roi, mul_r, mul_g, mul_b,
            "clipped padded roi");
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
        captraw_execute_options options = {};
        options.params = params.data();
        options.params_size =
            static_cast<std::uint64_t>(params.size());
        CHECK(captraw_execute_serial(&op, &small_view, &large_view,
                                     &options) == CAPTRAW_OK);
        const captraw_rect mapped_roi = {0, 0, small_width, small_height};
        verify_wb_output(
            small_input, small_stride_floats, large_sentinel, large_output,
            large_stride_floats, large_width, mapped_roi, mul_r, mul_g, mul_b,
            "small input large output padded");
        expect_storage_equal(small_input, small_original, "small input unchanged");
    }
}

void test_bad_views(const captraw_operator_descriptor &op) {
    const int32_t width = 4;
    const int32_t height = 3;
    const std::uint64_t stride_bytes = 48u;
    const std::size_t count = 36u;
    std::vector<float> input_storage = make_values(count, -2.0f, 0.5f);
    std::vector<float> output_storage = make_values(count, 9000.0f, 1.0f);
    const std::vector<float> input_original = input_storage;
    const std::vector<float> error_sentinel = output_storage;
    captraw_buffer_view input = make_rgb_view(
        input_storage.data(),
        static_cast<std::uint64_t>(input_storage.size() * sizeof(float)), width,
        height, stride_bytes);
    captraw_buffer_view output = make_rgb_view(
        output_storage.data(),
        static_cast<std::uint64_t>(output_storage.size() * sizeof(float)), width,
        height, stride_bytes);
    const std::vector<std::uint8_t> params = make_params(3200.0, 1.0, 1.0);

    auto exec_with = [&](const captraw_buffer_view *candidate_input,
                         captraw_buffer_view *candidate_output,
                         const captraw_rect *candidate_roi,
                         captraw_status expected) -> bool {
        captraw_execute_options options = {};
        options.output_roi = candidate_roi;
        options.params = params.data();
        options.params_size = static_cast<std::uint64_t>(params.size());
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
        static_cast<void *>(
            reinterpret_cast<std::uint8_t *>(misaligned_backing.data()) + 1u);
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
            &input, &misaligned_output, nullptr, CAPTRAW_ERR_INVALID_BUFFER));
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
    expect_storage_equal(rgba_storage, rgba_original, "rgba input not modified");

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

void test_overlapping_views(const captraw_operator_descriptor &op) {
    const int32_t width = 4;
    const int32_t height = 3;
    const std::size_t stride_floats = static_cast<std::size_t>(width) * 3u;
    const std::size_t count = stride_floats * static_cast<std::size_t>(height);
    const std::uint64_t size_bytes =
        static_cast<std::uint64_t>(count) * sizeof(float);
    const std::uint64_t stride_bytes =
        static_cast<std::uint64_t>(stride_floats) * sizeof(float);
    const std::vector<std::uint8_t> params = make_params(3200.0, 1.0, 1.0);
    const double mul_r = 1.9395076977249777;
    const double mul_g = 1.0;
    const double mul_b = 0.37634222768505771;
    const captraw_rect full_roi = {0, 0, width, height};

    // Exact same view is allowed in place and must match an out-of-place run
    // bit for bit.
    {
        std::vector<float> storage = make_values(count, -12.0f, 0.5f);
        const std::vector<float> original = storage;
        captraw_buffer_view view = make_rgb_view(
            storage.data(), size_bytes, width, height, stride_bytes);
        captraw_execute_options options = {};
        options.params = params.data();
        options.params_size = static_cast<std::uint64_t>(params.size());
        CHECK(captraw_execute_serial(&op, &view, &view, &options) ==
              CAPTRAW_OK);
        verify_wb_output(
            original, stride_floats, original, storage, stride_floats, width,
            full_roi, mul_r, mul_g, mul_b, "in-place wb output");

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
        const std::vector<float> original = storage;
        captraw_buffer_view in_view = make_rgb_view(
            storage.data(), size_bytes, width, height, stride_bytes);
        captraw_buffer_view out_view = make_rgb_view(
            static_cast<void *>(storage.data() + 4u), size_bytes, width,
            height, stride_bytes);
        captraw_execute_options options = {};
        options.params = params.data();
        options.params_size = static_cast<std::uint64_t>(params.size());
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
        const std::vector<float> original = storage;
        captraw_buffer_view in_view = make_rgb_view(
            storage.data(), size_bytes, width, height, stride_bytes);
        captraw_buffer_view out_view = make_rgb_view(
            storage.data(), 13u * 3u * sizeof(float), width, height,
            13u * sizeof(float));
        captraw_execute_options options = {};
        options.params = params.data();
        options.params_size = static_cast<std::uint64_t>(params.size());
        CHECK(captraw_execute_serial(&op, &in_view, &out_view, &options) ==
              CAPTRAW_ERR_INVALID_ARGUMENT);
        expect_storage_equal(
            storage, original, "same base different stride unchanged");
    }

    // Adjacent but non-overlapping byte ranges in one allocation are allowed.
    {
        std::vector<float> storage(2u * count, 0.0f);
        for (std::size_t index = 0u; index < count; ++index) {
            storage[index] = static_cast<float>(index) * 0.5f - 7.0f;
        }
        std::vector<float> input_values(
            storage.begin(),
            storage.begin() + static_cast<std::ptrdiff_t>(count));
        const std::vector<float> input_original = input_values;
        const std::vector<float> sentinel =
            make_values(count, 31000.0f, -1.0f);
        std::copy(sentinel.begin(), sentinel.end(), storage.begin() + 36);
        captraw_buffer_view in_view = make_rgb_view(
            storage.data(), size_bytes, width, height, stride_bytes);
        captraw_buffer_view out_view = make_rgb_view(
            static_cast<void *>(storage.data() + count), size_bytes, width,
            height, stride_bytes);
        captraw_execute_options options = {};
        options.params = params.data();
        options.params_size = static_cast<std::uint64_t>(params.size());
        CHECK(captraw_execute_serial(&op, &in_view, &out_view, &options) ==
              CAPTRAW_OK);
        std::vector<float> output_after(storage.begin() + 36, storage.end());
        verify_wb_output(
            input_values, stride_floats, sentinel, output_after,
            stride_floats, width, full_roi, mul_r, mul_g, mul_b,
            "adjacent non-overlapping views");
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
    const std::vector<std::uint8_t> valid = make_params(6500.0, 1.0, 1.0);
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
    request.params_size = static_cast<std::uint64_t>(valid.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    std::vector<std::uint8_t> bad_params = valid;
    bad_params[0] = 0u;
    request = base;
    request.params = bad_params.data();
    request.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    // Non-finite temperature with otherwise valid header.
    std::vector<std::uint8_t> nan_params = valid;
    put_u64_le(nan_params.data() + 12u, 0x7FF8000000000000u);
    request = base;
    request.params = nan_params.data();
    request.params_size = static_cast<std::uint64_t>(nan_params.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    // Bad params are rejected even for an empty ROI (module validates params
    // before the empty-ROI shortcut on a direct execute call).
    request = base;
    request.output_roi = {0, 0, 0, height};
    request.input_roi = {0, 0, 0, 0};
    request.params = bad_params.data();
    request.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request.params = nan_params.data();
    request.params_size = static_cast<std::uint64_t>(nan_params.size());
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
    verify_wb_exact(
        input_values, output_values, 0.99713787407592225, 1.0,
        0.99959755100869474, "direct execute 6500 K");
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

    std::vector<std::uint8_t> bad_params = make_params(6500.0, 1.0, 1.0);
    bad_params[0] = 0u;
    const std::vector<std::uint8_t> nan_params =
        make_params(std::numeric_limits<double>::quiet_NaN(), 1.0, 1.0);
    const std::uint8_t short_payload[3] = {1u, 2u, 3u};
    const captraw_rect empty_output_roi = {0, 0, 0, height};
    captraw_execute_options options = {};
    options.output_roi = &empty_output_roi;
    options.params = bad_params.data();
    options.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(captraw_execute_serial(&op, &input_view, &output_view, &options) ==
          CAPTRAW_OK);
    expect_storage_equal(
        output, sentinel, "executor empty ROI skips bad params header");

    options.params = nan_params.data();
    options.params_size = static_cast<std::uint64_t>(nan_params.size());
    CHECK(captraw_execute_serial(&op, &input_view, &output_view, &options) ==
          CAPTRAW_OK);
    expect_storage_equal(
        output, sentinel, "executor empty ROI skips non-finite params");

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
        large_output, large_sentinel, "executor empty mapped ROI skips bad params");

    captraw_execute_request request = {};
    request.input = &input_view;
    request.output = &output_view;
    request.output_roi = empty_output_roi;
    request.input_roi = {0, 0, 0, 0};
    request.input_halo = {0, 0, 0, 0};
    request.params = bad_params.data();
    request.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request.params = nan_params.data();
    request.params_size = static_cast<std::uint64_t>(nan_params.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request.params = short_payload;
    request.params_size = 3u;
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);
    request.params = nullptr;
    request.params_size = static_cast<std::uint64_t>(bad_params.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_ERR_INVALID_ARGUMENT);

    const std::vector<std::uint8_t> valid_params =
        make_params(6500.0, 1.0, 1.0);
    request.params = valid_params.data();
    request.params_size = static_cast<std::uint64_t>(valid_params.size());
    CHECK(op.execute(op.state, &request) == CAPTRAW_OK);
    expect_storage_equal(
        output, sentinel, "direct execute empty ROI with valid params is OK");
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
    const std::vector<std::uint8_t> params = make_params(6500.0, 1.0, 1.0);
    const double mul_r = 0.99713787407592225;
    const double mul_g = 1.0;
    const double mul_b = 0.99959755100869474;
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
                   const void *param_ptr, std::uint64_t param_size,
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
        options.params = param_ptr;
        options.params_size = param_size;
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
    const void *const param_ptr = params.data();
    const std::uint64_t param_size =
        static_cast<std::uint64_t>(params.size());

    // Complete run: entry + post-map + one poll per row + post-execute.
    std::vector<float> full_output;
    CancelRunResult result = run(0, nullptr, param_ptr, param_size, full_output);
    CHECK(result.status == CAPTRAW_OK);
    CHECK(result.calls == height + 3);
    verify_wb_output(
        input, stride_floats, sentinel, full_output, stride_floats, width,
        full_roi, mul_r, mul_g, mul_b, "cancel complete run");
    expect_storage_equal(input, input_original, "input unchanged complete run");

    // Entry cancellation: no execute, no pixels written.
    std::vector<float> output;
    result = run(1, nullptr, param_ptr, param_size, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 1);
    verify_wb_output(
        input, stride_floats, sentinel, output, stride_floats, width, no_roi,
        mul_r, mul_g, mul_b, "entry cancellation");

    // First row poll (3rd call: executor entry, executor post-map, row 0).
    result = run(3, nullptr, param_ptr, param_size, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 3);
    verify_wb_output(
        input, stride_floats, sentinel, output, stride_floats, width, no_roi,
        mul_r, mul_g, mul_b, "first row cancellation");

    // Row 1 poll: row 0 was already written (partial writes are retained and
    // caller-discardable); rows 1..3 stay untouched.
    result = run(4, nullptr, param_ptr, param_size, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 4);
    verify_wb_output(
        input, stride_floats, sentinel, output, stride_floats, width,
        first_row_roi, mul_r, mul_g, mul_b, "mid-run cancellation");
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
    result = run(height + 3, nullptr, param_ptr, param_size, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == height + 3);
    verify_wb_output(
        input, stride_floats, sentinel, output, stride_floats, width, full_roi,
        mul_r, mul_g, mul_b, "post-execute cancellation");
    expect_storage_equal(
        output, full_output, "post-execute cancel equals full output");

    // Empty output ROI: cancellation at entry still wins; without
    // cancellation the executor returns OK without calling execute.
    const captraw_rect empty_roi = {0, 0, 0, 2};
    result = run(1, &empty_roi, param_ptr, param_size, output);
    CHECK(result.status == CAPTRAW_ERR_CANCELLED);
    CHECK(result.calls == 1);
    expect_storage_equal(output, sentinel, "cancelled empty ROI output");
    result = run(0, &empty_roi, param_ptr, param_size, output);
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
        static_cast<std::uint64_t>(throw_output.size() * sizeof(float)), width,
        height, stride_bytes);
    captraw_cancel_token throw_token = {nullptr, &throwing_cancel};
    captraw_execute_options throw_options = {};
    throw_options.params = param_ptr;
    throw_options.params_size = param_size;
    throw_options.cancel = &throw_token;
    CHECK(captraw_execute_serial(&op, &input_view, &throw_view,
                                 &throw_options) == CAPTRAW_ERR_CANCELLED);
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
    direct_request.params = param_ptr;
    direct_request.params_size = param_size;
    direct_request.cancel = &throw_token;
    throw_output = sentinel;
    CHECK(op.execute(op.state, &direct_request) == CAPTRAW_ERR_CANCELLED);
    expect_storage_equal(
        throw_output, sentinel, "direct throwing cancel output untouched");
}

}  // namespace

int main(int argc, char **argv) {
    if (argc != 2) {
        std::fprintf(
            stderr, "usage: %s <captraw-whitebalance-module>\n",
            argc > 0 && argv[0] != nullptr ? argv[0]
                                           : "whitebalance_module_smoke");
        return 2;
    }
    const char *const module_path = argv[1];

    captraw_module_identity wrong_id = kWhitebalanceIdentity;
    wrong_id.id = "captraw.modules.other";
    captraw_module_handle *handle = nullptr;
    CHECK(captraw_module_load(module_path, &wrong_id, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);
    captraw_module_identity wrong_version = kWhitebalanceIdentity;
    wrong_version.version = {1u, 0u, 1u};
    handle = nullptr;
    CHECK(captraw_module_load(module_path, &wrong_version, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);

    handle = nullptr;
    const captraw_module_load_status load_status =
        captraw_module_load(module_path, &kWhitebalanceIdentity, &handle);
    CHECK(load_status == CAPTRAW_MODULE_LOAD_OK);
    CHECK(handle != nullptr);
    if (handle == nullptr) {
        std::fprintf(
            stderr, "captraw_whitebalance_module_smoke: load failed: %s\n",
            captraw_module_load_error_message(load_status));
        std::printf(
            "captraw_whitebalance_module_smoke: %d checks, %d failures\n",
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
        test_identity_params(op);
        test_frozen_vectors(op);
        test_snapshot_grid(op);
        test_nonfinite_pixels(op);
        test_param_clamping(op);
        test_bad_params(op);
        test_roi_padding_stride(op);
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
    CHECK(captraw_module_load(module_path, &kWhitebalanceIdentity, &reloaded) ==
          CAPTRAW_MODULE_LOAD_OK);
    CHECK(reloaded != nullptr);
    captraw_module_unload(&reloaded);
    CHECK(reloaded == nullptr);

    std::printf(
        "captraw_whitebalance_module_smoke: %d checks, %d failures\n",
        g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
