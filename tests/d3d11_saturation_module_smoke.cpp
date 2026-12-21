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
int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); } } while (0)
void putFloat(std::uint8_t *p, float v) {
    std::uint32_t b = 0; std::memcpy(&b, &v, 4);
    p[0] = static_cast<std::uint8_t>(b); p[1] = static_cast<std::uint8_t>(b >> 8);
    p[2] = static_cast<std::uint8_t>(b >> 16); p[3] = static_cast<std::uint8_t>(b >> 24);
}
captraw_buffer_view view(float *data, int w, int h, std::uint64_t strideFloats,
                         captraw_pixel_format fmt = CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR) {
    captraw_buffer_view v = {};
    v.data = data; v.size_bytes = strideFloats * static_cast<std::uint64_t>(h) * sizeof(float);
    v.width = w; v.height = h; v.row_stride_bytes = strideFloats * sizeof(float);
    v.format = fmt; return v;
}
int32_t alwaysCancel(void *) { return 1; }
int32_t cancelSecond(void *data) { return ++*static_cast<int *>(data) == 2 ? 1 : 0; }
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const captraw_module_identity expected{"captraw.modules.saturation.d3d11", {1, 0, 0}};
    captraw_module_handle *h = nullptr;
    CHECK(captraw_module_load(argv[1], &expected, &h) == CAPTRAW_MODULE_LOAD_OK);
    CHECK(h != nullptr);
    if (!h) return 1;
    const captraw_module_descriptor *d = captraw_module_handle_descriptor(h);
    CHECK(d && d->manifest.backend_mask == CAPTRAW_BACKEND_FLAG_D3D11);
    CHECK(d && d->operator_count == 1u);
    const captraw_operator_descriptor &op = d->operators[0];
    CHECK(captraw_operator_descriptor_validate(&op) == CAPTRAW_OK);
    CHECK(op.backend == CAPTRAW_BACKEND_D3D11);
    CHECK(std::strcmp(op.id, "captraw.saturation") == 0);

    const int W = 17, H = 11;
    const std::uint64_t stride = 3u * W + 5u;
    std::vector<float> input(static_cast<std::size_t>(stride) * H, 777.0f);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const std::size_t base = static_cast<std::size_t>(y) * stride + x * 3u;
            const float r = static_cast<float>(((y * 31 + x * 17) % 4001) - 1000) * 16.0f;
            const float g = static_cast<float>((y * 1000 + x * 419) % 65536);
            const float b = static_cast<float>((y * 521 + x * 1301) % 65536);
            input[base] = r; input[base + 1] = g; input[base + 2] = b;
        }
    }
    std::vector<float> sentinel(static_cast<std::size_t>(stride) * H, 54321.0f);
    std::vector<float> out = sentinel;
    captraw_buffer_view inView = view(input.data(), W, H, stride);
    captraw_buffer_view outView = view(out.data(), W, H, stride);
    captraw_execute_request req = {};
    req.input = &inView; req.output = &outView;
    req.input_roi = {0, 0, W, H}; req.output_roi = {0, 0, W, H};
    std::uint8_t p8[8];
    putFloat(p8, 50.f); putFloat(p8 + 4, 20.f);
    req.params = p8; req.params_size = 8;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    std::vector<float> reference = sentinel;
    int64_t bad = 0;
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            const std::size_t base = static_cast<std::size_t>(y) * stride + x * 3u;
            float r = input[base], g = input[base + 1], b = input[base + 2];
            CHECK(captraw::sat::apply(r, g, b, captraw::sat::kSrgbDefaultLuminance,
                                      {50.f, 20.f}) == captraw::sat::Status::Ok);
            reference[base] = r; reference[base + 1] = g; reference[base + 2] = b;
            for (int c = 0; c < 3; ++c) {
                const float diff = std::fabs(out[base + c] - reference[base + c]);
                if (!std::isfinite(diff) || diff > 0.25f) ++bad;
            }
        }
    }
    CHECK(bad == 0);
    for (std::size_t i = 0; i < out.size(); ++i) {
        const bool pixel = (i / stride < static_cast<std::size_t>(H)) &&
                           ((i % stride) < static_cast<std::size_t>(W * 3));
        if (!pixel) CHECK(out[i] == sentinel[i]);
    }

    // Sub-ROI, cancelled-before-start and non-finite rejection preserve output.
    out = sentinel;
    req.input_roi = {2, 1, 11, 7}; req.output_roi = {2, 1, 11, 7};
    captraw_cancel_token token = {nullptr, &alwaysCancel};
    req.cancel = &token;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_CANCELLED);
    CHECK(out == sentinel);
    req.cancel = nullptr;
    std::vector<float> badInput = input;
    badInput[static_cast<std::size_t>(stride) + 3 * 3] =
        std::numeric_limits<float>::infinity();
    captraw_buffer_view badView = inView; badView.data = badInput.data();
    req.input = &badView;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(out == sentinel);
    req.input = &inView;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        const std::size_t base = static_cast<std::size_t>(y) * stride + x * 3u;
        const bool inside = x >= 2 && x < 13 && y >= 1 && y < 8;
        for (int c = 0; c < 3; ++c) {
            if (inside) CHECK(std::fabs(out[base + c] - reference[base + c]) <= 0.25f);
            else CHECK(out[base + c] == sentinel[base + c]);
        }
        CHECK(out[static_cast<std::size_t>(y) * stride + W * 3] == sentinel[static_cast<std::size_t>(y) * stride + W * 3]);
    }
    req.input_roi = {0, 0, W, H}; req.output_roi = {0, 0, W, H};

    // Empty params are bit-exact identity including non-finite bits.
    std::vector<float> special = input;
    special[0] = std::numeric_limits<float>::quiet_NaN();
    special[stride + 3] = std::numeric_limits<float>::infinity();
    captraw_buffer_view spView = inView; spView.data = special.data();
    out = sentinel; req.input = &spView; req.output = &outView;
    req.params = nullptr; req.params_size = 0;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    for (int y = 0; y < H; ++y) {
        for (int i = 0; i < W * 3; ++i) {
            const std::size_t at = static_cast<std::size_t>(y) * stride + i;
            CHECK(std::memcmp(&out[at], &special[at], 4) == 0);
        }
        CHECK(out[static_cast<std::size_t>(y) * stride + W * 3] ==
              sentinel[static_cast<std::size_t>(y) * stride + W * 3]);
    }

    // Explicit sRGB and custom luminance rows execute; malformed params rejected.
    std::uint8_t p20[20];
    putFloat(p20, 50.f); putFloat(p20 + 4, 20.f);
    for (int i = 0; i < 3; ++i) putFloat(p20 + 8 + i * 4, captraw::sat::kSrgbDefaultLuminance[i]);
    out = sentinel; req.input = &inView; req.params = p20; req.params_size = 20;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    std::uint8_t custom[20]; std::memcpy(custom, p20, 20);
    putFloat(custom + 8, 0.f); putFloat(custom + 12, 1.f); putFloat(custom + 16, 0.f);
    out = sentinel; req.params = custom; req.params_size = 20;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        const std::size_t base = static_cast<std::size_t>(y) * stride + x * 3u;
        float r = input[base], g = input[base + 1], b = input[base + 2];
        CHECK(captraw::sat::apply(r, g, b, {0.f, 1.f, 0.f}, {50.f, 20.f}) ==
              captraw::sat::Status::Ok);
        CHECK(std::fabs(out[base] - r) <= 0.25f &&
              std::fabs(out[base + 1] - g) <= 0.25f &&
              std::fabs(out[base + 2] - b) <= 0.25f);
    }
    std::uint8_t nanRow[20]; std::memcpy(nanRow, p20, 20);
    putFloat(nanRow + 12, std::numeric_limits<float>::quiet_NaN());
    out = sentinel; req.params = nanRow;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_INVALID_ARGUMENT && out == sentinel);
    req.params = p8; req.params_size = 4;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_INVALID_ARGUMENT && out == sentinel);

    // In-place identical view and wrong format/null request.
    std::vector<float> inplace = input;
    captraw_buffer_view ip = view(inplace.data(), W, H, stride);
    req.input = &ip; req.output = &ip; req.params = p8; req.params_size = 8;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    CHECK(inplace[0] != input[0]);
    std::vector<float> overlap(static_cast<std::size_t>(stride) * H + 3u);
    std::memcpy(overlap.data(), input.data(), input.size() * sizeof(float));
    const std::vector<float> beforeOverlap = overlap;
    captraw_buffer_view overlapIn = view(overlap.data(), W, H, stride);
    captraw_buffer_view overlapOut = view(overlap.data() + 3, W, H, stride);
    req.input = &overlapIn; req.output = &overlapOut;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(std::memcmp(overlap.data(), beforeOverlap.data(), overlap.size() * sizeof(float)) == 0);
    int cancelCalls = 0; captraw_cancel_token midToken = {&cancelCalls, &cancelSecond};
    out = sentinel; req.input = &inView; req.output = &outView; req.cancel = &midToken;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_CANCELLED && out == sentinel);
    CHECK(cancelCalls >= 2); req.cancel = nullptr;
    std::vector<float> rgba(static_cast<std::size_t>(W) * 4u * H, 1.0f);
    captraw_buffer_view wrong = view(rgba.data(), W, H, static_cast<std::uint64_t>(W) * 4u,
                                     CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR);
    req.input = &inView; req.output = &wrong;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_UNSUPPORTED_FORMAT);
    CHECK(op.execute(op.state, nullptr) == CAPTRAW_ERR_INVALID_ARGUMENT);
    captraw_module_unload(&h);
    CHECK(h == nullptr);
    // Reload after the loader-driven shutdown hook: a fresh GPU session must
    // be creatable and usable without retaining/deadlocking the old D3D11
    // device under the native unload lock.
    CHECK(captraw_module_load(argv[1], &expected, &h) == CAPTRAW_MODULE_LOAD_OK);
    CHECK(h != nullptr);
    if (h) {
        const captraw_module_descriptor *d2 = captraw_module_handle_descriptor(h);
        CHECK(d2 && d2->operator_count == 1u);
        const captraw_operator_descriptor &op2 = d2->operators[0];
        out = sentinel;
        req.input = &inView; req.output = &outView;
        req.input_roi = {0, 0, W, H}; req.output_roi = {0, 0, W, H};
        req.params = p8; req.params_size = 8; req.cancel = nullptr;
        CHECK(op2.execute(op2.state, &req) == CAPTRAW_OK);
        CHECK(out[0] != sentinel[0]);
        captraw_module_unload(&h);
        CHECK(h == nullptr);
    }
    std::printf("captraw_d3d11_saturation_module_smoke: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
