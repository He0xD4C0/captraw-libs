// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// Dynamically loadable D3D11 saturation/vibrance operator backend. The
// public operator id remains captraw.saturation with backend D3D11. Params
// follow the CPU module's 0/8/20-byte encoding, except that the D3D11 shader
// only implements captraw::sat::kSrgbDefaultLuminance: a 20-byte row is
// accepted only when it is bit-equal to that default; custom rows are rejected.
// A persistent D3D11 session is created lazily and serialized by a mutex.
// Packaging is done before GPU submission; output is written only after a
// successful, non-cancelled completion so errors/cancel do not write partial.
#include "captraw/d3d11.hpp"
#include "captraw/module_loader.h"
#include "captraw/saturation.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

namespace {
constexpr std::uint64_t kRgbBytes = 3u * sizeof(float);
bool rect_valid(const captraw_rect &r) noexcept {
    if (r.width < 0 || r.height < 0) return false;
    const std::int64_t right = static_cast<std::int64_t>(r.x) + r.width;
    const std::int64_t bottom = static_cast<std::int64_t>(r.y) + r.height;
    const std::int64_t max = (std::numeric_limits<std::int32_t>::max)();
    return right <= max && bottom <= max;
}
bool rect_empty(const captraw_rect &r) noexcept {
    return r.width == 0 || r.height == 0;
}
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
    const std::uint64_t a0 =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(a));
    const std::uint64_t b0 =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(b));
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
        std::array<float, 3> row{};
        for (std::size_t i = 0; i < 3u; ++i) {
            row[i] = read_le(p + 8 + i * 4u);
            if (!std::isfinite(row[i])) return false;
        }
        if (row != captraw::sat::kSrgbDefaultLuminance) return false;
    }
    return true;
}
captraw_status map_status(captraw::d3d11::Status s) noexcept {
    using S = captraw::d3d11::Status;
    switch (s) {
    case S::Ok: return CAPTRAW_OK;
    case S::Cancelled: return CAPTRAW_ERR_CANCELLED;
    case S::Timeout: return CAPTRAW_ERR_INTERNAL;
    case S::BudgetExceeded:
    case S::AllocationFailed: return CAPTRAW_ERR_ALLOCATION_FAILED;
    case S::InvalidArgument: return CAPTRAW_ERR_INVALID_ARGUMENT;
    case S::UnsupportedPlatform:
    case S::Unavailable: return CAPTRAW_ERR_UNSUPPORTED_BACKEND;
    default: return CAPTRAW_ERR_INTERNAL;
    }
}
struct SharedGpu {
    std::mutex mutex;
    captraw::d3d11::Session *session = nullptr;
    captraw_status ensure() noexcept {
        if (session != nullptr) return CAPTRAW_OK;
        try {
            const auto s = captraw::d3d11::createSession(&session);
            if (s != captraw::d3d11::Status::Ok) {
                session = nullptr;
                return map_status(s);
            }
            return CAPTRAW_OK;
        } catch (...) {
            return CAPTRAW_ERR_ALLOCATION_FAILED;
        }
    }
};
SharedGpu *&shared_gpu_slot() noexcept {
    static SharedGpu *state = nullptr;
    return state;
}
SharedGpu *shared_gpu() noexcept {
    // Heap state is never destroyed from a static destructor: doing that from
    // FreeLibrary's loader lock can deadlock in D3D11 COM teardown. The
    // exported captraw_module_shutdown_v1 destroys/releases it before the
    // loader calls FreeLibrary. A caller bypassing captraw_module_unload
    // safely retains one session until process teardown.
    SharedGpu *&state = shared_gpu_slot();
    if (state == nullptr) state = new (std::nothrow) SharedGpu();
    return state;
}
void shutdown_gpu() noexcept {
    SharedGpu *&state = shared_gpu_slot();
    if (state == nullptr) return;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        captraw::d3d11::destroySession(state->session);
        state->session = nullptr;
    }
    delete state;
    state = nullptr;
}
std::int32_t cancel_adapter(void *token) {
    return captraw_cancel_requested(
        static_cast<const captraw_cancel_token *>(token));
}

