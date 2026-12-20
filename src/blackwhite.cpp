// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2019 Alberto Griggio <alberto.griggio@gmail.com>
// Copyright (C) 2026 CaptRAW Contributors
//
// Adapted from ART (artraweditor/ART) src/engine/ipbw.cc at commit
// 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b. See blackwhite.hpp for scope.

#include "captraw/blackwhite.hpp"

#include <array>
#include <cmath>
#include <utility>

namespace captraw::bw {
namespace {

struct NamedTriple {
    std::string_view name;
    std::array<float, 3> value;
};

struct NamedQuad {
    std::string_view name;
    std::array<float, 4> value;
};

constexpr NamedTriple kMixerPresets[] = {
    {"NormalContrast", {43.f, 33.f, 30.f}},
    {"Panchromatic", {33.3f, 33.3f, 33.3f}},
    {"HyperPanchromatic", {41.f, 25.f, 34.f}},
    {"LowSensitivity", {27.f, 27.f, 46.f}},
    {"HighSensitivity", {30.f, 28.f, 42.f}},
    {"Orthochromatic", {0.f, 42.f, 58.f}},
    {"HighContrast", {40.f, 34.f, 60.f}},
    {"Luminance", {30.f, 59.f, 11.f}},
    {"Landscape", {66.f, 24.f, 10.f}},
    {"Portrait", {54.f, 44.f, 12.f}},
    {"InfraRed", {-40.f, 200.f, -17.f}},
};

constexpr NamedQuad kFilters[] = {
    {"None", {1.f, 1.f, 1.f, 1.f}},
    {"Red", {1.f, 0.05f, 0.f, 1.08f}},
    {"Orange", {1.f, 0.6f, 0.f, 1.35f}},
    {"Yellow", {1.f, 1.f, 0.05f, 1.23f}},
    {"YellowGreen", {0.6f, 1.f, 0.3f, 1.32f}},
    {"Green", {0.2f, 1.f, 0.3f, 1.41f}},
    {"Cyan", {0.05f, 1.f, 1.f, 1.23f}},
    {"Blue", {0.f, 0.05f, 1.f, 1.20f}},
    {"Purple", {1.f, 0.05f, 1.f, 1.23f}},
};

float clampUnitSum(float sum) noexcept {
    if (sum >= 0.f && sum < 1.f) {
        return 1.f;
    }
    if (sum < 0.f && sum > -1.f) {
        return -1.f;
    }
    return sum;
}

bool validMixerInput(float value) noexcept {
    return std::isfinite(value) && value >= -100.f && value <= 200.f;
}

}  // namespace

const char* statusMessage(Status status) noexcept {
    switch (status) {
        case Status::Ok: return "Ok";
        case Status::InvalidArgument: return "InvalidArgument";
    }
    return "Unknown";
}

Status computeMixerConstants(std::string_view setting, std::string_view filter,
                             float mixerRed, float mixerGreen,
                             float mixerBlue, MixerConstants& out) noexcept {
    if (!validMixerInput(mixerRed) || !validMixerInput(mixerGreen) ||
        !validMixerInput(mixerBlue)) {
        return Status::InvalidArgument;
    }
    // Upstream captures som from the caller's values *before* applying a
    // named preset and uses it for RGB-Abs kcorec.
    float som = mixerRed + mixerGreen + mixerBlue;
    som = clampUnitSum(som);

    for (const NamedTriple& preset : kMixerPresets) {
        if (preset.name == setting) {
            mixerRed = preset.value[0];
            mixerGreen = preset.value[1];
            mixerBlue = preset.value[2];
            break;
        }
    }
    float kcorec = 1.f;
    if (setting == "RGB-Abs" || setting == "ROYGCBPM-Abs") {
        kcorec = som / 100.f;
    }
    const double rrm = mixerRed;
    const double ggm = mixerGreen;
    const double bbm = mixerBlue;

    float somm = mixerRed + mixerGreen + mixerBlue;
    somm = clampUnitSum(somm);
    mixerRed = mixerRed / somm;
    mixerGreen = mixerGreen / somm;
    mixerBlue = mixerBlue / somm;

    float filred = 1.f;
    float filgreen = 1.f;
    float filblue = 1.f;
    float filcor = 1.f;
    for (const NamedQuad& entry : kFilters) {
        if (entry.name == filter) {
            filred = entry.value[0];
            filgreen = entry.value[1];
            filblue = entry.value[2];
            filcor = entry.value[3];
            break;
        }
    }
    mixerRed = mixerRed * filred;
    mixerGreen = mixerGreen * filgreen;
    mixerBlue = mixerBlue * filblue;
    if (mixerRed + mixerGreen + mixerBlue == 0.f) {
        mixerRed += 1.f;
    }
    mixerRed = filcor * mixerRed / (mixerRed + mixerGreen + mixerBlue);
    mixerGreen = filcor * mixerGreen / (mixerRed + mixerGreen + mixerBlue);
    mixerBlue = filcor * mixerBlue / (mixerRed + mixerGreen + mixerBlue);
    if (filter != "None") {
        som = mixerRed + mixerGreen + mixerBlue;
        som = clampUnitSum(som);
        if (setting == "RGB-Abs") {
            kcorec = kcorec * som;
        }
    }
    if (!std::isfinite(mixerRed) || !std::isfinite(mixerGreen) ||
        !std::isfinite(mixerBlue) || !std::isfinite(kcorec) ||
        !std::isfinite(filcor)) {
        return Status::InvalidArgument;
    }
    out.red = mixerRed;
    out.green = mixerGreen;
    out.blue = mixerBlue;
    out.filterCorrection = filcor;
    out.kcorec = kcorec;
    out.rawRed = rrm;
    out.rawGreen = ggm;
    out.rawBlue = bbm;
    return Status::Ok;
}

Status applyMixer(const MixerConstants& constants, float& r, float& g,
                  float& b) noexcept {
    if (!std::isfinite(constants.red) || !std::isfinite(constants.green) ||
        !std::isfinite(constants.blue) || !std::isfinite(constants.kcorec) ||
        !std::isfinite(constants.filterCorrection)) {
        return Status::InvalidArgument;
    }
    const float value =
        (constants.red * r + constants.green * g + constants.blue * b) *
        constants.kcorec;
    r = value;
    g = value;
    b = value;
    return Status::Ok;
}

}  // namespace captraw::bw
