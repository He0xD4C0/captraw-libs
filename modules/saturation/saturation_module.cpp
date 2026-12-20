// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Dynamically loadable RGB saturation/vibrance operator
// (captraw.saturation). Uses only the public kernel ABI and the
// ART-derived captraw_saturation static library; no shared mutable state.
//
// Params (little-endian IEEE float32, alignment-free):
//   0 bytes: bit-exact identity copy (input pixels including non-finite bits).
//   8 bytes: saturation%, vibrance%; luminance = kSrgbDefaultLuminance.
//   20 bytes: saturation%, vibrance%, luminance row[0..2].
//   Other lengths / NULL nonzero / non-finite values -> INVALID_ARGUMENT.
// With non-empty params all ROI RGB channels must be finite; non-finite input
// is rejected before any output write. Cancellation is polled on each
// validation row as well as each output row, so a requested cancel interrupts
// even the finite pre-scan before any write. Output is floored at 2^-16 by the
// library when settings are nonzero. Transform operates in ART 0..65535
// working scale using std::pow (see captraw/internal saturation.hpp).
#include "captraw/module_loader.h"
#include "captraw/saturation.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <utility>

namespace {
constexpr std::uint64_t kRgbBytes = 3u * sizeof(float);

bool rect_valid(const captraw_rect &r) noexcept {
    if (r.width < 0 || r.height < 0) return false;
    const std::int64_t right = static_cast<std::int64_t>(r.x) + r.width;
    const std::int64_t bottom = static_cast<std::int64_t>(r.y) + r.height;
    const std::int64_t max = std::numeric_limits<std::int32_t>::max();
    return right <= max && bottom <= max;
}
bool rect_empty(const captraw_rect &r) noexcept { return r.width == 0 || r.height == 0; }
bool rect_inside(const captraw_rect &r, std::int32_t w, std::int32_t h) noexcept {
    if (!rect_valid(r) || w <= 0 || h <= 0) return false;
    if (rect_empty(r)) return true;
    return r.x >= 0 && r.y >= 0 &&
           static_cast<std::int64_t>(r.x) + r.width <= w &&
           static_cast<std::int64_t>(r.y) + r.height <= h;
}
bool rect_contains(const captraw_rect &o, const captraw_rect &i) noexcept {
    if (!rect_valid(o) || !rect_valid(i)) return false;
    if (rect_empty(i)) return true;
    if (rect_empty(o)) return false;
    return i.x >= o.x && i.y >= o.y &&
           static_cast<std::int64_t>(i.x) + i.width <=
               static_cast<std::int64_t>(o.x) + o.width &&
           static_cast<std::int64_t>(i.y) + i.height <=
               static_cast<std::int64_t>(o.y) + o.height;
}
bool identical_views(const captraw_buffer_view &a,
                     const captraw_buffer_view &b) noexcept {
    return a.data == b.data && a.size_bytes == b.size_bytes &&
           a.width == b.width && a.height == b.height &&
           a.row_stride_bytes == b.row_stride_bytes && a.format == b.format &&
           a.reserved == b.reserved;
}
bool overlap(const void *a, std::uint64_t as, const void *b,
             std::uint64_t bs) noexcept {
    const std::uint64_t max = (std::numeric_limits<std::uint64_t>::max)();
    const std::uint64_t a0 = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(a));
    const std::uint64_t b0 = static_cast<std::uint64_t>(
        reinterpret_cast<std::uintptr_t>(b));
    const std::uint64_t a1 = as > max - a0 ? max : a0 + as;
    const std::uint64_t b1 = bs > max - b0 ? max : b0 + bs;
    return a0 < b1 && b0 < a1;
}
captraw_status map_roi(void *, const captraw_rect *out_roi, int32_t iw,
                       int32_t ih, captraw_halo *out_halo,
                       captraw_rect *out_input) {
    captraw_halo halo{0, 0, 0, 0};
    captraw_rect mapped{0, 0, 0, 0};
    captraw_status s = CAPTRAW_ERR_INVALID_ARGUMENT;
    if (out_roi && out_halo && out_input) {
        const captraw_rect local = *out_roi;
        s = captraw_roi_map_input(&local, &halo, iw, ih, &mapped);
    }
    if (out_halo) *out_halo = halo;
    if (out_input) *out_input = mapped;
    return s;
}
float read_le(const std::uint8_t *p) noexcept {
    const std::uint32_t bits = static_cast<std::uint32_t>(p[0]) |
        (static_cast<std::uint32_t>(p[1]) << 8) |
        (static_cast<std::uint32_t>(p[2]) << 16) |
        (static_cast<std::uint32_t>(p[3]) << 24);
    float value = 0.f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}
struct Decoded {
    bool identity = false;
    captraw::sat::Settings settings;
    std::array<float, 3> row = captraw::sat::kSrgbDefaultLuminance;
};
bool decode(const void *params, std::uint64_t size, Decoded &out) noexcept {
    if (size == 0u) {
        out.identity = true;
        return true;
    }
    if (params == nullptr || (size != 8u && size != 20u)) return false;
    const auto *p = static_cast<const std::uint8_t *>(params);
    out.identity = false;
    out.settings.saturation = read_le(p);
    out.settings.vibrance = read_le(p + 4);
    if (!std::isfinite(out.settings.saturation) ||
        !std::isfinite(out.settings.vibrance)) return false;
    if (size == 20u) {
        for (std::size_t i = 0; i < 3u; ++i) {
            out.row[i] = read_le(p + 8 + i * 4u);
            if (!std::isfinite(out.row[i])) return false;
        }
    }
    return true;
}

