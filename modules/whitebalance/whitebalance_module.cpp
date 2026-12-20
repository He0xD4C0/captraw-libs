// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Dynamically loadable white-balance RGB gain operator (captraw.whitebalance).
// The module uses only the public CaptRAW kernel C ABI and the imported
// ART-derived pure CPU math captraw::color::ColorTemp (captraw_colortemp). It
// keeps no mutable global state, creates no threads and includes no
// kernel-private header. Once per execute() call the caller's parameters are
// turned into one RGB multiplier triple with ColorTemp; every pixel inside the
// ROI is then scaled by those doubles and rounded once to float.
//
// Parameter binary contract (all multi-byte integers and IEEE-754 binary64
// values are little-endian; bytes are decoded with shifts/memcpy, so the
// params pointer may have any alignment):
//
//   params_size == 0
//     Identity mode. The params pointer is ignored (it may be NULL or
//     non-NULL). Each input pixel is copied to the output unchanged, bit for
//     bit, with NO clamping or arithmetic: -0, subnormals, values above 65535,
//     +/-Inf and NaN payloads all survive. This matches the identity/default
//     contract of the exposure and tonecurve modules.
//
//   params_size != 0
//     params must be non-NULL and must contain exactly 36 bytes: a 12-byte
//     header followed by three binary64 values (no trailing bytes, no implicit
//     padding):
//
//       offset  size  field (little-endian)
//       0       4     magic = 0x31425743 ("CWB1" as bytes 'C','W','B','1')
//       4       2     version = 1 (u16)
//       6       2     flags = 0 (u16; reserved, must be zero)
//       8       4     reserved = 0 (u32; must be zero)
//       12      8     temperature as IEEE-754 binary64 LE (Kelvin)
//       20      8     green as IEEE-754 binary64 LE (relative green gain)
//       28      8     equal as IEEE-754 binary64 LE (equalizer)
//
//     Wrong size (truncated or trailing bytes), NULL params, bad magic/
//     version/flags/reserved, or a non-finite temperature/green/equal return
//     CAPTRAW_ERR_INVALID_ARGUMENT before any output pixel is written. Finite
//     values are NOT range-checked or clamped here: the module delegates to
//     ColorTemp(temperature, green, equal, "") in temperature mode (the
//     four-argument constructor with the empty model spelling), whose upstream
//     clamp rules are authoritative: temp -> [1500, 60000] K,
//     green -> [0.02, 10], equal -> [0.8, 1.5]. Zero, negative temperatures,
//     huge finite values (e.g. +/-1e308) and subnormals are therefore all
//     accepted and clamped by ColorTemp, not rejected. Non-finite values are
//     rejected by the module before ColorTemp is called. std::invalid_argument
//     from ColorTemp maps to CAPTRAW_ERR_INVALID_ARGUMENT, std::bad_alloc to
//     CAPTRAW_ERR_ALLOCATION_FAILED, any other exception to
//     CAPTRAW_ERR_INTERNAL; none of them writes output.
//
// Pixel math: ColorTemp::getMultipliers(r, g, b) returns the sRGB/D65
// white-balance multipliers (temperature mode: g == 1, max(r, g, b) >= 1; the
// exact normalization is defined by colortemp.hpp). For every channel of every
// pixel inside the ROI: out = (float)((double)in * mul) -- double multiply,
// one round-to-float, NO clamping, no range check of input pixels. Negative
// values, values above 1 or above 65535 and finite HDR magnitudes keep their
// scaled IEEE-754 result (possibly overflowing to +/-Inf); NaN and +/-Inf
// inputs are not parameter errors and propagate by IEEE-754 arithmetic; -0
// stays -0 when multiplied by a positive multiplier.
//
// Cancellation and layout: execute polls captraw_cancel_requested(
// request->cancel) once before each processed row and returns
// CAPTRAW_ERR_CANCELLED when it observes a non-zero result; rows already
// written are not rolled back (the caller must discard output on failure).
// Only pixels inside input_roi (which must be contained in output_roi) are
// read/written; row padding bytes are untouched. Two overlapping views are
// rejected with CAPTRAW_ERR_INVALID_ARGUMENT unless both views are identical
// (same data, size_bytes, dimensions, stride, format and reserved), in which
// case in-place processing is supported pixel by pixel. Identity mode polls
// per row as well.
#include "captraw/module_loader.h"

#include "captraw/colortemp.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>

