// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/kernel.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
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

const captraw_module_identity kDemoIdentity = {
    "captraw.example.demo",
    {1u, 0u, 0u},
};

captraw_buffer_view make_rgb_view(
    void *data, std::uint64_t size_bytes, int32_t width, int32_t height,
    std::uint64_t row_stride_bytes) {
    captraw_buffer_view view = {};
    view.data = data;
    view.size_bytes = size_bytes;
    view.width = width;
    view.height = height;
    view.row_stride_bytes = row_stride_bytes;
    view.format = CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR;
    return view;
}

void test_error_messages() {
    for (int value = static_cast<int>(CAPTRAW_MODULE_LOAD_OK);
         value <= static_cast<int>(CAPTRAW_MODULE_LOAD_ERR_INTERNAL); ++value) {
        const char *const message = captraw_module_load_error_message(
            static_cast<captraw_module_load_status>(value));
        CHECK(message != nullptr);
        CHECK(message != nullptr && message[0] != '\0');
    }
    CHECK(captraw_module_load_error_message(
              enum_from_bits<captraw_module_load_status>(9999u)) != nullptr);
}

void test_invalid_arguments(const char *demo_path) {
    int marker = 0;
    captraw_module_handle *handle =
        reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(nullptr, &kDemoIdentity, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT);
    CHECK(handle == nullptr);

    handle = reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load("", &kDemoIdentity, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT);
    CHECK(handle == nullptr);

    handle = reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(
              "captraw_module_demo.dll", &kDemoIdentity, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT);
    CHECK(handle == nullptr);

    handle = reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(demo_path, nullptr, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT);
    CHECK(handle == nullptr);

    captraw_module_identity bad = kDemoIdentity;
    bad.id = nullptr;
    handle = reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(demo_path, &bad, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT);
    CHECK(handle == nullptr);

    bad = kDemoIdentity;
    bad.id = "bad id";
    handle = reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(demo_path, &bad, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT);
    CHECK(handle == nullptr);

    CHECK(captraw_module_load(demo_path, &kDemoIdentity, nullptr) ==
          CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT);

    captraw_module_unload(nullptr);
    captraw_module_handle *empty = nullptr;
    captraw_module_unload(&empty);
    CHECK(empty == nullptr);
}

void test_missing_and_bad_files(
    const char *demo_path, const char *no_entry_path, const char *bad_abi_path,
    const char *not_a_library_path) {
    int marker = 0;
    const std::string missing_path = std::string(demo_path) + ".missing";

    captraw_module_handle *handle =
        reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(missing_path.c_str(), &kDemoIdentity, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_NOT_FOUND);
    CHECK(handle == nullptr);

    handle = reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(not_a_library_path, &kDemoIdentity, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_LOAD_FAILED);
    CHECK(handle == nullptr);

    handle = reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(no_entry_path, &kDemoIdentity, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_MISSING_ENTRY);
    CHECK(handle == nullptr);

    const captraw_module_identity bad_abi_identity = {
        "captraw.example.badabi",
        {1u, 0u, 0u},
    };
    handle = reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(bad_abi_path, &bad_abi_identity, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_ABI_MISMATCH);
    CHECK(handle == nullptr);
}

void test_identity_mismatch(const char *demo_path) {
    int marker = 0;
    captraw_module_identity wrong_id = kDemoIdentity;
    wrong_id.id = "captraw.example.other";
    captraw_module_handle *handle =
        reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(demo_path, &wrong_id, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);

    captraw_module_identity wrong_version = kDemoIdentity;
    wrong_version.version = {1u, 0u, 1u};
    handle = reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(demo_path, &wrong_version, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);

    wrong_version.version = {2u, 0u, 0u};
    handle = reinterpret_cast<captraw_module_handle *>(&marker);
    CHECK(captraw_module_load(demo_path, &wrong_version, &handle) ==
          CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH);
    CHECK(handle == nullptr);
}

