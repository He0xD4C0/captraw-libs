// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_ALLOCATOR_H
#define CAPTRAW_ALLOCATOR_H

#include "captraw/abi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Host-owned allocation callbacks. allocate returns NULL on failure and must
 * return storage aligned for any fundamental C++ type (at least 4 bytes for
 * float buffers). free is called with the same user_data and pointer. Neither
 * callback may retain kernel-owned memory after free returns. */
typedef void *(*captraw_alloc_fn)(void *user_data, uint64_t size_bytes);
typedef void (*captraw_free_fn)(void *user_data, void *ptr);

typedef struct captraw_allocator {
    void *user_data;
    captraw_alloc_fn allocate;
    captraw_free_fn free;
} captraw_allocator;

/* Returns 1 when allocator and both callbacks are non-NULL, otherwise 0. */
CAPTRAW_KERNEL_API int32_t captraw_allocator_valid(
    const captraw_allocator *allocator) CAPTRAW_KERNEL_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* CAPTRAW_ALLOCATOR_H */
