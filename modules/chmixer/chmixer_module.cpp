// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Dynamically loadable channel-mixer RGB operator (captraw.chmixer). This
// CaptRAW adapter uses only the public kernel C ABI and the ART-derived static
// math library captraw_chmixer. It keeps no mutable global state, starts no
// threads and includes no kernel-private header.
//
// Parameter binary contract (little-endian; alignment-free):
//   params_size == 0 (params ignored, may be NULL):
//     default RGB matrix (1,0,0; 0,1,0; 0,0,1). Pixel application still uses
//     ART's per-channel max(mix,0), so negative components clamp to zero.
//   params_size == 40, params != NULL (RGB matrix):
//     int32 mode must be 0, followed by nine int32 coefficients in row order
//     red[3], green[3], blue[3]; each in [-5000,5000] (matrix row = value/1000).
//   params_size == 64, params != NULL (primaries/chroma):
//     int32 mode must be 1, followed by nine finite float32 rgbToXyz values in
//     row-major order, then three int32 hueTweak and three int32 satTweak
//     values, each in [-100,100].
//   Any other size, mode, NULL with non-zero size, out-of-range coefficient,
//   non-finite float or invalid mode returns CAPTRAW_ERR_INVALID_ARGUMENT
//   before output is written. The matrix is built once per execute call.
//
// Pixel math: buildChannelMixerMatrix from captraw_chmixer supplies the 3x3
// matrix; applyChannelMixerRgb mixes each input_roi RGB32F_LINEAR pixel in
// place with that matrix and clamps each component to >=0 (no upper clamp;
// NaN propagates). Only input_roi pixels (contained in output_roi, same
// coordinates in the output) are read/written; stride padding is untouched.
// Identical views permit in-place processing; other overlap is rejected.
// Cancellation is polled before each processed row and returns
// CAPTRAW_ERR_CANCELLED without rolling back earlier rows.
#include "captraw/module_loader.h"

#include "captraw/chmixer.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>

namespace {

constexpr std::uint64_t kRgbBytes = 3u * sizeof(float);
constexpr std::uint64_t kRgbMatrixPayloadBytes = 40u;
constexpr std::uint64_t kPrimariesPayloadBytes = 64u;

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

std::uint32_t read_u32(const std::uint8_t *bytes) noexcept {
    return static_cast<std::uint32_t>(bytes[0]) |
           (static_cast<std::uint32_t>(bytes[1]) << 8u) |
           (static_cast<std::uint32_t>(bytes[2]) << 16u) |
           (static_cast<std::uint32_t>(bytes[3]) << 24u);
}

std::int32_t read_i32(const std::uint8_t *bytes) noexcept {
    const std::uint32_t bits = read_u32(bytes);
    std::int32_t value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

float read_f32(const std::uint8_t *bytes) noexcept {
    const std::uint32_t bits = read_u32(bytes);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

bool parse_matrix(
    const void *params, std::uint64_t params_size,
    captraw::chmixer::Matrix3f &matrix) noexcept {
    using namespace captraw::chmixer;
    if (params_size == 0u) {
        const ChannelMixerParams defaults;
        return buildChannelMixerMatrix(Matrix3f{}, defaults, matrix) ==
               ChannelMixerStatus::Ok;
    }
    if (params == nullptr) {
        return false;
    }
    const std::uint8_t *const bytes =
        static_cast<const std::uint8_t *>(params);
    if (params_size == kRgbMatrixPayloadBytes) {
        if (read_i32(bytes) != 0) {
            return false;
        }
        ChannelMixerParams decoded;
        decoded.mode = ChannelMixerMode::RgbMatrix;
        for (int channel = 0; channel < 3; ++channel) {
            decoded.red[channel] = read_i32(bytes + 4 + channel * 4);
            decoded.green[channel] = read_i32(bytes + 16 + channel * 4);
            decoded.blue[channel] = read_i32(bytes + 28 + channel * 4);
        }
        return buildChannelMixerMatrix(Matrix3f{}, decoded, matrix) ==
               ChannelMixerStatus::Ok;
    }
    if (params_size == kPrimariesPayloadBytes) {
        if (read_i32(bytes) != 1) {
            return false;
        }
        Matrix3f rgbToXyz{};
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                rgbToXyz.m[row][column] =
                    read_f32(bytes + 4 + (row * 3 + column) * 4);
            }
        }
        ChannelMixerParams decoded;
        decoded.mode = ChannelMixerMode::PrimariesChroma;
        for (int channel = 0; channel < 3; ++channel) {
            decoded.hueTweak[channel] = read_i32(bytes + 40 + channel * 4);
            decoded.satTweak[channel] = read_i32(bytes + 52 + channel * 4);
        }
        return buildChannelMixerMatrix(rgbToXyz, decoded, matrix) ==
               ChannelMixerStatus::Ok;
    }
    return false;
}

captraw_status chmixer_map_input_roi(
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

captraw_status chmixer_execute(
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

    captraw::chmixer::Matrix3f matrix{};
    if (!parse_matrix(request->params, request->params_size, matrix)) {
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
                captraw::chmixer::applyChannelMixerRgb(
                    matrix, pixel[0], pixel[1], pixel[2]);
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
        "captraw.chmixer",
        {1u, 0u, 0u},
        CAPTRAW_BACKEND_CPU,
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
        &chmixer_map_input_roi,
        &chmixer_execute,
        nullptr,
    },
};

const captraw_module_descriptor kModuleDescriptor = {
    {
        "captraw.modules.chmixer",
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
