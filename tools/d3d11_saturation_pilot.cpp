// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
// Functional/perf D3D11 Compute Shader 5.0 pilot for the CPU saturation
// reference. Not a production backend. Requires a hardware D3D11 device.
#include "captraw/saturation.hpp"

#ifdef _WIN32
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {
constexpr std::uint32_t kDefaultPixels = 1048576u;
constexpr std::uint32_t kMaxPixels = 16777216u;
constexpr std::uint32_t kMaxIterations = 200u;
constexpr std::uint32_t kMinThresholdIterations = 20u;
constexpr double kRequiredSpeedup = 1.5;

struct Pixel {
    float r;
    float g;
    float b;
    float a;
};

double percentile(std::vector<double> values, double fraction) {
    std::sort(values.begin(), values.end());
    const std::size_t rank = static_cast<std::size_t>(
        std::ceil(fraction * static_cast<double>(values.size())));
    return values[rank == 0u ? 0u : rank - 1u];
}

void usage() {
    std::cerr << "usage: captraw_d3d11_saturation_pilot [--elements N]\n"
                 "       [--iterations N] [--require-threshold] [--json]\n";
}

bool parseU32(const char* text, std::uint32_t& value) {
    if (text == nullptr || text[0] == '\0') return false;
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(text, &end, 10);
    if (end == text || *end != '\0' || parsed > 0xfffffffful) return false;
    value = static_cast<std::uint32_t>(parsed);
    return true;
}
} // namespace

int main(int argc, char** argv) {
    std::uint32_t pixels = kDefaultPixels;
    std::uint32_t iterations = 1u;
    bool requireThreshold = false;
    bool json = false;
    for (int i = 1; i < argc; ++i) {
        const std::string arg(argv[i]);
        if (arg == "--json") json = true;
        else if (arg == "--require-threshold") requireThreshold = true;
        else if (arg == "--elements" || arg == "--iterations") {
            if (i + 1 >= argc) { usage(); return 2; }
            std::uint32_t value = 0u;
            if (!parseU32(argv[++i], value)) { usage(); return 2; }
            if (arg == "--elements") pixels = value;
            else iterations = value;
        } else { usage(); return 2; }
    }
    if (pixels < 1u || pixels > kMaxPixels || iterations < 1u ||
        iterations > kMaxIterations ||
        (requireThreshold && iterations < kMinThresholdIterations)) {
        usage();
        return 2;
    }
#ifndef _WIN32
    std::cerr << "d3d11_saturation_pilot: Windows only\n";
    return 3;
#else
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    D3D_FEATURE_LEVEL level{};
    const HRESULT created = D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0u, nullptr, 0u,
        D3D11_SDK_VERSION, &device, &level, &context);
    if (FAILED(created) || device == nullptr || context == nullptr ||
        level < D3D_FEATURE_LEVEL_11_0) {
        std::cerr << "d3d11_saturation_pilot: hardware D3D11 FL11 unavailable\n";
        return 4;
    }
    const char* hlsl = R"(
