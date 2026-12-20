// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_CACHE_KEY_H
#define CAPTRAW_CACHE_KEY_H

#include "captraw/abi.h"
#include "captraw/buffer.h"
#include "captraw/module.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Inputs for a canonical cache key. operator_id uses the identifier rules from
 * module.h. params_hash is the stable 64-bit FNV-1a fingerprint of the
 * operator's canonical serialized parameter bytes, as produced by
 * captraw_params_hash (format version 1); the kernel does not verify how the
 * caller computed it.
 * input_key is caller-owned opaque bytes (for example a content digest) and
 * must be non-NULL with non-zero length. output_roi must be valid, non-empty
 * and within the intended output; input ROI is derived from the operator
 * mapping. input_format/output_format/backend must be recognized. */
typedef struct captraw_cache_key_spec {
    const char *operator_id;
    captraw_version operator_version;
    uint64_t params_hash;
    const uint8_t *input_key;
    uint64_t input_key_size;
    captraw_rect output_roi;
    captraw_pixel_format input_format;
    captraw_pixel_format output_format;
    captraw_backend backend;
} captraw_cache_key_spec;

/* Stable FNV-1a 64-bit fingerprint of a canonical serialized parameter byte
 * sequence: fixed byte order, no padding, no uninitialized bytes, and a fixed
 * numeric encoding (for example little-endian IEEE-754 bits for a gain).
 * Never pass raw C struct memory containing padding/unspecified bytes or
 * native-endian fields directly. It is deterministic across processes and
 * builds, but is NOT cryptographic and must not be used against adversarial
 * collisions. NULL data is allowed only when size_bytes is 0. All input bytes
 * are read before out_hash is written; the result is stored with memcpy, so
 * out_hash may point to any suitably aligned writable 8-byte storage,
 * including bytes inside data or a uint64_t object. On error 0 is written the
 * same way when out_hash is non-NULL. */
CAPTRAW_KERNEL_API captraw_status captraw_params_hash(
    const void *data,
    uint64_t size_bytes,
    uint64_t *out_hash) CAPTRAW_KERNEL_NOEXCEPT;

/* Returns the exact canonical key length in bytes. spec is copied and its
 * strings are read before the output is written, so out_size_bytes may alias
 * storage inside spec. Invalid spec returns INVALID_ARGUMENT,
 * UNSUPPORTED_FORMAT or UNSUPPORTED_BACKEND and zeroes the output. */
CAPTRAW_KERNEL_API captraw_status captraw_cache_key_size(
    const captraw_cache_key_spec *spec,
    uint64_t *out_size_bytes) CAPTRAW_KERNEL_NOEXCEPT;

/* Writes the canonical key in little-endian order:
 *   magic "CRK1" (4) | format version u32 = 1 | ABI major u32 |
 *   id length u32 | id bytes | operator version (3 x u32) |
 *   params hash u64 | input key length u32 | input key bytes |
 *   output ROI (x, y, width, height: 4 x i32) |
 *   input format u32 | output format u32 | backend u32
 * Total = 68 + id length + input key length bytes. No NUL terminators, padding
 * or platform endianness are serialized. If out_bytes is non-NULL but capacity
 * is too small, returns BUFFER_TOO_SMALL, writes nothing, and sets
 * *out_written_bytes to the required length. On success writes exactly the key
 * and reports its length. Inputs (spec, id bytes and input key) are copied or
 * consumed before the output bytes are written: the input key is moved to its
 * final key slot first, the id is copied locally, and out_written_bytes is
 * written last. Thus out_bytes may overlap spec, the id string or the input
 * key storage, and out_written_bytes may alias spec/id/key storage. out_bytes
 * and out_written_bytes must not overlap each other. *out_written_bytes is
 * required and written last: zero on errors other than BUFFER_TOO_SMALL, which
 * reports the required key length. */
CAPTRAW_KERNEL_API captraw_status captraw_cache_key_serialize(
    const captraw_cache_key_spec *spec,
    uint8_t *out_bytes,
    uint64_t out_capacity_bytes,
    uint64_t *out_written_bytes) CAPTRAW_KERNEL_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* CAPTRAW_CACHE_KEY_H */
