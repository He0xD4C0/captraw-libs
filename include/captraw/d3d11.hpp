// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_D3D11_HPP
#define CAPTRAW_D3D11_HPP

#include "captraw/saturation.hpp"
#include <array>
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
    BudgetExceeded = 7,
    AllocationFailed = 8,
    DeviceLost = 9,
};

using CancelCheck = std::int32_t (*)(void* user);

struct Session;
struct SessionOptions {
    // Zero selects the default 256 MiB per-buffer cap. Explicit values must
    // be multiples of 16 bytes in [16, 1 GiB]. The cap applies independently
    // to input, output, mid and staging buffers (three GPU buffers + host
    // staging).
    std::uint64_t maxBufferBytes = 0;
    // Optional aggregate limits; zero means no extra limit beyond per-buffer.
    // Checked before allocation/growth using exact device/host buffer sizes.
    std::uint64_t maxTotalDeviceBytes = 0;
    std::uint64_t maxTotalHostBytes = 0;
};

// Creates a persistent hardware D3D11 FL11.0 compute session. Session calls
// are serial and not thread-safe. Non-Windows returns UnsupportedPlatform.
Status createSession(Session** out,
                     const SessionOptions& options = SessionOptions{}) noexcept;
void destroySession(Session* session) noexcept;
// Actual capacity of one reusable buffer in pixels (0 before first allocation).
[[nodiscard]] std::uint32_t sessionCapacityPixels(const Session* session) noexcept;
// Exact allocated bytes for current capacity (0 before first allocation or
// for null). Device bytes: input/output/mid structured buffers plus three
// constant buffers; staging bytes are host-visible readback storage.
[[nodiscard]] std::uint64_t sessionDeviceBufferBytes(const Session* session) noexcept;
[[nodiscard]] std::uint64_t sessionStagingBufferBytes(const Session* session) noexcept;

// Executes saturation/vibrance on RGBA32F pixels using the session's reusable
// device resources. Input/output must not overlap. RGB must be finite; alpha
// is ignored and preserved. All-zero settings copy input bit-exactly before
// touching GPU resources. Cancellation is cooperative at task boundaries and
// timeoutMilliseconds==0 disables timeout; GPU work is not preempted mid-kernel
// and a cancelled/timed-out result is never copied to output.
Status saturationSession(Session* session, const float* input, float* output,
                         std::uint32_t pixels, const sat::Settings& settings,
                         std::uint32_t timeoutMilliseconds = 0,
                         CancelCheck isCancelled = nullptr,
                         void* cancelUser = nullptr);

// Same as saturationSession with an explicit finite luminance row[0..2]
// (same meaning as captraw::sat::apply's luminanceRow argument).
Status saturationSessionRow(Session* session, const float* input,
                            float* output, std::uint32_t pixels,
                            const sat::Settings& settings,
                            const std::array<float, 3>& luminanceRow,
                            std::uint32_t timeoutMilliseconds = 0,
                            CancelCheck isCancelled = nullptr,
                            void* cancelUser = nullptr);

// One-shot wrappers create and destroy a default session for non-identity
// work. They are convenience/correctness APIs, not the resident benchmark.
Status saturationRgbaf32Ex(const float* input, float* output,
                           std::uint32_t pixels,
                           const sat::Settings& settings,
                           std::uint32_t timeoutMilliseconds,
                           CancelCheck isCancelled, void* cancelUser);
Status saturationRgbaf32(const float* input, float* output,
                         std::uint32_t pixels,
                         const sat::Settings& settings);

// Linear exposure gain (same contract as captraw.exposure): ev must be finite
// in [-16,16]; rgb is scaled by 2**ev and alpha is preserved. Input values are
// not rejected for non-finite values (HDR/Inf/NaN multiplication semantics).
// The same persistent Session buffers/device are reused.
Status exposureSession(Session* session, const float* input, float* output,
                       std::uint32_t pixels, float ev,
                       std::uint32_t timeoutMilliseconds = 0,
                       CancelCheck isCancelled = nullptr,
                       void* cancelUser = nullptr);
Status exposureRgbaf32Ex(const float* input, float* output,
                         std::uint32_t pixels, float ev,
                         std::uint32_t timeoutMilliseconds,
                         CancelCheck isCancelled, void* cancelUser);
Status exposureRgbaf32(const float* input, float* output,
                       std::uint32_t pixels, float ev);

