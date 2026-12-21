// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/d3d11.hpp"
#include "captraw/chmixer.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

#ifdef _WIN32
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>
#endif

namespace captraw::d3d11 {
namespace {
constexpr std::uint64_t kDefaultMaxBufferBytes = 256ull * 1024ull * 1024ull;
constexpr std::uint64_t kMaxSessionBufferBytes = 1024ull * 1024ull * 1024ull;
constexpr std::uint64_t kBytesPerPixel = 16ull;

Status validateInput(const float* input, float* output,
                     std::uint32_t pixels,
                     const sat::Settings& settings) noexcept {
    if (input == nullptr || output == nullptr || pixels == 0u ||
        !std::isfinite(settings.saturation) ||
        !std::isfinite(settings.vibrance)) {
        return Status::InvalidArgument;
    }
    const auto in0 = reinterpret_cast<std::uintptr_t>(input);
    const auto out0 = reinterpret_cast<std::uintptr_t>(output);
    const auto width = static_cast<std::uintptr_t>(pixels) * 16u;
    if (width / 16u != pixels) return Status::InvalidArgument;
    const auto in1 = in0 + width;
    const auto out1 = out0 + width;
    if (in1 < in0 || out1 < out0 || (in0 < out1 && out0 < in1))
        return Status::InvalidArgument;
    for (std::uint32_t i = 0u; i < pixels; ++i) {
        if (!std::isfinite(input[i * 4u]) ||
            !std::isfinite(input[i * 4u + 1u]) ||
            !std::isfinite(input[i * 4u + 2u])) {
            return Status::InvalidArgument;
        }
    }
    return Status::Ok;
}
} // namespace

struct Session {
#ifdef _WIN32
    Microsoft::WRL::ComPtr<ID3D11Device> device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> shader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> exposureShader;
    Microsoft::WRL::ComPtr<ID3D11ComputeShader> chmixerShader;
    Microsoft::WRL::ComPtr<ID3D11Buffer> cb;
    Microsoft::WRL::ComPtr<ID3D11Buffer> exposureCb;
    Microsoft::WRL::ComPtr<ID3D11Buffer> chmixerCb;
    Microsoft::WRL::ComPtr<ID3D11Buffer> input;
    Microsoft::WRL::ComPtr<ID3D11Buffer> output;
    Microsoft::WRL::ComPtr<ID3D11Buffer> mid;
    Microsoft::WRL::ComPtr<ID3D11Buffer> staging;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> outputSrv;
    Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> midSrv;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> uav;
    Microsoft::WRL::ComPtr<ID3D11UnorderedAccessView> midUav;
#endif
    std::uint64_t maxBufferBytes = kDefaultMaxBufferBytes;
    std::uint64_t maxTotalDeviceBytes = 0u;
    std::uint64_t maxTotalHostBytes = 0u;
    std::uint32_t capacityPixels = 0u;
    bool lost = false;
};

namespace {
Status interruptStatus(std::chrono::steady_clock::time_point started,
                       std::uint32_t timeoutMilliseconds,
                       CancelCheck isCancelled, void* cancelUser) noexcept {
    if (isCancelled != nullptr && isCancelled(cancelUser) != 0)
        return Status::Cancelled;
    if (timeoutMilliseconds != 0u) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - started);
        if (elapsed.count() >= static_cast<long long>(timeoutMilliseconds))
            return Status::Timeout;
    }
    return Status::Ok;
}

#ifdef _WIN32
using Microsoft::WRL::ComPtr;

Status deviceFailure(Session& s) {
    if (FAILED(s.device->GetDeviceRemovedReason())) {
        s.lost = true;
        return Status::DeviceLost;
    }
    return Status::DeviceError;
}

const char* kShader = R"(
cbuffer Params : register(b0) {
    float gS; float gV; uint gN; uint gPad;
    float gR; float gG; float gB; float gPad2;
};
struct P { float r; float g; float b; float a; };
StructuredBuffer<P> src : register(t0);
RWStructuredBuffer<P> dst : register(u0);
float delta(float x, float factor) {
    float ax = abs(x / 65535.0);
    if (ax > (1.0 / 65536.0)) {
        float sign = (0.0 < x) ? 1.0 : ((x < 0.0) ? -1.0 : 0.0);
        return sign * pow(ax, factor) * 65535.0;
    }
    return x;
}
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint i = id.x;
    if (i >= gN) return;
    P p = src[i];
    float sf = 1.0 + gS / 100.0;
    float vf = 1.0 - gV / 1000.0;
    float l = p.r * gR + p.g * gG + p.b * gB;
    float rl = p.r - l, gl = p.g - l, bl = p.b - l;
    if (gV != 0.0) {
        rl = delta(rl, vf); gl = delta(gl, vf); bl = delta(bl, vf);
    }
    p.r = max(l + sf * rl, 1.0 / 65536.0);
    p.g = max(l + sf * gl, 1.0 / 65536.0);
    p.b = max(l + sf * bl, 1.0 / 65536.0);
    dst[i] = p;
}
)";

const char* kChmixerShader = R"(
cbuffer Params : register(b0) {
    float4 rows[3];
    uint gN; uint p0; uint p1; uint p2;
};
struct P { float r; float g; float b; float a; };
StructuredBuffer<P> src : register(t0);
RWStructuredBuffer<P> dst : register(u0);
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint i = id.x;
    if (i >= gN) return;
    P p = src[i];
    float r = p.r*rows[0].x + p.g*rows[0].y + p.b*rows[0].z;
    float g = p.r*rows[1].x + p.g*rows[1].y + p.b*rows[1].z;
    float b = p.r*rows[2].x + p.g*rows[2].y + p.b*rows[2].z;
    p.r = r < 0.0 ? 0.0 : r;
    p.g = g < 0.0 ? 0.0 : g;
    p.b = b < 0.0 ? 0.0 : b;
    dst[i] = p;
}
)";

const char* kExposureShader = R"(
cbuffer Params : register(b0) {
    float gGain; float gPad1; uint gN; uint gPad2;
    float gPad3; float gPad4; float gPad5; float gPad6;
};
struct P { float r; float g; float b; float a; };
StructuredBuffer<P> src : register(t0);
RWStructuredBuffer<P> dst : register(u0);
[numthreads(64,1,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint i = id.x;
    if (i >= gN) return;
    P p = src[i];
    p.r = p.r * gGain;
    p.g = p.g * gGain;
    p.b = p.b * gGain;
    dst[i] = p;
}
)";

