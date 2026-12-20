// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/module_loader.h"

#include <cstdint>
#include <cstring>
#include <limits>

namespace {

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

captraw_status example_map_input_roi(
    void *operator_state,
    const captraw_rect *output_roi,
    int32_t input_width,
    int32_t input_height,
    captraw_halo *out_halo,
    captraw_rect *out_input_roi) {
    (void)operator_state;
    if (out_halo != nullptr) {
        *out_halo = captraw_halo{0, 0, 0, 0};
    }
    if (out_input_roi != nullptr) {
        *out_input_roi = captraw_rect{0, 0, 0, 0};
    }
    if (output_roi == nullptr || out_halo == nullptr ||
        out_input_roi == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    const captraw_halo halo = {0, 0, 0, 0};
    *out_halo = halo;
    return captraw_roi_map_input(
        output_roi, &halo, input_width, input_height, out_input_roi);
}

captraw_status example_execute(
    void *operator_state, const captraw_execute_request *request) {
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
    if (request->params_size != 0u) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    if (rect_is_empty(request->output_roi) ||
        rect_is_empty(request->input_roi)) {
        return CAPTRAW_OK;
    }
    if (!rect_contains(request->output_roi, request->input_roi)) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }

    const std::uint64_t rgb_bytes =
        3u * static_cast<std::uint64_t>(sizeof(float));
    const std::uint8_t *const input_base =
        static_cast<const std::uint8_t *>(input.data);
    std::uint8_t *const output_base = static_cast<std::uint8_t *>(output.data);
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
            input_base + y * input.row_stride_bytes + origin_x * rgb_bytes;
        std::uint8_t *const out_row =
            output_base + y * output.row_stride_bytes + origin_x * rgb_bytes;
        for (std::uint64_t column = 0u; column < columns; ++column) {
            const std::uint64_t offset = column * rgb_bytes;
            float pixel[3] = {0.0f, 0.0f, 0.0f};
            std::memcpy(pixel, in_row + offset, sizeof(pixel));
            pixel[0] *= 2.0f;
            pixel[1] *= 2.0f;
            pixel[2] *= 2.0f;
            std::memcpy(out_row + offset, pixel, sizeof(pixel));
        }
    }
    return CAPTRAW_OK;
}

const captraw_operator_descriptor kOperators[] = {
    {
        "captraw.example.double",
        {1u, 0u, 0u},
        CAPTRAW_BACKEND_CPU,
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
        CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
        &example_map_input_roi,
        &example_execute,
        nullptr,
    },
};

const captraw_module_descriptor kModuleDescriptor = {
    {
        "captraw.example.demo",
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
