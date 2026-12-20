// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_CANCEL_H
#define CAPTRAW_CANCEL_H

#include "captraw/abi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Cooperative cancellation callback. A non-zero return requests cancellation.
 * A C++ exception escaping the callback is treated as cancellation. */
typedef int32_t (*captraw_cancel_check_fn)(void *user_data);

typedef struct captraw_cancel_token {
    void *user_data;
    captraw_cancel_check_fn is_cancelled;
} captraw_cancel_token;

/* NULL-safe: a NULL token or NULL callback means "not cancelled". Returns 1
 * only when cancellation is requested. The token is borrowed for the call. */
CAPTRAW_KERNEL_API int32_t captraw_cancel_requested(
    const captraw_cancel_token *token) CAPTRAW_KERNEL_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* CAPTRAW_CANCEL_H */
