// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_BUILTIN_H
#define CAPTRAW_BUILTIN_H

#include "captraw/operator.h"

#ifdef __cplusplus
extern "C" {
#endif

/* CPU reference/demo operator "captraw.brightness" version 1.0.0.
 * Input and output are RGB32F_LINEAR with the same dimensions/coordinates and
 * zero halo. For every pixel in both output and mapped input regions:
 *   out.rgb = in.rgb * gain
 * No clamping is applied, so values may exceed 1.0. gain must be finite and
 * >= 0. A zero params_size selects gain = 1.0 (identity); otherwise params
 * must point to captraw_brightness_params. Output pixels outside the mapped
 * input ROI are left unchanged. Input and output must not partially overlap;
 * identical views are processed in place pixel by pixel. */
typedef struct captraw_brightness_params {
    float gain;
} captraw_brightness_params;

/* Returns a pointer to static storage valid for the process lifetime. */
CAPTRAW_KERNEL_API const captraw_operator_descriptor *
captraw_builtin_brightness(void) CAPTRAW_KERNEL_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* CAPTRAW_BUILTIN_H */
