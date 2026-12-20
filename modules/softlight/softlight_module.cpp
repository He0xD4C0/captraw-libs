// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Dynamically loadable soft-light RGB operator (captraw.softlight). This
// CaptRAW adapter uses only the public kernel C ABI and the ART-derived static
// math library captraw_softlight. It keeps no mutable global state, starts no
// threads and includes no kernel-private header.
//
// Parameter binary contract (little-endian IEEE-754 binary32; alignment-free):
//   params_size == 0 (params ignored, may be NULL):
//     identity. Every output ROI pixel is copied bit-for-bit from the input.
//   params_size == 4, params != NULL:
//     four little-endian bytes decode to one finite float strength in [0,100].
//     Values outside that range, NaN/Inf, NULL, short or longer payloads return
//     CAPTRAW_ERR_INVALID_ARGUMENT before output is written. Strength 0 is the
//     same bit-exact identity as an empty payload.
//
// Pixel math: captraw::softlight::SoftLightCurve(strength) is prepared once
// before the first pixel write (allocation failure -> ALLOCATION_FAILED, no
// output changes). Each ROI pixel's R,G,B floats are passed through the
// ART-derived 0..65535-domain Pegtop soft-light curve in place, independently;
// negative values map to 0, >65535/HDR and NaN/+Inf remain bit-identical, and
// no neighbour/plane data is read. Only pixels in input_roi (contained in
// output_roi, same coordinates in the output) are touched; stride padding is
// untouched. Identical views permit in-place processing; other overlap returns
// INVALID_ARGUMENT. Cancellation is polled before each processed row and
// returns CAPTRAW_ERR_CANCELLED without rolling back earlier rows.
#include "captraw/module_loader.h"

#include "captraw/softlight.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>

namespace {

constexpr std::uint64_t kRgbBytes = 3u * sizeof(float);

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

bool views_are_identical(
    const captraw_buffer_view &a, const captraw_buffer_view &b) noexcept {
    return a.data == b.data && a.size_bytes == b.size_bytes &&
           a.width == b.width && a.height == b.height &&
           a.row_stride_bytes == b.row_stride_bytes &&
           a.format == b.format && a.reserved == b.reserved;
}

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

captraw_status softlight_map_input_roi(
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

bool parse_strength(const void *params, std::uint64_t params_size,
                    float &strength) noexcept {
    if (params_size == 0u) {
        strength = 0.0f;
        return true;
    }
    if (params == nullptr || params_size != sizeof(float)) {
        return false;
    }
    const std::uint8_t *const bytes =
        static_cast<const std::uint8_t *>(params);
    const std::uint32_t bits =
        static_cast<std::uint32_t>(bytes[0]) |
        (static_cast<std::uint32_t>(bytes[1]) << 8u) |
        (static_cast<std::uint32_t>(bytes[2]) << 16u) |
        (static_cast<std::uint32_t>(bytes[3]) << 24u);
    float decoded = 0.0f;
    std::memcpy(&decoded, &bits, sizeof(decoded));
    if (!std::isfinite(decoded) || decoded < 0.0f || decoded > 100.0f) {
        return false;
    }
    strength = decoded;
    return true;
}

captraw_status softlight_execute(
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

    float strength = 0.0f;
    if (!parse_strength(request->params, request->params_size, strength)) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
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

    try {
        const captraw::softlight::SoftLightCurve curve(strength);
        for (std::uint64_t row = 0u; row < rows; ++row) {
            if (captraw_cancel_requested(request->cancel) != 0) {
                return CAPTRAW_ERR_CANCELLED;
            }
            const std::uint64_t y = origin_y + row;
            const std::uint8_t *const in_row =
                input_base + y * input_stride + origin_x * kRgbBytes;
            std::uint8_t *const out_row =
                output_base + y * output_stride + origin_x * kRgbBytes;
            for (std::uint64_t column = 0u; column < columns; ++column) {
                const std::uint64_t offset = column * kRgbBytes;
                float pixel[3] = {0.0f, 0.0f, 0.0f};
                std::memcpy(pixel, in_row + offset, sizeof(pixel));
                if (curve.apply(pixel, 1u) !=
                    captraw::softlight::SoftLightStatus::Ok) {
                    return CAPTRAW_ERR_INTERNAL;
                }
                std::memcpy(out_row + offset, pixel, sizeof(pixel));
            }
        }
    } catch (const std::invalid_argument &) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    } catch (const std::bad_alloc &) {
        return CAPTRAW_ERR_ALLOCATION_FAILED;
    } catch (...) {
        return CAPTRAW_ERR_INTERNAL;
    }
    return CAPTRAW_OK;
}

const captraw_operator_descriptor kOperators[] = {
    {
        "captraw.softlight",
        {1u, 0u, 0u},
        CAPTRAW_BACKEND_CPU,
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
        &softlight_map_input_roi,
        &softlight_execute,
        nullptr,
    },
};

const captraw_module_descriptor kModuleDescriptor = {
    {
        "captraw.modules.softlight",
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

} // namespace

extern "C" {

CAPTRAW_MODULE_EXPORT const captraw_module_descriptor *captraw_module_query_v1(
    void) CAPTRAW_KERNEL_NOEXCEPT {
    return &kModuleDescriptor;
}

} // extern "C"
