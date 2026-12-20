// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/module_loader.h"

extern "C" {

CAPTRAW_MODULE_EXPORT int32_t captraw_test_no_entry_marker(
    void) CAPTRAW_KERNEL_NOEXCEPT {
    return 1;
}

}  // extern "C"
