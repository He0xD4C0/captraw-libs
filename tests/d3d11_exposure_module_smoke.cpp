// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/kernel.h"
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
captraw_buffer_view view(float *data, int w, int h, std::uint64_t stride,
                         captraw_pixel_format fmt = CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR) {
    captraw_buffer_view v = {};
    v.data = data; v.size_bytes = stride * static_cast<std::uint64_t>(h) * sizeof(float);
    v.width = w; v.height = h; v.row_stride_bytes = stride * sizeof(float); v.format = fmt;
    return v;
}
int32_t cancelNow(void *) { return 1; }
int32_t cancelSecond(void *data) { return ++*static_cast<int *>(data) == 2 ? 1 : 0; }
bool closeTo(float got, float want, double toleranceScale) {
    const double tolerance = toleranceScale * std::numeric_limits<float>::epsilon() *
        std::fabs(static_cast<double>(want));
    return std::fabs(static_cast<double>(got) - static_cast<double>(want)) <= tolerance;
}
}

int main(int argc, char **argv) {
    if (argc != 2) return 2;
    const captraw_module_identity expected{"captraw.modules.exposure.d3d11", {1, 0, 0}};
    captraw_module_handle *h = nullptr;
    CHECK(captraw_module_load(argv[1], &expected, &h) == CAPTRAW_MODULE_LOAD_OK && h);
    if (!h) return 1;
    const captraw_module_descriptor *d = captraw_module_handle_descriptor(h);
    CHECK(d && d->manifest.backend_mask == CAPTRAW_BACKEND_FLAG_D3D11);
    const captraw_operator_descriptor &op = d->operators[0];
    CHECK(captraw_operator_descriptor_validate(&op) == CAPTRAW_OK);
    CHECK(op.backend == CAPTRAW_BACKEND_D3D11);
    CHECK(std::strcmp(op.id, "captraw.exposure") == 0);

    const int W = 17, H = 11;
    const std::uint64_t stride = 3u * W + 5u;
    std::vector<float> input(static_cast<std::size_t>(stride) * H, 777.0f);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        const std::size_t base = static_cast<std::size_t>(y) * stride + x * 3u;
        input[base] = (static_cast<float>((y * 31 + x * 17) % 2001) - 1000.0f) * 0.25f;
        input[base + 1] = static_cast<float>((y * 1000 + x * 419) % 65536) * 0.01f - 2.0f;
        input[base + 2] = static_cast<float>((y * 521 + x * 1301) % 65536) * 0.1f;
    }
    const std::vector<float> sentinel(static_cast<std::size_t>(stride) * H, 54321.0f);
    std::vector<float> out = sentinel;
    captraw_buffer_view inView = view(input.data(), W, H, stride);
    captraw_buffer_view outView = view(out.data(), W, H, stride);
    captraw_execute_request req = {};
    req.input = &inView; req.output = &outView;
    req.input_roi = {0, 0, W, H}; req.output_roi = {0, 0, W, H};
    std::uint8_t p4[4]; putFloat(p4, 2.0f);
    req.params = p4; req.params_size = 4;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        const std::size_t base = static_cast<std::size_t>(y) * stride + x * 3u;
        for (int c = 0; c < 3; ++c) {
            const float want = std::ldexp(input[base + c], 2);
            CHECK(out[base + c] == want && std::signbit(out[base + c]) == std::signbit(want));
        }
    }
    for (int y = 0; y < H; ++y) for (std::uint64_t x = 3u * W; x < stride; ++x)
        CHECK(out[static_cast<std::size_t>(y) * stride + x] == sentinel[static_cast<std::size_t>(y) * stride + x]);

    putFloat(p4, -1.5f);
    out = sentinel;
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    const double factor = std::exp2(-1.5);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        const std::size_t base = static_cast<std::size_t>(y) * stride + x * 3u;
        for (int c = 0; c < 3; ++c) {
            const float want = static_cast<float>(static_cast<double>(input[base + c]) * factor);
            CHECK(closeTo(out[base + c], want, 8.0));
        }
    }

    // Sub-ROI and in-place exact integer EV.
    putFloat(p4, -2.0f);
    out = sentinel; req.input_roi = {2, 1, 11, 7}; req.output_roi = {2, 1, 11, 7};
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x) {
        const std::size_t base = static_cast<std::size_t>(y) * stride + x * 3u;
        const bool inside = x >= 2 && x < 13 && y >= 1 && y < 8;
        for (int c = 0; c < 3; ++c) {
            if (inside) CHECK(out[base + c] == input[base + c] * 0.25f);
            else CHECK(out[base + c] == sentinel[base + c]);
        }
    }
    req.input_roi = {0, 0, W, H}; req.output_roi = {0, 0, W, H};
    std::vector<float> inplace = input;
    captraw_buffer_view ip = view(inplace.data(), W, H, stride);
    req.input = &ip; req.output = &ip; putFloat(p4, 1.0f);
    CHECK(op.execute(op.state, &req) == CAPTRAW_OK);
    CHECK(inplace[0] == input[0] * 2.0f);
    std::vector<float> overlap(static_cast<std::size_t>(stride) * H + 3u);
    std::memcpy(overlap.data(), input.data(), input.size() * sizeof(float));
    const std::vector<float> beforeOverlap = overlap;
    captraw_buffer_view overlapInput = view(overlap.data(), W, H, stride);
    captraw_buffer_view overlapView = view(overlap.data() + 3, W, H, stride);
    req.input = &overlapInput; req.output = &overlapView; putFloat(p4, 2.0f);
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(std::memcmp(overlap.data(), beforeOverlap.data(), overlap.size() * sizeof(float)) == 0);

    // Empty params are bit-exact identity including non-finite values.
    std::vector<float> special = input;
    special[0] = std::numeric_limits<float>::quiet_NaN();
    special[stride + 3] = std::numeric_limits<float>::infinity();
    special[stride + 4] = -std::numeric_limits<float>::infinity();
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
    // Invalid payload/EV and cancel never write.
    req.input = &inView; req.params = p4;
    for (std::uint64_t size : {1u, 2u, 3u, 5u, 8u}) {
        out = sentinel; req.params_size = size;
        CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_INVALID_ARGUMENT && out == sentinel);
    }
    for (const float bad : {16.1f, -16.1f, std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity()}) {
        putFloat(p4, bad); out = sentinel; req.params = p4; req.params_size = 4;
        CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_INVALID_ARGUMENT && out == sentinel);
    }
    putFloat(p4, 2.0f);
    captraw_cancel_token token = {nullptr, &cancelNow};
    out = sentinel; req.params = p4; req.params_size = 4; req.cancel = &token;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_CANCELLED && out == sentinel);
    out = sentinel; req.params = nullptr; req.params_size = 0;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_CANCELLED && out == sentinel);
    req.cancel = nullptr;
    int cancelCalls = 0; captraw_cancel_token midToken = {&cancelCalls, &cancelSecond};
    out = sentinel; req.input = &inView; req.output = &outView;
    req.params = p4; req.params_size = 4; req.cancel = &midToken;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_CANCELLED && out == sentinel);
    CHECK(cancelCalls >= 2); req.cancel = nullptr;

    std::vector<float> rgba(static_cast<std::size_t>(W) * 4u * H, 1.0f);
    captraw_buffer_view wrong = view(rgba.data(), W, H, static_cast<std::uint64_t>(W) * 4u,
                                     CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR);
    req.input = &inView; req.output = &wrong; req.params = p4; req.params_size = 4;
    CHECK(op.execute(op.state, &req) == CAPTRAW_ERR_UNSUPPORTED_FORMAT);
    CHECK(op.execute(op.state, nullptr) == CAPTRAW_ERR_INVALID_ARGUMENT);
    captraw_module_unload(&h);
    CHECK(h == nullptr);
    CHECK(captraw_module_load(argv[1], &expected, &h) == CAPTRAW_MODULE_LOAD_OK && h);
    if (h) {
        const captraw_operator_descriptor &op2 = captraw_module_handle_descriptor(h)->operators[0];
        out = sentinel; req.input = &inView; req.output = &outView;
        putFloat(p4, 1.0f); req.params = p4; req.params_size = 4; req.cancel = nullptr;
        CHECK(op2.execute(op2.state, &req) == CAPTRAW_OK);
        CHECK(out[0] == input[0] * 2.0f);
        captraw_module_unload(&h);
    }
    std::printf("captraw_d3d11_exposure_module_smoke: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