void test_demo_load_and_execution(const char *demo_path) {
    captraw_module_handle *handle = nullptr;
    CHECK(captraw_module_load(demo_path, &kDemoIdentity, &handle) ==
          CAPTRAW_MODULE_LOAD_OK);
    CHECK(handle != nullptr);
    if (handle == nullptr) {
        return;
    }

    const captraw_module_descriptor *const descriptor =
        captraw_module_handle_descriptor(handle);
    CHECK(descriptor != nullptr);
    CHECK(captraw_module_handle_descriptor(nullptr) == nullptr);
    if (descriptor != nullptr) {
        CHECK(captraw_module_manifest_validate(&descriptor->manifest) ==
              CAPTRAW_OK);
        CHECK(std::strcmp(descriptor->manifest.id, "captraw.example.demo") ==
              0);
        CHECK(descriptor->manifest.version.major == 1u &&
              descriptor->manifest.version.minor == 0u &&
              descriptor->manifest.version.patch == 0u);
        CHECK(descriptor->manifest.abi_version.major ==
              CAPTRAW_KERNEL_ABI_MAJOR);
        CHECK(descriptor->manifest.abi_version.minor ==
              CAPTRAW_KERNEL_ABI_MINOR);
        CHECK(descriptor->manifest.abi_version.patch ==
              CAPTRAW_KERNEL_ABI_PATCH);
        CHECK((descriptor->manifest.backend_mask & CAPTRAW_BACKEND_FLAG_CPU) !=
              0u);
        CHECK(descriptor->manifest.license != nullptr &&
              std::strcmp(
                  descriptor->manifest.license, "GPL-3.0-or-later") == 0);
        CHECK(descriptor->manifest.origin != nullptr &&
              std::strcmp(
                  descriptor->manifest.origin, "CaptRAW Contributors") == 0);
        CHECK(descriptor->operator_count == 1u);
        CHECK(descriptor->operators != nullptr);

        if (descriptor->operator_count == 1u &&
            descriptor->operators != nullptr) {
            const captraw_operator_descriptor &op =
                descriptor->operators[0];
            CHECK(captraw_operator_descriptor_validate(&op) == CAPTRAW_OK);
            CHECK(std::strcmp(op.id, "captraw.example.double") == 0);
            CHECK(op.version.major == 1u && op.version.minor == 0u &&
                  op.version.patch == 0u);
            CHECK(op.backend == CAPTRAW_BACKEND_CPU);
            CHECK(op.input_format == CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
            CHECK(op.output_format == CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR);
            CHECK(op.map_input_roi != nullptr && op.execute != nullptr);

            const captraw_rect requested_roi = {1, 0, 2, 2};
            captraw_halo halo = {-1, -1, -1, -1};
            captraw_rect mapped = {9, 9, 9, 9};
            CHECK(captraw_operator_map_input_roi(
                      &op, &requested_roi, 3, 2, &halo, &mapped) ==
                  CAPTRAW_OK);
            CHECK(halo.left == 0 && halo.top == 0 && halo.right == 0 &&
                  halo.bottom == 0);
            CHECK(mapped.x == 1 && mapped.y == 0 && mapped.width == 2 &&
                  mapped.height == 2);

            std::vector<float> input(18u, 0.0f);
            for (std::size_t index = 0u; index < input.size(); ++index) {
                input[index] =
                    static_cast<float>(index + 1u) * 0.125f;
            }
            const std::vector<float> original = input;
            std::vector<float> output(18u, -5.0f);
            captraw_buffer_view input_view = make_rgb_view(
                input.data(), static_cast<std::uint64_t>(
                                  input.size() * sizeof(float)),
                3, 2, 36u);
            captraw_buffer_view output_view = make_rgb_view(
                output.data(), static_cast<std::uint64_t>(
                                   output.size() * sizeof(float)),
                3, 2, 36u);
            CHECK(captraw_execute_serial(
                      &op, &input_view, &output_view, nullptr) == CAPTRAW_OK);
            bool scaled = true;
            for (std::size_t index = 0u; index < input.size(); ++index) {
                if (output[index] != original[index] * 2.0f) {
                    scaled = false;
                }
            }
            CHECK(scaled);
            CHECK(std::memcmp(
                      input.data(), original.data(),
                      input.size() * sizeof(float)) == 0);
        }
    }

    captraw_module_unload(&handle);
    CHECK(handle == nullptr);
    captraw_module_unload(&handle);
    CHECK(handle == nullptr);
    captraw_module_unload(nullptr);
}

void test_duplicate_and_reload(const char *demo_path) {
    captraw_module_handle *first = nullptr;
    captraw_module_handle *second = nullptr;
    CHECK(captraw_module_load(demo_path, &kDemoIdentity, &first) ==
              CAPTRAW_MODULE_LOAD_OK &&
          first != nullptr);
    CHECK(captraw_module_load(demo_path, &kDemoIdentity, &second) ==
              CAPTRAW_MODULE_LOAD_OK &&
          second != nullptr);

    const captraw_module_descriptor *const first_descriptor =
        captraw_module_handle_descriptor(first);
    const captraw_module_descriptor *const second_descriptor =
        captraw_module_handle_descriptor(second);
    CHECK(first_descriptor != nullptr && second_descriptor != nullptr);
    if (first != nullptr && second != nullptr) {
        captraw_module_unload(&first);
        CHECK(first == nullptr);
        CHECK(captraw_module_handle_descriptor(second) == second_descriptor);
        if (second_descriptor != nullptr) {
            CHECK(std::strcmp(
                      second_descriptor->manifest.id,
                      "captraw.example.demo") == 0);
        }
    }
    captraw_module_unload(&first);
    captraw_module_unload(&second);
    CHECK(first == nullptr && second == nullptr);

    captraw_module_handle *reloaded = nullptr;
    CHECK(captraw_module_load(demo_path, &kDemoIdentity, &reloaded) ==
          CAPTRAW_MODULE_LOAD_OK);
    CHECK(reloaded != nullptr);
    captraw_module_unload(&reloaded);
    CHECK(reloaded == nullptr);
}

}  // namespace

int main(int argc, char **argv) {
    if (argc != 5) {
        std::fprintf(
            stderr,
            "usage: %s <demo-module> <no-entry-module> <bad-abi-module> "
            "<not-a-library>\n",
            argc > 0 && argv[0] != nullptr ? argv[0] : "module_loader_smoke");
        return 2;
    }
    test_error_messages();
    test_invalid_arguments(argv[1]);
    test_missing_and_bad_files(argv[1], argv[2], argv[3], argv[4]);
    test_identity_mismatch(argv[1]);
    test_demo_load_and_execution(argv[1]);
    test_duplicate_and_reload(argv[1]);
    std::printf(
        "captraw_module_loader_smoke: %d checks, %d failures\n", g_checks,
        g_failures);
    return g_failures == 0 ? 0 : 1;
}
