// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/abi.h"

extern "C" {

CAPTRAW_KERNEL_API captraw_status captraw_abi_version_query(
    captraw_version *out_version) CAPTRAW_KERNEL_NOEXCEPT {
    if (out_version == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    const captraw_version version = {
        CAPTRAW_KERNEL_ABI_MAJOR, CAPTRAW_KERNEL_ABI_MINOR,
        CAPTRAW_KERNEL_ABI_PATCH};
    *out_version = version;
    return CAPTRAW_OK;
}

CAPTRAW_KERNEL_API const char *captraw_status_message(
    captraw_status status) CAPTRAW_KERNEL_NOEXCEPT {
    switch (status) {
        case CAPTRAW_OK:
            return "ok";
        case CAPTRAW_ERR_INVALID_ARGUMENT:
            return "invalid argument";
        case CAPTRAW_ERR_INVALID_BUFFER:
            return "invalid buffer";
        case CAPTRAW_ERR_UNSUPPORTED_FORMAT:
            return "unsupported pixel format";
        case CAPTRAW_ERR_UNSUPPORTED_BACKEND:
            return "unsupported backend";
        case CAPTRAW_ERR_CANCELLED:
            return "cancelled";
        case CAPTRAW_ERR_BUFFER_TOO_SMALL:
            return "buffer too small";
        case CAPTRAW_ERR_ABI_MISMATCH:
            return "ABI mismatch";
        case CAPTRAW_ERR_INVALID_MODULE:
            return "invalid module";
        case CAPTRAW_ERR_INVALID_OPERATOR:
            return "invalid operator";
        case CAPTRAW_ERR_ALLOCATION_FAILED:
            return "allocation failed";
        case CAPTRAW_ERR_INTERNAL:
            return "internal error";
        default:
            return "unknown status";
    }
}

}  // extern "C"
