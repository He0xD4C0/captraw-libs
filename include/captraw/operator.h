// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_OPERATOR_H
#define CAPTRAW_OPERATOR_H

#include "captraw/abi.h"
#include "captraw/allocator.h"
#include "captraw/buffer.h"
#include "captraw/cancel.h"
#include "captraw/module.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Borrowed, valid for the duration of one execute callback. The kernel passes
 * copies of the input/output views; pixel data remains caller-owned. Output
 * writes must stay inside output_roi and within the output buffer. params is
 * operator-specific and may be NULL only when params_size is 0. allocator and
 * cancel are optional. Operators must not retain any borrowed pointer. */
typedef struct captraw_execute_request {
    const captraw_buffer_view *input;
    captraw_buffer_view *output;
    captraw_rect output_roi;
    captraw_rect input_roi;
    captraw_halo input_halo;
    const void *params;
    uint64_t params_size;
    const captraw_allocator *allocator;
    const captraw_cancel_token *cancel;
} captraw_execute_request;

/* Declares how an output ROI maps to an input ROI and halo. The callback must
 * return the following canonical mapping, with non-negative halo:
 *   out_input_roi = clip(expand(output_roi, out_halo), input bounds)
 * Calls are serial per operator state; a NULL state is allowed. Return a
 * captraw_status; CAPTRAW_OK means the two out parameters were written. */
typedef captraw_status (*captraw_operator_map_input_roi_fn)(
    void *operator_state,
    const captraw_rect *output_roi,
    int32_t input_width,
    int32_t input_height,
    captraw_halo *out_halo,
    captraw_rect *out_input_roi);

/* Executes one planned region. Poll request->cancel through
 * captraw_cancel_requested and return CAPTRAW_ERR_CANCELLED when observed.
 * The executor checks cancellation before and after this call; on error or
 * cancellation any pixels already written are caller-discardable. */
typedef captraw_status (*captraw_operator_execute_fn)(
    void *operator_state,
    const captraw_execute_request *request);

/* Function-table style operator descriptor. The descriptor, id and state must
 * remain valid for every call. backend selects the implementation binding;
 * formats describe the buffer layouts accepted and produced. */
typedef struct captraw_operator_descriptor {
    const char *id;
    captraw_version version;
    captraw_backend backend;
    captraw_pixel_format input_format;
    captraw_pixel_format output_format;
    captraw_operator_map_input_roi_fn map_input_roi;
    captraw_operator_execute_fn execute;
    void *state;
} captraw_operator_descriptor;

/* Validates descriptor shape without calling it. NULL returns
 * INVALID_ARGUMENT. Invalid id or missing callbacks returns INVALID_OPERATOR.
 * Unknown backend returns UNSUPPORTED_BACKEND; unknown formats return
 * UNSUPPORTED_FORMAT. Backend availability is checked by the executor. */
CAPTRAW_KERNEL_API captraw_status captraw_operator_descriptor_validate(
    const captraw_operator_descriptor *op) CAPTRAW_KERNEL_NOEXCEPT;

/* Invokes map_input_roi and verifies the canonical clipped mapping and
 * non-negative halo. The descriptor and output_roi are copied before outputs
 * are written, so out_input_roi may alias output_roi. The two outputs must not
 * overlap each other. On error each non-NULL output is zeroed. A callback
 * status other than OK is propagated; a C++ exception from the callback is
 * caught and returns INTERNAL; a malformed mapping returns INVALID_OPERATOR. */
CAPTRAW_KERNEL_API captraw_status captraw_operator_map_input_roi(
    const captraw_operator_descriptor *op,
    const captraw_rect *output_roi,
    int32_t input_width,
    int32_t input_height,
    captraw_halo *out_halo,
    captraw_rect *out_input_roi) CAPTRAW_KERNEL_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* CAPTRAW_OPERATOR_H */
