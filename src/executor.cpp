// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/executor.h"

#include "captraw/allocator.h"
#include "internal.hpp"

extern "C" {

CAPTRAW_KERNEL_API int32_t captraw_cancel_requested(
    const captraw_cancel_token *token) CAPTRAW_KERNEL_NOEXCEPT {
    if (token == nullptr || token->is_cancelled == nullptr) {
        return 0;
    }
    try {
        return token->is_cancelled(token->user_data) != 0 ? 1 : 0;
    } catch (...) {
        return 1;
    }
}

CAPTRAW_KERNEL_API captraw_status captraw_execute_serial(
    const captraw_operator_descriptor *op,
    const captraw_buffer_view *input,
    captraw_buffer_view *output,
    const captraw_execute_options *options) CAPTRAW_KERNEL_NOEXCEPT {
    if (op == nullptr || input == nullptr || output == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    captraw_status status = captraw_operator_descriptor_validate(op);
    if (status != CAPTRAW_OK) {
        return status;
    }
    if (op->backend != CAPTRAW_BACKEND_CPU) {
        return CAPTRAW_ERR_UNSUPPORTED_BACKEND;
    }
    status = captraw_buffer_validate(input);
    if (status != CAPTRAW_OK) {
        return status;
    }
    status = captraw_buffer_validate(output);
    if (status != CAPTRAW_OK) {
        return status;
    }
    if (input->format != op->input_format ||
        output->format != op->output_format) {
        return CAPTRAW_ERR_UNSUPPORTED_FORMAT;
    }

    const captraw_execute_options defaults = {nullptr, nullptr, 0u, nullptr, nullptr};
    const captraw_execute_options *const opts =
        options != nullptr ? options : &defaults;
    if (opts->params_size != 0u && opts->params == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    if (opts->allocator != nullptr &&
        captraw_allocator_valid(opts->allocator) == 0) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }

    captraw_rect requested_output_roi = {0, 0, output->width, output->height};
    if (opts->output_roi != nullptr) {
        if (!captraw_internal::rect_is_valid(*opts->output_roi)) {
            return CAPTRAW_ERR_INVALID_ARGUMENT;
        }
        requested_output_roi = *opts->output_roi;
    }
    captraw_rect output_roi = captraw_internal::empty_roi();
    status = captraw_rect_clip_to_bounds(
        &requested_output_roi, output->width, output->height, &output_roi);
    if (status != CAPTRAW_OK) {
        return status;
    }

    if (captraw_cancel_requested(opts->cancel) != 0) {
        return CAPTRAW_ERR_CANCELLED;
    }
    if (captraw_internal::rect_is_empty(output_roi)) {
        return CAPTRAW_OK;
    }

    captraw_halo halo = captraw_internal::empty_halo();
    captraw_rect input_roi = captraw_internal::empty_roi();
    status = captraw_operator_map_input_roi(
        op, &output_roi, input->width, input->height, &halo, &input_roi);
    if (status != CAPTRAW_OK) {
        return status;
    }
    if (captraw_cancel_requested(opts->cancel) != 0) {
        return CAPTRAW_ERR_CANCELLED;
    }
    if (captraw_internal::rect_is_empty(input_roi)) {
        return CAPTRAW_OK;
    }

    captraw_buffer_view input_view = *input;
    captraw_buffer_view output_view = *output;
    captraw_execute_request request = {};
    request.input = &input_view;
    request.output = &output_view;
    request.output_roi = output_roi;
    request.input_roi = input_roi;
    request.input_halo = halo;
    request.params = opts->params;
    request.params_size = opts->params_size;
    request.allocator = opts->allocator;
    request.cancel = opts->cancel;

    try {
        status = op->execute(op->state, &request);
    } catch (...) {
        return CAPTRAW_ERR_INTERNAL;
    }
    status = captraw_internal::normalize_callback_status(status);
    if (status != CAPTRAW_OK) {
        return status;
    }
    if (captraw_cancel_requested(opts->cancel) != 0) {
        return CAPTRAW_ERR_CANCELLED;
    }
    return CAPTRAW_OK;
}

}  // extern "C"
