// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/kernel.h"
#include "captraw/saturation.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace {
int checks = 0;
int failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)

void putFloat(std::uint8_t *p, float v) {
    std::uint32_t b = 0;
    std::memcpy(&b, &v, 4);
    p[0] = static_cast<std::uint8_t>(b); p[1] = static_cast<std::uint8_t>(b >> 8);
    p[2] = static_cast<std::uint8_t>(b >> 16); p[3] = static_cast<std::uint8_t>(b >> 24);
}
captraw_buffer_view view(float *data, int w, int h, std::uint64_t stride, captraw_pixel_format fmt = CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR) {
    captraw_buffer_view v = {};
    v.data = data; v.size_bytes = stride * static_cast<std::uint64_t>(h) * sizeof(float);
    v.width = w; v.height = h; v.row_stride_bytes = stride * sizeof(float); v.format = fmt;
    return v;
}
int32_t cancelled(void *) { return 1; }
struct CancelProbe {
    int calls = 0;
    int cancelAt = 0;
};
int32_t cancelAtCall(void *data) {
    auto *probe = static_cast<CancelProbe *>(data);
    ++probe->calls;
    return probe->cancelAt != 0 && probe->calls >= probe->cancelAt ? 1 : 0;
}
}

int main(int argc, char **argv) {
    if (argc != 2) { std::fprintf(stderr, "usage: module_path\n"); return 2; }
    const captraw_module_identity expected{"captraw.modules.saturation", {1, 0, 0}};
    captraw_module_identity wrong = expected;
    wrong.id = "captraw.modules.other";
    captraw_module_handle *h = nullptr;
    CHECK(captraw_module_load(argv[1], &wrong, &h) == CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(h == nullptr);
    CHECK(captraw_module_load(argv[1], &expected, &h) == CAPTRAW_MODULE_LOAD_OK);
    CHECK(h != nullptr);
    if (!h) return 1;
    const captraw_module_descriptor *d = captraw_module_handle_descriptor(h);
    CHECK(d && d->operator_count == 1u && d->operators != nullptr);
    CHECK(std::strcmp(d->manifest.id, "captraw.modules.saturation") == 0);
    CHECK(d->manifest.abi_version.major == CAPTRAW_KERNEL_ABI_MAJOR);
    const captraw_operator_descriptor &op = d->operators[0];
    CHECK(captraw_operator_descriptor_validate(&op) == CAPTRAW_OK);
    CHECK(std::strcmp(op.id, "captraw.saturation") == 0);
    CHECK(op.backend == CAPTRAW_BACKEND_CPU);

    // 2x2 pixels with stride 8 floats per row: 2 padding floats per row.
    const int W = 2, H = 2, stride = 8;
    std::vector<float> input(static_cast<std::size_t>(stride) * H, 777.0f);
    const float pixels[2][2][3] = {
        {{13107.f, 26214.f, 39321.f}, {0.f, 0.f, 1.f}},
        {{-5.f, -5.f, 15.f}, {65535.f, 32768.f, 0.f}},
    };
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            for (int c = 0; c < 3; ++c)
                input[static_cast<std::size_t>(y) * stride + x * 3 + c] = pixels[y][x][c];
    const captraw_rect full{0, 0, W, H};
    captraw_buffer_view inView = view(input.data(), W, H, stride);
    std::vector<float> out(static_cast<std::size_t>(stride) * H, 54321.0f);
    const std::vector<float> sentinel = out;
    captraw_buffer_view outView = view(out.data(), W, H, stride);
    captraw_execute_request req = {};
    req.input = &inView; req.output = &outView;
    req.output_roi = full; req.input_roi = full;

    // Empty params: bit-exact identity, including a NaN and infinities.
    std::vector<float> special = input;
    special[0] = std::numeric_limits<float>::quiet_NaN();
    special[4] = std::numeric_limits<float>::infinity();
    captraw_buffer_view spView = view(special.data(), W, H, stride);
    req.input = &spView;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W * 3; ++x) {
            const std::size_t i = static_cast<std::size_t>(y) * stride + x;
            CHECK(std::memcmp(&special[i], &out[i], 4) == 0);
        }
        const std::size_t pad = static_cast<std::size_t>(y) * stride + W * 3;
        CHECK(out[pad] == 54321.0f && out[pad + 1] == 54321.0f);
    }
    // Non-empty params reject non-finite pixels without writes.
    std::uint8_t p8[8]; putFloat(p8, 50.f); putFloat(p8 + 4, 0.f);
    out = sentinel; req.input = &spView; req.params = p8; req.params_size = 8;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(out == sentinel);

    // Saturation/vibrance with default sRGB row; padding and sentinel outside ROI untouched.
    out = sentinel; req.input = &inView;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            float r = pixels[y][x][0], g = pixels[y][x][1], b = pixels[y][x][2];
            CHECK(captraw::sat::apply(r, g, b, captraw::sat::kSrgbDefaultLuminance, {50.f, 0.f}) == captraw::sat::Status::Ok);
            const std::size_t base = static_cast<std::size_t>(y) * stride + x * 3;
            CHECK(out[base] == r && out[base + 1] == g && out[base + 2] == b);
        }
        const std::size_t pad = static_cast<std::size_t>(y) * stride + W * 3;
        CHECK(out[pad] == 54321.0f && out[pad + 1] == 54321.0f);
    }
    // 20-byte params with explicit luminance row {0,1,0}, saturation -100 -> gray at G.
    std::uint8_t p20[20]; putFloat(p20, -100.f); putFloat(p20 + 4, 0.f);
    putFloat(p20 + 8, 0.f); putFloat(p20 + 12, 1.f); putFloat(p20 + 16, 0.f);
    req.params = p20; req.params_size = 20;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            const std::size_t base = static_cast<std::size_t>(y) * stride + x * 3;
            const float expect = std::max(pixels[y][x][1], 1.f / 65536.f);
            CHECK(std::fabs(out[base] - expect) < 0.001f && out[base + 1] == out[base] && out[base + 2] == out[base]);
        }
    // Malformed payloads or non-finite parameters leave output untouched.
    for (std::uint64_t size : {1u, 4u, 7u, 12u, 19u, 21u}) {
        out = sentinel; req.params = p20; req.params_size = size;
        CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_INVALID_ARGUMENT);
        CHECK(out == sentinel);
    }
    std::uint8_t bad8[8]; putFloat(bad8, std::numeric_limits<float>::quiet_NaN()); putFloat(bad8 + 4, 0.f);
    out = sentinel; req.params = bad8; req.params_size = 8;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(out == sentinel);
    req.params = nullptr; req.params_size = 8;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(out == sentinel);

    // Cancellation is polled before the first row and preserves output.
    out = sentinel; req.params = p8; req.params_size = 8;
    captraw_cancel_token token = {nullptr, &cancelled};
    req.cancel = &token;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_CANCELLED);
    CHECK(out == sentinel);
    req.cancel = nullptr;
    // Non-empty params also poll during the finite validation rows.
    for (int cancelAt : {1, 2, 3}) {
        out = sentinel;
        CancelProbe probe{0, cancelAt};
        captraw_cancel_token early = {&probe, &cancelAtCall};
        req.cancel = &early;
        CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_CANCELLED);
        CHECK(probe.calls == cancelAt);
        CHECK(out == sentinel);
    }
    // Validation rows (2) succeed; row 0 is written, then row 1 cancels.
    out = sentinel;
    CancelProbe late{0, 4};
    captraw_cancel_token later = {&late, &cancelAtCall};
    req.cancel = &later;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_CANCELLED);
    CHECK(late.calls == 4);
    for (int x = 0; x < W * 3; ++x)
        CHECK(out[x] != sentinel[x]);
    CHECK(out[6] == 54321.0f && out[7] == 54321.0f);
    for (std::size_t i = stride; i < out.size(); ++i)
        CHECK(out[i] == sentinel[i]);
    req.cancel = nullptr;
    // In-place identical views are allowed.
    std::vector<float> inplace = input;
    captraw_buffer_view ip = view(inplace.data(), W, H, stride);
    req.input = &ip; req.output = &ip;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    CHECK(inplace[0] != input[0]);
    // Wrong format and null request are rejected.
    std::vector<float> rgba(16, 1.f);
    captraw_buffer_view wrongFmt = view(rgba.data(), 2, 2, 8, CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR);
    req.input = &inView; req.output = &wrongFmt;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_UNSUPPORTED_FORMAT);
    CHECK(op.execute(op.state, nullptr) == CAPTRAW_ERR_INVALID_ARGUMENT);
    captraw_module_unload(&h);
    CHECK(h == nullptr);
    std::printf("captraw_saturation_module_smoke: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
