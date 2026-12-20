// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/allocator.h"

extern "C" {

CAPTRAW_KERNEL_API int32_t captraw_allocator_valid(
    const captraw_allocator *allocator) CAPTRAW_KERNEL_NOEXCEPT {
    if (allocator == nullptr || allocator->allocate == nullptr ||
        allocator->free == nullptr) {
        return 0;
    }
    return 1;
}

}  // extern "C"
