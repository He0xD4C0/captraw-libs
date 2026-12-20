// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/builtin.h"

#include "internal.hpp"

#include <cmath>
#include <cstdint>
#include <cstring>

namespace {

captraw_status brightness_map_input_roi(
    void *operator_state,
    const captraw_rect *output_roi,
    int32_t input_width,
    int32_t input_height,
    captraw_halo *out_halo,
    captraw_rect *out_input_roi) {
    (void)operator_state;
    captraw_halo halo_result = captraw_internal::empty_halo();
    captraw_rect mapped_result = captraw_internal::empty_roi();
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

captraw_status brightness_execute(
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
    if (!captraw_internal::rect_is_valid(request->output_roi) ||
        !captraw_internal::rect_is_valid(request->input_roi) ||
        !captraw_internal::halo_is_valid(request->input_halo)) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    if (request->input_halo.left != 0 || request->input_halo.top != 0 ||
        request->input_halo.right != 0 || request->input_halo.bottom != 0) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    if (!captraw_internal::rect_inside_bounds(
            request->output_roi, output.width, output.height) ||
        !captraw_internal::rect_inside_bounds(
            request->input_roi, input.width, input.height)) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }

    float gain = 1.0f;
    if (request->params_size != 0u) {
        if (request->params == nullptr ||
            request->params_size != sizeof(captraw_brightness_params)) {
            return CAPTRAW_ERR_INVALID_ARGUMENT;
        }
        captraw_brightness_params params = {0.0f};
        std::memcpy(&params, request->params, sizeof(params));
        gain = params.gain;
    }
    if (!std::isfinite(gain) || gain < 0.0f) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }

    if (captraw_internal::rect_is_empty(request->output_roi) ||
        captraw_internal::rect_is_empty(request->input_roi)) {
        return CAPTRAW_OK;
    }
    if (!captraw_internal::rect_contains(
            request->output_roi, request->input_roi)) {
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
    const std::uint64_t rgb_bytes =
        3u * static_cast<std::uint64_t>(sizeof(float));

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
            pixel[0] *= gain;
            pixel[1] *= gain;
            pixel[2] *= gain;
            std::memcpy(out_row + offset, pixel, sizeof(pixel));
        }
    }
    return CAPTRAW_OK;
}

const captraw_operator_descriptor kBrightnessOperator = {
    "captraw.brightness",
    {1u, 0u, 0u},
    CAPTRAW_BACKEND_CPU,
    CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
    CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
    &brightness_map_input_roi,
    &brightness_execute,
    nullptr,
};

}  // namespace

extern "C" {

CAPTRAW_KERNEL_API const captraw_operator_descriptor *captraw_builtin_brightness(
    void) CAPTRAW_KERNEL_NOEXCEPT {
    return &kBrightnessOperator;
}

}  // extern "C"
