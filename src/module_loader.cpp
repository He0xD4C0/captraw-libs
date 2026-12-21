// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#include "captraw/module_loader.h"

#include "internal.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <string>
#  include <vector>
#  ifndef LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR
#    define LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR 0x00000100u
#  endif
#  ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#    define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800u
#  endif
#else
#  include <cerrno>
#  include <dlfcn.h>
#  include <sys/stat.h>
#endif

struct captraw_module_handle {
    void *native_handle;
    captraw_module_descriptor descriptor;
    captraw_module_shutdown_v1_fn shutdown_entry;
};

namespace {

bool contains_directory_separator(const char *path) noexcept {
#if defined(_WIN32)
    return std::strchr(path, '\\') != nullptr ||
           std::strchr(path, '/') != nullptr;
#else
    return std::strchr(path, '/') != nullptr;
#endif
}

bool versions_equal(
    const captraw_version &left, const captraw_version &right) noexcept {
    return left.major == right.major && left.minor == right.minor &&
           left.patch == right.patch;
}

void close_native_library(void *native_handle) noexcept {
    if (native_handle == nullptr) {
        return;
    }
#if defined(_WIN32)
    (void)FreeLibrary(static_cast<HMODULE>(native_handle));
#else
    (void)dlclose(native_handle);
#endif
}

class NativeLibraryGuard {
public:
    explicit NativeLibraryGuard(void *native_handle) noexcept
        : native_handle_(native_handle) {}

    ~NativeLibraryGuard() {
        close_native_library(native_handle_);
    }

    void release() noexcept {
        native_handle_ = nullptr;
    }

    NativeLibraryGuard(const NativeLibraryGuard &) = delete;
    NativeLibraryGuard &operator=(const NativeLibraryGuard &) = delete;

private:
    void *native_handle_;
};

#if defined(_WIN32)

bool is_missing_file_error(DWORD error) noexcept {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ||
           error == ERROR_BAD_NETPATH || error == ERROR_BAD_NET_NAME ||
           error == ERROR_NOT_READY;
}

class ThreadErrorModeGuard {
public:
    ThreadErrorModeGuard() noexcept : previous_mode_(0u), active_(false) {}

    ~ThreadErrorModeGuard() noexcept {
        restore();
    }

    bool enable() noexcept {
        DWORD previous_mode = 0u;
        if (SetThreadErrorMode(
                SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX,
                &previous_mode) == 0) {
            return false;
        }
        previous_mode_ = previous_mode;
        active_ = true;
        return true;
    }

    void restore() noexcept {
        if (active_) {
            (void)SetThreadErrorMode(previous_mode_, nullptr);
            active_ = false;
        }
    }

