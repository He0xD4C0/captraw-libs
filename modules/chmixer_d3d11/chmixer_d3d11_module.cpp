// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
//
// D3D11 channel-mixer module. Parameter decoding and matrix construction use
// the CPU captraw_chmixer authority; the persistent D3D11 Session only applies
// the resulting finite 3x3 matrix. Layout/cancellation/overlap contracts match
// the CPU operator.
#include "captraw/d3d11.hpp"
#include "captraw/chmixer.hpp"
#include "captraw/module_loader.h"
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <vector>

namespace {
constexpr std::uint64_t kRgbBytes = 12u;
bool rect_valid(const captraw_rect& r) noexcept {
    if (r.width < 0 || r.height < 0) return false;
    const std::int64_t right = static_cast<std::int64_t>(r.x) + r.width;
    const std::int64_t bottom = static_cast<std::int64_t>(r.y) + r.height;
    const std::int64_t max = (std::numeric_limits<std::int32_t>::max)();
    return right <= max && bottom <= max;
}
bool rect_empty(const captraw_rect& r) noexcept { return r.width == 0 || r.height == 0; }
bool rect_inside(const captraw_rect& r, std::int32_t w, std::int32_t h) noexcept {
    if (!rect_valid(r) || w <= 0 || h <= 0) return false;
    if (rect_empty(r)) return true;
    return r.x >= 0 && r.y >= 0 &&
           static_cast<std::int64_t>(r.x) + r.width <= w &&
           static_cast<std::int64_t>(r.y) + r.height <= h;
}
bool rect_contains(const captraw_rect& o, const captraw_rect& i) noexcept {
    if (!rect_valid(o) || !rect_valid(i)) return false;
    if (rect_empty(i)) return true;
    if (rect_empty(o)) return false;
    return i.x >= o.x && i.y >= o.y &&
           static_cast<std::int64_t>(i.x) + i.width <=
               static_cast<std::int64_t>(o.x) + o.width &&
           static_cast<std::int64_t>(i.y) + i.height <=
               static_cast<std::int64_t>(o.y) + o.height;
}
bool identical_views(const captraw_buffer_view& a, const captraw_buffer_view& b) noexcept {
    return a.data == b.data && a.size_bytes == b.size_bytes && a.width == b.width &&
           a.height == b.height && a.row_stride_bytes == b.row_stride_bytes &&
           a.format == b.format && a.reserved == b.reserved;
}
bool overlap(const void* a, std::uint64_t as, const void* b, std::uint64_t bs) noexcept {
    const std::uint64_t max = (std::numeric_limits<std::uint64_t>::max)();
    const std::uint64_t a0 = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(a));
    const std::uint64_t b0 = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(b));
    const std::uint64_t a1 = as > max - a0 ? max : a0 + as;
    const std::uint64_t b1 = bs > max - b0 ? max : b0 + bs;
    return a0 < b1 && b0 < a1;
}
captraw_status map_roi(void*, const captraw_rect* out_roi, int32_t iw, int32_t ih,
                       captraw_halo* halo, captraw_rect* input) {
    captraw_halo h{}; captraw_rect mapped{};
    captraw_status s = CAPTRAW_ERR_INVALID_ARGUMENT;
    if (out_roi && halo && input) {
        const captraw_rect local = *out_roi;
        s = captraw_roi_map_input(&local, &h, iw, ih, &mapped);
    }
    if (halo) *halo = h;
    if (input) *input = mapped;
    return s;
}
std::int32_t read_i32(const std::uint8_t* p) noexcept {
    const std::uint32_t bits = static_cast<std::uint32_t>(p[0]) |
        (static_cast<std::uint32_t>(p[1]) << 8) |
        (static_cast<std::uint32_t>(p[2]) << 16) |
        (static_cast<std::uint32_t>(p[3]) << 24);
    std::int32_t v = 0; std::memcpy(&v, &bits, sizeof(v)); return v;
}
float read_f32(const std::uint8_t* p) noexcept {
    const std::uint32_t bits = static_cast<std::uint32_t>(read_i32(p));
    float v = 0.0f; std::memcpy(&v, &bits, sizeof(v)); return v;
}
bool parse_matrix(const void* params, std::uint64_t size,
                  captraw::chmixer::Matrix3f& matrix) noexcept {
    using namespace captraw::chmixer;
    if (size == 0u) {
        return buildChannelMixerMatrix(Matrix3f{}, ChannelMixerParams{}, matrix) ==
               ChannelMixerStatus::Ok;
    }
    if (params == nullptr) return false;
    const std::uint8_t* bytes = static_cast<const std::uint8_t*>(params);
    if (size == 40u) {
        if (read_i32(bytes) != 0) return false;
        ChannelMixerParams decoded;
        decoded.mode = ChannelMixerMode::RgbMatrix;
        for (int i = 0; i < 3; ++i) {
            decoded.red[i] = read_i32(bytes + 4 + i * 4);
            decoded.green[i] = read_i32(bytes + 16 + i * 4);
            decoded.blue[i] = read_i32(bytes + 28 + i * 4);
        }
        return buildChannelMixerMatrix(Matrix3f{}, decoded, matrix) ==
               ChannelMixerStatus::Ok;
    }
    if (size == 64u) {
        if (read_i32(bytes) != 1) return false;
        Matrix3f rgbToXyz{};
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c)
                rgbToXyz.m[r][c] = read_f32(bytes + 4 + (r * 3 + c) * 4);
        ChannelMixerParams decoded;
        decoded.mode = ChannelMixerMode::PrimariesChroma;
        for (int i = 0; i < 3; ++i) {
            decoded.hueTweak[i] = read_i32(bytes + 40 + i * 4);
            decoded.satTweak[i] = read_i32(bytes + 52 + i * 4);
        }
        return buildChannelMixerMatrix(rgbToXyz, decoded, matrix) ==
               ChannelMixerStatus::Ok;
    }
    return false;
}
captraw_status map_status(captraw::d3d11::Status s) noexcept {
    using S = captraw::d3d11::Status;
    switch (s) {
    case S::Ok: return CAPTRAW_OK;
    case S::Cancelled: return CAPTRAW_ERR_CANCELLED;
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
    captraw::d3d11::Session* session = nullptr;
    captraw_status ensure() noexcept {
        if (session) return CAPTRAW_OK;
        try {
            const auto s = captraw::d3d11::createSession(&session);
            if (s != captraw::d3d11::Status::Ok) { session = nullptr; return map_status(s); }
            return CAPTRAW_OK;
        } catch (...) { return CAPTRAW_ERR_ALLOCATION_FAILED; }
    }
};
SharedGpu*& slot() noexcept { static SharedGpu* p = nullptr; return p; }
SharedGpu* shared() noexcept {
    auto*& p = slot();
    if (!p) p = new (std::nothrow) SharedGpu();
    return p;
}
void shutdown_gpu() noexcept {
    SharedGpu*& p = slot();
    if (!p) return;
    { std::lock_guard<std::mutex> lock(p->mutex);
      captraw::d3d11::destroySession(p->session); p->session = nullptr; }
    delete p; p = nullptr;
}
std::int32_t cancel_adapter(void* token) {
    return captraw_cancel_requested(static_cast<const captraw_cancel_token*>(token));
}
captraw_status execute(void*, const captraw_execute_request* req) {
    if (req == nullptr || req->input == nullptr || req->output == nullptr)
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    const captraw_buffer_view& in = *req->input;
    captraw_buffer_view& out = *req->output;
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
    captraw::chmixer::Matrix3f matrix{};
    if (!parse_matrix(req->params, req->params_size, matrix))
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    if (rect_empty(req->output_roi) || rect_empty(req->input_roi)) return CAPTRAW_OK;
    if (!rect_contains(req->output_roi, req->input_roi)) return CAPTRAW_ERR_INVALID_ARGUMENT;
    if (overlap(in.data, in.size_bytes, out.data, out.size_bytes) && !identical_views(in, out))
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    const auto* inBase = static_cast<const std::uint8_t*>(in.data);
    auto* outBase = static_cast<std::uint8_t*>(out.data);
    const std::uint64_t ix = static_cast<std::uint64_t>(req->input_roi.x);
    const std::uint64_t iy = static_cast<std::uint64_t>(req->input_roi.y);
    const std::uint64_t ox = static_cast<std::uint64_t>(req->output_roi.x);
    const std::uint64_t oy = static_cast<std::uint64_t>(req->output_roi.y);
    const std::uint64_t cols = static_cast<std::uint64_t>(req->input_roi.width);
    const std::uint64_t rows = static_cast<std::uint64_t>(req->input_roi.height);
    try {
        const std::uint64_t pixels64 = cols * rows;
        if (pixels64 > (std::numeric_limits<std::uint32_t>::max)() ||
            pixels64 > static_cast<std::uint64_t>((std::numeric_limits<std::size_t>::max)() / 16u))
            return CAPTRAW_ERR_ALLOCATION_FAILED;
        const std::uint32_t pixels = static_cast<std::uint32_t>(pixels64);
        std::vector<float> packedIn(static_cast<std::size_t>(pixels) * 4u);
        std::vector<float> packedOut(static_cast<std::size_t>(pixels) * 4u);
        for (std::uint64_t row = 0; row < rows; ++row) {
            if (captraw_cancel_requested(req->cancel) != 0) return CAPTRAW_ERR_CANCELLED;
            const std::uint8_t* src = inBase + (iy + row) * in.row_stride_bytes + ix * kRgbBytes;
            for (std::uint64_t col = 0; col < cols; ++col) {
                float rgb[3]; std::memcpy(rgb, src + col * kRgbBytes, sizeof(rgb));
                const std::uint64_t off = (row * cols + col) * 4u;
                packedIn[off] = rgb[0]; packedIn[off + 1u] = rgb[1];
                packedIn[off + 2u] = rgb[2]; packedIn[off + 3u] = 1.0f;
            }
        }
        SharedGpu* gpu = shared();
        if (!gpu) return CAPTRAW_ERR_ALLOCATION_FAILED;
        std::lock_guard<std::mutex> lock(gpu->mutex);
        s = gpu->ensure();
        if (s != CAPTRAW_OK) return s;
        auto gs = captraw::d3d11::chmixerSession(
            gpu->session, &matrix.m[0][0], packedIn.data(), packedOut.data(),
            pixels, 0u, &cancel_adapter,
            const_cast<captraw_cancel_token*>(req->cancel));
        if (gs != captraw::d3d11::Status::Ok) {
            using S = captraw::d3d11::Status;
            const bool recoverable = gs == S::UnsupportedPlatform ||
                gs == S::Unavailable || gs == S::DeviceLost ||
                gs == S::DeviceError || gs == S::BudgetExceeded ||
                gs == S::AllocationFailed;
            if (!recoverable) return map_status(gs);
            if (gs == S::DeviceLost || gs == S::DeviceError) {
                captraw::d3d11::destroySession(gpu->session);
                gpu->session = nullptr;
            }
            bool usedGpu = false;
            const auto fallback = captraw::d3d11::chmixerRgbaf32WithFallback(
                &matrix.m[0][0], packedIn.data(), packedOut.data(), pixels,
                0u, &cancel_adapter,
                const_cast<captraw_cancel_token*>(req->cancel), &usedGpu);
            if (fallback != captraw::d3d11::Status::Ok) return map_status(fallback);
        }
        if (captraw_cancel_requested(req->cancel) != 0) return CAPTRAW_ERR_CANCELLED;
        for (std::uint64_t row = 0; row < rows; ++row) {
            std::uint8_t* dst = outBase + (oy + row) * out.row_stride_bytes + ox * kRgbBytes;
            for (std::uint64_t col = 0; col < cols; ++col) {
                const std::uint64_t off = (row * cols + col) * 4u;
                std::memcpy(dst + col * kRgbBytes, packedOut.data() + off, kRgbBytes);
            }
        }
        return CAPTRAW_OK;
    } catch (const std::bad_alloc&) { return CAPTRAW_ERR_ALLOCATION_FAILED; }
}
const captraw_operator_descriptor kOperators[] = {{
    "captraw.chmixer", {1u, 0u, 0u}, CAPTRAW_BACKEND_D3D11,
    CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR, CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR,
    &map_roi, &execute, nullptr,
}};
const captraw_module_descriptor kModule = {
    {"captraw.modules.chmixer.d3d11", {1u, 0u, 0u},
     {CAPTRAW_KERNEL_ABI_MAJOR, CAPTRAW_KERNEL_ABI_MINOR, CAPTRAW_KERNEL_ABI_PATCH},
     CAPTRAW_BACKEND_FLAG_D3D11, "GPL-3.0-or-later", "CaptRAW Contributors"},
    kOperators, 1u,
};
} // namespace
extern "C" CAPTRAW_MODULE_EXPORT const captraw_module_descriptor*
captraw_module_query_v1(void) CAPTRAW_KERNEL_NOEXCEPT { return &kModule; }
extern "C" CAPTRAW_MODULE_EXPORT void
captraw_module_shutdown_v1(void) CAPTRAW_KERNEL_NOEXCEPT { shutdown_gpu(); }
