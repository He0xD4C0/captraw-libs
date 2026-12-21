// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_SRC_INTERNAL_HPP
#define CAPTRAW_SRC_INTERNAL_HPP

#include "captraw/abi.h"
#include "captraw/buffer.h"
#include "captraw/module.h"

#include <cstddef>
#include <cstdint>
#include <limits>

namespace captraw_internal {

inline captraw_rect empty_roi() noexcept {
    captraw_rect roi = {0, 0, 0, 0};
    return roi;
}

inline captraw_halo empty_halo() noexcept {
    captraw_halo halo = {0, 0, 0, 0};
    return halo;
}

inline bool rect_is_valid(const captraw_rect &roi) noexcept {
    if (roi.width < 0 || roi.height < 0) {
        return false;
    }
    const std::int64_t right =
        static_cast<std::int64_t>(roi.x) + static_cast<std::int64_t>(roi.width);
    const std::int64_t bottom =
        static_cast<std::int64_t>(roi.y) + static_cast<std::int64_t>(roi.height);
    const std::int64_t maximum =
        static_cast<std::int64_t>(std::numeric_limits<std::int32_t>::max());
    return right <= maximum && bottom <= maximum;
}

inline bool rect_is_empty(const captraw_rect &roi) noexcept {
    return roi.width == 0 || roi.height == 0;
}

inline bool rects_equal(const captraw_rect &a, const captraw_rect &b) noexcept {
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

inline bool halo_is_valid(const captraw_halo &halo) noexcept {
    return halo.left >= 0 && halo.top >= 0 && halo.right >= 0 && halo.bottom >= 0;
}

inline bool rect_inside_bounds(
    const captraw_rect &roi, std::int32_t bounds_width, std::int32_t bounds_height) noexcept {
    if (!rect_is_valid(roi) || bounds_width <= 0 || bounds_height <= 0) {
        return false;
    }
    if (rect_is_empty(roi)) {
        return true;
    }
    return roi.x >= 0 && roi.y >= 0 &&
           static_cast<std::int64_t>(roi.x) + static_cast<std::int64_t>(roi.width) <=
               static_cast<std::int64_t>(bounds_width) &&
           static_cast<std::int64_t>(roi.y) + static_cast<std::int64_t>(roi.height) <=
               static_cast<std::int64_t>(bounds_height);
}

inline bool rect_contains(const captraw_rect &outer, const captraw_rect &inner) noexcept {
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
           static_cast<std::int64_t>(inner.x) + inner.width <=
               static_cast<std::int64_t>(outer.x) + outer.width &&
           static_cast<std::int64_t>(inner.y) + inner.height <=
               static_cast<std::int64_t>(outer.y) + outer.height;
}

inline bool pixel_format_is_known(captraw_pixel_format format) noexcept {
    return format == CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR ||
           format == CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR;
}

inline bool backend_is_known(captraw_backend backend) noexcept {
    return backend == CAPTRAW_BACKEND_CPU || backend == CAPTRAW_BACKEND_VULKAN ||
           backend == CAPTRAW_BACKEND_D3D11;
}

inline bool status_is_known(captraw_status status) noexcept {
    const int value = static_cast<int>(status);
    return value >= static_cast<int>(CAPTRAW_OK) &&
           value <= static_cast<int>(CAPTRAW_ERR_INTERNAL);
}

inline captraw_status normalize_callback_status(captraw_status status) noexcept {
    return status_is_known(status) ? status : CAPTRAW_ERR_INTERNAL;
}

/* ABI identifier: 1..127 ASCII bytes from [A-Za-z0-9._:-]. */
inline bool id_is_valid(const char *id) noexcept {
    if (id == nullptr) {
        return false;
    }
    std::size_t length = 0;
    for (const char *cursor = id; *cursor != '\0'; ++cursor) {
        ++length;
        if (length > 127) {
            return false;
        }
        const unsigned char value = static_cast<unsigned char>(*cursor);
        const bool allowed =
            (value >= static_cast<unsigned char>('A') &&
             value <= static_cast<unsigned char>('Z')) ||
            (value >= static_cast<unsigned char>('a') &&
             value <= static_cast<unsigned char>('z')) ||
            (value >= static_cast<unsigned char>('0') &&
             value <= static_cast<unsigned char>('9')) ||
            value == static_cast<unsigned char>('.') ||
            value == static_cast<unsigned char>('_') ||
            value == static_cast<unsigned char>('-') ||
            value == static_cast<unsigned char>(':');
        if (!allowed) {
            return false;
        }
    }
    return length > 0;
}

}  // namespace captraw_internal

#endif /* CAPTRAW_SRC_INTERNAL_HPP */
