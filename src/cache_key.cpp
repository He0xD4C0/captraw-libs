// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/cache_key.h"

#include "captraw/module.h"
#include "internal.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>

namespace {

const std::uint8_t kMagic[4] = {
    static_cast<std::uint8_t>('C'),
    static_cast<std::uint8_t>('R'),
    static_cast<std::uint8_t>('K'),
    static_cast<std::uint8_t>('1'),
};
const std::uint32_t kKeyFormatVersion = 1u;
const std::uint64_t kFixedKeyBytes = 68u;

struct ParsedSpec {
    std::uint64_t id_length;
    std::uint64_t key_length;
    std::uint64_t total_size;
};

void write_u32(
    std::uint8_t *dest, std::uint64_t &offset, std::uint32_t value) noexcept {
    for (unsigned int index = 0u; index < 4u; ++index) {
        dest[offset++] = static_cast<std::uint8_t>(
            (value >> (index * 8u)) & static_cast<std::uint32_t>(0xFFu));
    }
}

void write_u64(
    std::uint8_t *dest, std::uint64_t &offset, std::uint64_t value) noexcept {
    for (unsigned int index = 0u; index < 8u; ++index) {
        dest[offset++] = static_cast<std::uint8_t>(
            (value >> (index * 8u)) & static_cast<std::uint64_t>(0xFFu));
    }
}

void write_i32(
    std::uint8_t *dest, std::uint64_t &offset, std::int32_t value) noexcept {
    write_u32(dest, offset, static_cast<std::uint32_t>(value));
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((no_sanitize("enum")))
#endif
captraw_status prepare_spec(
    const captraw_cache_key_spec *spec, ParsedSpec &parsed) noexcept {
    parsed.id_length = 0u;
    parsed.key_length = 0u;
    parsed.total_size = 0u;
    if (spec == nullptr || !captraw_internal::id_is_valid(spec->operator_id)) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    if (!captraw_internal::pixel_format_is_known(spec->input_format) ||
        !captraw_internal::pixel_format_is_known(spec->output_format)) {
        return CAPTRAW_ERR_UNSUPPORTED_FORMAT;
    }
    if (!captraw_internal::backend_is_known(spec->backend)) {
        return CAPTRAW_ERR_UNSUPPORTED_BACKEND;
    }
    if (!captraw_internal::rect_is_valid(spec->output_roi) ||
        captraw_internal::rect_is_empty(spec->output_roi)) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    if (spec->input_key == nullptr || spec->input_key_size == 0u ||
        spec->input_key_size >
            static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }

    const std::uint64_t id_length =
        static_cast<std::uint64_t>(std::strlen(spec->operator_id));
    parsed.id_length = id_length;
    parsed.key_length = spec->input_key_size;
    parsed.total_size = kFixedKeyBytes + id_length + spec->input_key_size;
    return CAPTRAW_OK;
}

}  // namespace

extern "C" {

CAPTRAW_KERNEL_API captraw_status captraw_params_hash(
    const void *data,
    uint64_t size_bytes,
    uint64_t *out_hash) CAPTRAW_KERNEL_NOEXCEPT {
    if (out_hash == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    std::uint64_t result = 0u;
    captraw_status status = CAPTRAW_OK;
    if (data == nullptr && size_bytes != 0u) {
        status = CAPTRAW_ERR_INVALID_ARGUMENT;
    } else {
        const std::uint8_t *const bytes =
            static_cast<const std::uint8_t *>(data);
        std::uint64_t hash = 0xCBF29CE484222325ULL;
        for (std::uint64_t index = 0u; index < size_bytes; ++index) {
            hash ^= static_cast<std::uint64_t>(bytes[index]);
            hash *= 0x100000001B3ULL;
        }
        result = hash;
    }
    std::memcpy(out_hash, &result, sizeof(result));
    return status;
}

CAPTRAW_KERNEL_API captraw_status captraw_cache_key_size(
    const captraw_cache_key_spec *spec,
    uint64_t *out_size_bytes) CAPTRAW_KERNEL_NOEXCEPT {
    if (out_size_bytes == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    std::uint64_t result = 0u;
    captraw_status status = CAPTRAW_ERR_INVALID_ARGUMENT;
    if (spec != nullptr) {
        const captraw_cache_key_spec local_spec = *spec;
        ParsedSpec parsed = {};
        status = prepare_spec(&local_spec, parsed);
        if (status == CAPTRAW_OK) {
            result = parsed.total_size;
        }
    }
    *out_size_bytes = result;
    return status;
}

CAPTRAW_KERNEL_API captraw_status captraw_cache_key_serialize(
    const captraw_cache_key_spec *spec,
    uint8_t *out_bytes,
    uint64_t out_capacity_bytes,
    uint64_t *out_written_bytes) CAPTRAW_KERNEL_NOEXCEPT {
    if (out_written_bytes == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    std::uint64_t written = 0u;
    captraw_status status = CAPTRAW_ERR_INVALID_ARGUMENT;
    if (spec != nullptr) {
        const captraw_cache_key_spec local_spec = *spec;
        ParsedSpec parsed = {};
        status = prepare_spec(&local_spec, parsed);
        if (status == CAPTRAW_OK) {
            if (out_bytes == nullptr) {
                status = CAPTRAW_ERR_INVALID_ARGUMENT;
            } else if (out_capacity_bytes < parsed.total_size) {
                written = parsed.total_size;
                status = CAPTRAW_ERR_BUFFER_TOO_SMALL;
            } else {
                const std::size_t id_length =
                    static_cast<std::size_t>(parsed.id_length);
                const std::size_t key_length =
                    static_cast<std::size_t>(parsed.key_length);
                char id_copy[128] = {};
                std::memcpy(id_copy, local_spec.operator_id, id_length);

                /* Move the key to its final slot before writing the header or
                 * tail: the input key and out_bytes may overlap. The id was
                 * copied first because the destination may also overlap the
                 * caller's id string. */
                const std::uint64_t key_offset = 40u + parsed.id_length;
                std::memmove(
                    out_bytes + key_offset, local_spec.input_key, key_length);

                std::uint64_t offset = 0u;
                for (std::size_t index = 0u; index < sizeof(kMagic); ++index) {
                    out_bytes[offset++] = kMagic[index];
                }
                write_u32(out_bytes, offset, kKeyFormatVersion);
                write_u32(out_bytes, offset, CAPTRAW_KERNEL_ABI_MAJOR);
                write_u32(
                    out_bytes, offset,
                    static_cast<std::uint32_t>(parsed.id_length));
                std::memcpy(out_bytes + offset, id_copy, id_length);
                offset += parsed.id_length;
                write_u32(out_bytes, offset, local_spec.operator_version.major);
                write_u32(out_bytes, offset, local_spec.operator_version.minor);
                write_u32(out_bytes, offset, local_spec.operator_version.patch);
                write_u64(out_bytes, offset, local_spec.params_hash);
                write_u32(
                    out_bytes, offset,
                    static_cast<std::uint32_t>(parsed.key_length));
                offset += parsed.key_length;
                write_i32(out_bytes, offset, local_spec.output_roi.x);
                write_i32(out_bytes, offset, local_spec.output_roi.y);
                write_i32(out_bytes, offset, local_spec.output_roi.width);
                write_i32(out_bytes, offset, local_spec.output_roi.height);
                write_u32(
                    out_bytes, offset,
                    static_cast<std::uint32_t>(local_spec.input_format));
                write_u32(
                    out_bytes, offset,
                    static_cast<std::uint32_t>(local_spec.output_format));
                write_u32(
                    out_bytes, offset,
                    static_cast<std::uint32_t>(local_spec.backend));
                if (offset == parsed.total_size) {
                    written = offset;
                    status = CAPTRAW_OK;
                } else {
                    written = 0u;
                    status = CAPTRAW_ERR_INTERNAL;
                }
            }
        }
    }
    *out_written_bytes = written;
    return status;
}

}  // extern "C"
