// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/operator.h"

#include "internal.hpp"

extern "C" {

CAPTRAW_KERNEL_API captraw_status captraw_operator_descriptor_validate(
    const captraw_operator_descriptor *op) CAPTRAW_KERNEL_NOEXCEPT {
    if (op == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    if (!captraw_internal::id_is_valid(op->id) ||
        op->map_input_roi == nullptr || op->execute == nullptr) {
        return CAPTRAW_ERR_INVALID_OPERATOR;
    }
    if (!captraw_internal::backend_is_known(op->backend)) {
        return CAPTRAW_ERR_UNSUPPORTED_BACKEND;
    }
    if (!captraw_internal::pixel_format_is_known(op->input_format) ||
        !captraw_internal::pixel_format_is_known(op->output_format)) {
        return CAPTRAW_ERR_UNSUPPORTED_FORMAT;
    }
    return CAPTRAW_OK;
}

CAPTRAW_KERNEL_API captraw_status captraw_operator_map_input_roi(
    const captraw_operator_descriptor *op,
    const captraw_rect *output_roi,
    int32_t input_width,
    int32_t input_height,
    captraw_halo *out_halo,
    captraw_rect *out_input_roi) CAPTRAW_KERNEL_NOEXCEPT {
    captraw_halo halo_result = captraw_internal::empty_halo();
    captraw_rect mapped_result = captraw_internal::empty_roi();
    captraw_status status = CAPTRAW_ERR_INVALID_ARGUMENT;
    if (op != nullptr && output_roi != nullptr && out_halo != nullptr &&
        out_input_roi != nullptr) {
        const captraw_operator_descriptor local_op = *op;
        const captraw_rect local_output_roi = *output_roi;
        status = captraw_operator_descriptor_validate(&local_op);
        if (status == CAPTRAW_OK) {
            if (!captraw_internal::rect_is_valid(local_output_roi) ||
                input_width <= 0 || input_height <= 0) {
                status = CAPTRAW_ERR_INVALID_ARGUMENT;
            } else {
                captraw_halo halo = captraw_internal::empty_halo();
                captraw_rect mapped = captraw_internal::empty_roi();
                try {
                    status = local_op.map_input_roi(
                        local_op.state, &local_output_roi, input_width,
                        input_height, &halo, &mapped);
                } catch (...) {
                    status = CAPTRAW_ERR_INTERNAL;
                }
                status = captraw_internal::normalize_callback_status(status);
                if (status == CAPTRAW_OK) {
                    if (!captraw_internal::halo_is_valid(halo) ||
                        !captraw_internal::rect_is_valid(mapped)) {
                        status = CAPTRAW_ERR_INVALID_OPERATOR;
                    } else {
                        captraw_rect expanded = captraw_internal::empty_roi();
                        captraw_rect expected = captraw_internal::empty_roi();
                        captraw_status mapping_status = captraw_rect_expand_halo(
                            &local_output_roi, &halo, &expanded);
                        if (mapping_status == CAPTRAW_OK) {
                            mapping_status = captraw_rect_clip_to_bounds(
                                &expanded, input_width, input_height, &expected);
                        }
                        if (mapping_status != CAPTRAW_OK ||
                            !captraw_internal::rects_equal(mapped, expected)) {
                            status = CAPTRAW_ERR_INVALID_OPERATOR;
                        } else {
                            halo_result = halo;
                            mapped_result = mapped;
                        }
                    }
                }
            }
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

}  // extern "C"
