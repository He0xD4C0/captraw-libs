// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/buffer.h"

#include "captraw/allocator.h"
#include "internal.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>

namespace {

constexpr std::uint32_t kFloatBytes = static_cast<std::uint32_t>(sizeof(float));
constexpr std::uint32_t kFloatAlignment = static_cast<std::uint32_t>(alignof(float));
static_assert(sizeof(float) == 4, "captraw float pixel formats require 32-bit float");
static_assert(std::numeric_limits<float>::is_iec559,
              "captraw float pixel formats require IEEE-754 float");

captraw_status buffer_alloc_impl(
    const captraw_allocator &allocator,
    captraw_pixel_format format,
    int32_t width,
    int32_t height,
    captraw_buffer_view &out_view) noexcept {
    out_view = captraw_buffer_view{};
    if (captraw_allocator_valid(&allocator) == 0) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    const uint32_t bytes_per_pixel =
        captraw_pixel_format_bytes_per_pixel(format);
    if (bytes_per_pixel == 0u) {
        return CAPTRAW_ERR_UNSUPPORTED_FORMAT;
    }
    if (width <= 0 || height <= 0) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }

    const std::uint64_t row_bytes =
        static_cast<std::uint64_t>(width) *
        static_cast<std::uint64_t>(bytes_per_pixel);
    const std::uint64_t row_count = static_cast<std::uint64_t>(height);
    const std::uint64_t max_u64 = std::numeric_limits<std::uint64_t>::max();
    if (row_bytes > max_u64 / row_count) {
        return CAPTRAW_ERR_ALLOCATION_FAILED;
    }
    const std::uint64_t total_bytes = row_bytes * row_count;
    if (total_bytes >
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        return CAPTRAW_ERR_ALLOCATION_FAILED;
    }

    void *data = nullptr;
    try {
        data = allocator.allocate(allocator.user_data, total_bytes);
    } catch (...) {
        return CAPTRAW_ERR_INTERNAL;
    }
    if (data == nullptr) {
        return CAPTRAW_ERR_ALLOCATION_FAILED;
    }

    captraw_buffer_view view = captraw_buffer_view{};
    view.data = data;
    view.size_bytes = total_bytes;
    view.width = width;
    view.height = height;
    view.row_stride_bytes = row_bytes;
    view.format = format;
    view.reserved = 0u;

    const captraw_status status = captraw_buffer_validate(&view);
    if (status != CAPTRAW_OK) {
        try {
            allocator.free(allocator.user_data, data);
        } catch (...) {
            return CAPTRAW_ERR_INTERNAL;
        }
        return status;
    }
    out_view = view;
    return CAPTRAW_OK;
}

}  // namespace