Status ensureCapacity(Session& s, std::uint32_t pixels) {
    const std::uint64_t maxPixels64 = s.maxBufferBytes / kBytesPerPixel;
    if (static_cast<std::uint64_t>(pixels) > maxPixels64)
        return Status::BudgetExceeded;
    if (s.capacityPixels >= pixels && s.input && s.output && s.mid &&
        s.staging && s.srv && s.outputSrv && s.midSrv && s.uav && s.midUav)
        return Status::Ok;
    std::uint64_t cap = maxPixels64 < 65536ull ? maxPixels64 : 65536ull;
    if (cap < pixels) {
        cap = 65536ull;
        while (cap < pixels) cap *= 2ull;
        if (cap > maxPixels64) cap = maxPixels64;
    }
    if (cap > (std::numeric_limits<std::uint32_t>::max)())
        cap = (std::numeric_limits<std::uint32_t>::max)();
    if (cap < pixels) return Status::BudgetExceeded;
    const std::uint32_t capacity = static_cast<std::uint32_t>(cap);
    const std::uint64_t deviceNeeded = cap * kBytesPerPixel * 3u + 128u;
    const std::uint64_t hostNeeded = cap * kBytesPerPixel;
    if ((s.maxTotalDeviceBytes != 0u && deviceNeeded > s.maxTotalDeviceBytes) ||
        (s.maxTotalHostBytes != 0u && hostNeeded > s.maxTotalHostBytes))
        return Status::BudgetExceeded;
    const UINT bytes = static_cast<UINT>(
        static_cast<std::uint64_t>(capacity) * kBytesPerPixel);
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = bytes;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    desc.StructureByteStride = 16u;
    ComPtr<ID3D11Buffer> input, output, mid, staging;
    if (FAILED(s.device->CreateBuffer(&desc, nullptr, input.GetAddressOf())))
        return Status::AllocationFailed;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.CPUAccessFlags = 0u;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(s.device->CreateBuffer(&desc, nullptr, output.GetAddressOf())))
        return Status::AllocationFailed;
    if (FAILED(s.device->CreateBuffer(&desc, nullptr, mid.GetAddressOf())))
        return Status::AllocationFailed;
    D3D11_BUFFER_DESC st{};
    st.ByteWidth = bytes;
    st.Usage = D3D11_USAGE_STAGING;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(s.device->CreateBuffer(&st, nullptr, staging.GetAddressOf())))
        return Status::AllocationFailed;
    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_UNKNOWN;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srvDesc.Buffer.NumElements = capacity;
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(s.device->CreateShaderResourceView(input.Get(), &srvDesc,
                                                   srv.GetAddressOf())))
        return Status::AllocationFailed;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
    uavDesc.Format = DXGI_FORMAT_UNKNOWN;
    uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uavDesc.Buffer.NumElements = capacity;
    ComPtr<ID3D11UnorderedAccessView> uav;
    if (FAILED(s.device->CreateUnorderedAccessView(output.Get(), &uavDesc,
                                                    uav.GetAddressOf())))
        return Status::AllocationFailed;
    ComPtr<ID3D11ShaderResourceView> outputSrv;
    if (FAILED(s.device->CreateShaderResourceView(output.Get(), &srvDesc,
                                                   outputSrv.GetAddressOf())))
        return Status::AllocationFailed;
    ComPtr<ID3D11UnorderedAccessView> midUav;
    if (FAILED(s.device->CreateUnorderedAccessView(mid.Get(), &uavDesc,
                                                    midUav.GetAddressOf())))
        return Status::AllocationFailed;
    ComPtr<ID3D11ShaderResourceView> midSrv;
    if (FAILED(s.device->CreateShaderResourceView(mid.Get(), &srvDesc,
                                                   midSrv.GetAddressOf())))
        return Status::AllocationFailed;
    s.input = input; s.output = output; s.mid = mid; s.staging = staging;
    s.srv = srv; s.outputSrv = outputSrv; s.midSrv = midSrv;
    s.uav = uav; s.midUav = midUav;
    s.capacityPixels = capacity;
    return Status::Ok;
}
#endif
} // namespace

Status createSession(Session** out, const SessionOptions& options) noexcept {
    if (out == nullptr) return Status::InvalidArgument;
    *out = nullptr;
    std::uint64_t limit = options.maxBufferBytes;
    if (limit == 0u) limit = kDefaultMaxBufferBytes;
    if (limit < kBytesPerPixel || limit > kMaxSessionBufferBytes ||
        limit % kBytesPerPixel != 0u) {
        return Status::InvalidArgument;
    }
#ifndef _WIN32
    (void)limit;
    return Status::UnsupportedPlatform;
#else
    try {
        auto session = std::make_unique<Session>();
        session->maxBufferBytes = limit;
        session->maxTotalDeviceBytes = options.maxTotalDeviceBytes;
        session->maxTotalHostBytes = options.maxTotalHostBytes;
        D3D_FEATURE_LEVEL level{};
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                     0u, nullptr, 0u, D3D11_SDK_VERSION,
                                     session->device.GetAddressOf(), &level,
                                     session->context.GetAddressOf())) ||
            level < D3D_FEATURE_LEVEL_11_0) {
            return Status::Unavailable;
        }
        ComPtr<ID3DBlob> code, errors;
        if (FAILED(D3DCompile(kShader, std::strlen(kShader), "saturation",
                              nullptr, nullptr, "main", "cs_5_0",
                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u,
                              code.GetAddressOf(), errors.GetAddressOf()))) {
            return Status::DeviceError;
        }
        if (FAILED(session->device->CreateComputeShader(
                code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                session->shader.GetAddressOf()))) {
            return Status::DeviceError;
        }
        code.Reset(); errors.Reset();
        if (FAILED(D3DCompile(kExposureShader, std::strlen(kExposureShader),
                              "exposure", nullptr, nullptr, "main", "cs_5_0",
                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u,
                              code.GetAddressOf(), errors.GetAddressOf())) ||
            FAILED(session->device->CreateComputeShader(
                code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                session->exposureShader.GetAddressOf()))) {
            return Status::DeviceError;
        }
        code.Reset(); errors.Reset();
        if (FAILED(D3DCompile(kChmixerShader, std::strlen(kChmixerShader),
                              "chmixer", nullptr, nullptr, "main", "cs_5_0",
                              D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u,
                              code.GetAddressOf(), errors.GetAddressOf())) ||
            FAILED(session->device->CreateComputeShader(
                code->GetBufferPointer(), code->GetBufferSize(), nullptr,
                session->chmixerShader.GetAddressOf()))) {
            return Status::DeviceError;
        }
        D3D11_BUFFER_DESC cbDesc{};
        cbDesc.ByteWidth = 32u;
        cbDesc.Usage = D3D11_USAGE_DEFAULT;
        cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(session->device->CreateBuffer(
                &cbDesc, nullptr, session->cb.GetAddressOf()))) {
            return Status::AllocationFailed;
        }
        if (FAILED(session->device->CreateBuffer(
                &cbDesc, nullptr, session->exposureCb.GetAddressOf()))) {
            return Status::AllocationFailed;
        }
        cbDesc.ByteWidth = 64u;
        if (FAILED(session->device->CreateBuffer(
                &cbDesc, nullptr, session->chmixerCb.GetAddressOf()))) {
            return Status::AllocationFailed;
        }
        *out = session.release();
        return Status::Ok;
    } catch (const std::bad_alloc&) {
        return Status::AllocationFailed;
    }
#endif
}

void destroySession(Session* session) noexcept { delete session; }

std::uint32_t sessionCapacityPixels(const Session* session) noexcept {
    return session == nullptr ? 0u : session->capacityPixels;
}

std::uint64_t sessionDeviceBufferBytes(const Session* session) noexcept {
    if (session == nullptr || session->capacityPixels == 0u) return 0u;
    return static_cast<std::uint64_t>(session->capacityPixels) * kBytesPerPixel * 3u +
           32u + 32u + 64u;
}

std::uint64_t sessionStagingBufferBytes(const Session* session) noexcept {
    if (session == nullptr || session->capacityPixels == 0u) return 0u;
    return static_cast<std::uint64_t>(session->capacityPixels) * kBytesPerPixel;
}