    ThreadErrorModeGuard(const ThreadErrorModeGuard &) = delete;
    ThreadErrorModeGuard &operator=(const ThreadErrorModeGuard &) = delete;

private:
    DWORD previous_mode_;
    bool active_;
};

captraw_module_load_status load_native_library(
    const char *path, void *&out_native) noexcept {
    out_native = nullptr;
    // Keep Windows hard-error UI suppressed for the complete filesystem probe
    // and load interval: GetFullPathNameW, GetFileAttributesW, LoadLibraryExW.
    // Every return path (including exceptions) restores the previous mode.
    ThreadErrorModeGuard error_mode_guard;
    if (!error_mode_guard.enable()) {
        return CAPTRAW_MODULE_LOAD_ERR_LOAD_FAILED;
    }
    try {
        const std::size_t path_length = std::strlen(path);
        if (path_length == 0u ||
            path_length >
                static_cast<std::size_t>(std::numeric_limits<int>::max())) {
            return CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT;
        }
        const int input_length = static_cast<int>(path_length);
        const int wide_length = MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, path, input_length, nullptr, 0);
        if (wide_length <= 0) {
            return CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT;
        }
        std::wstring wide_path(static_cast<std::size_t>(wide_length), L'\0');
        if (MultiByteToWideChar(
                CP_UTF8, MB_ERR_INVALID_CHARS, path, input_length,
                wide_path.data(), wide_length) != wide_length) {
            return CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT;
        }

        std::vector<wchar_t> full_path_buffer(260u);
        std::wstring full_path;
        for (int attempt = 0; attempt < 2; ++attempt) {
            if (full_path_buffer.size() >
                static_cast<std::size_t>(
                    std::numeric_limits<DWORD>::max())) {
                return CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT;
            }
            const DWORD capacity =
                static_cast<DWORD>(full_path_buffer.size());
            const DWORD length = GetFullPathNameW(
                wide_path.c_str(), capacity, full_path_buffer.data(), nullptr);
            if (length == 0u) {
                return CAPTRAW_MODULE_LOAD_ERR_LOAD_FAILED;
            }
            if (static_cast<std::size_t>(length) <
                full_path_buffer.size()) {
                full_path.assign(
                    full_path_buffer.data(), static_cast<std::size_t>(length));
                break;
            }
            full_path_buffer.resize(static_cast<std::size_t>(length));
        }
        if (full_path.empty()) {
            return CAPTRAW_MODULE_LOAD_ERR_LOAD_FAILED;
        }

        if (GetFileAttributesW(full_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            const DWORD error = GetLastError();
            if (is_missing_file_error(error)) {
                return CAPTRAW_MODULE_LOAD_ERR_NOT_FOUND;
            }
            return CAPTRAW_MODULE_LOAD_ERR_LOAD_FAILED;
        }

        const DWORD flags = static_cast<DWORD>(
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
            LOAD_LIBRARY_SEARCH_SYSTEM32);
        // A malformed DLL must return an error, never wait on a Windows
        // hard-error dialog (in particular when the host has no interactive
        // desktop, as in CTest and service workers).
        const HMODULE module =
            LoadLibraryExW(full_path.c_str(), nullptr, flags);
        const DWORD load_error = module == nullptr ? GetLastError() : 0;
        if (module == nullptr) {
            if (is_missing_file_error(load_error)) {
                return CAPTRAW_MODULE_LOAD_ERR_NOT_FOUND;
            }
            return CAPTRAW_MODULE_LOAD_ERR_LOAD_FAILED;
        }
        out_native = static_cast<void *>(module);
        return CAPTRAW_MODULE_LOAD_OK;
    } catch (...) {
        return CAPTRAW_MODULE_LOAD_ERR_INTERNAL;
    }
}

#else

captraw_module_load_status load_native_library(
    const char *path, void *&out_native) noexcept {
    out_native = nullptr;
    struct stat file_info = {};
    if (stat(path, &file_info) != 0) {
        return (errno == ENOENT || errno == ENOTDIR)
                   ? CAPTRAW_MODULE_LOAD_ERR_NOT_FOUND
                   : CAPTRAW_MODULE_LOAD_ERR_LOAD_FAILED;
    }
    (void)dlerror();
    void *const native_handle = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (native_handle == nullptr) {
        (void)dlerror();
        return CAPTRAW_MODULE_LOAD_ERR_LOAD_FAILED;
    }
    out_native = native_handle;
    return CAPTRAW_MODULE_LOAD_OK;
}

#endif

captraw_module_load_status resolve_query_entry(
    void *native_handle, captraw_module_query_v1_fn &out_entry) noexcept {
    out_entry = nullptr;
#if defined(_WIN32)
    const FARPROC symbol = GetProcAddress(
        static_cast<HMODULE>(native_handle),
        CAPTRAW_MODULE_QUERY_V1_SYMBOL);
    if (symbol == nullptr) {
        return CAPTRAW_MODULE_LOAD_ERR_MISSING_ENTRY;
    }
    static_assert(
        sizeof(out_entry) == sizeof(symbol),
        "module entry and FARPROC must have the same representation");
    std::memcpy(&out_entry, &symbol, sizeof(out_entry));
#else
    (void)dlerror();
    void *const symbol = dlsym(native_handle, CAPTRAW_MODULE_QUERY_V1_SYMBOL);
    if (dlerror() != nullptr || symbol == nullptr) {
        return CAPTRAW_MODULE_LOAD_ERR_MISSING_ENTRY;
    }
    static_assert(
        sizeof(out_entry) == sizeof(symbol),
        "module entry and dlsym result must have the same representation");
    std::memcpy(&out_entry, &symbol, sizeof(out_entry));
#endif
    return CAPTRAW_MODULE_LOAD_OK;
}

captraw_module_shutdown_v1_fn resolve_optional_shutdown(
    void *native_handle) noexcept {
    captraw_module_shutdown_v1_fn entry = nullptr;
#if defined(_WIN32)
    const FARPROC symbol = GetProcAddress(
        static_cast<HMODULE>(native_handle),
        CAPTRAW_MODULE_SHUTDOWN_V1_SYMBOL);
    if (symbol == nullptr) return nullptr;
    static_assert(sizeof(entry) == sizeof(symbol),
                  "shutdown entry and FARPROC must have the same representation");
    std::memcpy(&entry, &symbol, sizeof(entry));
#else
    (void)dlerror();
    void *const symbol = dlsym(native_handle, CAPTRAW_MODULE_SHUTDOWN_V1_SYMBOL);
    if (dlerror() != nullptr || symbol == nullptr) return nullptr;
    static_assert(sizeof(entry) == sizeof(symbol),
                  "shutdown entry and dlsym result must have the same representation");
    std::memcpy(&entry, &symbol, sizeof(entry));
#endif
    return entry;
}

}  // namespace