captraw_status d3d_execute(void *, const captraw_execute_request *req) {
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
    try {
        if (decoded.identity) {
            const std::uint64_t rowBytes = cols * kRgbBytes;
            std::vector<std::uint8_t> packed(
                static_cast<std::size_t>(rowBytes * rows));
            for (std::uint64_t row = 0; row < rows; ++row) {
                if (captraw_cancel_requested(req->cancel) != 0)
                    return CAPTRAW_ERR_CANCELLED;
                const std::uint8_t *src = inBase +
                    (iy + row) * in.row_stride_bytes + ix * kRgbBytes;
                std::memcpy(packed.data() + row * rowBytes, src,
                            static_cast<std::size_t>(rowBytes));
            }
            for (std::uint64_t row = 0; row < rows; ++row) {
                std::uint8_t *dst = outBase +
                    (oy + row) * out.row_stride_bytes + ox * kRgbBytes;
                std::memcpy(dst, packed.data() + row * rowBytes,
                            static_cast<std::size_t>(rowBytes));
            }
            return CAPTRAW_OK;
        }
        const std::uint64_t pixels64 = cols * rows;
        if (pixels64 > (std::numeric_limits<std::uint32_t>::max)() ||
            pixels64 > static_cast<std::uint64_t>(
                (std::numeric_limits<std::size_t>::max)() / 16u))
            return CAPTRAW_ERR_ALLOCATION_FAILED;
        const std::uint32_t pixels = static_cast<std::uint32_t>(pixels64);
        std::vector<float> packedIn(static_cast<std::size_t>(pixels) * 4u);
        std::vector<float> packedOut(static_cast<std::size_t>(pixels) * 4u);
        for (std::uint64_t row = 0; row < rows; ++row) {
            if (captraw_cancel_requested(req->cancel) != 0)
                return CAPTRAW_ERR_CANCELLED;
            const std::uint8_t *src = inBase +
                (iy + row) * in.row_stride_bytes + ix * kRgbBytes;
            for (std::uint64_t col = 0; col < cols; ++col) {
                float rgb[3];
                std::memcpy(rgb, src + col * kRgbBytes, sizeof(rgb));
                if (!std::isfinite(rgb[0]) || !std::isfinite(rgb[1]) ||
                    !std::isfinite(rgb[2]))
                    return CAPTRAW_ERR_INVALID_ARGUMENT;
                const std::uint64_t off = (row * cols + col) * 4u;
                packedIn[off] = rgb[0];
                packedIn[off + 1u] = rgb[1];
                packedIn[off + 2u] = rgb[2];
                packedIn[off + 3u] = 1.0f;
            }
        }
        SharedGpu *gpu = shared_gpu();
        if (gpu == nullptr) return CAPTRAW_ERR_ALLOCATION_FAILED;
        std::lock_guard<std::mutex> lock(gpu->mutex);
        s = gpu->ensure();
        if (s != CAPTRAW_OK) return s;
        const auto gs = captraw::d3d11::saturationSession(
            gpu->session, packedIn.data(), packedOut.data(), pixels,
            decoded.settings, 0u, &cancel_adapter,
            const_cast<captraw_cancel_token *>(req->cancel));
        if (gs != captraw::d3d11::Status::Ok) return map_status(gs);
        if (captraw_cancel_requested(req->cancel) != 0)
            return CAPTRAW_ERR_CANCELLED;
        for (std::uint64_t row = 0; row < rows; ++row) {
            std::uint8_t *dst = outBase +
                (oy + row) * out.row_stride_bytes + ox * kRgbBytes;
            for (std::uint64_t col = 0; col < cols; ++col) {
                const std::uint64_t off = (row * cols + col) * 4u;
                std::memcpy(dst + col * kRgbBytes, packedOut.data() + off,
                            kRgbBytes);
            }
        }
        return CAPTRAW_OK;
    } catch (const std::bad_alloc &) {
        return CAPTRAW_ERR_ALLOCATION_FAILED;
    }
}

const captraw_operator_descriptor kOperators[] = {{
    "captraw.saturation",
    {1u, 0u, 0u},
    CAPTRAW_BACKEND_D3D11,
    CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
    CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
    &map_roi,
    &d3d_execute,
    nullptr,
}};
const captraw_module_descriptor kModule = {
    {"captraw.modules.saturation.d3d11", {1u, 0u, 0u},
     {CAPTRAW_KERNEL_ABI_MAJOR, CAPTRAW_KERNEL_ABI_MINOR,
      CAPTRAW_KERNEL_ABI_PATCH},
     CAPTRAW_BACKEND_FLAG_D3D11, "GPL-3.0-or-later",
     "CaptRAW Contributors"},
    kOperators, 1u,
};
} // namespace

extern "C" CAPTRAW_MODULE_EXPORT const captraw_module_descriptor *
captraw_module_query_v1(void) CAPTRAW_KERNEL_NOEXCEPT {
    return &kModule;
}

extern "C" CAPTRAW_MODULE_EXPORT void
captraw_module_shutdown_v1(void) CAPTRAW_KERNEL_NOEXCEPT {
    shutdown_gpu();
}
