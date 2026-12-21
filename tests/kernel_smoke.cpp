// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/kernel.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <vector>

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(condition)                                                        \
    do {                                                                        \
        ++g_checks;                                                             \
        if (!(condition)) {                                                     \
            ++g_failures;                                                       \
            std::fprintf(                                                       \
                stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);    \
        }                                                                       \
    } while (false)

struct HostAllocatorState {
    int alloc_calls;
    int free_calls;
    int fail_next_alloc;
    std::size_t last_size;
};

void *host_allocate(void *user_data, uint64_t size_bytes) {
    HostAllocatorState *const state =
        static_cast<HostAllocatorState *>(user_data);
    ++state->alloc_calls;
    if (state->fail_next_alloc != 0) {
        --state->fail_next_alloc;
        return nullptr;
    }
    state->last_size = static_cast<std::size_t>(size_bytes);
    return std::malloc(static_cast<std::size_t>(size_bytes));
}

void host_free(void *user_data, void *ptr) {
    HostAllocatorState *const state =
        static_cast<HostAllocatorState *>(user_data);
    ++state->free_calls;
    std::free(ptr);
}

captraw_allocator make_allocator(HostAllocatorState &state) {
    captraw_allocator allocator = {};
    allocator.user_data = &state;
    allocator.allocate = &host_allocate;
    allocator.free = &host_free;
    return allocator;
}

captraw_buffer_view make_view(
    void *data,
    uint64_t size_bytes,
    int32_t width,
    int32_t height,
    uint64_t row_stride_bytes,
    captraw_pixel_format format) {
    captraw_buffer_view view = {};
    view.data = data;
    view.size_bytes = size_bytes;
    view.width = width;
    view.height = height;
    view.row_stride_bytes = row_stride_bytes;
    view.format = format;
    return view;
}

#if defined(__GNUC__) || defined(__clang__)
#define CAPTRAW_TEST_NO_ENUM_UBSAN __attribute__((no_sanitize("enum")))
#else
#define CAPTRAW_TEST_NO_ENUM_UBSAN
#endif