// Resident two-operator chain: saturation/vibrance (explicit luminance row
// required to be finite) followed by linear exposure ev in [-16,16], performed
// in one upload and one readback on the same persistent Session. Intermediate
// stays in device memory; alpha and cancellation semantics match the single
// operators. The capacity budget applies per GPU/host buffer (the chain uses
// one additional device intermediate buffer).
Status saturationExposureSession(Session* session, const float* input,
                                 float* output, std::uint32_t pixels,
                                 const sat::Settings& settings,
                                 const std::array<float, 3>& luminanceRow,
                                 float ev,
                                 std::uint32_t timeoutMilliseconds = 0,
                                 CancelCheck isCancelled = nullptr,
                                 void* cancelUser = nullptr);

// Automatic execution with staged CPU fallback. If hardware D3D11 cannot
// create/run (UnsupportedPlatform, Unavailable, DeviceLost, DeviceError,
// AllocationFailed, BudgetExceeded), the same operation is evaluated by the
// CPU reference into a temporary buffer and committed only on success.
// InvalidArgument/Cancelled/Timeout are never hidden by fallback.
// usedGpu (optional) reports whether the GPU path produced the result.
Status saturationRgbaf32WithFallback(
    const float* input, float* output, std::uint32_t pixels,
    const sat::Settings& settings,
    const std::array<float, 3>& luminanceRow = sat::kSrgbDefaultLuminance,
    std::uint32_t timeoutMilliseconds = 0,
    CancelCheck isCancelled = nullptr, void* cancelUser = nullptr,
    bool* usedGpu = nullptr);
Status exposureRgbaf32WithFallback(
    const float* input, float* output, std::uint32_t pixels, float ev,
    std::uint32_t timeoutMilliseconds = 0,
    CancelCheck isCancelled = nullptr, void* cancelUser = nullptr,
    bool* usedGpu = nullptr);
Status saturationExposureWithFallback(
    const float* input, float* output, std::uint32_t pixels,
    const sat::Settings& settings,
    const std::array<float, 3>& luminanceRow = sat::kSrgbDefaultLuminance,
    float ev = 0.0f, std::uint32_t timeoutMilliseconds = 0,
    CancelCheck isCancelled = nullptr, void* cancelUser = nullptr,
    bool* usedGpu = nullptr);
// Row-major finite 3x3 channel-mixer matrix applied to RGB32F and clamped
// component-wise to >= 0 (no upper clamp; NaN propagates). Matrix construction
// for RGB/primaries modes remains in the CPU captraw_chmixer authority.
Status chmixerSession(Session* session, const float* matrix,
                      const float* input, float* output,
                      std::uint32_t pixels,
                      std::uint32_t timeoutMilliseconds = 0,
                      CancelCheck isCancelled = nullptr,
                      void* cancelUser = nullptr);
Status chmixerRgbaf32(const float* matrix, const float* input,
                      float* output, std::uint32_t pixels);
Status chmixerRgbaf32WithFallback(
    const float* matrix, const float* input, float* output,
    std::uint32_t pixels, std::uint32_t timeoutMilliseconds = 0,
    CancelCheck isCancelled = nullptr, void* cancelUser = nullptr,
    bool* usedGpu = nullptr);
// Resident two-operator chain saturation/vibrance -> channel-mixer matrix,
// one upload, two device dispatches and one readback. Alpha is preserved and
// the same matrix/finite-row/EV-free contracts apply.
Status saturationChmixerSession(
    Session* session, const float* input, float* output,
    std::uint32_t pixels, const sat::Settings& settings,
    const std::array<float, 3>& luminanceRow, const float* matrix,
    std::uint32_t timeoutMilliseconds = 0,
    CancelCheck isCancelled = nullptr, void* cancelUser = nullptr);
Status saturationChmixerWithFallback(
    const float* input, float* output, std::uint32_t pixels,
    const sat::Settings& settings,
    const std::array<float, 3>& luminanceRow, const float* matrix,
    std::uint32_t timeoutMilliseconds = 0,
    CancelCheck isCancelled = nullptr, void* cancelUser = nullptr,
    bool* usedGpu = nullptr);
// Three-operator resident chain: saturation/vibrance -> channel-mixer matrix
// -> linear exposure (ev in [-16,16]), one upload and one final readback.
Status saturationChmixerExposureSession(
    Session* session, const float* input, float* output,
    std::uint32_t pixels, const sat::Settings& settings,
    const std::array<float, 3>& luminanceRow, const float* matrix, float ev,
    std::uint32_t timeoutMilliseconds = 0,
    CancelCheck isCancelled = nullptr, void* cancelUser = nullptr);
Status saturationChmixerExposureWithFallback(
    const float* input, float* output, std::uint32_t pixels,
    const sat::Settings& settings,
    const std::array<float, 3>& luminanceRow, const float* matrix, float ev,
    std::uint32_t timeoutMilliseconds = 0,
    CancelCheck isCancelled = nullptr, void* cancelUser = nullptr,
    bool* usedGpu = nullptr);
} // namespace captraw::d3d11
#endif
