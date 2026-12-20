// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/module_loader.h"

namespace {

const captraw_module_descriptor kBadAbiDescriptor = {
    {
        "captraw.example.badabi",
        {1u, 0u, 0u},
        {
            CAPTRAW_KERNEL_ABI_MAJOR + 1u,
            CAPTRAW_KERNEL_ABI_MINOR,
            CAPTRAW_KERNEL_ABI_PATCH,
        },
        CAPTRAW_BACKEND_FLAG_CPU,
        "GPL-3.0-or-later",
        "CaptRAW Contributors",
    },
    nullptr,
    0u,
};

}  // namespace

extern "C" {

CAPTRAW_MODULE_EXPORT const captraw_module_descriptor *captraw_module_query_v1(
    void) CAPTRAW_KERNEL_NOEXCEPT {
    return &kBadAbiDescriptor;
}

}  // extern "C"