Status saturationSessionRow(Session* session, const float* input,
                            float* output, std::uint32_t pixels,
                            const sat::Settings& settings,
                            const std::array<float, 3>& luminanceRow,
                         std::uint32_t timeoutMilliseconds,
                         CancelCheck isCancelled, void* cancelUser) {
    if (session == nullptr) return Status::InvalidArgument;
#ifdef _WIN32
    if (session->lost ||
        FAILED(session->device->GetDeviceRemovedReason())) {
        session->lost = true;
        return Status::DeviceLost;
    }
#endif
    if (!std::isfinite(luminanceRow[0]) ||
        !std::isfinite(luminanceRow[1]) ||
        !std::isfinite(luminanceRow[2]))
        return Status::InvalidArgument;
    const Status valid = validateInput(input, output, pixels, settings);
    if (valid != Status::Ok) return valid;
    const auto started = std::chrono::steady_clock::now();
    auto interrupted = [&] {
        return interruptStatus(started, timeoutMilliseconds, isCancelled,
                               cancelUser);
    };
    Status status = interrupted();
    if (status != Status::Ok) return status;
    if (settings.saturation == 0.0f && settings.vibrance == 0.0f) {
        std::memcpy(output, input,
                    static_cast<std::size_t>(pixels) * kBytesPerPixel);
        return Status::Ok;
    }
#ifndef _WIN32
    return Status::UnsupportedPlatform;
#else
    status = ensureCapacity(*session, pixels);
    if (status != Status::Ok) return status;
    const UINT bytes = static_cast<UINT>(
        static_cast<std::uint64_t>(pixels) * kBytesPerPixel);
    struct Params {
        float saturation;
        float vibrance;
        std::uint32_t count;
        std::uint32_t pad;
        float rowR;
        float rowG;
        float rowB;
        float pad2;
    } params{settings.saturation, settings.vibrance, pixels, 0u,
             luminanceRow[0], luminanceRow[1], luminanceRow[2], 0.0f};
    session->context->UpdateSubresource(session->exposureCb.Get(), 0u, nullptr,
                                        &params, 0u, 0u);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(session->context->Map(session->input.Get(), 0u,
                                     D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) ||
        mapped.pData == nullptr) {
        return deviceFailure(*session);
    }
    std::memcpy(mapped.pData, input, bytes);
    session->context->Unmap(session->input.Get(), 0u);
    status = interrupted();
    if (status != Status::Ok) return status;
    ID3D11ShaderResourceView* views[] = {session->srv.Get()};
    ID3D11UnorderedAccessView* uavs[] = {session->uav.Get()};
    ID3D11Buffer* cbs[] = {session->exposureCb.Get()};
    ID3D11ComputeShader* shaders[] = {session->shader.Get()};
    session->context->CSSetShader(shaders[0], nullptr, 0u);
    session->context->CSSetShaderResources(0u, 1u, views);
    session->context->CSSetUnorderedAccessViews(0u, 1u, uavs, nullptr);
    session->context->CSSetConstantBuffers(0u, 1u, cbs);
    session->context->Dispatch((pixels + 63u) / 64u, 1u, 1u);
    ID3D11UnorderedAccessView* nullUav = nullptr;
    session->context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    session->context->CopyResource(session->staging.Get(),
                                   session->output.Get());
    if (FAILED(session->context->Map(session->staging.Get(), 0u,
                                     D3D11_MAP_READ, 0u, &mapped)) ||
        mapped.pData == nullptr) {
        return deviceFailure(*session);
    }
    status = interrupted();
    if (status == Status::Ok)
        std::memcpy(output, mapped.pData, bytes);
    session->context->Unmap(session->staging.Get(), 0u);
    return status;
#endif
}

Status saturationSession(Session* session, const float* input, float* output,
                         std::uint32_t pixels, const sat::Settings& settings,
                         std::uint32_t timeoutMilliseconds,
                         CancelCheck isCancelled, void* cancelUser) {
    return saturationSessionRow(session, input, output, pixels, settings,
                                sat::kSrgbDefaultLuminance,
                                timeoutMilliseconds, isCancelled, cancelUser);
}

Status saturationRgbaf32Ex(const float* input, float* output,
                           std::uint32_t pixels,
                           const sat::Settings& settings,
                           std::uint32_t timeoutMilliseconds,
                           CancelCheck isCancelled, void* cancelUser) {
    const Status valid = validateInput(input, output, pixels, settings);
    if (valid != Status::Ok) return valid;
#ifndef _WIN32
    const auto started = std::chrono::steady_clock::now();
    const Status early = interruptStatus(started, timeoutMilliseconds,
                                         isCancelled, cancelUser);
    if (early != Status::Ok) return early;
    if (settings.saturation == 0.0f && settings.vibrance == 0.0f) {
        std::memcpy(output, input,
                    static_cast<std::size_t>(pixels) * kBytesPerPixel);
        return Status::Ok;
    }
    return Status::UnsupportedPlatform;
#else
    Session* session = nullptr;
    Status status = createSession(&session);
    if (status != Status::Ok) return status;
    status = saturationSession(session, input, output, pixels, settings,
                               timeoutMilliseconds, isCancelled, cancelUser);
    destroySession(session);
    return status;
#endif
}

Status saturationRgbaf32(const float* input, float* output,
                         std::uint32_t pixels,
                         const sat::Settings& settings) {
    return saturationRgbaf32Ex(input, output, pixels, settings, 0u, nullptr,
                               nullptr);
}

namespace {
Status validateExposure(const float* input, float* output, std::uint32_t pixels,
                        float ev) noexcept {
    if (input == nullptr || output == nullptr || pixels == 0u ||
        !std::isfinite(ev) || ev < -16.0f || ev > 16.0f) {
        return Status::InvalidArgument;
    }
    const auto in0 = reinterpret_cast<std::uintptr_t>(input);
    const auto out0 = reinterpret_cast<std::uintptr_t>(output);
    const auto width = static_cast<std::uintptr_t>(pixels) * 16u;
    if (width / 16u != pixels) return Status::InvalidArgument;
    const auto in1 = in0 + width;
    const auto out1 = out0 + width;
    if (in1 < in0 || out1 < out0 || (in0 < out1 && out0 < in1))
        return Status::InvalidArgument;
    return Status::Ok;
}
Status validateChmixer(const float* matrix, const float* input, float* output,
                       std::uint32_t pixels) noexcept {
    const Status base = validateExposure(input, output, pixels, 0.0f);
    if (base != Status::Ok) return base;
    if (matrix == nullptr) return Status::InvalidArgument;
    for (std::uint32_t i = 0u; i < 9u; ++i)
        if (!std::isfinite(matrix[i])) return Status::InvalidArgument;
    return Status::Ok;
}
} // namespace