template <typename Enum>
CAPTRAW_TEST_NO_ENUM_UBSAN Enum enum_from_bits(std::uint32_t bits) {
    static_assert(sizeof(Enum) == 4, "ABI enum must be 32-bit");
    Enum value = static_cast<Enum>(0);
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

struct ThrowingFreeState {
    int free_calls;
    int throw_on_free;
};

void *throwing_free_allocate(void *user_data, uint64_t size_bytes) {
    (void)user_data;
    return std::malloc(static_cast<std::size_t>(size_bytes));
}

void throwing_free_free(void *user_data, void *ptr) {
    ThrowingFreeState *const state =
        static_cast<ThrowingFreeState *>(user_data);
    ++state->free_calls;
    std::free(ptr);
    if (state->throw_on_free != 0) {
        state->throw_on_free = 0;
        throw 1;
    }
}

struct MisalignedAllocatorState {
    void *raw;
    int alloc_calls;
    int free_calls;
};

void *misaligned_allocate(void *user_data, uint64_t size_bytes) {
    MisalignedAllocatorState *const state =
        static_cast<MisalignedAllocatorState *>(user_data);
    ++state->alloc_calls;
    state->raw = std::malloc(static_cast<std::size_t>(size_bytes) + 1u);
    if (state->raw == nullptr) {
        return nullptr;
    }
    return static_cast<std::uint8_t *>(state->raw) + 1u;
}

void misaligned_free(void *user_data, void *ptr) {
    (void)ptr;
    MisalignedAllocatorState *const state =
        static_cast<MisalignedAllocatorState *>(user_data);
    ++state->free_calls;
    std::free(state->raw);
    state->raw = nullptr;
}

captraw_status test_zero_halo_map(
    void *operator_state,
    const captraw_rect *output_roi,
    int32_t input_width,
    int32_t input_height,
    captraw_halo *out_halo,
    captraw_rect *out_input_roi) {
    (void)operator_state;
    if (out_halo == nullptr || out_input_roi == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    const captraw_halo halo = {0, 0, 0, 0};
    *out_halo = halo;
    return captraw_roi_map_input(
        output_roi, &halo, input_width, input_height, out_input_roi);
}

captraw_status test_bad_map(
    void *operator_state,
    const captraw_rect *output_roi,
    int32_t input_width,
    int32_t input_height,
    captraw_halo *out_halo,
    captraw_rect *out_input_roi) {
    (void)operator_state;
    (void)output_roi;
    (void)input_width;
    (void)input_height;
    if (out_halo == nullptr || out_input_roi == nullptr) {
        return CAPTRAW_ERR_INVALID_ARGUMENT;
    }
    const captraw_halo halo = {0, 0, 0, 0};
    const captraw_rect wrong_roi = {0, 0, 1, 1};
    *out_halo = halo;
    *out_input_roi = wrong_roi;
    return CAPTRAW_OK;
}

captraw_status test_noop_execute(
    void *operator_state, const captraw_execute_request *request) {
    (void)operator_state;
    (void)request;
    return CAPTRAW_OK;
}

captraw_status test_throwing_execute(
    void *operator_state, const captraw_execute_request *request) {
    (void)operator_state;
    (void)request;
    throw 1;
}

struct CancelState {
    int32_t calls;
    int32_t cancel_at;
};

int32_t test_cancel_on_call(void *user_data) {
    CancelState *const state = static_cast<CancelState *>(user_data);
    ++state->calls;
    return state->calls >= state->cancel_at ? 1 : 0;
}

int32_t test_cancel_throws(void *user_data) {
    (void)user_data;
    throw 1;
}

std::uint32_t read_le32(
    const std::vector<std::uint8_t> &bytes, std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) |
           (static_cast<std::uint32_t>(bytes[offset + 1u]) << 8u) |
           (static_cast<std::uint32_t>(bytes[offset + 2u]) << 16u) |
           (static_cast<std::uint32_t>(bytes[offset + 3u]) << 24u);
}

std::uint64_t read_le64(
    const std::vector<std::uint8_t> &bytes, std::size_t offset) {
    std::uint64_t value = 0u;
    for (unsigned int index = 0u; index < 8u; ++index) {
        value |= static_cast<std::uint64_t>(bytes[offset + index]) << (index * 8u);
    }
    return value;
}

void test_abi_and_status() {
    captraw_version version = {9u, 9u, 9u};
    CHECK(captraw_abi_version_query(&version) == CAPTRAW_OK);
    CHECK(version.major == CAPTRAW_KERNEL_ABI_MAJOR);
    CHECK(version.minor == CAPTRAW_KERNEL_ABI_MINOR);
    CHECK(version.patch == CAPTRAW_KERNEL_ABI_PATCH);
    CHECK(captraw_abi_version_query(nullptr) == CAPTRAW_ERR_INVALID_ARGUMENT);

    for (int value = static_cast<int>(CAPTRAW_OK);
         value <= static_cast<int>(CAPTRAW_ERR_INTERNAL); ++value) {
        CHECK(captraw_status_message(static_cast<captraw_status>(value)) != nullptr);
    }
    CHECK(captraw_status_message(enum_from_bits<captraw_status>(9999u)) != nullptr);

    CHECK(captraw_allocator_valid(nullptr) == 0);
    HostAllocatorState state = {0, 0, 0, 0u};
    captraw_allocator allocator = make_allocator(state);
    CHECK(captraw_allocator_valid(&allocator) == 1);
    allocator.allocate = nullptr;
    CHECK(captraw_allocator_valid(&allocator) == 0);
    allocator = make_allocator(state);
    allocator.free = nullptr;
    CHECK(captraw_allocator_valid(&allocator) == 0);
}

void test_buffers() {
    CHECK(captraw_pixel_format_bytes_per_pixel(
              CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR) == 12u);
    CHECK(captraw_pixel_format_bytes_per_pixel(
              CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR) == 16u);
    CHECK(captraw_pixel_format_bytes_per_pixel(
              CAPTRAW_PIXEL_FORMAT_UNKNOWN) == 0u);
    CHECK(captraw_pixel_format_bytes_per_pixel(
              enum_from_bits<captraw_pixel_format>(99u)) == 0u);

    HostAllocatorState state = {0, 0, 0, 0u};
    captraw_allocator allocator = make_allocator(state);
    captraw_buffer_view rgb = {};
    CHECK(captraw_buffer_alloc(nullptr, CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR, 4, 3,
                               &rgb) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(captraw_buffer_alloc(&allocator, CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR, 0,
                               3, &rgb) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(captraw_buffer_alloc(&allocator, CAPTRAW_PIXEL_FORMAT_UNKNOWN, 1, 1,
                               &rgb) == CAPTRAW_ERR_UNSUPPORTED_FORMAT);
    CHECK(captraw_buffer_alloc(&allocator, CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR, 4,
                               3, nullptr) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(state.alloc_calls == 0);

    CHECK(captraw_buffer_alloc(&allocator, CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR, 4,
                               3, &rgb) == CAPTRAW_OK);
    CHECK(rgb.data != nullptr);
    CHECK(rgb.size_bytes == 144u);
    CHECK(rgb.width == 4 && rgb.height == 3);
    CHECK(rgb.row_stride_bytes == 48u);
    CHECK(rgb.format == CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    CHECK(rgb.reserved == 0u);
    CHECK(state.alloc_calls == 1 && state.last_size == 144u);
    CHECK(captraw_buffer_validate(&rgb) == CAPTRAW_OK);
    CHECK(captraw_buffer_validate(nullptr) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(captraw_buffer_free(nullptr, &rgb) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(captraw_buffer_free(&allocator, nullptr) == CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(captraw_buffer_free(&allocator, &rgb) == CAPTRAW_OK);
    CHECK(state.free_calls == 1);
    CHECK(rgb.data == nullptr && rgb.size_bytes == 0u && rgb.width == 0);
    CHECK(captraw_buffer_free(&allocator, &rgb) == CAPTRAW_OK);
    CHECK(state.free_calls == 1);

    captraw_buffer_view rgba = {};
    CHECK(captraw_buffer_alloc(&allocator, CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR, 2,
                               2, &rgba) == CAPTRAW_OK);
    CHECK(rgba.size_bytes == 64u && rgba.row_stride_bytes == 32u);
    CHECK(captraw_buffer_validate(&rgba) == CAPTRAW_OK);
    CHECK(captraw_buffer_free(&allocator, &rgba) == CAPTRAW_OK);
    CHECK(state.alloc_calls == 2 && state.free_calls == 2);

    state.fail_next_alloc = 1;
    captraw_buffer_view failed = {};
    CHECK(captraw_buffer_alloc(&allocator, CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR, 1,
                               1, &failed) == CAPTRAW_ERR_ALLOCATION_FAILED);
    CHECK(failed.data == nullptr);
    CHECK(state.alloc_calls == 3);
    const int32_t int_max = std::numeric_limits<int32_t>::max();
    captraw_buffer_view huge = {};
    CHECK(captraw_buffer_alloc(&allocator, CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR,
                               int_max, int_max,
                               &huge) == CAPTRAW_ERR_ALLOCATION_FAILED);
    CHECK(huge.data == nullptr);
    CHECK(state.alloc_calls == 3);

    MisalignedAllocatorState misaligned = {nullptr, 0, 0};
    captraw_allocator misaligned_allocator = {};
    misaligned_allocator.user_data = &misaligned;
    misaligned_allocator.allocate = &misaligned_allocate;
    misaligned_allocator.free = &misaligned_free;
    captraw_buffer_view misaligned_view = {};
    CHECK(captraw_buffer_alloc(&misaligned_allocator,
                               CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR, 1, 1,
                               &misaligned_view) == CAPTRAW_ERR_INVALID_BUFFER);
    CHECK(misaligned.alloc_calls == 1 && misaligned.free_calls == 1 &&
          misaligned.raw == nullptr);
    CHECK(misaligned_view.data == nullptr && misaligned_view.size_bytes == 0u &&
          misaligned_view.width == 0);

    ThrowingFreeState throwing_free = {0, 1};
    captraw_allocator throwing_allocator = {};
    throwing_allocator.user_data = &throwing_free;
    throwing_allocator.allocate = &throwing_free_allocate;
    throwing_allocator.free = &throwing_free_free;
    captraw_buffer_view throwing_view = {};
    CHECK(captraw_buffer_alloc(&throwing_allocator,
                               CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR, 2, 2,
                               &throwing_view) == CAPTRAW_OK);
    CHECK(throwing_view.data != nullptr);
    CHECK(captraw_buffer_free(&throwing_allocator, &throwing_view) ==
          CAPTRAW_ERR_INTERNAL);
    CHECK(throwing_free.free_calls == 1);
    CHECK(throwing_view.data == nullptr && throwing_view.size_bytes == 0u &&
          throwing_view.width == 0 && throwing_view.height == 0 &&
          throwing_view.row_stride_bytes == 0u && throwing_view.reserved == 0u &&
          throwing_view.format == CAPTRAW_PIXEL_FORMAT_UNKNOWN);
    CHECK(captraw_buffer_free(&throwing_allocator, &throwing_view) == CAPTRAW_OK);
    CHECK(throwing_free.free_calls == 1);

    std::vector<float> pixels(48u, 0.0f);
    captraw_buffer_view view =
        make_view(pixels.data(), 144u, 4, 3, 48u,
                  CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_OK);

    view.reserved = 1u;
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_ERR_INVALID_BUFFER);
    view.reserved = 0u;
    view.data = nullptr;
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_ERR_INVALID_BUFFER);
    view.data = pixels.data();
    view.width = 0;
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_ERR_INVALID_BUFFER);
    view.width = 4;
    view.format = CAPTRAW_PIXEL_FORMAT_UNKNOWN;
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_ERR_UNSUPPORTED_FORMAT);
    view.format = CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR;
    view.row_stride_bytes = 44u;
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_ERR_INVALID_BUFFER);
    view.row_stride_bytes = 48u;
    view.size_bytes = 143u;
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_ERR_INVALID_BUFFER);
    view.size_bytes = 144u;

    std::uint8_t *const misaligned_bytes =
        reinterpret_cast<std::uint8_t *>(pixels.data()) + 1u;
    view.data = misaligned_bytes;
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_ERR_INVALID_BUFFER);
    view.data = pixels.data();

    view.width = 2;
    view.height = 2;
    view.row_stride_bytes = 28u;
    view.size_bytes = 51u;
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_ERR_INVALID_BUFFER);
    view.size_bytes = 56u;
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_OK);
    view.row_stride_bytes = 26u;
    view.size_bytes = 192u;
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_ERR_INVALID_BUFFER);

    view.width = 4;
    view.height = 3;
    view.row_stride_bytes = 64u;
    view.size_bytes = 192u;
    view.format = CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR;
    CHECK(captraw_buffer_validate(&view) == CAPTRAW_OK);
}

