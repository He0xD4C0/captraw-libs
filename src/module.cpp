// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/module.h"

#include "internal.hpp"

extern "C" {

CAPTRAW_KERNEL_API captraw_status captraw_module_manifest_validate(
    const captraw_module_manifest *manifest) CAPTRAW_KERNEL_NOEXCEPT {
    if (manifest == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    if (!captraw_internal::id_is_valid(manifest->id) ||
        manifest->license == nullptr || manifest->license[0] == '\0' ||
        manifest->origin == nullptr || manifest->origin[0] == '\0') {
        return CAPTRAW_ERR_INVALID_MODULE;
    }
    const uint32_t known_backends = CAPTRAW_BACKEND_FLAG_CPU |
                                    CAPTRAW_BACKEND_FLAG_VULKAN |
                                    CAPTRAW_BACKEND_FLAG_D3D11;
    if (manifest->backend_mask == 0u ||
        (manifest->backend_mask & ~known_backends) != 0u) {
        return CAPTRAW_ERR_INVALID_MODULE;
    }
    if (manifest->abi_version.major != CAPTRAW_KERNEL_ABI_MAJOR ||
        manifest->abi_version.minor > CAPTRAW_KERNEL_ABI_MINOR) {
        return CAPTRAW_ERR_ABI_MISMATCH;
    }
    return CAPTRAW_OK;
}

}  // extern "C"