Status exposureSession(Session* session, const float* input, float* output,
                       std::uint32_t pixels, float ev,
                       std::uint32_t timeoutMilliseconds,
                       CancelCheck isCancelled, void* cancelUser) {
    if (session == nullptr) return Status::InvalidArgument;
#ifdef _WIN32
    if (session->lost ||
        FAILED(session->device->GetDeviceRemovedReason())) {
        session->lost = true;
        return Status::DeviceLost;
    }
#endif
    const Status valid = validateExposure(input, output, pixels, ev);
    if (valid != Status::Ok) return valid;
    const auto started = std::chrono::steady_clock::now();
    auto interrupted = [&] {
        return interruptStatus(started, timeoutMilliseconds, isCancelled,
                               cancelUser);
    };
    Status status = interrupted();
    if (status != Status::Ok) return status;
#ifndef _WIN32
    return Status::UnsupportedPlatform;
#else
    status = ensureCapacity(*session, pixels);
    if (status != Status::Ok) return status;
    const UINT bytes = static_cast<UINT>(
        static_cast<std::uint64_t>(pixels) * kBytesPerPixel);
    struct Params {
        float gain;
        float pad1;
        std::uint32_t count;
        std::uint32_t pad2;
        float pad3;
        float pad4;
        float pad5;
        float pad6;
    } params{static_cast<float>(std::exp2(static_cast<double>(ev))),
             0.0f, pixels, 0u, 0.0f, 0.0f, 0.0f, 0.0f};
    session->context->UpdateSubresource(session->cb.Get(), 0u, nullptr,
                                        &params, 0u, 0u);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(session->context->Map(session->input.Get(), 0u,
                                     D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) ||
        mapped.pData == nullptr) {
        return deviceFailure(*session);
    }
    std::memcpy(mapped.pData, input, bytes);
    session->context->Unmap(session->input.Get(), 0u);
    status = interrupted();
    if (status != Status::Ok) return status;
    ID3D11ShaderResourceView* views[] = {session->srv.Get()};
    ID3D11UnorderedAccessView* uavs[] = {session->uav.Get()};
    ID3D11Buffer* cbs[] = {session->cb.Get()};
    ID3D11ComputeShader* shaders[] = {session->exposureShader.Get()};
    session->context->CSSetShader(shaders[0], nullptr, 0u);
    session->context->CSSetShaderResources(0u, 1u, views);
    session->context->CSSetUnorderedAccessViews(0u, 1u, uavs, nullptr);
    session->context->CSSetConstantBuffers(0u, 1u, cbs);
    session->context->Dispatch((pixels + 63u) / 64u, 1u, 1u);
    ID3D11UnorderedAccessView* nullUav = nullptr;
    session->context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    session->context->CopyResource(session->staging.Get(),
                                   session->output.Get());
    if (FAILED(session->context->Map(session->staging.Get(), 0u,
                                     D3D11_MAP_READ, 0u, &mapped)) ||
        mapped.pData == nullptr) {
        return deviceFailure(*session);
    }
    status = interrupted();
    if (status == Status::Ok)
        std::memcpy(output, mapped.pData, bytes);
    session->context->Unmap(session->staging.Get(), 0u);
    return status;
#endif
}

Status exposureRgbaf32Ex(const float* input, float* output,
                         std::uint32_t pixels, float ev,
                         std::uint32_t timeoutMilliseconds,
                         CancelCheck isCancelled, void* cancelUser) {
    const Status valid = validateExposure(input, output, pixels, ev);
    if (valid != Status::Ok) return valid;
#ifndef _WIN32
    const auto started = std::chrono::steady_clock::now();
    return interruptStatus(started, timeoutMilliseconds, isCancelled, cancelUser);
#else
    Session* session = nullptr;
    Status status = createSession(&session);
    if (status != Status::Ok) return status;
    status = exposureSession(session, input, output, pixels, ev,
                             timeoutMilliseconds, isCancelled, cancelUser);
    destroySession(session);
    return status;
#endif
}

Status exposureRgbaf32(const float* input, float* output,
                       std::uint32_t pixels, float ev) {
    return exposureRgbaf32Ex(input, output, pixels, ev, 0u, nullptr, nullptr);
}

Status saturationExposureSession(Session* session, const float* input,
                                 float* output, std::uint32_t pixels,
                                 const sat::Settings& settings,
                                 const std::array<float, 3>& luminanceRow,
                                 float ev, std::uint32_t timeoutMilliseconds,
                                 CancelCheck isCancelled, void* cancelUser) {
    if (session == nullptr) return Status::InvalidArgument;
#ifdef _WIN32
    if (session->lost ||
        FAILED(session->device->GetDeviceRemovedReason())) {
        session->lost = true;
        return Status::DeviceLost;
    }
#endif
    const Status valid = validateInput(input, output, pixels, settings);
    if (valid != Status::Ok) return valid;
    if (!std::isfinite(luminanceRow[0]) ||
        !std::isfinite(luminanceRow[1]) ||
        !std::isfinite(luminanceRow[2]) ||
        !std::isfinite(ev) || ev < -16.0f || ev > 16.0f)
        return Status::InvalidArgument;
    const auto started = std::chrono::steady_clock::now();
    auto interrupted = [&] {
        return interruptStatus(started, timeoutMilliseconds, isCancelled,
                               cancelUser);
    };
    Status status = interrupted();
    if (status != Status::Ok) return status;
#ifndef _WIN32
    return Status::UnsupportedPlatform;
#else
    status = ensureCapacity(*session, pixels);
    if (status != Status::Ok) return status;
    const UINT bytes = static_cast<UINT>(
        static_cast<std::uint64_t>(pixels) * kBytesPerPixel);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(session->context->Map(session->input.Get(), 0u,
                                     D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) ||
        mapped.pData == nullptr) {
        return deviceFailure(*session);
    }
    std::memcpy(mapped.pData, input, bytes);
    session->context->Unmap(session->input.Get(), 0u);
    status = interrupted();
    if (status != Status::Ok) return status;
    struct SatParams {
        float saturation;
        float vibrance;
        std::uint32_t count;
        std::uint32_t pad;
        float rowR;
        float rowG;
        float rowB;
        float pad2;
    } satParams{settings.saturation, settings.vibrance, pixels, 0u,
                luminanceRow[0], luminanceRow[1], luminanceRow[2], 0.0f};
    struct ExpParams {
        float gain;
        float pad1;
        std::uint32_t count;
        std::uint32_t pad2;
        float pad3;
        float pad4;
        float pad5;
        float pad6;
    } expParams{static_cast<float>(std::exp2(static_cast<double>(ev))),
                0.0f, pixels, 0u, 0.0f, 0.0f, 0.0f, 0.0f};
    session->context->UpdateSubresource(session->cb.Get(), 0u, nullptr,
                                        &satParams, 0u, 0u);
    session->context->UpdateSubresource(session->exposureCb.Get(), 0u,
                                        nullptr, &expParams, 0u, 0u);
    const UINT groups = (pixels + 63u) / 64u;
    ID3D11ShaderResourceView* inViews[] = {session->srv.Get()};
    ID3D11UnorderedAccessView* outUavs[] = {session->uav.Get()};
    ID3D11Buffer* satCbs[] = {session->cb.Get()};
    ID3D11ComputeShader* satShaders[] = {session->shader.Get()};
    session->context->CSSetShader(satShaders[0], nullptr, 0u);
    session->context->CSSetShaderResources(0u, 1u, inViews);
    session->context->CSSetUnorderedAccessViews(0u, 1u, outUavs, nullptr);
    session->context->CSSetConstantBuffers(0u, 1u, satCbs);
    session->context->Dispatch(groups, 1u, 1u);
    ID3D11UnorderedAccessView* nullUav = nullptr;
    session->context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    status = interrupted();
    if (status != Status::Ok) return status;
    ID3D11ShaderResourceView* midViews[] = {session->outputSrv.Get()};
    ID3D11UnorderedAccessView* midUavs[] = {session->midUav.Get()};
    ID3D11Buffer* expCbs[] = {session->exposureCb.Get()};
    ID3D11ComputeShader* expShaders[] = {session->exposureShader.Get()};
    session->context->CSSetShader(expShaders[0], nullptr, 0u);
    session->context->CSSetShaderResources(0u, 1u, midViews);
    session->context->CSSetUnorderedAccessViews(0u, 1u, midUavs, nullptr);
    session->context->CSSetConstantBuffers(0u, 1u, expCbs);
    session->context->Dispatch(groups, 1u, 1u);
    session->context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    session->context->CopyResource(session->staging.Get(), session->mid.Get());
    if (FAILED(session->context->Map(session->staging.Get(), 0u,
                                     D3D11_MAP_READ, 0u, &mapped)) ||
        mapped.pData == nullptr) {
        return deviceFailure(*session);
    }
    status = interrupted();
    if (status == Status::Ok)
        std::memcpy(output, mapped.pData, bytes);
    session->context->Unmap(session->staging.Get(), 0u);
    return status;
#endif
}