cbuffer Params : register(b0) {
    float gSaturation;
    float gVibrance;
    uint gCount;
    uint gPad;
};
struct Pixel { float r; float g; float b; float a; };
StructuredBuffer<Pixel> source : register(t0);
RWStructuredBuffer<Pixel> target : register(u0);
float vibranceDelta(float x, float factor) {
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
    if (i >= gCount) return;
    Pixel p = source[i];
    float saturation = 1.0 + gSaturation / 100.0;
    float vibrance = 1.0 - gVibrance / 1000.0;
    float l = p.r * 0.2126729 + p.g * 0.7151521 + p.b * 0.072175;
    float rl = p.r - l;
    float gl = p.g - l;
    float bl = p.b - l;
    if (gVibrance != 0.0) {
        rl = vibranceDelta(rl, vibrance);
        gl = vibranceDelta(gl, vibrance);
        bl = vibranceDelta(bl, vibrance);
    }
    p.r = max(l + saturation * rl, 1.0 / 65536.0);
    p.g = max(l + saturation * gl, 1.0 / 65536.0);
    p.b = max(l + saturation * bl, 1.0 / 65536.0);
    target[i] = p;
}
)";
    ID3DBlob* code = nullptr;
    ID3DBlob* errors = nullptr;
    const HRESULT compiled = D3DCompile(
        hlsl, std::strlen(hlsl), "saturation", nullptr, nullptr, "main",
        "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0u, &code, &errors);
    if (FAILED(compiled) || code == nullptr) {
        std::cerr << "d3d11_saturation_pilot: shader compile failed\n";
        return 5;
    }
    ID3D11ComputeShader* shader = nullptr;
    if (FAILED(device->CreateComputeShader(code->GetBufferPointer(),
                                           code->GetBufferSize(), nullptr,
                                           &shader))) {
        code->Release();
        return 5;
    }
    code->Release();
    if (errors != nullptr) errors->Release();

    std::vector<Pixel> input(pixels);
    std::vector<Pixel> cpuOutput(pixels);
    for (std::uint32_t i = 0u; i < pixels; ++i) {
        const int raw = static_cast<int>((i * 37u + 11u) % 4001u) - 1000;
        input[i] = {static_cast<float>(raw) * 16.0f,
                    static_cast<float>(i % 65536u),
                    static_cast<float>((i * 13u) % 65536u), 1.0f};
    }
    D3D11_BUFFER_DESC desc{};
    desc.ByteWidth = pixels * sizeof(Pixel);
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    desc.StructureByteStride = sizeof(Pixel);
    D3D11_SUBRESOURCE_DATA init{input.data(), 0u, 0u};
    ID3D11Buffer* inBuffer = nullptr;
    if (FAILED(device->CreateBuffer(&desc, &init, &inBuffer))) return 6;
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    ID3D11Buffer* outBuffer = nullptr;
    if (FAILED(device->CreateBuffer(&desc, nullptr, &outBuffer))) return 6;
    D3D11_BUFFER_DESC stagingDesc{};
    stagingDesc.ByteWidth = desc.ByteWidth;
    stagingDesc.Usage = D3D11_USAGE_STAGING;
    stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Buffer* staging = nullptr;
    if (FAILED(device->CreateBuffer(&stagingDesc, nullptr, &staging))) return 6;
    D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_UNKNOWN;
    srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    srvDesc.Buffer.NumElements = pixels;
    ID3D11ShaderResourceView* srv = nullptr;
    if (FAILED(device->CreateShaderResourceView(inBuffer, &srvDesc, &srv))) return 6;
    D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
    uavDesc.Format = DXGI_FORMAT_UNKNOWN;
    uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    uavDesc.Buffer.NumElements = pixels;
    ID3D11UnorderedAccessView* uav = nullptr;
    if (FAILED(device->CreateUnorderedAccessView(outBuffer, &uavDesc, &uav))) return 6;
    struct Params { float saturation; float vibrance; std::uint32_t count; std::uint32_t pad; };
    const Params params{50.0f, 20.0f, pixels, 0u};
    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.ByteWidth = sizeof(Params);
    cbDesc.Usage = D3D11_USAGE_DEFAULT;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    D3D11_SUBRESOURCE_DATA cbInit{&params, 0u, 0u};
    ID3D11Buffer* cb = nullptr;
    if (FAILED(device->CreateBuffer(&cbDesc, &cbInit, &cb))) return 6;
    context->CSSetShader(shader, nullptr, 0u);
    context->CSSetShaderResources(0u, 1u, &srv);
    context->CSSetUnorderedAccessViews(0u, 1u, &uav, nullptr);
    context->CSSetConstantBuffers(0u, 1u, &cb);

    auto cpuRun = [&]() {
        const captraw::sat::Settings settings{50.0f, 20.0f};
        for (std::uint32_t i = 0u; i < pixels; ++i) {
            Pixel p = input[i];
            (void)captraw::sat::apply(p.r, p.g, p.b,
                                      captraw::sat::kSrgbDefaultLuminance,
                                      settings);
            cpuOutput[i] = p;
        }
    };
    cpuRun();
    auto gpuRun = [&]() {
        const UINT groups = (pixels + 63u) / 64u;
        context->Dispatch(groups, 1u, 1u);
        ID3D11UnorderedAccessView* nullUav = nullptr;
        context->CSSetUnorderedAccessViews(0u, 1u, &nullUav, nullptr);
        context->CopyResource(staging, outBuffer);
        context->Flush();
    };
    gpuRun();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(context->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped))) return 7;
    const Pixel* readback = static_cast<const Pixel*>(mapped.pData);
    std::uint64_t mismatches = 0u;
    double maxError = 0.0;
    for (std::uint32_t i = 0u; i < pixels; ++i) {
        const Pixel g = readback[i];
        const Pixel c = cpuOutput[i];
        for (float diff : {std::fabs(g.r - c.r), std::fabs(g.g - c.g),
                           std::fabs(g.b - c.b)}) {
            maxError = (std::max)(maxError, static_cast<double>(diff));
            if (!std::isfinite(diff) || diff > 0.25f) {
                if (mismatches < 1000000u) ++mismatches;
            }
        }
    }
    context->Unmap(staging, 0u);
    std::vector<double> cpuMs, gpuMs;
    for (std::uint32_t it = 0u; it < iterations; ++it) {
        auto t0 = std::chrono::steady_clock::now();
        cpuRun();
        auto t1 = std::chrono::steady_clock::now();
        cpuMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        t0 = std::chrono::steady_clock::now();
        gpuRun();
        if (FAILED(context->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped))) return 7;
        context->Unmap(staging, 0u);
        t1 = std::chrono::steady_clock::now();
        gpuMs.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
    }
    const double cpu50 = percentile(cpuMs, 0.5), cpu95 = percentile(cpuMs, 0.95);
    const double gpu50 = percentile(gpuMs, 0.5), gpu95 = percentile(gpuMs, 0.95);
    const double sp50 = cpu50 / gpu50, sp95 = cpu95 / gpu95;
    const bool passed = sp50 >= kRequiredSpeedup && sp95 >= kRequiredSpeedup;
    const bool ok = mismatches == 0u;
    if (json) {
        std::cout << "{\"backend\":\"d3d11\",\"shaderModel\":\"cs_5_0\",\"elements\":"
                  << pixels << ",\"iterations\":" << iterations
                  << ",\"mismatches\":" << mismatches << ",\"maxAbsoluteError\":"
                  << maxError << ",\"cpuP50Milliseconds\":" << cpu50
                  << ",\"cpuP95Milliseconds\":" << cpu95
                  << ",\"gpuP50Milliseconds\":" << gpu50
                  << ",\"gpuP95Milliseconds\":" << gpu95
                  << ",\"speedupP50\":" << sp50 << ",\"speedupP95\":" << sp95
                  << ",\"requiredSpeedup\":" << kRequiredSpeedup
                  << ",\"thresholdPassed\":" << (passed ? "true" : "false")
                  << ",\"ok\":" << (ok ? "true" : "false") << "}\n";
    } else {
        std::cout << "d3d11 saturation pixels=" << pixels << " iterations=" << iterations
                  << " mismatches=" << mismatches << " maxAbsErr=" << maxError
                  << " cpuP50=" << cpu50 << " cpuP95=" << cpu95
                  << " gpuP50=" << gpu50 << " gpuP95=" << gpu95
                  << " speedupP50=" << sp50 << " speedupP95=" << sp95
                  << " thresholdPassed=" << (passed ? "true" : "false") << "\n";
    }
    cb->Release(); uav->Release(); srv->Release(); staging->Release();
    outBuffer->Release(); inBuffer->Release(); shader->Release();
    context->Release(); device->Release();
    if (!ok) return 6;
    return (requireThreshold && !passed) ? 8 : 0;
#endif
}