void test_roi_and_halo() {
    captraw_rect a = {-2, -1, 6, 5};
    captraw_rect b = {1, 0, 3, 10};
    captraw_rect out = {9, 9, 9, 9};
    CHECK(captraw_rect_intersect(&a, &b, &out) == CAPTRAW_OK);
    CHECK(out.x == 1 && out.y == 0 && out.width == 3 && out.height == 4);

    a = {0, 0, 2, 2};
    b = {2, 0, 2, 2};
    out = {9, 9, 9, 9};
    CHECK(captraw_rect_intersect(&a, &b, &out) == CAPTRAW_OK);
    CHECK(out.x == 0 && out.y == 0 && out.width == 0 && out.height == 0);
    CHECK(captraw_rect_intersect(nullptr, &b, &out) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    a = {0, 0, -1, 2};
    CHECK(captraw_rect_intersect(&a, &b, &out) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(out.width == 0 && out.height == 0);

    const captraw_rect roi = {2, 3, 4, 5};
    const captraw_halo halo = {1, 2, 3, 4};
    out = {9, 9, 9, 9};
    CHECK(captraw_rect_expand_halo(&roi, &halo, &out) == CAPTRAW_OK);
    CHECK(out.x == 1 && out.y == 1 && out.width == 8 && out.height == 11);
    const captraw_halo negative_halo = {-1, 0, 0, 0};
    CHECK(captraw_rect_expand_halo(&roi, &negative_halo, &out) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(out.width == 0 && out.height == 0);
    const int32_t int_max = std::numeric_limits<int32_t>::max();
    const captraw_rect edge_roi = {int_max - 1, 0, 1, 1};
    const captraw_halo edge_halo = {0, 0, 1, 0};
    CHECK(captraw_rect_expand_halo(&edge_roi, &edge_halo, &out) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    const captraw_rect empty_roi = {5, 5, 0, 2};
    CHECK(captraw_rect_expand_halo(&empty_roi, &halo, &out) == CAPTRAW_OK);
    CHECK(out.x == 0 && out.y == 0 && out.width == 0 && out.height == 0);

    const captraw_rect clip_input = {-2, -2, 5, 5};
    CHECK(captraw_rect_clip_to_bounds(&clip_input, 4, 4, &out) == CAPTRAW_OK);
    CHECK(out.x == 0 && out.y == 0 && out.width == 3 && out.height == 3);
    CHECK(captraw_rect_clip_to_bounds(&clip_input, 0, 4, &out) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(out.width == 0 && out.height == 0);

    captraw_rect mapped = {9, 9, 9, 9};
    const captraw_rect output_far = {8, 8, 4, 4};
    const captraw_halo map_halo = {2, 2, 2, 2};
    CHECK(captraw_roi_map_input(&output_far, &map_halo, 10, 10, &mapped) ==
          CAPTRAW_OK);
    CHECK(mapped.x == 6 && mapped.y == 6 && mapped.width == 4 &&
          mapped.height == 4);
    const captraw_rect output_origin = {0, 0, 4, 4};
    CHECK(captraw_roi_map_input(&output_origin, &map_halo, 10, 10, &mapped) ==
          CAPTRAW_OK);
    CHECK(mapped.x == 0 && mapped.y == 0 && mapped.width == 6 &&
          mapped.height == 6);
    const captraw_rect output_disjoint = {20, 20, 4, 4};
    CHECK(captraw_roi_map_input(&output_disjoint, &map_halo, 10, 10, &mapped) ==
          CAPTRAW_OK);
    CHECK(mapped.x == 0 && mapped.y == 0 && mapped.width == 0 &&
          mapped.height == 0);
    CHECK(captraw_roi_map_input(&output_far, &map_halo, 0, 10, &mapped) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(mapped.width == 0 && mapped.height == 0);
    CHECK(captraw_roi_map_input(&output_far, &negative_halo, 10, 10, &mapped) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(captraw_roi_map_input(nullptr, &map_halo, 10, 10, &mapped) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(captraw_roi_map_input(&output_far, &map_halo, 10, 10, nullptr) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);

    captraw_rect alias_rect = {-2, -1, 6, 5};
    const captraw_rect alias_other = {1, 0, 3, 10};
    CHECK(captraw_rect_intersect(&alias_rect, &alias_other, &alias_rect) ==
          CAPTRAW_OK);
    CHECK(alias_rect.x == 1 && alias_rect.y == 0 && alias_rect.width == 3 &&
          alias_rect.height == 4);

    alias_rect = {2, 3, 4, 5};
    const captraw_halo alias_halo = {1, 2, 3, 4};
    CHECK(captraw_rect_expand_halo(&alias_rect, &alias_halo, &alias_rect) ==
          CAPTRAW_OK);
    CHECK(alias_rect.x == 1 && alias_rect.y == 1 && alias_rect.width == 8 &&
          alias_rect.height == 11);

    alias_rect = {-2, -2, 5, 5};
    CHECK(captraw_rect_clip_to_bounds(&alias_rect, 4, 4, &alias_rect) ==
          CAPTRAW_OK);
    CHECK(alias_rect.x == 0 && alias_rect.y == 0 && alias_rect.width == 3 &&
          alias_rect.height == 3);

    alias_rect = {8, 8, 4, 4};
    CHECK(captraw_roi_map_input(&alias_rect, &map_halo, 10, 10, &alias_rect) ==
          CAPTRAW_OK);
    CHECK(alias_rect.x == 6 && alias_rect.y == 6 && alias_rect.width == 4 &&
          alias_rect.height == 4);

    alias_rect = {0, 0, -1, 2};
    CHECK(captraw_rect_intersect(&alias_rect, &alias_other, &alias_rect) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(alias_rect.x == 0 && alias_rect.y == 0 && alias_rect.width == 0 &&
          alias_rect.height == 0);
}

void test_module_manifest() {
    captraw_module_manifest manifest = {};
    manifest.id = "captraw.cpu.demo";
    manifest.version = {1u, 2u, 3u};
    manifest.abi_version = {
        CAPTRAW_KERNEL_ABI_MAJOR, CAPTRAW_KERNEL_ABI_MINOR,
        CAPTRAW_KERNEL_ABI_PATCH};
    manifest.backend_mask = CAPTRAW_BACKEND_FLAG_CPU |
                            CAPTRAW_BACKEND_FLAG_VULKAN |
                            CAPTRAW_BACKEND_FLAG_D3D11;
    manifest.license = "GPL-3.0-or-later";
    manifest.origin = "CaptRAW Contributors";
    CHECK(captraw_module_manifest_validate(&manifest) == CAPTRAW_OK);
    CHECK(captraw_module_manifest_validate(nullptr) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);

    captraw_module_manifest changed = manifest;
    changed.id = "bad id";
    CHECK(captraw_module_manifest_validate(&changed) ==
          CAPTRAW_ERR_INVALID_MODULE);
    changed = manifest;
    changed.id = "";
    CHECK(captraw_module_manifest_validate(&changed) ==
          CAPTRAW_ERR_INVALID_MODULE);
    changed = manifest;
    changed.license = nullptr;
    CHECK(captraw_module_manifest_validate(&changed) ==
          CAPTRAW_ERR_INVALID_MODULE);
    changed = manifest;
    changed.origin = "";
    CHECK(captraw_module_manifest_validate(&changed) ==
          CAPTRAW_ERR_INVALID_MODULE);
    changed = manifest;
    changed.backend_mask = 0u;
    CHECK(captraw_module_manifest_validate(&changed) ==
          CAPTRAW_ERR_INVALID_MODULE);
    changed = manifest;
    changed.backend_mask = 0x80000000u;
    CHECK(captraw_module_manifest_validate(&changed) ==
          CAPTRAW_ERR_INVALID_MODULE);
    changed = manifest;
    changed.backend_mask = CAPTRAW_BACKEND_FLAG_VULKAN;
    CHECK(captraw_module_manifest_validate(&changed) == CAPTRAW_OK);
    changed.backend_mask = CAPTRAW_BACKEND_FLAG_D3D11;
    CHECK(captraw_module_manifest_validate(&changed) == CAPTRAW_OK);

    changed = manifest;
    changed.abi_version.major = CAPTRAW_KERNEL_ABI_MAJOR + 1u;
    CHECK(captraw_module_manifest_validate(&changed) ==
          CAPTRAW_ERR_ABI_MISMATCH);
    changed = manifest;
    changed.abi_version.minor = CAPTRAW_KERNEL_ABI_MINOR + 1u;
    CHECK(captraw_module_manifest_validate(&changed) ==
          CAPTRAW_ERR_ABI_MISMATCH);
    changed = manifest;
    changed.abi_version.patch = 99u;
    CHECK(captraw_module_manifest_validate(&changed) == CAPTRAW_OK);
}

void test_brightness_and_executor() {
    const captraw_operator_descriptor *const op = captraw_builtin_brightness();
    CHECK(op != nullptr);
    if (op == nullptr) {
        return;
    }
    CHECK(captraw_operator_descriptor_validate(op) == CAPTRAW_OK);
    CHECK(std::strcmp(op->id, "captraw.brightness") == 0);
    CHECK(op->version.major == 1u && op->version.minor == 0u &&
          op->version.patch == 0u);
    CHECK(op->backend == CAPTRAW_BACKEND_CPU);
    CHECK(op->input_format == CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    CHECK(op->output_format == CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    CHECK(op->map_input_roi != nullptr && op->execute != nullptr);
    CHECK(op->state == nullptr);

    const float source[18] = {
        0.125f, 0.25f, 0.5f, 1.0f, 0.25f, 0.75f, 2.0f, 0.125f, 0.5f,
        0.0625f, 0.5f, 1.0f, 0.25f, 0.25f, 0.25f, 0.5f, 1.0f, 2.0f};
    std::vector<float> input(source, source + 18);
    std::vector<float> output(18u, -7.0f);
    captraw_buffer_view in_view =
        make_view(input.data(), 18u * sizeof(float), 3, 2, 36u,
                  CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    captraw_buffer_view out_view =
        make_view(output.data(), 18u * sizeof(float), 3, 2, 36u,
                  CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);

    captraw_halo halo = {-1, 0, 0, 0};
    captraw_rect mapped = {9, 9, 9, 9};
    const captraw_rect partial_roi = {1, 0, 2, 2};
    CHECK(captraw_operator_map_input_roi(op, &partial_roi, 3, 2, &halo,
                                         &mapped) == CAPTRAW_OK);
    CHECK(halo.left == 0 && halo.top == 0 && halo.right == 0 &&
          halo.bottom == 0);
    CHECK(mapped.x == 1 && mapped.y == 0 && mapped.width == 2 &&
          mapped.height == 2);
    halo.left = 7;
    mapped.x = 7;
    CHECK(captraw_operator_map_input_roi(op, nullptr, 3, 2, &halo, &mapped) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(halo.left == 0 && mapped.x == 0 && mapped.width == 0);

    captraw_rect alias_roi = {1, 0, 2, 2};
    captraw_halo alias_out_halo = {9, 9, 9, 9};
    CHECK(captraw_operator_map_input_roi(op, &alias_roi, 3, 2,
                                         &alias_out_halo,
                                         &alias_roi) == CAPTRAW_OK);
    CHECK(alias_out_halo.left == 0 && alias_out_halo.top == 0 &&
          alias_out_halo.right == 0 && alias_out_halo.bottom == 0);
    CHECK(alias_roi.x == 1 && alias_roi.y == 0 && alias_roi.width == 2 &&
          alias_roi.height == 2);

    captraw_rect callback_alias_roi = {1, 0, 2, 2};
    captraw_halo callback_alias_halo = {9, 9, 9, 9};
    CHECK(op->map_input_roi(op->state, &callback_alias_roi, 3, 2,
                            &callback_alias_halo,
                            &callback_alias_roi) == CAPTRAW_OK);
    CHECK(callback_alias_halo.left == 0 && callback_alias_halo.top == 0 &&
          callback_alias_halo.right == 0 && callback_alias_halo.bottom == 0);
    CHECK(callback_alias_roi.x == 1 && callback_alias_roi.y == 0 &&
          callback_alias_roi.width == 2 && callback_alias_roi.height == 2);

    std::fill(output.begin(), output.end(), -7.0f);
    CHECK(captraw_execute_serial(op, &in_view, &out_view, nullptr) ==
          CAPTRAW_OK);
    CHECK(std::memcmp(input.data(), output.data(), input.size() * sizeof(float)) ==
          0);

    captraw_brightness_params params = {2.0f};
    captraw_execute_options opts = {};
    opts.params = &params;
    opts.params_size = sizeof(params);
    std::fill(output.begin(), output.end(), -7.0f);
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_OK);
    bool scaled_ok = true;
    for (std::size_t index = 0u; index < input.size(); ++index) {
        if (output[index] != input[index] * 2.0f) {
            scaled_ok = false;
        }
    }
    CHECK(scaled_ok);
    CHECK(std::memcmp(input.data(), source, sizeof(source)) == 0);

    params.gain = 0.5f;
    std::fill(output.begin(), output.end(), -7.0f);
    opts.output_roi = &partial_roi;
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_OK);
    bool roi_ok = true;
    for (int32_t y = 0; y < 2; ++y) {
        for (int32_t x = 0; x < 3; ++x) {
            for (int32_t channel = 0; channel < 3; ++channel) {
                const std::size_t index =
                    static_cast<std::size_t>((y * 3 + x) * 3 + channel);
                const float expected =
                    (x >= 1 && y < 2) ? source[index] * 0.5f : -7.0f;
                if (output[index] != expected) {
                    roi_ok = false;
                }
            }
        }
    }
    CHECK(roi_ok);

    params.gain = 2.0f;
    std::fill(output.begin(), output.end(), -7.0f);
    const captraw_rect clipped_roi = {2, 1, 5, 5};
    opts.output_roi = &clipped_roi;
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_OK);
    bool clipped_ok = true;
    for (int32_t y = 0; y < 2; ++y) {
        for (int32_t x = 0; x < 3; ++x) {
            for (int32_t channel = 0; channel < 3; ++channel) {
                const std::size_t index =
                    static_cast<std::size_t>((y * 3 + x) * 3 + channel);
                const float expected =
                    (x == 2 && y == 1) ? source[index] * 2.0f : -7.0f;
                if (output[index] != expected) {
                    clipped_ok = false;
                }
            }
        }
    }
    CHECK(clipped_ok);

    std::fill(output.begin(), output.end(), -3.0f);
    const captraw_rect empty_requested_roi = {0, 0, 0, 0};
    opts.output_roi = &empty_requested_roi;
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_OK);
    bool empty_untouched = true;
    for (std::size_t index = 0u; index < output.size(); ++index) {
        if (output[index] != -3.0f) {
            empty_untouched = false;
        }
    }
    CHECK(empty_untouched);

    const captraw_rect invalid_roi = {0, 0, -1, 2};
    opts.output_roi = &invalid_roi;
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);

    params.gain = 0.5f;
    opts.output_roi = nullptr;
    const float nan_value = std::numeric_limits<float>::quiet_NaN();
    captraw_brightness_params bad_params = {-1.0f};
    CHECK(captraw_execute_serial(op, &in_view, &out_view, nullptr) ==
          CAPTRAW_OK);
    opts.params = nullptr;
    opts.params_size = 1u;
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    opts.params = &params;
    opts.params_size = sizeof(params) - 1u;
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    bad_params.gain = -1.0f;
    opts.params = &bad_params;
    opts.params_size = sizeof(bad_params);
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    bad_params.gain = nan_value;
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);

    captraw_operator_descriptor vulkan_op = *op;
    vulkan_op.backend = CAPTRAW_BACKEND_VULKAN;
    CHECK(captraw_operator_descriptor_validate(&vulkan_op) == CAPTRAW_OK);
    CHECK(captraw_execute_serial(&vulkan_op, &in_view, &out_view, nullptr) ==
          CAPTRAW_ERR_UNSUPPORTED_BACKEND);
    captraw_operator_descriptor d3d11_op = *op;
    d3d11_op.backend = CAPTRAW_BACKEND_D3D11;
    CHECK(captraw_operator_descriptor_validate(&d3d11_op) == CAPTRAW_OK);
    CHECK(captraw_execute_serial(&d3d11_op, &in_view, &out_view, nullptr) ==
          CAPTRAW_ERR_UNSUPPORTED_BACKEND);
    captraw_operator_descriptor broken_op = *op;
    broken_op.execute = nullptr;
    CHECK(captraw_operator_descriptor_validate(&broken_op) ==
          CAPTRAW_ERR_INVALID_OPERATOR);
    CHECK(captraw_execute_serial(&broken_op, &in_view, &out_view, nullptr) ==
          CAPTRAW_ERR_INVALID_OPERATOR);

    captraw_operator_descriptor fake_op = {};
    fake_op.id = "test.invalid.map";
    fake_op.version = {1u, 0u, 0u};
    fake_op.backend = CAPTRAW_BACKEND_CPU;
    fake_op.input_format = CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR;
    fake_op.output_format = CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR;
    fake_op.map_input_roi = &test_bad_map;
    fake_op.execute = &test_noop_execute;
    CHECK(captraw_operator_descriptor_validate(&fake_op) == CAPTRAW_OK);
    const captraw_rect fake_roi = {0, 0, 2, 2};
    halo.left = 9;
    mapped.x = 9;
    CHECK(captraw_operator_map_input_roi(&fake_op, &fake_roi, 4, 4, &halo,
                                         &mapped) ==
          CAPTRAW_ERR_INVALID_OPERATOR);
    CHECK(halo.left == 0 && mapped.x == 0 && mapped.width == 0);
    CHECK(captraw_execute_serial(&fake_op, &in_view, &out_view, nullptr) ==
          CAPTRAW_ERR_INVALID_OPERATOR);

    captraw_operator_descriptor throwing_op = fake_op;
    throwing_op.id = "test.throwing";
    throwing_op.map_input_roi = &test_zero_halo_map;
    throwing_op.execute = &test_throwing_execute;
    std::fill(output.begin(), output.end(), -7.0f);
    CHECK(captraw_execute_serial(&throwing_op, &in_view, &out_view, nullptr) ==
          CAPTRAW_ERR_INTERNAL);
    bool throw_untouched = true;
    for (std::size_t index = 0u; index < output.size(); ++index) {
        if (output[index] != -7.0f) {
            throw_untouched = false;
        }
    }
    CHECK(throw_untouched);

    std::vector<float> small_input(12u, 0.25f);
    std::vector<float> large_output(48u, -4.0f);
    for (std::size_t index = 0u; index < small_input.size(); ++index) {
        small_input[index] =
            static_cast<float>(index + 1u) * 0.125f;
    }
    captraw_buffer_view small_in_view =
        make_view(small_input.data(), 12u * sizeof(float), 2, 2, 24u,
                  CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    captraw_buffer_view large_out_view =
        make_view(large_output.data(), 48u * sizeof(float), 4, 4, 48u,
                  CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    opts = {};
    opts.params = &params;
    opts.params_size = sizeof(params);
    CHECK(captraw_execute_serial(op, &small_in_view, &large_out_view, &opts) ==
          CAPTRAW_OK);
    bool mapped_ok = true;
    for (int32_t y = 0; y < 4; ++y) {
        for (int32_t x = 0; x < 4; ++x) {
            for (int32_t channel = 0; channel < 3; ++channel) {
                const std::size_t out_index =
                    static_cast<std::size_t>((y * 4 + x) * 3 + channel);
                const float expected =
                    (x < 2 && y < 2)
                        ? small_input[static_cast<std::size_t>(
                              (y * 2 + x) * 3 + channel)] *
                              0.5f
                        : -4.0f;
                if (large_output[out_index] != expected) {
                    mapped_ok = false;
                }
            }
        }
    }
    CHECK(mapped_ok);

    std::fill(large_output.begin(), large_output.end(), -4.0f);
    const captraw_rect disjoint_roi = {2, 2, 2, 2};
    opts.output_roi = &disjoint_roi;
    CHECK(captraw_execute_serial(op, &small_in_view, &large_out_view, &opts) ==
          CAPTRAW_OK);
    bool disjoint_untouched = true;
    for (std::size_t index = 0u; index < large_output.size(); ++index) {
        if (large_output[index] != -4.0f) {
            disjoint_untouched = false;
        }
    }
    CHECK(disjoint_untouched);

    std::vector<float> rgba_pixels(4u, 0.5f);
    std::vector<float> rgb_pixels(18u, -1.0f);
    captraw_buffer_view rgba_view =
        make_view(rgba_pixels.data(), 4u * sizeof(float), 1, 1, 16u,
                  CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR);
    captraw_buffer_view rgb_out_view =
        make_view(rgb_pixels.data(), 18u * sizeof(float), 3, 2, 36u,
                  CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    CHECK(captraw_buffer_validate(&rgba_view) == CAPTRAW_OK);
    CHECK(captraw_execute_serial(op, &rgba_view, &rgb_out_view, nullptr) ==
          CAPTRAW_ERR_UNSUPPORTED_FORMAT);
    CHECK(captraw_execute_serial(op, &in_view, &rgba_view, nullptr) ==
          CAPTRAW_ERR_UNSUPPORTED_FORMAT);
    CHECK(captraw_execute_serial(nullptr, &in_view, &out_view, nullptr) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(captraw_execute_serial(op, nullptr, &out_view, nullptr) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(captraw_execute_serial(op, &in_view, nullptr, nullptr) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
}

void test_cancellation() {
    const captraw_operator_descriptor *const op = captraw_builtin_brightness();
    if (op == nullptr) {
        CHECK(false);
        return;
    }
    std::vector<float> input(18u, 0.5f);
    std::vector<float> output(18u, -7.0f);
    captraw_buffer_view in_view =
        make_view(input.data(), 18u * sizeof(float), 3, 2, 36u,
                  CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    captraw_buffer_view out_view =
        make_view(output.data(), 18u * sizeof(float), 3, 2, 36u,
                  CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);

    CHECK(captraw_cancel_requested(nullptr) == 0);
    captraw_cancel_token token = {};
    CHECK(captraw_cancel_requested(&token) == 0);
    token.is_cancelled = &test_cancel_throws;
    CHECK(captraw_cancel_requested(&token) == 1);

    CancelState state = {0, 100};
    token.user_data = &state;
    token.is_cancelled = &test_cancel_on_call;
    captraw_execute_options opts = {};
    opts.cancel = &token;
    std::fill(output.begin(), output.end(), -7.0f);
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_OK);
    CHECK(state.calls == 5);

    state.calls = 0;
    state.cancel_at = 1;
    std::fill(output.begin(), output.end(), -7.0f);
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_ERR_CANCELLED);
    CHECK(state.calls == 1);
    bool pre_cancel_untouched = true;
    for (std::size_t index = 0u; index < output.size(); ++index) {
        if (output[index] != -7.0f) {
            pre_cancel_untouched = false;
        }
    }
    CHECK(pre_cancel_untouched);

    const captraw_rect cancelled_empty_roi = {0, 0, 0, 0};
    state.calls = 0;
    state.cancel_at = 1;
    opts.output_roi = &cancelled_empty_roi;
    std::fill(output.begin(), output.end(), -7.0f);
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_ERR_CANCELLED);
    CHECK(state.calls == 1);
    bool cancelled_empty_untouched = true;
    for (std::size_t index = 0u; index < output.size(); ++index) {
        if (output[index] != -7.0f) {
            cancelled_empty_untouched = false;
        }
    }
    CHECK(cancelled_empty_untouched);
    opts.output_roi = nullptr;

    state.calls = 0;
    state.cancel_at = 4;
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_ERR_CANCELLED);
    CHECK(state.calls == 4);

    state.calls = 0;
    state.cancel_at = 5;
    CHECK(captraw_execute_serial(op, &in_view, &out_view, &opts) ==
          CAPTRAW_ERR_CANCELLED);
    CHECK(state.calls == 5);

    std::vector<float> small_cancel_input(12u, 0.5f);
    std::vector<float> large_cancel_output(48u, -5.0f);
    captraw_buffer_view small_cancel_view =
        make_view(small_cancel_input.data(), 12u * sizeof(float), 2, 2, 24u,
                  CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    captraw_buffer_view large_cancel_view =
        make_view(large_cancel_output.data(), 48u * sizeof(float), 4, 4, 48u,
                  CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
    state.calls = 0;
    state.cancel_at = 2;
    const captraw_rect disjoint_cancel_roi = {2, 2, 2, 2};
    opts.output_roi = &disjoint_cancel_roi;
    CHECK(captraw_execute_serial(op, &small_cancel_view, &large_cancel_view,
                                 &opts) == CAPTRAW_ERR_CANCELLED);
    CHECK(state.calls == 2);
    bool disjoint_cancel_untouched = true;
    for (std::size_t index = 0u; index < large_cancel_output.size(); ++index) {
        if (large_cancel_output[index] != -5.0f) {
            disjoint_cancel_untouched = false;
        }
    }
    CHECK(disjoint_cancel_untouched);
}

void test_cache_key_and_params_hash() {
    std::uint64_t hash = 999u;
    CHECK(captraw_params_hash(nullptr, 0u, &hash) == CAPTRAW_OK);
    CHECK(hash == 0xCBF29CE484222325ULL);
    const std::uint8_t letter_a = static_cast<std::uint8_t>('a');
    CHECK(captraw_params_hash(&letter_a, 1u, &hash) == CAPTRAW_OK);
    CHECK(hash == 0xAF63DC4C8601EC8CULL);
    const char foobar[] = "foobar";
    CHECK(captraw_params_hash(foobar, 6u, &hash) == CAPTRAW_OK);
    CHECK(hash == 0x85944171F73967E8ULL);
    CHECK(captraw_params_hash(nullptr, 1u, &hash) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(hash == 0u);
    CHECK(captraw_params_hash(foobar, 6u, nullptr) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);

    const char *const operator_id = "captraw.brightness";
    const std::size_t id_length = std::strlen(operator_id);
    CHECK(id_length == 18u);
    const std::uint8_t input_key[4] = {0xDEu, 0xADu, 0xBEu, 0xEFu};
    captraw_cache_key_spec spec = {};
    spec.operator_id = operator_id;
    spec.operator_version = {1u, 2u, 3u};
    spec.params_hash = 0x0123456789ABCDEFULL;
    spec.input_key = input_key;
    spec.input_key_size = 4u;
    spec.output_roi = {1, -2, 3, 4};
    spec.input_format = CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR;
    spec.output_format = CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR;
    spec.backend = CAPTRAW_BACKEND_CPU;

    const std::uint64_t expected_size =
        68u + static_cast<std::uint64_t>(id_length) + 4u;
    std::uint64_t queried_size = 123u;
    CHECK(captraw_cache_key_size(&spec, &queried_size) == CAPTRAW_OK);
    CHECK(queried_size == expected_size);
    CHECK(captraw_cache_key_size(nullptr, &queried_size) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(queried_size == 0u);
    CHECK(captraw_cache_key_size(&spec, nullptr) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);

    const std::size_t needed = static_cast<std::size_t>(expected_size);
    std::vector<std::uint8_t> bytes(needed + 8u, 0xAAu);
    std::uint64_t written = 999u;
    CHECK(captraw_cache_key_serialize(&spec, bytes.data(), expected_size,
                                      &written) == CAPTRAW_OK);
    CHECK(written == expected_size);
    bool trailing_untouched = true;
    for (std::size_t index = needed; index < bytes.size(); ++index) {
        if (bytes[index] != 0xAAu) {
            trailing_untouched = false;
        }
    }
    CHECK(trailing_untouched);

    std::size_t offset = 0u;
    CHECK(bytes[0] == static_cast<std::uint8_t>('C'));
    CHECK(bytes[1] == static_cast<std::uint8_t>('R'));
    CHECK(bytes[2] == static_cast<std::uint8_t>('K'));
    CHECK(bytes[3] == static_cast<std::uint8_t>('1'));
    offset = 4u;
    CHECK(read_le32(bytes, offset) == 1u);
    offset += 4u;
    CHECK(read_le32(bytes, offset) == CAPTRAW_KERNEL_ABI_MAJOR);
    offset += 4u;
    CHECK(read_le32(bytes, offset) == static_cast<std::uint32_t>(id_length));
    offset += 4u;
    CHECK(std::memcmp(bytes.data() + offset, operator_id, id_length) == 0);
    offset += id_length;
    CHECK(read_le32(bytes, offset) == 1u);
    offset += 4u;
    CHECK(read_le32(bytes, offset) == 2u);
    offset += 4u;
    CHECK(read_le32(bytes, offset) == 3u);
    offset += 4u;
    CHECK(read_le64(bytes, offset) == 0x0123456789ABCDEFULL);
    offset += 8u;
    CHECK(read_le32(bytes, offset) == 4u);
    offset += 4u;
    CHECK(std::memcmp(bytes.data() + offset, input_key, 4u) == 0);
    offset += 4u;
    CHECK(read_le32(bytes, offset) == 1u);
    offset += 4u;
    CHECK(read_le32(bytes, offset) == 0xFFFFFFFEu);
    offset += 4u;
    CHECK(read_le32(bytes, offset) == 3u);
    offset += 4u;
    CHECK(read_le32(bytes, offset) == 4u);
    offset += 4u;
    CHECK(read_le32(bytes, offset) ==
          static_cast<std::uint32_t>(CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR));
    offset += 4u;
    CHECK(read_le32(bytes, offset) ==
          static_cast<std::uint32_t>(CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR));
    offset += 4u;
    CHECK(read_le32(bytes, offset) ==
          static_cast<std::uint32_t>(CAPTRAW_BACKEND_CPU));
    offset += 4u;
    CHECK(offset == expected_size);

    std::vector<std::uint8_t> again(needed, 0u);
    std::uint64_t written_again = 0u;
    CHECK(captraw_cache_key_serialize(&spec, again.data(), needed,
                                      &written_again) == CAPTRAW_OK);
    CHECK(written_again == expected_size);
    CHECK(std::memcmp(bytes.data(), again.data(), needed) == 0);

    captraw_cache_key_spec changed = spec;
    changed.backend = CAPTRAW_BACKEND_VULKAN;
    std::vector<std::uint8_t> other(needed, 0u);
    CHECK(captraw_cache_key_serialize(&changed, other.data(), needed,
                                      &written_again) == CAPTRAW_OK);
    CHECK(std::memcmp(bytes.data(), other.data(), needed) != 0);

    std::vector<std::uint8_t> too_small(needed, 0xAAu);
    written = 999u;
    CHECK(captraw_cache_key_serialize(&spec, too_small.data(), needed - 1u,
                                      &written) ==
          CAPTRAW_ERR_BUFFER_TOO_SMALL);
    CHECK(written == expected_size);
    bool small_untouched = true;
    for (std::size_t index = 0u; index < too_small.size(); ++index) {
        if (too_small[index] != 0xAAu) {
            small_untouched = false;
        }
    }
    CHECK(small_untouched);
    CHECK(captraw_cache_key_serialize(&spec, nullptr, needed, &written) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);
    CHECK(written == 0u);
    CHECK(captraw_cache_key_serialize(&spec, again.data(), needed, nullptr) ==
          CAPTRAW_ERR_INVALID_ARGUMENT);

    auto expect_size_error = [](const captraw_cache_key_spec &candidate,
                                captraw_status expected) {
        std::uint64_t size_value = 1234u;
        CHECK(captraw_cache_key_size(&candidate, &size_value) == expected);
        CHECK(size_value == 0u);
    };
    captraw_cache_key_spec bad = spec;
    bad.operator_id = "";
    expect_size_error(bad, CAPTRAW_ERR_INVALID_ARGUMENT);
    bad = spec;
    bad.operator_id = "bad id";
    expect_size_error(bad, CAPTRAW_ERR_INVALID_ARGUMENT);
    bad = spec;
    bad.input_key = nullptr;
    expect_size_error(bad, CAPTRAW_ERR_INVALID_ARGUMENT);
    bad = spec;
    bad.input_key_size = 0u;
    expect_size_error(bad, CAPTRAW_ERR_INVALID_ARGUMENT);
    bad = spec;
    bad.input_key_size =
        static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max()) + 1u;
    expect_size_error(bad, CAPTRAW_ERR_INVALID_ARGUMENT);
    bad = spec;
    bad.output_roi.width = 0;
    expect_size_error(bad, CAPTRAW_ERR_INVALID_ARGUMENT);
    bad = spec;
    bad.output_roi.height = -1;
    expect_size_error(bad, CAPTRAW_ERR_INVALID_ARGUMENT);
    bad = spec;
    bad.input_format = enum_from_bits<captraw_pixel_format>(99u);
    expect_size_error(bad, CAPTRAW_ERR_UNSUPPORTED_FORMAT);
    bad = spec;
    bad.output_format = CAPTRAW_PIXEL_FORMAT_UNKNOWN;
    expect_size_error(bad, CAPTRAW_ERR_UNSUPPORTED_FORMAT);
    bad = spec;
    bad.backend = enum_from_bits<captraw_backend>(99u);
    expect_size_error(bad, CAPTRAW_ERR_UNSUPPORTED_BACKEND);

    const std::uint8_t hash_seed[8] = {
        1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
    std::uint64_t hash_storage = 0u;
    std::memcpy(&hash_storage, hash_seed, sizeof(hash_storage));
    std::uint64_t expected_hash = 0u;
    CHECK(captraw_params_hash(&hash_storage, sizeof(hash_storage),
                              &expected_hash) == CAPTRAW_OK);
    CHECK(captraw_params_hash(
              &hash_storage, sizeof(hash_storage), &hash_storage) ==
          CAPTRAW_OK);
    CHECK(hash_storage == expected_hash);

    captraw_cache_key_spec size_alias_spec = spec;
    CHECK(captraw_cache_key_size(&size_alias_spec,
                                 &size_alias_spec.input_key_size) == CAPTRAW_OK);
    CHECK(size_alias_spec.input_key_size == expected_size);

    captraw_cache_key_spec written_alias_spec = spec;
    std::vector<std::uint8_t> written_alias_bytes(needed, 0u);
    CHECK(captraw_cache_key_serialize(
              &written_alias_spec, written_alias_bytes.data(), needed,
              &written_alias_spec.input_key_size) == CAPTRAW_OK);
    CHECK(written_alias_spec.input_key_size == expected_size);
    CHECK(std::memcmp(written_alias_bytes.data(), bytes.data(), needed) == 0);

    std::vector<std::uint8_t> overlap_key(needed + 8u, 0u);
    for (std::size_t index = 0u; index < 4u; ++index) {
        overlap_key[index] = input_key[index];
    }
    captraw_cache_key_spec overlap_key_spec = spec;
    overlap_key_spec.input_key = overlap_key.data();
    std::uint64_t overlap_key_written = 0u;
    CHECK(captraw_cache_key_serialize(
              &overlap_key_spec, overlap_key.data(), needed,
              &overlap_key_written) == CAPTRAW_OK);
    CHECK(overlap_key_written == expected_size);
    CHECK(std::memcmp(overlap_key.data(), bytes.data(), needed) == 0);

    std::vector<std::uint8_t> overlap_id(needed + 8u, 0u);
    std::memcpy(overlap_id.data(), operator_id, id_length);
    captraw_cache_key_spec overlap_id_spec = spec;
    overlap_id_spec.operator_id =
        reinterpret_cast<const char *>(overlap_id.data());
    std::uint64_t overlap_id_written = 0u;
    CHECK(captraw_cache_key_serialize(
              &overlap_id_spec, overlap_id.data(), needed,
              &overlap_id_written) == CAPTRAW_OK);
    CHECK(overlap_id_written == expected_size);
    CHECK(std::memcmp(overlap_id.data(), bytes.data(), needed) == 0);
}

}  // namespace

int main() {
    test_abi_and_status();
    test_buffers();
    test_roi_and_halo();
    test_module_manifest();
    test_brightness_and_executor();
    test_cancellation();
    test_cache_key_and_params_hash();
    std::printf("captraw_kernel_smoke: %d checks, %d failures\n", g_checks,
                g_failures);
    return g_failures == 0 ? 0 : 1;
}
