// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_BUFFER_H
#define CAPTRAW_BUFFER_H

#include "captraw/abi.h"
#include "captraw/allocator.h"

#ifdef __cplusplus
extern "C" {
#endif

/* RGB32F_LINEAR: three tightly packed 32-bit IEEE floats per pixel in linear
 * light (12 bytes). RGBA32F_LINEAR: four floats (16 bytes). Enum values are
 * part of the ABI and are never renumbered. */
typedef enum captraw_pixel_format {
    CAPTRAW_PIXEL_FORMAT_UNKNOWN = 0,
    CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR = 1,
    CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR = 2
} captraw_pixel_format;

CAPTRAW_KERNEL_STATIC_ASSERT(
    sizeof(captraw_pixel_format) == 4,
    "captraw_pixel_format must be a 32-bit enum");

/* Half-open rectangle [x, x + width) x [y, y + height). Coordinates may be
 * negative on input; width and height must be non-negative and x + width /
 * y + height must be representable as int32_t. Empty means width == 0 or
 * height == 0. Functions that produce an empty result return {0, 0, 0, 0}. */
typedef struct captraw_rect {
    int32_t x;
    int32_t y;
    int32_t width;
    int32_t height;
} captraw_rect;

/* Non-negative extension around a rectangle, in pixels. */
typedef struct captraw_halo {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} captraw_halo;

/* Non-owning view of a caller-owned pixel buffer. Rows are row_stride_bytes
 * apart; row_stride_bytes must be >= row_bytes, a multiple of 4, and data must
 * be 4-byte aligned. These float formats are always stored as the enum packs
 * them, never as separate planes. The view struct itself may be copied. */
typedef struct captraw_buffer_view {
    void *data;
    uint64_t size_bytes;
    int32_t width;
    int32_t height;
    uint64_t row_stride_bytes;
    captraw_pixel_format format;
    uint32_t reserved; /* must be 0 */
} captraw_buffer_view;

/* Returns 0 for UNKNOWN / unrecognized formats. */
CAPTRAW_KERNEL_API uint32_t captraw_pixel_format_bytes_per_pixel(
    captraw_pixel_format format) CAPTRAW_KERNEL_NOEXCEPT;

/* Checks a BufferView without reading pixels. Returns:
 *   INVALID_ARGUMENT    buffer is NULL
 *   UNSUPPORTED_FORMAT  format is not recognized
 *   INVALID_BUFFER      data is NULL, dimensions are not positive, reserved is
 *                       non-zero, alignment/stride is invalid, or size_bytes
 *                       is smaller than the last row end
 *   OK                  valid, including padded rows
 * Input views are treated as read-only by operators; the C type is mutable so
 * the same view layout serves outputs. */
CAPTRAW_KERNEL_API captraw_status captraw_buffer_validate(
    const captraw_buffer_view *buffer) CAPTRAW_KERNEL_NOEXCEPT;

/* Allocates a tightly packed buffer through the host allocator. Inputs are
 * read before the output is written; the output is written exactly once, at
 * the end. On failure the output is zeroed and no allocation is retained.
 * A NULL allocator, NULL allocator callbacks, NULL output, or non-positive
 * dimensions return INVALID_ARGUMENT. Unknown formats return
 * UNSUPPORTED_FORMAT. Size overflow or allocate() returning NULL returns
 * ALLOCATION_FAILED. If the allocated view fails validation (for example the
 * allocator returns a pointer that is not 4-byte aligned), the block is
 * returned to the host free callback, the output is zeroed, and
 * INVALID_BUFFER is returned. A C++ exception from allocate()/free() is caught
 * and returns INTERNAL (the output is zeroed). */
CAPTRAW_KERNEL_API captraw_status captraw_buffer_alloc(
    const captraw_allocator *allocator,
    captraw_pixel_format format,
    int32_t width,
    int32_t height,
    captraw_buffer_view *out_buffer) CAPTRAW_KERNEL_NOEXCEPT;

/* Releases a buffer created by captraw_buffer_alloc through the same host
 * allocator. After validating the allocator, saves data and zeroes *buffer
 * BEFORE invoking allocator->free. If free throws, returns INTERNAL while
 * *buffer remains zeroed; retrying with the zeroed view returns OK without
 * invoking free again. Releasing the memory is the host callback's
 * responsibility. A zeroed view is a successful no-op. On a NULL
 * allocator/buffer or invalid allocator returns INVALID_ARGUMENT without
 * changing the view. */
CAPTRAW_KERNEL_API captraw_status captraw_buffer_free(
    const captraw_allocator *allocator,
    captraw_buffer_view *buffer) CAPTRAW_KERNEL_NOEXCEPT;

/* Rectangle intersection. Inputs are copied before out_roi is written, so
 * out_roi may alias a or b. On no overlap returns OK with {0,0,0,0}. Invalid
 * arguments or rectangles return INVALID_ARGUMENT and zero the non-NULL
 * output. */
CAPTRAW_KERNEL_API captraw_status captraw_rect_intersect(
    const captraw_rect *a,
    const captraw_rect *b,
    captraw_rect *out_roi) CAPTRAW_KERNEL_NOEXCEPT;

/* Expands a non-empty ROI by halo, retaining negative coordinates. roi and
 * halo are copied before out_roi is written, so out_roi may alias roi. If roi
 * is empty the result is empty. Negative halo or int32 coordinate overflow
 * returns INVALID_ARGUMENT and zeroes the output. */
CAPTRAW_KERNEL_API captraw_status captraw_rect_expand_halo(
    const captraw_rect *roi,
    const captraw_halo *halo,
    captraw_rect *out_roi) CAPTRAW_KERNEL_NOEXCEPT;

/* Intersects roi with [0, buffer_width) x [0, buffer_height). roi is copied
 * before out_roi is written, so out_roi may alias roi. Disjoint input returns
 * OK with {0,0,0,0}; invalid arguments return INVALID_ARGUMENT and zero the
 * output. */
CAPTRAW_KERNEL_API captraw_status captraw_rect_clip_to_bounds(
    const captraw_rect *roi,
    int32_t buffer_width,
    int32_t buffer_height,
    captraw_rect *out_roi) CAPTRAW_KERNEL_NOEXCEPT;

/* Canonical input mapping for a requested output ROI:
 *   clip(expand(output_roi, halo), [0, input_width) x [0, input_height))
 * halo must be non-negative and input dimensions positive. This computes the
 * intersection of the halo-expanded region with the input extent. Disjoint
 * regions return OK with an empty output ROI. output_roi and halo are copied
 * before out_input_roi is written, so out_input_roi may alias output_roi.
 * Invalids zero the non-NULL output. */
CAPTRAW_KERNEL_API captraw_status captraw_roi_map_input(
    const captraw_rect *output_roi,
    const captraw_halo *halo,
    int32_t input_width,
    int32_t input_height,
    captraw_rect *out_input_roi) CAPTRAW_KERNEL_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* CAPTRAW_BUFFER_H */