namespace {

constexpr std::uint32_t kParamsMagic = 0x31425743u; // "CWB1" little-endian
constexpr std::uint16_t kParamsVersion = 1u;
constexpr std::size_t kHeaderSize = 12u;
constexpr std::size_t kParamsSize = 36u;

static_assert(sizeof(double) == 8u &&
                  std::numeric_limits<double>::is_iec559 &&
                  sizeof(float) == 4u &&
                  std::numeric_limits<float>::is_iec559,
              "whitebalance params require IEEE-754 binary64/binary32");

bool rect_is_valid(const captraw_rect &roi) noexcept {
    if (roi.width < 0 || roi.height < 0) {
        return false;
    }
    const std::int64_t right =
        static_cast<std::int64_t>(roi.x) +
        static_cast<std::int64_t>(roi.width);
    const std::int64_t bottom =
        static_cast<std::int64_t>(roi.y) +
        static_cast<std::int64_t>(roi.height);
    const std::int64_t maximum =
        static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max());
    return right <= maximum && bottom <= maximum;
}

bool rect_is_empty(const captraw_rect &roi) noexcept {
    return roi.width == 0 || roi.height == 0;
}

bool rect_is_inside_bounds(
    const captraw_rect &roi, std::int32_t width, std::int32_t height) noexcept {
    if (!rect_is_valid(roi) || width <= 0 || height <= 0) {
        return false;
    }
    if (rect_is_empty(roi)) {
        return true;
    }
    return roi.x >= 0 && roi.y >= 0 &&
           static_cast<std::int64_t>(roi.x) +
                   static_cast<std::int64_t>(roi.width) <=
               static_cast<std::int64_t>(width) &&
           static_cast<std::int64_t>(roi.y) +
                   static_cast<std::int64_t>(roi.height) <=
               static_cast<std::int64_t>(height);
}

bool rect_contains(
    const captraw_rect &outer, const captraw_rect &inner) noexcept {
    if (!rect_is_valid(outer) || !rect_is_valid(inner)) {
        return false;
    }
    if (rect_is_empty(inner)) {
        return true;
    }
    if (rect_is_empty(outer)) {
        return false;
    }
    return inner.x >= outer.x && inner.y >= outer.y &&
           static_cast<std::int64_t>(inner.x) +
                   static_cast<std::int64_t>(inner.width) <=
               static_cast<std::int64_t>(outer.x) +
                   static_cast<std::int64_t>(outer.width) &&
           static_cast<std::int64_t>(inner.y) +
                   static_cast<std::int64_t>(inner.height) <=
               static_cast<std::int64_t>(outer.y) +
                   static_cast<std::int64_t>(outer.height);
}

bool halo_is_zero(const captraw_halo &halo) noexcept {
    return halo.left == 0 && halo.top == 0 && halo.right == 0 &&
           halo.bottom == 0;
}

captraw_status whitebalance_map_input_roi(
    void *operator_state,
    const captraw_rect *output_roi,
    int32_t input_width,
    int32_t input_height,
    captraw_halo *out_halo,
    captraw_rect *out_input_roi) {
    (void)operator_state;
    captraw_halo halo_result = {0, 0, 0, 0};
    captraw_rect mapped_result = {0, 0, 0, 0};
    captraw_status status = CAPTRAW_ERR_INVALID_ARGUMENT;
    if (output_roi != nullptr && out_halo != nullptr &&
        out_input_roi != nullptr) {
        const captraw_rect local_output_roi = *output_roi;
        const captraw_halo halo = {0, 0, 0, 0};
        status = captraw_roi_map_input(
            &local_output_roi, &halo, input_width, input_height,
            &mapped_result);
        if (status == CAPTRAW_OK) {
            halo_result = halo;
        }
    }
    if (out_halo != nullptr) {
        *out_halo = halo_result;
    }
    if (out_input_roi != nullptr) {
        *out_input_roi = mapped_result;
    }
    return status;
}

std::uint16_t read_u16_le(const std::uint8_t *bytes) noexcept {
    return static_cast<std::uint16_t>(
        static_cast<std::uint16_t>(bytes[0]) |
        static_cast<std::uint16_t>(
            static_cast<std::uint16_t>(bytes[1]) << 8u));
}

std::uint32_t read_u32_le(const std::uint8_t *bytes) noexcept {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8u) |
           (static_cast<std::uint32_t>(bytes[2]) << 16u) |
           (static_cast<std::uint32_t>(bytes[3]) << 24u);
}