Status saturationChmixerSession(
    Session* session, const float* input, float* output,
    std::uint32_t pixels, const sat::Settings& settings,
    const std::array<float, 3>& luminanceRow, const float* matrix,
    std::uint32_t timeoutMilliseconds, CancelCheck isCancelled,
    void* cancelUser) {
    if (session == nullptr) return Status::InvalidArgument;
    const Status valid = validateInput(input, output, pixels, settings);
    if (valid != Status::Ok) return valid;
    if (matrix == nullptr || !std::isfinite(luminanceRow[0]) ||
        !std::isfinite(luminanceRow[1]) || !std::isfinite(luminanceRow[2]))
        return Status::InvalidArgument;
    for (std::uint32_t i = 0u; i < 9u; ++i)
        if (!std::isfinite(matrix[i])) return Status::InvalidArgument;
    const auto started = std::chrono::steady_clock::now();
    auto interrupted = [&] {
        return interruptStatus(started, timeoutMilliseconds, isCancelled,
                               cancelUser);
    };
    Status status = interrupted();
    if (status != Status::Ok) return status;
#ifndef _WIN32
    return Status::UnsupportedPlatform;
#else
    if (session->lost ||
        FAILED(session->device->GetDeviceRemovedReason())) {
        session->lost = true;
        return Status::DeviceLost;
    }
    status = ensureCapacity(*session, pixels);
    if (status != Status::Ok) return status;
    const UINT bytes = static_cast<UINT>(
        static_cast<std::uint64_t>(pixels) * kBytesPerPixel);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(session->context->Map(session->input.Get(), 0u,
                                     D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) ||
        mapped.pData == nullptr)
        return deviceFailure(*session);
    std::memcpy(mapped.pData, input, bytes);
    session->context->Unmap(session->input.Get(), 0u);
    status = interrupted();
    if (status != Status::Ok) return status;
    struct SatParams {
        float saturation;
        float vibrance;
        std::uint32_t count;
        std::uint32_t pad;
        float rowR;
        float rowG;
        float rowB;
        float pad2;
    } satParams{settings.saturation, settings.vibrance, pixels, 0u,
                luminanceRow[0], luminanceRow[1], luminanceRow[2], 0.0f};
    struct MixParams {
        float rows[12];
        std::uint32_t count;
        std::uint32_t pad[3];
    } mixParams{};
    for (std::uint32_t row = 0u; row < 3u; ++row)
        for (std::uint32_t col = 0u; col < 3u; ++col)
            mixParams.rows[row * 4u + col] = matrix[row * 3u + col];
    mixParams.count = pixels;
    session->context->UpdateSubresource(session->cb.Get(), 0u, nullptr,
                                        &satParams, 0u, 0u);
    session->context->UpdateSubresource(session->chmixerCb.Get(), 0u, nullptr,
                                        &mixParams, 0u, 0u);
    const UINT groups = (pixels + 63u) / 64u;
    ID3D11ShaderResourceView* inViews[] = {session->srv.Get()};
    ID3D11UnorderedAccessView* outUavs[] = {session->uav.Get()};
    ID3D11Buffer* satCbs[] = {session->cb.Get()};
    ID3D11ComputeShader* satShaders[] = {session->shader.Get()};
    session->context->CSSetShader(satShaders[0], nullptr, 0u);
    session->context->CSSetShaderResources(0u, 1u, inViews);
    session->context->CSSetUnorderedAccessViews(0u, 1u, outUavs, nullptr);
    session->context->CSSetConstantBuffers(0u, 1u, satCbs);
    session->context->Dispatch(groups, 1u, 1u);
    ID3D11UnorderedAccessView* nullUav = nullptr;
    session->context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    status = interrupted();
    if (status != Status::Ok) return status;
    ID3D11ShaderResourceView* midViews[] = {session->outputSrv.Get()};
    ID3D11UnorderedAccessView* midUavs[] = {session->midUav.Get()};
    ID3D11Buffer* mixCbs[] = {session->chmixerCb.Get()};
    ID3D11ComputeShader* mixShaders[] = {session->chmixerShader.Get()};
    session->context->CSSetShader(mixShaders[0], nullptr, 0u);
    session->context->CSSetShaderResources(0u, 1u, midViews);
    session->context->CSSetUnorderedAccessViews(0u, 1u, midUavs, nullptr);
    session->context->CSSetConstantBuffers(0u, 1u, mixCbs);
    session->context->Dispatch(groups, 1u, 1u);
    session->context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    session->context->CopyResource(session->staging.Get(), session->mid.Get());
    if (FAILED(session->context->Map(session->staging.Get(), 0u,
                                     D3D11_MAP_READ, 0u, &mapped)) ||
        mapped.pData == nullptr)
        return deviceFailure(*session);
    status = interrupted();
    if (status == Status::Ok)
        std::memcpy(output, mapped.pData, bytes);
    session->context->Unmap(session->staging.Get(), 0u);
    return status;
#endif
}

namespace {
bool recoverableWithCpu(Status status) noexcept {
    switch (status) {
    case Status::UnsupportedPlatform:
    case Status::Unavailable:
    case Status::DeviceError:
    case Status::DeviceLost:
    case Status::BudgetExceeded:
    case Status::AllocationFailed:
        return true;
    default:
        return false;
    }
}
} // namespace

Status saturationRgbaf32WithFallback(
    const float* input, float* output, std::uint32_t pixels,
    const sat::Settings& settings, const std::array<float, 3>& luminanceRow,
    std::uint32_t timeoutMilliseconds, CancelCheck isCancelled,
    void* cancelUser, bool* usedGpu) {
    if (usedGpu != nullptr) *usedGpu = false;
    const Status valid = validateInput(input, output, pixels, settings);
    if (valid != Status::Ok) return valid;
    if (!std::isfinite(luminanceRow[0]) ||
        !std::isfinite(luminanceRow[1]) ||
        !std::isfinite(luminanceRow[2]))
        return Status::InvalidArgument;
    const auto started = std::chrono::steady_clock::now();
    Session* session = nullptr;
    Status status = createSession(&session);
    if (status == Status::Ok) {
        status = saturationSessionRow(session, input, output, pixels, settings,
                                      luminanceRow, timeoutMilliseconds,
                                      isCancelled, cancelUser);
        destroySession(session);
        if (status == Status::Ok) {
            if (usedGpu != nullptr) *usedGpu = true;
            return Status::Ok;
        }
    }
    if (!recoverableWithCpu(status)) return status;
    status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                             cancelUser);
    if (status != Status::Ok) return status;
    try {
        std::vector<float> staged(
            input, input + static_cast<std::size_t>(pixels) * 4u);
        for (std::uint32_t i = 0u; i < pixels; ++i) {
            if ((i & 255u) == 0u) {
                status = interruptStatus(started, timeoutMilliseconds,
                                         isCancelled, cancelUser);
                if (status != Status::Ok) return status;
            }
            float r = staged[i * 4u], g = staged[i * 4u + 1u],
                  b = staged[i * 4u + 2u];
            if (sat::apply(r, g, b, luminanceRow, settings) !=
                sat::Status::Ok)
                return Status::InvalidArgument;
            staged[i * 4u] = r; staged[i * 4u + 1u] = g; staged[i * 4u + 2u] = b;
        }
        status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                                 cancelUser);
        if (status != Status::Ok) return status;
        std::memcpy(output, staged.data(),
                    static_cast<std::size_t>(pixels) * 16u);
        return Status::Ok;
    } catch (const std::bad_alloc &) {
        return Status::AllocationFailed;
    }
}