extern "C" {

#if defined(__GNUC__) || defined(__clang__)
__attribute__((no_sanitize("enum")))
#endif
CAPTRAW_KERNEL_API uint32_t captraw_pixel_format_bytes_per_pixel(
    captraw_pixel_format format) CAPTRAW_KERNEL_NOEXCEPT {
    switch (format) {
        case CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR:
            return 3u * kFloatBytes;
        case CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR:
            return 4u * kFloatBytes;
        case CAPTRAW_PIXEL_FORMAT_UNKNOWN:
        default:
            return 0u;
    }
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((no_sanitize("enum")))
#endif
CAPTRAW_KERNEL_API captraw_status captraw_buffer_validate(
    const captraw_buffer_view *buffer) CAPTRAW_KERNEL_NOEXCEPT {
    if (buffer == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    const uint32_t bytes_per_pixel =
        captraw_pixel_format_bytes_per_pixel(buffer->format);
    if (bytes_per_pixel == 0u) {
        return CAPTRAW_ERR_UNSUPPORTED_FORMAT;
    }
    if (buffer->data == nullptr || buffer->width <= 0 || buffer->height <= 0 ||
        buffer->reserved != 0u) {
        return CAPTRAW_ERR_INVALID_BUFFER;
    }
    if (reinterpret_cast<std::uintptr_t>(buffer->data) % kFloatAlignment != 0u) {
        return CAPTRAW_ERR_INVALID_BUFFER;
    }
    if (buffer->row_stride_bytes % kFloatAlignment != 0u) {
        return CAPTRAW_ERR_INVALID_BUFFER;
    }

    const std::uint64_t width = static_cast<std::uint64_t>(buffer->width);
    const std::uint64_t height = static_cast<std::uint64_t>(buffer->height);
    const std::uint64_t row_bytes =
        width * static_cast<std::uint64_t>(bytes_per_pixel);
    if (buffer->row_stride_bytes < row_bytes) {
        return CAPTRAW_ERR_INVALID_BUFFER;
    }

    const std::uint64_t max_u64 = std::numeric_limits<std::uint64_t>::max();
    std::uint64_t last_row_offset = 0u;
    if (height > 1u) {
        if (buffer->row_stride_bytes > (max_u64 - row_bytes) / (height - 1u)) {
            return CAPTRAW_ERR_INVALID_BUFFER;
        }
        last_row_offset = (height - 1u) * buffer->row_stride_bytes;
    }
    const std::uint64_t required_bytes = last_row_offset + row_bytes;
    if (required_bytes >
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
        return CAPTRAW_ERR_INVALID_BUFFER;
    }
    if (buffer->size_bytes < required_bytes) {
        return CAPTRAW_ERR_INVALID_BUFFER;
    }
    return CAPTRAW_OK;
}

CAPTRAW_KERNEL_API captraw_status captraw_buffer_alloc(
    const captraw_allocator *allocator,
    captraw_pixel_format format,
    int32_t width,
    int32_t height,
    captraw_buffer_view *out_buffer) CAPTRAW_KERNEL_NOEXCEPT {
    if (out_buffer == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    captraw_buffer_view result = captraw_buffer_view{};
    captraw_status status = CAPTRAW_ERR_INVALID_ARGUMENT;
    if (allocator != nullptr) {
        const captraw_allocator local_allocator = *allocator;
        status = buffer_alloc_impl(local_allocator, format, width, height, result);
    }
    *out_buffer = result;
    return status;
}

CAPTRAW_KERNEL_API captraw_status captraw_buffer_free(
    const captraw_allocator *allocator,
    captraw_buffer_view *buffer) CAPTRAW_KERNEL_NOEXCEPT {
    if (buffer == nullptr || allocator == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    const captraw_allocator local_allocator = *allocator;
    if (captraw_allocator_valid(&local_allocator) == 0) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    void *const data = buffer->data;
    *buffer = captraw_buffer_view{};
    if (data == nullptr) {
        return CAPTRAW_OK;
    }
    try {
        local_allocator.free(local_allocator.user_data, data);
    } catch (...) {
        return CAPTRAW_ERR_INTERNAL;
    }
    return CAPTRAW_OK;
}

CAPTRAW_KERNEL_API captraw_status captraw_rect_intersect(
    const captraw_rect *a,
    const captraw_rect *b,
    captraw_rect *out_roi) CAPTRAW_KERNEL_NOEXCEPT {
    if (out_roi == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    captraw_rect result = captraw_internal::empty_roi();
    captraw_status status = CAPTRAW_ERR_INVALID_ARGUMENT;
    if (a != nullptr && b != nullptr) {
        const captraw_rect local_a = *a;
        const captraw_rect local_b = *b;
        if (captraw_internal::rect_is_valid(local_a) &&
            captraw_internal::rect_is_valid(local_b)) {
            status = CAPTRAW_OK;
            const std::int64_t left =
                local_a.x > local_b.x
                    ? static_cast<std::int64_t>(local_a.x)
                    : static_cast<std::int64_t>(local_b.x);
            const std::int64_t top =
                local_a.y > local_b.y
                    ? static_cast<std::int64_t>(local_a.y)
                    : static_cast<std::int64_t>(local_b.y);
            const std::int64_t a_right =
                static_cast<std::int64_t>(local_a.x) +
                static_cast<std::int64_t>(local_a.width);
            const std::int64_t b_right =
                static_cast<std::int64_t>(local_b.x) +
                static_cast<std::int64_t>(local_b.width);
            const std::int64_t right = a_right < b_right ? a_right : b_right;
            const std::int64_t a_bottom =
                static_cast<std::int64_t>(local_a.y) +
                static_cast<std::int64_t>(local_a.height);
            const std::int64_t b_bottom =
                static_cast<std::int64_t>(local_b.y) +
                static_cast<std::int64_t>(local_b.height);
            const std::int64_t bottom =
                a_bottom < b_bottom ? a_bottom : b_bottom;
            if (right > left && bottom > top) {
                result.x = static_cast<std::int32_t>(left);
                result.y = static_cast<std::int32_t>(top);
                result.width = static_cast<std::int32_t>(right - left);
                result.height = static_cast<std::int32_t>(bottom - top);
            }
        }
    }
    *out_roi = result;
    return status;
}

CAPTRAW_KERNEL_API captraw_status captraw_rect_expand_halo(
    const captraw_rect *roi,
    const captraw_halo *halo,
    captraw_rect *out_roi) CAPTRAW_KERNEL_NOEXCEPT {
    if (out_roi == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    captraw_rect result = captraw_internal::empty_roi();
    captraw_status status = CAPTRAW_ERR_INVALID_ARGUMENT;
    if (roi != nullptr && halo != nullptr) {
        const captraw_rect local_roi = *roi;
        const captraw_halo local_halo = *halo;
        if (captraw_internal::rect_is_valid(local_roi) &&
            captraw_internal::halo_is_valid(local_halo)) {
            status = CAPTRAW_OK;
            if (!captraw_internal::rect_is_empty(local_roi)) {
                const std::int64_t low = static_cast<std::int64_t>(
                    std::numeric_limits<std::int32_t>::min());
                const std::int64_t high = static_cast<std::int64_t>(
                    std::numeric_limits<std::int32_t>::max());
                const std::int64_t left =
                    static_cast<std::int64_t>(local_roi.x) -
                    static_cast<std::int64_t>(local_halo.left);
                const std::int64_t top =
                    static_cast<std::int64_t>(local_roi.y) -
                    static_cast<std::int64_t>(local_halo.top);
                const std::int64_t right =
                    static_cast<std::int64_t>(local_roi.x) +
                    static_cast<std::int64_t>(local_roi.width) +
                    static_cast<std::int64_t>(local_halo.right);
                const std::int64_t bottom =
                    static_cast<std::int64_t>(local_roi.y) +
                    static_cast<std::int64_t>(local_roi.height) +
                    static_cast<std::int64_t>(local_halo.bottom);
                const std::int64_t width =
                    static_cast<std::int64_t>(local_roi.width) +
                    static_cast<std::int64_t>(local_halo.left) +
                    static_cast<std::int64_t>(local_halo.right);
                const std::int64_t height =
                    static_cast<std::int64_t>(local_roi.height) +
                    static_cast<std::int64_t>(local_halo.top) +
                    static_cast<std::int64_t>(local_halo.bottom);
                if (left < low || top < low || right > high || bottom > high ||
                    width > high || height > high) {
                    status = CAPTRAW_ERR_INVALID_ARGUMENT;
                } else {
                    result.x = static_cast<std::int32_t>(left);
                    result.y = static_cast<std::int32_t>(top);
                    result.width = static_cast<std::int32_t>(width);
                    result.height = static_cast<std::int32_t>(height);
                }
            }
        }
    }
    *out_roi = result;
    return status;
}

CAPTRAW_KERNEL_API captraw_status captraw_rect_clip_to_bounds(
    const captraw_rect *roi,
    int32_t buffer_width,
    int32_t buffer_height,
    captraw_rect *out_roi) CAPTRAW_KERNEL_NOEXCEPT {
    if (out_roi == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    captraw_rect result = captraw_internal::empty_roi();
    captraw_status status = CAPTRAW_ERR_INVALID_ARGUMENT;
    if (roi != nullptr && buffer_width > 0 && buffer_height > 0) {
        const captraw_rect local_roi = *roi;
        if (captraw_internal::rect_is_valid(local_roi)) {
            const captraw_rect bounds = {0, 0, buffer_width, buffer_height};
            status = captraw_rect_intersect(&local_roi, &bounds, &result);
        }
    }
    *out_roi = result;
    return status;
}

CAPTRAW_KERNEL_API captraw_status captraw_roi_map_input(
    const captraw_rect *output_roi,
    const captraw_halo *halo,
    int32_t input_width,
    int32_t input_height,
    captraw_rect *out_input_roi) CAPTRAW_KERNEL_NOEXCEPT {
    if (out_input_roi == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    captraw_rect result = captraw_internal::empty_roi();
    captraw_status status = CAPTRAW_ERR_INVALID_ARGUMENT;
    if (output_roi != nullptr && halo != nullptr) {
        const captraw_rect local_output_roi = *output_roi;
        const captraw_halo local_halo = *halo;
        captraw_rect expanded = captraw_internal::empty_roi();
        status = captraw_rect_expand_halo(
            &local_output_roi, &local_halo, &expanded);
        if (status == CAPTRAW_OK) {
            status = captraw_rect_clip_to_bounds(
                &expanded, input_width, input_height, &result);
        }
    }
    *out_input_roi = result;
    return status;
}

}  // extern "C"