std::uint64_t read_u64_le(const std::uint8_t *bytes) noexcept {
    return static_cast<std::uint64_t>(bytes[0]) |
           (static_cast<std::uint64_t>(bytes[1]) << 8u) |
           (static_cast<std::uint64_t>(bytes[2]) << 16u) |
           (static_cast<std::uint64_t>(bytes[3]) << 24u) |
           (static_cast<std::uint64_t>(bytes[4]) << 32u) |
           (static_cast<std::uint64_t>(bytes[5]) << 40u) |
           (static_cast<std::uint64_t>(bytes[6]) << 48u) |
           (static_cast<std::uint64_t>(bytes[7]) << 56u);
}

double read_f64_le(const std::uint8_t *bytes) noexcept {
    const std::uint64_t bits = read_u64_le(bytes);
    double value = 0.0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

// Decodes the fixed 36-byte container only. Finite out-of-range values are
// deliberately passed through: ColorTemp is the single authority for the
// upstream clamp ranges.
bool parse_params(const void *params, std::uint64_t params_size,
                  double &temperature, double &green, double &equal) {
    if (params == nullptr || params_size != kParamsSize) {
        return false;
    }
    const std::uint8_t *const bytes =
        static_cast<const std::uint8_t *>(params);
    if (read_u32_le(bytes + 0u) != kParamsMagic ||
        read_u16_le(bytes + 4u) != kParamsVersion ||
        read_u16_le(bytes + 6u) != 0u ||
        read_u32_le(bytes + 8u) != 0u) {
        return false;
    }
    temperature = read_f64_le(bytes + kHeaderSize);
    green = read_f64_le(bytes + (kHeaderSize + 8u));
    equal = read_f64_le(bytes + (kHeaderSize + 16u));
    if (!std::isfinite(temperature) || !std::isfinite(green) ||
        !std::isfinite(equal)) {
        return false;
    }
    return true;
}

bool views_are_identical(
    const captraw_buffer_view &a, const captraw_buffer_view &b) noexcept {
    return a.data == b.data && a.size_bytes == b.size_bytes &&
           a.width == b.width && a.height == b.height &&
           a.row_stride_bytes == b.row_stride_bytes &&
           a.format == b.format && a.reserved == b.reserved;
}

// Conservative half-open byte-range overlap test over the full declared
// size_bytes of two validated views, with saturating end addresses.
bool byte_ranges_overlap(
    const void *a, std::uint64_t a_size, const void *b,
    std::uint64_t b_size) noexcept {
    const std::uint64_t maximum =
        (std::numeric_limits<std::uint64_t>::max)();
    const std::uint64_t a_start =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(a));
    const std::uint64_t b_start =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(b));
    const std::uint64_t a_end =
        a_size > maximum - a_start ? maximum : a_start + a_size;
    const std::uint64_t b_end =
        b_size > maximum - b_start ? maximum : b_start + b_size;
    return a_start < b_end && b_start < a_end;
}