Status exposureRgbaf32WithFallback(
    const float* input, float* output, std::uint32_t pixels, float ev,
    std::uint32_t timeoutMilliseconds, CancelCheck isCancelled,
    void* cancelUser, bool* usedGpu) {
    if (usedGpu != nullptr) *usedGpu = false;
    const Status valid = validateExposure(input, output, pixels, ev);
    if (valid != Status::Ok) return valid;
    const auto started = std::chrono::steady_clock::now();
    Session* session = nullptr;
    Status status = createSession(&session);
    if (status == Status::Ok) {
        status = exposureSession(session, input, output, pixels, ev,
                                 timeoutMilliseconds, isCancelled, cancelUser);
        destroySession(session);
        if (status == Status::Ok) {
            if (usedGpu != nullptr) *usedGpu = true;
            return Status::Ok;
        }
    }
    if (!recoverableWithCpu(status)) return status;
    status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                             cancelUser);
    if (status != Status::Ok) return status;
    try {
        std::vector<float> staged(
            input, input + static_cast<std::size_t>(pixels) * 4u);
        const double factor = std::exp2(static_cast<double>(ev));
        for (std::uint32_t i = 0u; i < pixels; ++i) {
            if ((i & 255u) == 0u) {
                status = interruptStatus(started, timeoutMilliseconds,
                                         isCancelled, cancelUser);
                if (status != Status::Ok) return status;
            }
            for (std::uint32_t c = 0u; c < 3u; ++c) {
                staged[i * 4u + c] = static_cast<float>(
                    static_cast<double>(staged[i * 4u + c]) * factor);
            }
        }
        status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                                 cancelUser);
        if (status != Status::Ok) return status;
        std::memcpy(output, staged.data(),
                    static_cast<std::size_t>(pixels) * 16u);
        return Status::Ok;
    } catch (const std::bad_alloc &) {
        return Status::AllocationFailed;
    }
}

Status saturationExposureWithFallback(
    const float* input, float* output, std::uint32_t pixels,
    const sat::Settings& settings, const std::array<float, 3>& luminanceRow,
    float ev, std::uint32_t timeoutMilliseconds, CancelCheck isCancelled,
    void* cancelUser, bool* usedGpu) {
    if (usedGpu != nullptr) *usedGpu = false;
    const Status valid = validateInput(input, output, pixels, settings);
    if (valid != Status::Ok) return valid;
    if (!std::isfinite(luminanceRow[0]) ||
        !std::isfinite(luminanceRow[1]) ||
        !std::isfinite(luminanceRow[2]) ||
        !std::isfinite(ev) || ev < -16.0f || ev > 16.0f)
        return Status::InvalidArgument;
    const auto started = std::chrono::steady_clock::now();
    Session* session = nullptr;
    Status status = createSession(&session);
    if (status == Status::Ok) {
        status = saturationExposureSession(
            session, input, output, pixels, settings, luminanceRow, ev,
            timeoutMilliseconds, isCancelled, cancelUser);
        destroySession(session);
        if (status == Status::Ok) {
            if (usedGpu != nullptr) *usedGpu = true;
            return Status::Ok;
        }
    }
    if (!recoverableWithCpu(status)) return status;
    status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                             cancelUser);
    if (status != Status::Ok) return status;
    try {
        std::vector<float> staged(
            input, input + static_cast<std::size_t>(pixels) * 4u);
        const double factor = std::exp2(static_cast<double>(ev));
        for (std::uint32_t i = 0u; i < pixels; ++i) {
            if ((i & 255u) == 0u) {
                status = interruptStatus(started, timeoutMilliseconds,
                                         isCancelled, cancelUser);
                if (status != Status::Ok) return status;
            }
            float r = staged[i * 4u], g = staged[i * 4u + 1u],
                  b = staged[i * 4u + 2u];
            if (sat::apply(r, g, b, luminanceRow, settings) !=
                sat::Status::Ok)
                return Status::InvalidArgument;
            staged[i * 4u] = static_cast<float>(static_cast<double>(r) * factor);
            staged[i * 4u + 1u] = static_cast<float>(static_cast<double>(g) * factor);
            staged[i * 4u + 2u] = static_cast<float>(static_cast<double>(b) * factor);
        }
        status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                                 cancelUser);
        if (status != Status::Ok) return status;
        std::memcpy(output, staged.data(),
                    static_cast<std::size_t>(pixels) * 16u);
        return Status::Ok;
    } catch (const std::bad_alloc &) {
        return Status::AllocationFailed;
    }
}

Status chmixerSession(Session* session, const float* matrix,
                      const float* input, float* output,
                      std::uint32_t pixels, std::uint32_t timeoutMilliseconds,
                      CancelCheck isCancelled, void* cancelUser) {
    if (session == nullptr) return Status::InvalidArgument;
    const Status valid = validateChmixer(matrix, input, output, pixels);
    if (valid != Status::Ok) return valid;
    const auto started = std::chrono::steady_clock::now();
    auto interrupted = [&] {
        return interruptStatus(started, timeoutMilliseconds, isCancelled,
                               cancelUser);
    };
    Status status = interrupted();
    if (status != Status::Ok) return status;
#ifndef _WIN32
    return Status::UnsupportedPlatform;
#else
    if (session->lost ||
        FAILED(session->device->GetDeviceRemovedReason())) {
        session->lost = true;
        return Status::DeviceLost;
    }
    status = ensureCapacity(*session, pixels);
    if (status != Status::Ok) return status;
    const UINT bytes = static_cast<UINT>(
        static_cast<std::uint64_t>(pixels) * kBytesPerPixel);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(session->context->Map(session->input.Get(), 0u,
                                     D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) ||
        mapped.pData == nullptr) {
        return deviceFailure(*session);
    }
    std::memcpy(mapped.pData, input, bytes);
    session->context->Unmap(session->input.Get(), 0u);
    status = interrupted();
    if (status != Status::Ok) return status;
    struct Params {
        float m[12];
        std::uint32_t count;
        std::uint32_t pad[3];
    } params{};
    for (std::uint32_t row = 0u; row < 3u; ++row)
        for (std::uint32_t col = 0u; col < 3u; ++col)
            params.m[row * 4u + col] = matrix[row * 3u + col];
    params.count = pixels;
    session->context->UpdateSubresource(session->chmixerCb.Get(), 0u, nullptr,
                                        &params, 0u, 0u);
    ID3D11ShaderResourceView* views[] = {session->srv.Get()};
    ID3D11UnorderedAccessView* uavs[] = {session->uav.Get()};
    ID3D11Buffer* cbs[] = {session->chmixerCb.Get()};
    ID3D11ComputeShader* shaders[] = {session->chmixerShader.Get()};
    session->context->CSSetShader(shaders[0], nullptr, 0u);
    session->context->CSSetShaderResources(0u, 1u, views);
    session->context->CSSetUnorderedAccessViews(0u, 1u, uavs, nullptr);
    session->context->CSSetConstantBuffers(0u, 1u, cbs);
    session->context->Dispatch((pixels + 63u) / 64u, 1u, 1u);
    ID3D11UnorderedAccessView* nullUav = nullptr;
    session->context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    status = interrupted();
    if (status != Status::Ok) return status;
    session->context->CopyResource(session->staging.Get(),
                                   session->output.Get());
    if (FAILED(session->context->Map(session->staging.Get(), 0u,
                                     D3D11_MAP_READ, 0u, &mapped)) ||
        mapped.pData == nullptr) {
        return deviceFailure(*session);
    }
    status = interrupted();
    if (status == Status::Ok)
        std::memcpy(output, mapped.pData, bytes);
    session->context->Unmap(session->staging.Get(), 0u);
    return status;
#endif
}

