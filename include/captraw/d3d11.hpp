// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_D3D11_HPP
#define CAPTRAW_D3D11_HPP

#include "captraw/saturation.hpp"

#include <cstdint>

namespace captraw::d3d11 {

enum class Status : std::uint8_t {
    Ok = 0,
    UnsupportedPlatform = 1,
    InvalidArgument = 2,
    Unavailable = 3,
    DeviceError = 4,
    Cancelled = 5,
    Timeout = 6,
};

// Cooperative cancellation callback: non-zero requests cancellation.
using CancelCheck = std::int32_t (*)(void* user);

// Extended entry with cooperative cancellation/timeout at task boundaries
// (before device creation, before Dispatch, and after Map before copying
// output). timeoutMilliseconds == 0 disables timeout. D3D11 compute dispatch
// is not interrupted mid-kernel; cancellation after Map discards the readback
// result without copying, but GPU work already submitted is not rolled back.
Status saturationRgbaf32Ex(const float* input, float* output,
                           std::uint32_t pixels,
                           const sat::Settings& settings,
                           std::uint32_t timeoutMilliseconds,
                           CancelCheck isCancelled, void* cancelUser);

// Converts `pixels` RGBA32F pixels in place-compatible row-major input to
// output using D3D11 Compute Shader 5.0 (Windows hardware D3D11 device only).
// Alpha is preserved. settings must be finite; saturation/vibrance use the
// same float32 formula and r=g=b floor as captraw::sat::apply with the fixed
// sRGB luminance row. Output is independent of input; overlapping buffers are
// rejected. This provider creates device resources per call (correctness API,
// not the timed resident pilot).
Status saturationRgbaf32(const float* input, float* output,
                         std::uint32_t pixels,
                         const sat::Settings& settings);

} // namespace captraw::d3d11
#endif
