// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_EXECUTOR_H
#define CAPTRAW_EXECUTOR_H

#include "captraw/abi.h"
#include "captraw/allocator.h"
#include "captraw/buffer.h"
#include "captraw/cancel.h"
#include "captraw/operator.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Zero-initialized options mean: full output buffer, identity/default operator
 * parameters (NULL, 0), no allocator and no cancellation. output_roi NULL also
 * means the full output buffer; otherwise it is clipped to the output bounds.
 * params may be NULL only when params_size is 0. allocator and cancel are
 * optional and borrowed for the duration of the call. */
typedef struct captraw_execute_options {
    const captraw_rect *output_roi;
    const void *params;
    uint64_t params_size;
    const captraw_allocator *allocator;
    const captraw_cancel_token *cancel;
} captraw_execute_options;

/* Minimal serial CPU executor for one operator and one planned region.
 * Validates the operator, both buffers, formats and options. Calls the
 * operator's ROI mapper and verifies its canonical mapping. After validation
 * succeeds, if cancellation is requested at the applicable entry check (the
 * check before the empty-output-ROI return, or the check after mapping before
 * the empty-input-ROI return), returns CANCELLED even if that ROI is empty.
 * If neither check cancels and the clipped output ROI or mapped input ROI is
 * empty, returns OK without calling execute. In that short-circuit path the
 * operator's parameter size/value validation is not run; only the executor's
 * own check (params == NULL with a non-zero params_size is INVALID_ARGUMENT)
 * still applies. Direct calls to an operator execute callback may validate
 * parameters before their own empty-ROI return. Otherwise runs execute
 * synchronously, propagates its status, and returns CANCELLED if cancellation
 * is observed during or after. Validation errors take precedence over
 * cancellation. Non-CPU backends return UNSUPPORTED_BACKEND. Not thread-affine:
 * no global state is kept.
 * Partial writes on error/cancellation are not rolled back by this skeleton;
 * the caller must discard the output. Input/output partial overlap is not a
 * supported execution layout. */
CAPTRAW_KERNEL_API captraw_status captraw_execute_serial(
    const captraw_operator_descriptor *op,
    const captraw_buffer_view *input,
    captraw_buffer_view *output,
    const captraw_execute_options *options) CAPTRAW_KERNEL_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* CAPTRAW_EXECUTOR_H */