Status chmixerRgbaf32(const float* matrix, const float* input,
                      float* output, std::uint32_t pixels) {
    Session* session = nullptr;
    const Status created = createSession(&session);
    if (created != Status::Ok) return created;
    const Status status = chmixerSession(session, matrix, input, output,
                                         pixels, 0u, nullptr, nullptr);
    destroySession(session);
    return status;
}

Status chmixerRgbaf32WithFallback(
    const float* matrix, const float* input, float* output,
    std::uint32_t pixels, std::uint32_t timeoutMilliseconds,
    CancelCheck isCancelled, void* cancelUser, bool* usedGpu) {
    if (usedGpu != nullptr) *usedGpu = false;
    const Status valid = validateChmixer(matrix, input, output, pixels);
    if (valid != Status::Ok) return valid;
    const auto started = std::chrono::steady_clock::now();
    Session* session = nullptr;
    Status status = createSession(&session);
    if (status == Status::Ok) {
        status = chmixerSession(session, matrix, input, output, pixels,
                                timeoutMilliseconds, isCancelled, cancelUser);
        destroySession(session);
        if (status == Status::Ok) {
            if (usedGpu != nullptr) *usedGpu = true;
            return Status::Ok;
        }
    }
    if (!recoverableWithCpu(status)) return status;
    status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                             cancelUser);
    if (status != Status::Ok) return status;
    try {
        std::vector<float> staged(
            input, input + static_cast<std::size_t>(pixels) * 4u);
        captraw::chmixer::Matrix3f mat{};
        for (std::uint32_t row = 0u; row < 3u; ++row)
            for (std::uint32_t col = 0u; col < 3u; ++col)
                mat.m[row][col] = matrix[row * 3u + col];
        for (std::uint32_t i = 0u; i < pixels; ++i) {
            if ((i & 255u) == 0u) {
                status = interruptStatus(started, timeoutMilliseconds,
                                         isCancelled, cancelUser);
                if (status != Status::Ok) return status;
            }
            captraw::chmixer::applyChannelMixerRgb(
                mat, staged[i * 4u], staged[i * 4u + 1u], staged[i * 4u + 2u]);
        }
        status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                                 cancelUser);
        if (status != Status::Ok) return status;
        std::memcpy(output, staged.data(),
                    static_cast<std::size_t>(pixels) * 16u);
        return Status::Ok;
    } catch (const std::bad_alloc &) {
        return Status::AllocationFailed;
    }
}

Status saturationChmixerWithFallback(
    const float* input, float* output, std::uint32_t pixels,
    const sat::Settings& settings, const std::array<float, 3>& luminanceRow,
    const float* matrix, std::uint32_t timeoutMilliseconds,
    CancelCheck isCancelled, void* cancelUser, bool* usedGpu) {
    if (usedGpu != nullptr) *usedGpu = false;
    const Status valid = validateInput(input, output, pixels, settings);
    if (valid != Status::Ok) return valid;
    if (matrix == nullptr || !std::isfinite(luminanceRow[0]) ||
        !std::isfinite(luminanceRow[1]) || !std::isfinite(luminanceRow[2]))
        return Status::InvalidArgument;
    for (std::uint32_t i = 0u; i < 9u; ++i)
        if (!std::isfinite(matrix[i])) return Status::InvalidArgument;
    const auto started = std::chrono::steady_clock::now();
    Session* session = nullptr;
    Status status = createSession(&session);
    if (status == Status::Ok) {
        status = saturationChmixerSession(
            session, input, output, pixels, settings, luminanceRow, matrix,
            timeoutMilliseconds, isCancelled, cancelUser);
        destroySession(session);
        if (status == Status::Ok) {
            if (usedGpu != nullptr) *usedGpu = true;
            return Status::Ok;
        }
    }
    if (!recoverableWithCpu(status)) return status;
    status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                             cancelUser);
    if (status != Status::Ok) return status;
    try {
        std::vector<float> staged(
            input, input + static_cast<std::size_t>(pixels) * 4u);
        captraw::chmixer::Matrix3f mat{};
        for (std::uint32_t row = 0u; row < 3u; ++row)
            for (std::uint32_t col = 0u; col < 3u; ++col)
                mat.m[row][col] = matrix[row * 3u + col];
        for (std::uint32_t i = 0u; i < pixels; ++i) {
            if ((i & 255u) == 0u) {
                status = interruptStatus(started, timeoutMilliseconds,
                                         isCancelled, cancelUser);
                if (status != Status::Ok) return status;
            }
            float r = staged[i * 4u], g = staged[i * 4u + 1u],
                  b = staged[i * 4u + 2u];
            if (sat::apply(r, g, b, luminanceRow, settings) !=
                sat::Status::Ok)
                return Status::InvalidArgument;
            captraw::chmixer::applyChannelMixerRgb(mat, r, g, b);
            staged[i * 4u] = r; staged[i * 4u + 1u] = g; staged[i * 4u + 2u] = b;
        }
        status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                                 cancelUser);
        if (status != Status::Ok) return status;
        std::memcpy(output, staged.data(),
                    static_cast<std::size_t>(pixels) * 16u);
        return Status::Ok;
    } catch (const std::bad_alloc &) {
        return Status::AllocationFailed;
    }
}