captraw_status whitebalance_execute(
    void *operator_state,
    const captraw_execute_request *request) {
    (void)operator_state;
    if (request == nullptr || request->input == nullptr ||
        request->output == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    const captraw_buffer_view &input = *request->input;
    const captraw_buffer_view &output = *request->output;
    captraw_status status = captraw_buffer_validate(&input);
    if (status != CAPTRAW_OK) {
        return status;
    }
    status = captraw_buffer_validate(&output);
    if (status != CAPTRAW_OK) {
        return status;
    }
    if (input.format != CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR ||
        output.format != CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR) {
        return CAPTRAW_ERR_UNSUPPORTED_FORMAT;
    }
    if (!rect_is_valid(request->output_roi) ||
        !rect_is_valid(request->input_roi) ||
        !halo_is_zero(request->input_halo)) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    if (!rect_is_inside_bounds(
            request->output_roi, output.width, output.height) ||
        !rect_is_inside_bounds(
            request->input_roi, input.width, input.height)) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }

    // Empty params select bit-exact identity. Otherwise the payload is
    // validated and the RGB multipliers are computed once with ColorTemp
    // before the empty-ROI shortcut and before any output pixel is written.
    // Direct calls with an empty ROI still reject malformed parameters,
    // mirroring the exposure and tonecurve modules.
    bool identity = true;
    double mul_r = 1.0;
    double mul_g = 1.0;
    double mul_b = 1.0;
    if (request->params_size != 0u) {
        double temperature = 0.0;
        double green = 0.0;
        double equal = 0.0;
        if (!parse_params(
                request->params, request->params_size, temperature, green,
                equal)) {
            return CAPTRAW_ERR_INVALID_ARGUMENT;
        }
        try {
            // Temperature mode is the four-argument constructor; the
            // three-double constructor would be the raw-multiplier mode.
            const captraw::color::ColorTemp white_balance(
                temperature, green, equal, "");
            white_balance.getMultipliers(mul_r, mul_g, mul_b);
        } catch (const std::invalid_argument &) {
            return CAPTRAW_ERR_INVALID_ARGUMENT;
        } catch (const std::bad_alloc &) {
            return CAPTRAW_ERR_ALLOCATION_FAILED;
        } catch (...) {
            return CAPTRAW_ERR_INTERNAL;
        }
        identity = false;
    }

    if (rect_is_empty(request->output_roi) ||
        rect_is_empty(request->input_roi)) {
        return CAPTRAW_OK;
    }
    if (!rect_contains(request->output_roi, request->input_roi)) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    if (byte_ranges_overlap(
            input.data, input.size_bytes, output.data,
            output.size_bytes) &&
        !views_are_identical(input, output)) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }

    const std::uint64_t rgb_bytes =
        3u * static_cast<std::uint64_t>(sizeof(float));
    const std::uint8_t *const input_base =
        static_cast<const std::uint8_t *>(input.data);
    std::uint8_t *const output_base = static_cast<std::uint8_t *>(output.data);
    const std::uint64_t input_stride = input.row_stride_bytes;
    const std::uint64_t output_stride = output.row_stride_bytes;
    const std::uint64_t origin_x =
        static_cast<std::uint64_t>(request->input_roi.x);
    const std::uint64_t origin_y =
        static_cast<std::uint64_t>(request->input_roi.y);
    const std::uint64_t columns =
        static_cast<std::uint64_t>(request->input_roi.width);
    const std::uint64_t rows =
        static_cast<std::uint64_t>(request->input_roi.height);

    for (std::uint64_t row = 0u; row < rows; ++row) {
        if (captraw_cancel_requested(request->cancel) != 0) {
            return CAPTRAW_ERR_CANCELLED;
        }
        const std::uint64_t y = origin_y + row;
        const std::uint8_t *const in_row =
            input_base + y * input_stride + origin_x * rgb_bytes;
        std::uint8_t *const out_row =
            output_base + y * output_stride + origin_x * rgb_bytes;
        for (std::uint64_t column = 0u; column < columns; ++column) {
            const std::uint64_t offset = column * rgb_bytes;
            float pixel[3] = {0.0f, 0.0f, 0.0f};
            std::memcpy(pixel, in_row + offset, sizeof(pixel));
            if (!identity) {
                // Double-precision multiply, one round to float, no clamp.
                pixel[0] = static_cast<float>(
                    static_cast<double>(pixel[0]) * mul_r);
                pixel[1] = static_cast<float>(
                    static_cast<double>(pixel[1]) * mul_g);
                pixel[2] = static_cast<float>(
                    static_cast<double>(pixel[2]) * mul_b);
            }
            std::memcpy(out_row + offset, pixel, sizeof(pixel));
        }
    }
    return CAPTRAW_OK;
}

const captraw_operator_descriptor kOperators[] = {
    {
        "captraw.whitebalance",
        {1u, 0u, 0u},
        CAPTRAW_BACKEND_CPU,
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
        &whitebalance_map_input_roi,
        &whitebalance_execute,
        nullptr,
    },
};

const captraw_module_descriptor kModuleDescriptor = {
    {
        "captraw.modules.whitebalance",
        {1u, 0u, 0u},
        {
            CAPTRAW_KERNEL_ABI_MAJOR,
            CAPTRAW_KERNEL_ABI_MINOR,
            CAPTRAW_KERNEL_ABI_PATCH,
        },
        CAPTRAW_BACKEND_FLAG_CPU,
        "GPL-3.0-or-later",
        "CaptRAW Contributors",
    },
    kOperators,
    1u,
};

}  // namespace

extern "C" {

CAPTRAW_MODULE_EXPORT const captraw_module_descriptor *captraw_module_query_v1(
    void) CAPTRAW_KERNEL_NOEXCEPT {
    return &kModuleDescriptor;
}

}  // extern "C"