extern "C" {

CAPTRAW_KERNEL_API captraw_module_load_status captraw_module_load(
    const char *explicit_path,
    const captraw_module_identity *expected_identity,
    captraw_module_handle **out_handle) CAPTRAW_KERNEL_NOEXCEPT {
    if (out_handle != nullptr) {
        *out_handle = nullptr;
    }
    if (explicit_path == nullptr || explicit_path[0] == '\0' ||
        expected_identity == nullptr || expected_identity->id == nullptr ||
        out_handle == nullptr ||
        !captraw_internal::id_is_valid(expected_identity->id) ||
        !contains_directory_separator(explicit_path)) {
        return CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT;
    }

    try {
        void *native_handle = nullptr;
        captraw_module_load_status status =
            load_native_library(explicit_path, native_handle);
        if (status != CAPTRAW_MODULE_LOAD_OK) {
            return status;
        }
        NativeLibraryGuard library_guard(native_handle);

        captraw_module_query_v1_fn query_entry = nullptr;
        status = resolve_query_entry(native_handle, query_entry);
        if (status != CAPTRAW_MODULE_LOAD_OK) {
            return status;
        }

        const captraw_module_descriptor *module_descriptor = nullptr;
        try {
            module_descriptor = query_entry();
        } catch (...) {
            return CAPTRAW_MODULE_LOAD_ERR_INTERNAL;
        }
        if (module_descriptor == nullptr) {
            return CAPTRAW_MODULE_LOAD_ERR_INVALID_DESCRIPTOR;
        }

        const captraw_status manifest_status =
            captraw_module_manifest_validate(&module_descriptor->manifest);
        if (manifest_status == CAPTRAW_ERR_ABI_MISMATCH) {
            return CAPTRAW_MODULE_LOAD_ERR_ABI_MISMATCH;
        }
        if (manifest_status != CAPTRAW_OK) {
            return CAPTRAW_MODULE_LOAD_ERR_INVALID_DESCRIPTOR;
        }
        if (std::strcmp(
                module_descriptor->manifest.id,
                expected_identity->id) != 0 ||
            !versions_equal(
                module_descriptor->manifest.version,
                expected_identity->version)) {
            return CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH;
        }
        if (module_descriptor->operator_count != 0u &&
            module_descriptor->operators == nullptr) {
            return CAPTRAW_MODULE_LOAD_ERR_INVALID_DESCRIPTOR;
        }
        for (std::uint32_t index = 0u;
             index < module_descriptor->operator_count; ++index) {
            if (captraw_operator_descriptor_validate(
                    &module_descriptor->operators[index]) != CAPTRAW_OK) {
                return CAPTRAW_MODULE_LOAD_ERR_INVALID_OPERATOR;
            }
        }

        captraw_module_handle *const loaded =
            new (std::nothrow) captraw_module_handle();
        if (loaded == nullptr) {
            return CAPTRAW_MODULE_LOAD_ERR_ALLOCATION_FAILED;
        }
        loaded->native_handle = native_handle;
        loaded->descriptor = *module_descriptor;
        loaded->shutdown_entry = resolve_optional_shutdown(native_handle);
        library_guard.release();
        *out_handle = loaded;
        return CAPTRAW_MODULE_LOAD_OK;
    } catch (...) {
        return CAPTRAW_MODULE_LOAD_ERR_INTERNAL;
    }
}

CAPTRAW_KERNEL_API const captraw_module_descriptor *
captraw_module_handle_descriptor(
    const captraw_module_handle *handle) CAPTRAW_KERNEL_NOEXCEPT {
    return handle != nullptr ? &handle->descriptor : nullptr;
}

CAPTRAW_KERNEL_API void captraw_module_unload(
    captraw_module_handle **handle) CAPTRAW_KERNEL_NOEXCEPT {
    if (handle == nullptr || *handle == nullptr) {
        return;
    }
    captraw_module_handle *const loaded = *handle;
    *handle = nullptr;
    void *const native_handle = loaded->native_handle;
    captraw_module_shutdown_v1_fn const shutdown_entry = loaded->shutdown_entry;
    delete loaded;
    if (shutdown_entry != nullptr) {
        try {
            shutdown_entry();
        } catch (...) {
        }
    }
    close_native_library(native_handle);
}

CAPTRAW_KERNEL_API const char *captraw_module_load_error_message(
    captraw_module_load_status status) CAPTRAW_KERNEL_NOEXCEPT {
    switch (status) {
        case CAPTRAW_MODULE_LOAD_OK:
            return "ok";
        case CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT:
            return "invalid module load argument or non-explicit module path";
        case CAPTRAW_MODULE_LOAD_ERR_NOT_FOUND:
            return "module file not found at the explicit path";
        case CAPTRAW_MODULE_LOAD_ERR_LOAD_FAILED:
            return "module file could not be loaded as a dynamic library";
        case CAPTRAW_MODULE_LOAD_ERR_MISSING_ENTRY:
            return "module does not export captraw_module_query_v1";
        case CAPTRAW_MODULE_LOAD_ERR_INVALID_DESCRIPTOR:
            return "module descriptor or manifest is invalid";
        case CAPTRAW_MODULE_LOAD_ERR_ABI_MISMATCH:
            return "module ABI major/minor is incompatible with this kernel";
        case CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH:
            return "module id or version does not match the expected identity";
        case CAPTRAW_MODULE_LOAD_ERR_INVALID_OPERATOR:
            return "module operator descriptor is invalid";
        case CAPTRAW_MODULE_LOAD_ERR_ALLOCATION_FAILED:
            return "module handle allocation failed";
        case CAPTRAW_MODULE_LOAD_ERR_INTERNAL:
            return "internal module loader error";
        default:
            return "unknown module load status";
    }
}

}  // extern "C"