Status saturationChmixerExposureSession(
    Session* session, const float* input, float* output,
    std::uint32_t pixels, const sat::Settings& settings,
    const std::array<float, 3>& luminanceRow, const float* matrix, float ev,
    std::uint32_t timeoutMilliseconds, CancelCheck isCancelled,
    void* cancelUser) {
    if (session == nullptr) return Status::InvalidArgument;
    const Status valid = validateInput(input, output, pixels, settings);
    if (valid != Status::Ok) return valid;
    if (matrix == nullptr || !std::isfinite(ev) || ev < -16.0f || ev > 16.0f ||
        !std::isfinite(luminanceRow[0]) || !std::isfinite(luminanceRow[1]) ||
        !std::isfinite(luminanceRow[2]))
        return Status::InvalidArgument;
    for (std::uint32_t i = 0u; i < 9u; ++i)
        if (!std::isfinite(matrix[i])) return Status::InvalidArgument;
    const auto started = std::chrono::steady_clock::now();
    auto interrupted = [&] {
        return interruptStatus(started, timeoutMilliseconds, isCancelled,
                               cancelUser);
    };
    Status status = interrupted();
    if (status != Status::Ok) return status;
#ifndef _WIN32
    return Status::UnsupportedPlatform;
#else
    if (session->lost ||
        FAILED(session->device->GetDeviceRemovedReason())) {
        session->lost = true;
        return Status::DeviceLost;
    }
    status = ensureCapacity(*session, pixels);
    if (status != Status::Ok) return status;
    const UINT bytes = static_cast<UINT>(
        static_cast<std::uint64_t>(pixels) * kBytesPerPixel);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(session->context->Map(session->input.Get(), 0u,
                                     D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) ||
        mapped.pData == nullptr)
        return deviceFailure(*session);
    std::memcpy(mapped.pData, input, bytes);
    session->context->Unmap(session->input.Get(), 0u);
    status = interrupted();
    if (status != Status::Ok) return status;
    struct SatParams {
        float s; float v; std::uint32_t n; std::uint32_t p;
        float r; float g; float b; float p2;
    } sat{settings.saturation, settings.vibrance, pixels, 0u,
          luminanceRow[0], luminanceRow[1], luminanceRow[2], 0.0f};
    struct MixParams {
        float rows[12]; std::uint32_t n; std::uint32_t p[3];
    } mix{};
    for (std::uint32_t r = 0u; r < 3u; ++r)
        for (std::uint32_t c = 0u; c < 3u; ++c)
            mix.rows[r * 4u + c] = matrix[r * 3u + c];
    mix.n = pixels;
    struct ExpParams {
        float gain; float p1; std::uint32_t n; std::uint32_t p2;
        float p3; float p4; float p5; float p6;
    } exp{static_cast<float>(std::exp2(static_cast<double>(ev))),
          0.0f, pixels, 0u, 0.0f, 0.0f, 0.0f, 0.0f};
    session->context->UpdateSubresource(session->cb.Get(), 0u, nullptr, &sat, 0u, 0u);
    session->context->UpdateSubresource(session->chmixerCb.Get(), 0u, nullptr, &mix, 0u, 0u);
    session->context->UpdateSubresource(session->exposureCb.Get(), 0u, nullptr, &exp, 0u, 0u);
    const UINT groups = (pixels + 63u) / 64u;
    ID3D11UnorderedAccessView* nullUav = nullptr;
    ID3D11ShaderResourceView* inView[] = {session->srv.Get()};
    ID3D11UnorderedAccessView* outView[] = {session->uav.Get()};
    ID3D11Buffer* satCb[] = {session->cb.Get()};
    ID3D11ComputeShader* satShader[] = {session->shader.Get()};
    session->context->CSSetShader(satShader[0], nullptr, 0u);
    session->context->CSSetShaderResources(0u, 1u, inView);
    session->context->CSSetUnorderedAccessViews(0u, 1u, outView, nullptr);
    session->context->CSSetConstantBuffers(0u, 1u, satCb);
    session->context->Dispatch(groups, 1u, 1u);
    session->context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    status = interrupted();
    if (status != Status::Ok) return status;
    ID3D11ShaderResourceView* outSrv[] = {session->outputSrv.Get()};
    ID3D11UnorderedAccessView* midView[] = {session->midUav.Get()};
    ID3D11Buffer* mixCb[] = {session->chmixerCb.Get()};
    ID3D11ComputeShader* mixShader[] = {session->chmixerShader.Get()};
    session->context->CSSetShader(mixShader[0], nullptr, 0u);
    session->context->CSSetShaderResources(0u, 1u, outSrv);
    session->context->CSSetUnorderedAccessViews(0u, 1u, midView, nullptr);
    session->context->CSSetConstantBuffers(0u, 1u, mixCb);
    session->context->Dispatch(groups, 1u, 1u);
    session->context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    status = interrupted();
    if (status != Status::Ok) return status;
    ID3D11ShaderResourceView* midSrvView[] = {session->midSrv.Get()};
    ID3D11Buffer* expCb[] = {session->exposureCb.Get()};
    ID3D11ComputeShader* expShader[] = {session->exposureShader.Get()};
    session->context->CSSetShader(expShader[0], nullptr, 0u);
    session->context->CSSetShaderResources(0u, 1u, midSrvView);
    session->context->CSSetUnorderedAccessViews(0u, 1u, outView, nullptr);
    session->context->CSSetConstantBuffers(0u, 1u, expCb);
    session->context->Dispatch(groups, 1u, 1u);
    session->context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    session->context->CopyResource(session->staging.Get(), session->output.Get());
    if (FAILED(session->context->Map(session->staging.Get(), 0u,
                                     D3D11_MAP_READ, 0u, &mapped)) ||
        mapped.pData == nullptr)
        return deviceFailure(*session);
    status = interrupted();
    if (status == Status::Ok)
        std::memcpy(output, mapped.pData, bytes);
    session->context->Unmap(session->staging.Get(), 0u);
    return status;
#endif
}

Status saturationChmixerExposureWithFallback(
    const float* input, float* output, std::uint32_t pixels,
    const sat::Settings& settings, const std::array<float, 3>& luminanceRow,
    const float* matrix, float ev, std::uint32_t timeoutMilliseconds,
    CancelCheck isCancelled, void* cancelUser, bool* usedGpu) {
    if (usedGpu != nullptr) *usedGpu = false;
    const Status valid = validateInput(input, output, pixels, settings);
    if (valid != Status::Ok) return valid;
    if (matrix == nullptr || !std::isfinite(ev) || ev < -16.0f || ev > 16.0f ||
        !std::isfinite(luminanceRow[0]) || !std::isfinite(luminanceRow[1]) ||
        !std::isfinite(luminanceRow[2]))
        return Status::InvalidArgument;
    for (std::uint32_t i = 0u; i < 9u; ++i)
        if (!std::isfinite(matrix[i])) return Status::InvalidArgument;
    const auto started = std::chrono::steady_clock::now();
    Session* session = nullptr;
    Status status = createSession(&session);
    if (status == Status::Ok) {
        status = saturationChmixerExposureSession(
            session, input, output, pixels, settings, luminanceRow, matrix, ev,
            timeoutMilliseconds, isCancelled, cancelUser);
        destroySession(session);
        if (status == Status::Ok) {
            if (usedGpu != nullptr) *usedGpu = true;
            return Status::Ok;
        }
    }
    if (!recoverableWithCpu(status)) return status;
    status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                             cancelUser);
    if (status != Status::Ok) return status;
    try {
        std::vector<float> staged(
            input, input + static_cast<std::size_t>(pixels) * 4u);
        captraw::chmixer::Matrix3f mat{};
        for (std::uint32_t row = 0u; row < 3u; ++row)
            for (std::uint32_t col = 0u; col < 3u; ++col)
                mat.m[row][col] = matrix[row * 3u + col];
        const double factor = std::exp2(static_cast<double>(ev));
        for (std::uint32_t i = 0u; i < pixels; ++i) {
            if ((i & 255u) == 0u) {
                status = interruptStatus(started, timeoutMilliseconds,
                                         isCancelled, cancelUser);
                if (status != Status::Ok) return status;
            }
            float r = staged[i * 4u], g = staged[i * 4u + 1u],
                  b = staged[i * 4u + 2u];
            if (sat::apply(r, g, b, luminanceRow, settings) !=
                sat::Status::Ok)
                return Status::InvalidArgument;
            captraw::chmixer::applyChannelMixerRgb(mat, r, g, b);
            staged[i * 4u] = static_cast<float>(static_cast<double>(r) * factor);
            staged[i * 4u + 1u] = static_cast<float>(static_cast<double>(g) * factor);
            staged[i * 4u + 2u] = static_cast<float>(static_cast<double>(b) * factor);
        }
        status = interruptStatus(started, timeoutMilliseconds, isCancelled,
                                 cancelUser);
        if (status != Status::Ok) return status;
        std::memcpy(output, staged.data(),
                    static_cast<std::size_t>(pixels) * 16u);
        return Status::Ok;
    } catch (const std::bad_alloc &) {
        return Status::AllocationFailed;
    }
}
} // namespace captraw::d3d11
