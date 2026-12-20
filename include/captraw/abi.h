// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_ABI_H
#define CAPTRAW_ABI_H

#include <stdint.h>

#if defined(_WIN32) && defined(CAPTRAW_KERNEL_SHARED)
#  if defined(CAPTRAW_KERNEL_BUILD)
#    define CAPTRAW_KERNEL_API __declspec(dllexport)
#  else
#    define CAPTRAW_KERNEL_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define CAPTRAW_KERNEL_API __attribute__((visibility("default")))
#else
#  define CAPTRAW_KERNEL_API
#endif

#ifdef __cplusplus
#  define CAPTRAW_KERNEL_NOEXCEPT noexcept
extern "C" {
#else
#  define CAPTRAW_KERNEL_NOEXCEPT
#endif

#ifdef __cplusplus
#  define CAPTRAW_KERNEL_STATIC_ASSERT(condition, message) \
    static_assert(condition, message)
#else
#  define CAPTRAW_KERNEL_STATIC_ASSERT(condition, message) \
    _Static_assert(condition, message)
#endif

/* Candidate ABI 1.0. ABI changes that are not backward compatible increment
 * CAPTRAW_KERNEL_ABI_MAJOR. All public headers use fixed-width C types only. */
#define CAPTRAW_KERNEL_ABI_MAJOR 1u
#define CAPTRAW_KERNEL_ABI_MINOR 0u
#define CAPTRAW_KERNEL_ABI_PATCH 0u

typedef struct captraw_version {
    uint32_t major;
    uint32_t minor;
    uint32_t patch;
} captraw_version;

typedef enum captraw_status {
    CAPTRAW_OK = 0,
    CAPTRAW_ERR_INVALID_ARGUMENT = 1,
    CAPTRAW_ERR_INVALID_BUFFER = 2,
    CAPTRAW_ERR_UNSUPPORTED_FORMAT = 3,
    CAPTRAW_ERR_UNSUPPORTED_BACKEND = 4,
    CAPTRAW_ERR_CANCELLED = 5,
    CAPTRAW_ERR_BUFFER_TOO_SMALL = 6,
    CAPTRAW_ERR_ABI_MISMATCH = 7,
    CAPTRAW_ERR_INVALID_MODULE = 8,
    CAPTRAW_ERR_INVALID_OPERATOR = 9,
    CAPTRAW_ERR_ALLOCATION_FAILED = 10,
    CAPTRAW_ERR_INTERNAL = 11
} captraw_status;

CAPTRAW_KERNEL_STATIC_ASSERT(
    sizeof(captraw_status) == 4, "captraw_status must be a 32-bit enum");

/* NULL-safe; on success writes the ABI version implemented by the library. */
CAPTRAW_KERNEL_API captraw_status captraw_abi_version_query(
    captraw_version *out_version) CAPTRAW_KERNEL_NOEXCEPT;

/* NULL-safe and never returns NULL. Unknown status values map to a generic
 * message. The returned string has static storage duration. */
CAPTRAW_KERNEL_API const char *captraw_status_message(
    captraw_status status) CAPTRAW_KERNEL_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* CAPTRAW_ABI_H */
