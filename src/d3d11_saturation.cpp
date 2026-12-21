// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/d3d11.hpp"

#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <wrl/client.h>
#endif

namespace captraw::d3d11 {

Status saturationRgbaf32Ex(const float* input, float* output,
                           std::uint32_t pixels,
                           const sat::Settings& settings,
                           std::uint32_t timeoutMilliseconds,
                           CancelCheck isCancelled, void* cancelUser) {
    if (input == nullptr || output == nullptr || pixels == 0u ||
        !std::isfinite(settings.saturation) ||
        !std::isfinite(settings.vibrance)) {
        return Status::InvalidArgument;
    }
    const auto in0 = reinterpret_cast<std::uintptr_t>(input);
    const auto in1 = in0 + static_cast<std::uintptr_t>(pixels) * 16u;
    const auto out0 = reinterpret_cast<std::uintptr_t>(output);
    const auto out1 = out0 + static_cast<std::uintptr_t>(pixels) * 16u;
    if (in1 < in0 || out1 < out0) return Status::InvalidArgument;
    if (in0 < out1 && out0 < in1) return Status::InvalidArgument;
    for (std::uint32_t i = 0; i < pixels; ++i) {
        if (!std::isfinite(input[i * 4u]) ||
            !std::isfinite(input[i * 4u + 1u]) ||
            !std::isfinite(input[i * 4u + 2u])) {
            return Status::InvalidArgument;
        }
    }
    if (settings.saturation == 0.0f && settings.vibrance == 0.0f) {
        std::memcpy(output, input,
                    static_cast<std::size_t>(pixels) * 4u * sizeof(float));
        return Status::Ok;
    }
    const auto started = std::chrono::steady_clock::now();
    auto interrupted = [&]() -> Status {
        if (isCancelled != nullptr && isCancelled(cancelUser) != 0)
            return Status::Cancelled;
        if (timeoutMilliseconds != 0u) {
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started);
            if (elapsed.count() >= static_cast<long long>(timeoutMilliseconds))
                return Status::Timeout;
        }
        return Status::Ok;
    };
    const Status before = interrupted();
    if (before != Status::Ok) return before;
#ifndef _WIN32
    return Status::UnsupportedPlatform;
#else
    using Microsoft::WRL::ComPtr;
    struct Params {
        float saturation;
        float vibrance;
        std::uint32_t count;
        std::uint32_t pad;
    };
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level{};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
                                 0u, nullptr, 0u, D3D11_SDK_VERSION,
                                 device.GetAddressOf(), &level,
                                 context.GetAddressOf())) ||
        level < D3D_FEATURE_LEVEL_11_0) {
        return Status::Unavailable;
    }
    const char* hlsl = R"(
cbuffer Params : register(b0) { float gS; float gV; uint gN; uint gPad; };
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
    float l = p.r * 0.2126729 + p.g * 0.7151521 + p.b * 0.072175;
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
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3DCompile(hlsl, std::strlen(hlsl), "saturation", nullptr,
                          nullptr, "main", "cs_5_0",
                          D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u,
                          code.GetAddressOf(), errors.GetAddressOf()))) {
        return Status::DeviceError;
    }
    ComPtr<ID3D11ComputeShader> shader;
    if (FAILED(device->CreateComputeShader(code->GetBufferPointer(),
                                           code->GetBufferSize(), nullptr,
                                           shader.GetAddressOf()))) {
        return Status::DeviceError;
    }
    const std::uint32_t bytes = pixels * 16u;
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = bytes;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    desc.StructureByteStride = 16u;
    D3D11_SUBRESOURCE_DATA init{input, 0u, 0u};
    ComPtr<ID3D11Buffer> inBuffer;
    if (FAILED(device->CreateBuffer(&desc, &init, inBuffer.GetAddressOf()))) {
        return Status::DeviceError;
    }
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    ComPtr<ID3D11Buffer> outBuffer;
    if (FAILED(device->CreateBuffer(&desc, nullptr, outBuffer.GetAddressOf()))) {
        return Status::DeviceError;
    }
    D3D11_BUFFER_DESC stDesc{};
    stDesc.ByteWidth = bytes;
    stDesc.Usage = D3D11_USAGE_STAGING;
    stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Buffer> staging;
    if (FAILED(device->CreateBuffer(&stDesc, nullptr, staging.GetAddressOf()))) {
        return Status::DeviceError;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_UNKNOWN;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srvDesc.Buffer.NumElements = pixels;
    ComPtr<ID3D11ShaderResourceView> srv;
    if (FAILED(device->CreateShaderResourceView(inBuffer.Get(), &srvDesc,
                                                srv.GetAddressOf()))) {
        return Status::DeviceError;
    }
    D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
    uavDesc.Format = DXGI_FORMAT_UNKNOWN;
    uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uavDesc.Buffer.NumElements = pixels;
    ComPtr<ID3D11UnorderedAccessView> uav;
    if (FAILED(device->CreateUnorderedAccessView(outBuffer.Get(), &uavDesc,
                                                  uav.GetAddressOf()))) {
        return Status::DeviceError;
    }
    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(Params);
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    const Params params{settings.saturation, settings.vibrance, pixels, 0u};
    D3D11_SUBRESOURCE_DATA cbInit{&params, 0u, 0u};
    ComPtr<ID3D11Buffer> cb;
    if (FAILED(device->CreateBuffer(&cbDesc, &cbInit, cb.GetAddressOf()))) {
        return Status::DeviceError;
    }
    ID3D11ShaderResourceView* views[] = {srv.Get()};
    ID3D11UnorderedAccessView* uavs[] = {uav.Get()};
    ID3D11Buffer* cbs[] = {cb.Get()};
    ID3D11ComputeShader* shaders[] = {shader.Get()};
    context->CSSetShader(shaders[0], nullptr, 0u);
    context->CSSetShaderResources(0u, 1u, views);
    context->CSSetUnorderedAccessViews(0u, 1u, uavs, nullptr);
    context->CSSetConstantBuffers(0u, 1u, cbs);
    const Status beforeDispatch = interrupted();
    if (beforeDispatch != Status::Ok) return beforeDispatch;
    context->Dispatch((pixels + 63u) / 64u, 1u, 1u);
    ID3D11UnorderedAccessView* nullUav = nullptr;
    context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
    context->CopyResource(staging.Get(), outBuffer.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging.Get(), 0u, D3D11_MAP_READ, 0u, &mapped)) ||
        mapped.pData == nullptr) {
        return Status::DeviceError;
    }
    const Status afterMap = interrupted();
    if (afterMap != Status::Ok) {
        context->Unmap(staging.Get(), 0u);
        return afterMap;
    }
    std::memcpy(output, mapped.pData, bytes);
    context->Unmap(staging.Get(), 0u);
    return Status::Ok;
#endif
}

Status saturationRgbaf32(const float* input, float* output,
                         std::uint32_t pixels,
                         const sat::Settings& settings) {
    return saturationRgbaf32Ex(input, output, pixels, settings, 0u, nullptr,
                               nullptr);
}
} // namespace captraw::d3d11