captraw_status sat_execute(void *, const captraw_execute_request *req) {
    if (req == nullptr || req->input == nullptr || req->output == nullptr)
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    const captraw_buffer_view &in = *req->input;
    captraw_buffer_view &out = *req->output;
    captraw_status s = captraw_buffer_validate(&in);
    if (s != CAPTRAW_OK) return s;
    s = captraw_buffer_validate(&out);
    if (s != CAPTRAW_OK) return s;
    if (in.format != CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR ||
        out.format != CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR)
        return CAPTRAW_ERR_UNSUPPORTED_FORMAT;
    if (!rect_valid(req->output_roi) || !rect_valid(req->input_roi) ||
        req->input_halo.left || req->input_halo.top ||
        req->input_halo.right || req->input_halo.bottom)
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    if (!rect_inside(req->output_roi, out.width, out.height) ||
        !rect_inside(req->input_roi, in.width, in.height))
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    Decoded decoded;
    if (!decode(req->params, req->params_size, decoded))
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    if (rect_empty(req->output_roi) || rect_empty(req->input_roi))
        return CAPTRAW_OK;
    if (!rect_contains(req->output_roi, req->input_roi))
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    if (overlap(in.data, in.size_bytes, out.data, out.size_bytes) &&
        !identical_views(in, out))
        return CAPTRAW_ERR_INVALID_ARGUMENT;

    const auto *inBase = static_cast<const std::uint8_t *>(in.data);
    auto *outBase = static_cast<std::uint8_t *>(out.data);
    const std::uint64_t ix = static_cast<std::uint64_t>(req->input_roi.x);
    const std::uint64_t iy = static_cast<std::uint64_t>(req->input_roi.y);
    const std::uint64_t ox = static_cast<std::uint64_t>(req->output_roi.x);
    const std::uint64_t oy = static_cast<std::uint64_t>(req->output_roi.y);
    const std::uint64_t cols = static_cast<std::uint64_t>(req->input_roi.width);
    const std::uint64_t rows = static_cast<std::uint64_t>(req->input_roi.height);
    // Non-empty parameters reject non-finite ROI input before any write.
    if (!decoded.identity) {
        for (std::uint64_t row = 0; row < rows; ++row) {
            if (captraw_cancel_requested(req->cancel) != 0)
                return CAPTRAW_ERR_CANCELLED;
            const std::uint8_t *p = inBase + (iy + row) * in.row_stride_bytes +
                                    ix * kRgbBytes;
            for (std::uint64_t col = 0; col < cols; ++col) {
                float v[3];
                std::memcpy(v, p + col * kRgbBytes, sizeof(v));
                if (!std::isfinite(v[0]) || !std::isfinite(v[1]) ||
                    !std::isfinite(v[2]))
                    return CAPTRAW_ERR_INVALID_ARGUMENT;
            }
        }
    }
    for (std::uint64_t row = 0; row < rows; ++row) {
        if (captraw_cancel_requested(req->cancel) != 0)
            return CAPTRAW_ERR_CANCELLED;
        const std::uint8_t *inRow =
            inBase + (iy + row) * in.row_stride_bytes + ix * kRgbBytes;
        std::uint8_t *outRow =
            outBase + (oy + row) * out.row_stride_bytes + ox * kRgbBytes;
        for (std::uint64_t col = 0; col < cols; ++col) {
            const std::uint64_t off = col * kRgbBytes;
            if (decoded.identity) {
                std::memcpy(outRow + off, inRow + off, kRgbBytes);
                continue;
            }
            float px[3];
            std::memcpy(px, inRow + off, sizeof(px));
            if (captraw::sat::apply(px[0], px[1], px[2], decoded.row,
                                    decoded.settings) !=
                captraw::sat::Status::Ok)
                return CAPTRAW_ERR_INVALID_ARGUMENT;
            std::memcpy(outRow + off, px, sizeof(px));
        }
    }
    return CAPTRAW_OK;
}

const captraw_operator_descriptor kOperators[] = {{
    "captraw.saturation",
    {1u, 0u, 0u},
    CAPTRAW_BACKEND_CPU,
    CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
    CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
    &map_roi,
    &sat_execute,
    nullptr,
}};
const captraw_module_descriptor kModule = {
    {"captraw.modules.saturation", {1u, 0u, 0u},
     {CAPTRAW_KERNEL_ABI_MAJOR, CAPTRAW_KERNEL_ABI_MINOR,
      CAPTRAW_KERNEL_ABI_PATCH},
     CAPTRAW_BACKEND_FLAG_CPU, "GPL-3.0-or-later", "CaptRAW Contributors"},
    kOperators, 1u,
};
} // namespace

extern "C" CAPTRAW_MODULE_EXPORT const captraw_module_descriptor *
captraw_module_query_v1(void) CAPTRAW_KERNEL_NOEXCEPT {
    return &kModule;
}
