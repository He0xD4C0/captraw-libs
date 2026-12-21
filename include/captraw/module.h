// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_MODULE_H
#define CAPTRAW_MODULE_H

#include "captraw/abi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum captraw_backend {
    CAPTRAW_BACKEND_UNKNOWN = 0,
    CAPTRAW_BACKEND_CPU = 1,
    CAPTRAW_BACKEND_VULKAN = 2,
    // Additive Windows D3D11 compute backend (no change to existing values
    // or ABI major).
    CAPTRAW_BACKEND_D3D11 = 3
} captraw_backend;

CAPTRAW_KERNEL_STATIC_ASSERT(
    sizeof(captraw_backend) == 4, "captraw_backend must be a 32-bit enum");

#define CAPTRAW_BACKEND_FLAG_CPU UINT32_C(0x1)
#define CAPTRAW_BACKEND_FLAG_VULKAN UINT32_C(0x2)
#define CAPTRAW_BACKEND_FLAG_D3D11 UINT32_C(0x4)

/* Module descriptor fields. All strings are borrowed, NUL-terminated UTF-8
 * with static or module lifetime. id must be 1..127 bytes from
 * [A-Za-z0-9._:-]. version is the module's semver. abi_version is the kernel
 * ABI it was built against. backend_mask is a non-zero set of
 * CAPTRAW_BACKEND_FLAG_* bits. license and origin must be non-empty. */
typedef struct captraw_module_manifest {
    const char *id;
    captraw_version version;
    captraw_version abi_version;
    uint32_t backend_mask;
    const char *license;
    const char *origin;
} captraw_module_manifest;

/* Validates manifest structure and ABI compatibility without loading code.
 * NULL manifest returns INVALID_ARGUMENT. Missing/invalid id, license, origin
 * or backend_mask returns INVALID_MODULE. license/origin are only checked for
 * non-empty bytes (not UTF-8 validity) and version is not semver-validated.
 * A different ABI major, or an ABI minor newer than this library, returns
 * ABI_MISMATCH. */
CAPTRAW_KERNEL_API captraw_status captraw_module_manifest_validate(
    const captraw_module_manifest *manifest) CAPTRAW_KERNEL_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* CAPTRAW_MODULE_H */
