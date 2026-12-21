// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 CaptRAW Contributors
#ifndef CAPTRAW_MODULE_LOADER_H
#define CAPTRAW_MODULE_LOADER_H

#include "captraw/abi.h"
#include "captraw/module.h"
#include "captraw/operator.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Dynamic module entry contract (version 1). A loadable module exports this
 * unmangled symbol with C linkage. The loader resolves it, calls it once with
 * no arguments, validates the returned descriptor, and keeps the module loaded
 * while the handle is alive. No C++ exception may cross the entry call. */
#define CAPTRAW_MODULE_QUERY_V1_SYMBOL "captraw_module_query_v1"
/* Optional module shutdown hook. If exported, captraw_module_unload calls it
 * after deleting the handle data and before releasing the native library.
 * It takes no arguments, must not throw across the ABI, and the caller must
 * ensure no operator execution or borrowed descriptor use is in flight.
 * Modules without this symbol are unloaded exactly as before. */
#define CAPTRAW_MODULE_SHUTDOWN_V1_SYMBOL "captraw_module_shutdown_v1"

/* Export annotation for a module's entry definition. It is intentionally
 * separate from CAPTRAW_KERNEL_API so a module can export only its entry. */
#if defined(_WIN32)
#  define CAPTRAW_MODULE_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#  define CAPTRAW_MODULE_EXPORT __attribute__((visibility("default")))
#else
#  define CAPTRAW_MODULE_EXPORT
#endif

/* Read-only descriptor returned by the v1 entry. manifest strings, operators
 * and any state reachable through callbacks are borrowed from the module and
 * must stay valid for as long as the module is loaded. operators points to
 * operator_count contiguous descriptors, or is NULL when operator_count is 0.
 * The loader copies the manifest and table pointer into its handle, but does
 * not copy the pointed-to strings or operator table. */
typedef struct captraw_module_descriptor {
    captraw_module_manifest manifest;
    const captraw_operator_descriptor *operators;
    uint32_t operator_count;
} captraw_module_descriptor;

/* Module entry function type (C linkage, no parameters). */
typedef const captraw_module_descriptor *(*captraw_module_query_v1_fn)(void);
typedef void (*captraw_module_shutdown_v1_fn)(void);

/* Expected identity supplied by the caller, normally from a lock file or
 * manifest. id must be a valid module identifier (see module.h) and is
 * compared byte-for-byte with manifest.id. version must match manifest.version
 * exactly (major, minor and patch). ABI compatibility is checked separately:
 * the module's declared ABI major must equal this kernel's major and its ABI
 * minor must not be newer than this kernel's minor. */
typedef struct captraw_module_identity {
    const char *id;
    captraw_version version;
} captraw_module_identity;

/* Opaque loaded-module handle. */
typedef struct captraw_module_handle captraw_module_handle;

typedef enum captraw_module_load_status {
    CAPTRAW_MODULE_LOAD_OK = 0,
    CAPTRAW_MODULE_LOAD_ERR_INVALID_ARGUMENT = 1,
    CAPTRAW_MODULE_LOAD_ERR_NOT_FOUND = 2,
    CAPTRAW_MODULE_LOAD_ERR_LOAD_FAILED = 3,
    CAPTRAW_MODULE_LOAD_ERR_MISSING_ENTRY = 4,
    CAPTRAW_MODULE_LOAD_ERR_INVALID_DESCRIPTOR = 5,
    CAPTRAW_MODULE_LOAD_ERR_ABI_MISMATCH = 6,
    CAPTRAW_MODULE_LOAD_ERR_IDENTITY_MISMATCH = 7,
    CAPTRAW_MODULE_LOAD_ERR_INVALID_OPERATOR = 8,
    CAPTRAW_MODULE_LOAD_ERR_ALLOCATION_FAILED = 9,
    CAPTRAW_MODULE_LOAD_ERR_INTERNAL = 10
} captraw_module_load_status;

CAPTRAW_KERNEL_STATIC_ASSERT(
    sizeof(captraw_module_load_status) == 4,
    "captraw_module_load_status must be a 32-bit enum");

/* Loads the dynamic module named by explicit_path and verifies it.
 *
 * explicit_path is a non-empty UTF-8 path to the module file and must contain
 * a directory separator ("/" on POSIX; "/" or "\" on Windows). A bare filename
 * is rejected with INVALID_ARGUMENT so the loader never performs PATH or
 * current-directory library search. A relative path containing a separator is
 * resolved as that file path. On POSIX the loader calls
 * dlopen(explicit_path, RTLD_NOW | RTLD_LOCAL); it does not search PATH,
 * LD_LIBRARY_PATH or the current directory for a bare name. On Windows the
 * UTF-8 path is converted to UTF-16 and resolved to a full path with
 * GetFullPathNameW, then loaded with LoadLibraryExW(full_path, NULL,
 * LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32). That
 * makes the module's own directory first for its dependencies and restricts
 * dependency lookup to the module directory and System32 (for OS/runtime
 * DLLs); the application directory, user directories, legacy current
 * directory and PATH are not searched. There is no fallback to LoadLibraryW
 * or legacy search flags if the restricted load fails.
 *
 * The loader resolves CAPTRAW_MODULE_QUERY_V1_SYMBOL, calls it, and rejects
 * the module with a clear status (and unloads it) on any failure: missing
 * file, invalid library or missing entry, null/invalid manifest, ABI major or
 * minor incompatibility, operator table or descriptor validation failure, or
 * id/version disagreement with expected_identity. On success *out_handle
 * receives an opaque handle. On every failure *out_handle is set to NULL.
 *
 * Each successful load owns one native library reference (dlopen/
 * LoadLibraryExW reference counting is left to the OS). Loading the same path
 * twice returns two handles; each must be unloaded. Different paths resolving
 * to the same binary may share the OS module and reference count. This loader
 * adds no global registry or reference count. Handles and every pointer
 * obtained from the descriptor are borrowed from the module: after the last
 * native reference is unloaded they become invalid. The caller is responsible
 * for ensuring no execution is in flight and no borrowed descriptor, operator
 * or state pointer is used after captraw_module_unload; the loader does not
 * detect such use-after-unload. */
CAPTRAW_KERNEL_API captraw_module_load_status captraw_module_load(
    const char *explicit_path,
    const captraw_module_identity *expected_identity,
    captraw_module_handle **out_handle) CAPTRAW_KERNEL_NOEXCEPT;

/* Returns the read-only descriptor owned by handle, or NULL if handle is NULL.
 * The returned pointer and its borrowed module data remain valid until the
 * handle is unloaded. */
CAPTRAW_KERNEL_API const captraw_module_descriptor *
captraw_module_handle_descriptor(
    const captraw_module_handle *handle) CAPTRAW_KERNEL_NOEXCEPT;

/* Unloads the module and sets *handle to NULL. NULL-safe and idempotent:
 * handle == NULL, *handle == NULL, or a repeated call after a successful
 * unload are no-ops. The caller must not concurrently use the handle or any
 * pointer borrowed from the module. The OS loader's native reference count is
 * released; no other reference count is kept. */
CAPTRAW_KERNEL_API void captraw_module_unload(
    captraw_module_handle **handle) CAPTRAW_KERNEL_NOEXCEPT;

/* NULL-safe and never returns NULL. Unknown status values map to a generic
 * message. The returned string has static storage duration. */
CAPTRAW_KERNEL_API const char *captraw_module_load_error_message(
    captraw_module_load_status status) CAPTRAW_KERNEL_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* CAPTRAW_MODULE_LOADER_H */
