# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 CaptRAW Contributors
cmake_minimum_required(VERSION 3.20)
project(captraw_kernel VERSION 0.1.0 LANGUAGES CXX)

include(CTest)

# This target is the candidate kernel root for the future captraw-libs
# repository. It has no third-party dependencies and does not include ART.
add_library(captraw_kernel
    src/abi.cpp
    src/allocator.cpp
    src/buffer.cpp
    src/module.cpp
    src/module_loader.cpp
    src/operator.cpp
    src/builtin_brightness.cpp
    src/cache_key.cpp
    src/executor.cpp
)
add_library(captraw::kernel ALIAS captraw_kernel)

target_include_directories(captraw_kernel PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(captraw_kernel PUBLIC cxx_std_17)
set_target_properties(captraw_kernel PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)

# Static by default. BUILD_SHARED_LIBS=ON builds the candidate DSO ABI with
# dllexport/dllimport on Windows and default visibility elsewhere.
if(BUILD_SHARED_LIBS)
    target_compile_definitions(captraw_kernel
        PRIVATE CAPTRAW_KERNEL_BUILD=1 CAPTRAW_KERNEL_SHARED=1
        INTERFACE CAPTRAW_KERNEL_SHARED=1
    )
endif()

if(MSVC)
    set(CAPTRAW_KERNEL_WARNINGS /W4 /permissive-)
else()
    set(CAPTRAW_KERNEL_WARNINGS -Wall -Wextra -Wpedantic)
endif()

# Real hardware GPU acceptance is opt-in: default CI/software machines must
# not turn a skipped/unavailable GPU into a pass. Enable explicitly on the
# GTX 1070 target workstation (or another real D3D11 hardware machine).
option(CAPTRAW_ENABLE_HARDWARE_GPU_TESTS
       "Register real hardware GPU pilot acceptance tests" OFF)

# Windows D3D11 Compute Shader legacy-GPU pilot (no external runtime).
if(WIN32)
    add_executable(captraw_d3d11_saturation_pilot
        tools/d3d11_saturation_pilot.cpp
    )
    target_link_libraries(captraw_d3d11_saturation_pilot PRIVATE
        captraw_saturation d3d11 d3dcompiler dxgi
    )
    set_target_properties(captraw_d3d11_saturation_pilot PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_d3d11_saturation_pilot PRIVATE
        ${CAPTRAW_KERNEL_WARNINGS}
    )
    if(BUILD_TESTING AND CAPTRAW_ENABLE_HARDWARE_GPU_TESTS)
        add_test(NAME captraw_d3d11_saturation_hardware
            COMMAND "${CMAKE_COMMAND}"
                "-DPILOT=$<TARGET_FILE:captraw_d3d11_saturation_pilot>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/d3d11_saturation_threshold_check.cmake"
        )
        add_executable(captraw_d3d11_saturation_provider_smoke
            tests/d3d11_saturation_provider_smoke.cpp)
        target_link_libraries(captraw_d3d11_saturation_provider_smoke PRIVATE
            captraw_d3d11)
        set_target_properties(captraw_d3d11_saturation_provider_smoke PROPERTIES
            CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        target_compile_options(captraw_d3d11_saturation_provider_smoke PRIVATE
            ${CAPTRAW_KERNEL_WARNINGS})
        add_test(NAME captraw_d3d11_saturation_provider_hardware
            COMMAND captraw_d3d11_saturation_provider_smoke)
        add_executable(captraw_d3d11_session_bench
            tools/d3d11_session_bench.cpp)
        target_link_libraries(captraw_d3d11_session_bench PRIVATE
            captraw_d3d11)
        set_target_properties(captraw_d3d11_session_bench PROPERTIES
            CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        target_compile_options(captraw_d3d11_session_bench PRIVATE
            ${CAPTRAW_KERNEL_WARNINGS})
        add_test(NAME captraw_d3d11_session_hardware
            COMMAND "${CMAKE_COMMAND}"
                "-DPILOT=$<TARGET_FILE:captraw_d3d11_session_bench>"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/d3d11_saturation_threshold_check.cmake"
        )
        add_test(NAME captraw_d3d11_chain_hardware
            COMMAND "${CMAKE_COMMAND}"
                "-DPILOT=$<TARGET_FILE:captraw_d3d11_session_bench>"
                -DPILOT_CHAIN=ON
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/d3d11_saturation_threshold_check.cmake"
        )
        add_test(NAME captraw_d3d11_chain_chmixer_hardware
            COMMAND "${CMAKE_COMMAND}"
                "-DPILOT=$<TARGET_FILE:captraw_d3d11_session_bench>"
                -DPILOT_CHAIN_CHMIXER=ON
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/d3d11_saturation_threshold_check.cmake"
        )
        add_test(NAME captraw_d3d11_triple_chain_hardware
            COMMAND "${CMAKE_COMMAND}"
                "-DPILOT=$<TARGET_FILE:captraw_d3d11_session_bench>"
                -DPILOT_TRIPLE_CHAIN=ON
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/d3d11_saturation_threshold_check.cmake"
        )
    endif()
elseif(BUILD_TESTING)
    add_executable(captraw_d3d11_saturation_stub_smoke
        tests/d3d11_saturation_stub_smoke.cpp)
    target_link_libraries(captraw_d3d11_saturation_stub_smoke PRIVATE
        captraw_d3d11)
    set_target_properties(captraw_d3d11_saturation_stub_smoke PROPERTIES
        CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
    target_compile_options(captraw_d3d11_saturation_stub_smoke PRIVATE
        ${CAPTRAW_KERNEL_WARNINGS})
    add_test(NAME captraw_d3d11_saturation_stub_smoke
        COMMAND captraw_d3d11_saturation_stub_smoke)
endif()


target_compile_options(captraw_kernel PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
if(CMAKE_DL_LIBS)
    target_link_libraries(captraw_kernel PRIVATE ${CMAKE_DL_LIBS})
endif()

# Pure C++17 DCP metadata reader adapted from fixed ART source. It is always a
# Portable D3D11 saturation provider: Windows hardware compute; other
# platforms compile the deterministic UnsupportedPlatform stub.
add_library(captraw_d3d11 STATIC src/d3d11_saturation.cpp)
target_include_directories(captraw_d3d11 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
set_target_properties(captraw_d3d11 PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_compile_options(captraw_d3d11 PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
if(WIN32)
    target_link_libraries(captraw_d3d11 PUBLIC captraw_saturation captraw_chmixer d3d11 d3dcompiler dxgi)
else()
    target_link_libraries(captraw_d3d11 PUBLIC captraw_saturation captraw_chmixer)
endif()

# Pure C++17 DCP metadata reader adapted from fixed ART source. It is always a
# static library (independent of BUILD_SHARED_LIBS and the kernel C ABI).
add_library(captraw_dcp_metadata STATIC
    src/dcp_metadata.cpp
)
add_library(captraw::dcp_metadata ALIAS captraw_dcp_metadata)
target_include_directories(captraw_dcp_metadata PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(captraw_dcp_metadata PUBLIC cxx_std_17)
set_target_properties(captraw_dcp_metadata PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_compile_options(captraw_dcp_metadata PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# Pure C++17 DCP HueSatMap/LookTable/AdobeToneCurve/baseline-exposure slice
# adapted from fixed ART source. Always static; links only the metadata module.
add_library(captraw_dcp_tables STATIC
    src/dcp_tables.cpp
)
add_library(captraw::dcp_tables ALIAS captraw_dcp_tables)
target_include_directories(captraw_dcp_tables PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(captraw_dcp_tables PUBLIC cxx_std_17)
set_target_properties(captraw_dcp_tables PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_link_libraries(captraw_dcp_tables PUBLIC captraw_dcp_metadata)
target_compile_options(captraw_dcp_tables PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# Camera-to-XYZ/color-matrix math adapted from fixed ART source. Static C++
# module over DcpMetadata; no ICCStore, ColorTemp or pixel processing.
add_library(captraw_dcp_color STATIC
    src/dcp_color.cpp
)
add_library(captraw::dcp_color ALIAS captraw_dcp_color)
target_include_directories(captraw_dcp_color PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(captraw_dcp_color PUBLIC cxx_std_17)
set_target_properties(captraw_dcp_color PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_link_libraries(captraw_dcp_color PUBLIC captraw_dcp_metadata)
target_compile_options(captraw_dcp_color PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# White-balance color temperature math adapted from fixed ART source. Kept as
# a static C++ module (not part of the C ABI); callers need C++ exceptions.
add_library(captraw_colortemp STATIC
    src/colortemp.cpp
)
add_library(captraw::colortemp ALIAS captraw_colortemp)
target_include_directories(captraw_colortemp PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(captraw_colortemp PUBLIC cxx_std_17)
set_target_properties(captraw_colortemp PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_compile_options(captraw_colortemp PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# ART soft-light operator (Pegtop blend through ART sRGB gamma tables), kept
# as a standalone static CPU module with no globals or kernel ABI dependency.
add_library(captraw_softlight STATIC
    src/softlight.cpp
)
add_library(captraw::softlight ALIAS captraw_softlight)
target_include_directories(captraw_softlight PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(captraw_softlight PUBLIC cxx_std_17)
set_target_properties(captraw_softlight PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_compile_options(captraw_softlight PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# ART channel mixer matrix/pixel math (RGB matrix and primaries/chroma modes),
# kept standalone with no ICCStore, globals or kernel ABI dependency.
add_library(captraw_chmixer STATIC
    src/chmixer.cpp
)
add_library(captraw::chmixer ALIAS captraw_chmixer)
target_include_directories(captraw_chmixer PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(captraw_chmixer PUBLIC cxx_std_17)
set_target_properties(captraw_chmixer PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_compile_options(captraw_chmixer PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# ART B&W mixer constants and non-gamma/non-colorCast RGB mix slice. Always
# static; pure C++17 with no kernel/ART runtime dependency.
add_library(captraw_bw STATIC
    src/blackwhite.cpp
)
add_library(captraw::bw ALIAS captraw_bw)
target_include_directories(captraw_bw PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(captraw_bw PUBLIC cxx_std_17)
set_target_properties(captraw_bw PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_compile_options(captraw_bw PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# Saturation/vibrance slice adapted from fixed ART source. Static pure C++17.
add_library(captraw_saturation STATIC
    src/saturation.cpp
)
add_library(captraw::saturation ALIAS captraw_saturation)
target_include_directories(captraw_saturation PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(captraw_saturation PUBLIC cxx_std_17)
set_target_properties(captraw_saturation PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_compile_options(captraw_saturation PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# Prepared DCP profile (camera->working-space apply + step2) adapted from
# fixed ART source. Always static; links the DCP colour and table modules.
add_library(captraw_dcp_apply STATIC
    src/dcp_apply.cpp
)
add_library(captraw::dcp_apply ALIAS captraw_dcp_apply)
target_include_directories(captraw_dcp_apply PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
)
target_compile_features(captraw_dcp_apply PUBLIC cxx_std_17)
set_target_properties(captraw_dcp_apply PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
)
target_link_libraries(captraw_dcp_apply PUBLIC captraw_dcp_tables captraw_dcp_color)
target_compile_options(captraw_dcp_apply PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

add_library(captraw_module_demo SHARED tests/module_demo.cpp)
target_link_libraries(captraw_module_demo PRIVATE captraw_kernel)
set_target_properties(captraw_module_demo PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    PREFIX ""
    OUTPUT_NAME "captraw_module_demo"
)
target_compile_options(captraw_module_demo PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# First loadable operator module: linear exposure gain. It is always built as
# a shared module, uses only the public kernel ABI and keeps no private state.
add_library(captraw_exposure_module SHARED modules/exposure/exposure_module.cpp)
target_link_libraries(captraw_exposure_module PRIVATE captraw_kernel)
set_target_properties(captraw_exposure_module PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    PREFIX ""
    OUTPUT_NAME "captraw_exposure_module"
)
target_compile_options(captraw_exposure_module PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# Second loadable operator module: ART-adapted Adobe DCP tone curve. Uses the
# public kernel ABI and links the static ART-derived captraw_dcp_tables math
# into the module; the module keeps no shared state.
add_library(captraw_tonecurve_module SHARED modules/tonecurve/tonecurve_module.cpp)
target_link_libraries(captraw_tonecurve_module PRIVATE captraw_kernel captraw_dcp_tables)
set_target_properties(captraw_tonecurve_module PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    PREFIX ""
    OUTPUT_NAME "captraw_tonecurve_module"
)
target_compile_options(captraw_tonecurve_module PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# Third loadable operator module: white balance from ColorTemp temperature/
# green/equal. Uses the public kernel ABI and links the static ART-derived
# captraw_colortemp math into the module; the module keeps no shared state.
add_library(captraw_whitebalance_module SHARED modules/whitebalance/whitebalance_module.cpp)
target_link_libraries(captraw_whitebalance_module PRIVATE captraw_kernel captraw_colortemp)
set_target_properties(captraw_whitebalance_module PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    PREFIX ""
    OUTPUT_NAME "captraw_whitebalance_module"
)
target_compile_options(captraw_whitebalance_module PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# Fourth loadable operator module: ART-derived soft-light blend. Uses the
# public kernel ABI and links the static captraw_softlight curve library; the
# module keeps no shared state and exposes captraw.softlight.
add_library(captraw_softlight_module SHARED modules/softlight/softlight_module.cpp)
target_link_libraries(captraw_softlight_module PRIVATE captraw_kernel captraw_softlight)
set_target_properties(captraw_softlight_module PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    PREFIX ""
    OUTPUT_NAME "captraw_softlight_module"
)
target_compile_options(captraw_softlight_module PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# Fifth loadable operator module: ART-derived channel mixer matrix/pixel math.
# Uses the public kernel ABI and links static captraw_chmixer; no shared state,
# exposes captraw.chmixer.
add_library(captraw_chmixer_module SHARED modules/chmixer/chmixer_module.cpp)
target_link_libraries(captraw_chmixer_module PRIVATE captraw_kernel captraw_chmixer)
set_target_properties(captraw_chmixer_module PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    PREFIX ""
    OUTPUT_NAME "captraw_chmixer_module"
)
target_compile_options(captraw_chmixer_module PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# Sixth loadable operator module: ART-derived saturation/vibrance pixel math.
add_library(captraw_saturation_module SHARED modules/saturation/saturation_module.cpp)
target_link_libraries(captraw_saturation_module PRIVATE captraw_kernel captraw_saturation)
set_target_properties(captraw_saturation_module PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    PREFIX ""
    OUTPUT_NAME "captraw_saturation_module"
)
target_compile_options(captraw_saturation_module PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

if(WIN32)
    add_library(captraw_saturation_d3d11_module SHARED
        modules/saturation_d3d11/saturation_d3d11_module.cpp)
    target_link_libraries(captraw_saturation_d3d11_module PRIVATE
        captraw_kernel captraw_d3d11)
    set_target_properties(captraw_saturation_d3d11_module PROPERTIES
        CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
        PREFIX "" OUTPUT_NAME "captraw_saturation_d3d11_module")
    target_compile_options(captraw_saturation_d3d11_module PRIVATE
        ${CAPTRAW_KERNEL_WARNINGS})
    add_library(captraw_exposure_d3d11_module SHARED
        modules/exposure_d3d11/exposure_d3d11_module.cpp)
    target_link_libraries(captraw_exposure_d3d11_module PRIVATE
        captraw_kernel captraw_d3d11)
    set_target_properties(captraw_exposure_d3d11_module PROPERTIES
        CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
        PREFIX "" OUTPUT_NAME "captraw_exposure_d3d11_module")
    target_compile_options(captraw_exposure_d3d11_module PRIVATE
        ${CAPTRAW_KERNEL_WARNINGS})
    add_library(captraw_chmixer_d3d11_module SHARED
        modules/chmixer_d3d11/chmixer_d3d11_module.cpp)
    target_link_libraries(captraw_chmixer_d3d11_module PRIVATE
        captraw_kernel captraw_d3d11 captraw_chmixer)
    set_target_properties(captraw_chmixer_d3d11_module PROPERTIES
        CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
        PREFIX "" OUTPUT_NAME "captraw_chmixer_d3d11_module")
    target_compile_options(captraw_chmixer_d3d11_module PRIVATE
        ${CAPTRAW_KERNEL_WARNINGS})
    if(BUILD_TESTING AND CAPTRAW_ENABLE_HARDWARE_GPU_TESTS)
        add_executable(captraw_d3d11_saturation_module_smoke
            tests/d3d11_saturation_module_smoke.cpp)
        target_link_libraries(captraw_d3d11_saturation_module_smoke PRIVATE
            captraw_kernel captraw_saturation)
        set_target_properties(captraw_d3d11_saturation_module_smoke PROPERTIES
            CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        target_compile_options(captraw_d3d11_saturation_module_smoke PRIVATE
            ${CAPTRAW_KERNEL_WARNINGS})
        add_test(NAME captraw_d3d11_saturation_module_hardware
            COMMAND captraw_d3d11_saturation_module_smoke
                $<TARGET_FILE:captraw_saturation_d3d11_module>)
        add_executable(captraw_d3d11_exposure_module_smoke
            tests/d3d11_exposure_module_smoke.cpp)
        target_link_libraries(captraw_d3d11_exposure_module_smoke PRIVATE
            captraw_kernel)
        set_target_properties(captraw_d3d11_exposure_module_smoke PROPERTIES
            CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        target_compile_options(captraw_d3d11_exposure_module_smoke PRIVATE
            ${CAPTRAW_KERNEL_WARNINGS})
        add_test(NAME captraw_d3d11_exposure_module_hardware
            COMMAND captraw_d3d11_exposure_module_smoke
                $<TARGET_FILE:captraw_exposure_d3d11_module>)
        add_executable(captraw_d3d11_chmixer_module_smoke
            tests/d3d11_chmixer_module_smoke.cpp)
        target_link_libraries(captraw_d3d11_chmixer_module_smoke PRIVATE
            captraw_kernel captraw_chmixer)
        set_target_properties(captraw_d3d11_chmixer_module_smoke PROPERTIES
            CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
        target_compile_options(captraw_d3d11_chmixer_module_smoke PRIVATE
            ${CAPTRAW_KERNEL_WARNINGS})
        add_test(NAME captraw_d3d11_chmixer_module_hardware
            COMMAND captraw_d3d11_chmixer_module_smoke
                $<TARGET_FILE:captraw_chmixer_d3d11_module>)
    endif()
endif()

# Runtime Vulkan capability probe (no SDK headers/loader link; dynamic loader).
add_executable(captraw_vulkan_caps_probe tools/vulkan_caps_probe.cpp)
set_target_properties(captraw_vulkan_caps_probe PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
target_compile_options(captraw_vulkan_caps_probe PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
if(NOT WIN32)
    target_link_libraries(captraw_vulkan_caps_probe PRIVATE ${CMAKE_DL_LIBS})
endif()

# Generates a per-file DCP attribution manifest from an extracted fixed ART
# tree. No DCP data is embedded; uses the standalone metadata parser.
add_executable(captraw_dcp_attribution tools/dcp_attribution.cpp)
target_link_libraries(captraw_dcp_attribution PRIVATE captraw_dcp_metadata)
set_target_properties(captraw_dcp_attribution PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
target_compile_options(captraw_dcp_attribution PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

# Optional Vulkan 1.1 compute functional pilot. Built only when official
# vulkan/vulkan.h headers are available; all functions are loaded dynamically,
# so no link-time Vulkan loader library is required.
find_path(CAPTRAW_VULKAN_INCLUDE_DIR NAMES vulkan/vulkan.h)
if(CAPTRAW_VULKAN_INCLUDE_DIR)
    add_executable(captraw_vulkan_exposure_pilot
        tools/vulkan_exposure_pilot.cpp
        tools/vulkan_exposure_spv.hpp
        tools/vulkan_exposure.comp
    )
    target_include_directories(captraw_vulkan_exposure_pilot PRIVATE
        "${CAPTRAW_VULKAN_INCLUDE_DIR}"
    )
    target_compile_definitions(captraw_vulkan_exposure_pilot PRIVATE
        VK_NO_PROTOTYPES
    )
    set_target_properties(captraw_vulkan_exposure_pilot PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_vulkan_exposure_pilot PRIVATE
        ${CAPTRAW_KERNEL_WARNINGS})
    if(NOT WIN32)
        target_link_libraries(captraw_vulkan_exposure_pilot PRIVATE
            ${CMAKE_DL_LIBS})
    endif()
    message(STATUS "CaptRAW Vulkan exposure pilot enabled: ${CAPTRAW_VULKAN_INCLUDE_DIR}")
else()
    message(STATUS "CaptRAW Vulkan exposure pilot skipped: vulkan/vulkan.h not found")
endif()

if(BUILD_TESTING)
    add_executable(captraw_kernel_smoke tests/kernel_smoke.cpp)
    target_link_libraries(captraw_kernel_smoke PRIVATE captraw_kernel)
    set_target_properties(captraw_kernel_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_kernel_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_test(NAME captraw_kernel_smoke COMMAND captraw_kernel_smoke)

    add_library(captraw_module_no_entry SHARED tests/module_no_entry.cpp)
    target_include_directories(captraw_module_no_entry PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    )
    set_target_properties(captraw_module_no_entry PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        PREFIX ""
        OUTPUT_NAME "captraw_module_no_entry"
    )
    target_compile_options(captraw_module_no_entry PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

    add_library(captraw_module_bad_abi SHARED tests/module_bad_abi.cpp)
    target_include_directories(captraw_module_bad_abi PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
    )
    set_target_properties(captraw_module_bad_abi PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
        PREFIX ""
        OUTPUT_NAME "captraw_module_bad_abi"
    )
    target_compile_options(captraw_module_bad_abi PRIVATE ${CAPTRAW_KERNEL_WARNINGS})

    add_executable(captraw_module_loader_smoke tests/module_loader_smoke.cpp)
    target_link_libraries(captraw_module_loader_smoke PRIVATE captraw_kernel)
    set_target_properties(captraw_module_loader_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(
        captraw_module_loader_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_dependencies(captraw_module_loader_smoke
        captraw_module_demo
        captraw_module_no_entry
        captraw_module_bad_abi
    )
    add_test(NAME captraw_module_loader_smoke
        COMMAND captraw_module_loader_smoke
            "$<TARGET_FILE:captraw_module_demo>"
            "$<TARGET_FILE:captraw_module_no_entry>"
            "$<TARGET_FILE:captraw_module_bad_abi>"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/module_demo.cpp"
    )

    add_executable(captraw_exposure_module_smoke tests/exposure_module_smoke.cpp)
    target_link_libraries(captraw_exposure_module_smoke PRIVATE captraw_kernel)
    set_target_properties(captraw_exposure_module_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(
        captraw_exposure_module_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_dependencies(captraw_exposure_module_smoke captraw_exposure_module)
    add_test(NAME captraw_exposure_module_smoke
        COMMAND captraw_exposure_module_smoke
            "$<TARGET_FILE:captraw_exposure_module>"
    )

    add_executable(captraw_tonecurve_module_smoke tests/tonecurve_module_smoke.cpp)
    target_link_libraries(captraw_tonecurve_module_smoke PRIVATE captraw_kernel)
    set_target_properties(captraw_tonecurve_module_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(
        captraw_tonecurve_module_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_dependencies(captraw_tonecurve_module_smoke captraw_tonecurve_module)
    add_test(NAME captraw_tonecurve_module_smoke
        COMMAND captraw_tonecurve_module_smoke
            "$<TARGET_FILE:captraw_tonecurve_module>"
    )

    add_executable(captraw_whitebalance_module_smoke tests/whitebalance_module_smoke.cpp)
    target_link_libraries(captraw_whitebalance_module_smoke PRIVATE captraw_kernel)
    set_target_properties(captraw_whitebalance_module_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(
        captraw_whitebalance_module_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_dependencies(captraw_whitebalance_module_smoke captraw_whitebalance_module)
    add_test(NAME captraw_whitebalance_module_smoke
        COMMAND captraw_whitebalance_module_smoke
            "$<TARGET_FILE:captraw_whitebalance_module>"
    )

    add_executable(captraw_dcp_metadata_smoke tests/dcp_metadata_smoke.cpp)
    target_link_libraries(captraw_dcp_metadata_smoke PRIVATE captraw_dcp_metadata)
    set_target_properties(captraw_dcp_metadata_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(
        captraw_dcp_metadata_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_test(NAME captraw_dcp_metadata_smoke COMMAND captraw_dcp_metadata_smoke)

    add_executable(captraw_dcp_tables_smoke tests/dcp_tables_smoke.cpp)
    target_link_libraries(captraw_dcp_tables_smoke PRIVATE captraw_dcp_tables)
    set_target_properties(captraw_dcp_tables_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(
        captraw_dcp_tables_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_test(NAME captraw_dcp_tables_smoke COMMAND captraw_dcp_tables_smoke)

    add_executable(captraw_dcp_color_smoke tests/dcp_color_smoke.cpp)
    target_link_libraries(captraw_dcp_color_smoke PRIVATE captraw_dcp_color)
    set_target_properties(captraw_dcp_color_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(
        captraw_dcp_color_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_test(NAME captraw_dcp_color_smoke COMMAND captraw_dcp_color_smoke)

    add_executable(captraw_colortemp_smoke tests/colortemp_smoke.cpp)
    target_link_libraries(captraw_colortemp_smoke PRIVATE captraw_colortemp)
    set_target_properties(captraw_colortemp_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(
        captraw_colortemp_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_test(NAME captraw_colortemp_smoke COMMAND captraw_colortemp_smoke)

    add_executable(captraw_dcp_apply_smoke tests/dcp_apply_smoke.cpp)
    target_link_libraries(captraw_dcp_apply_smoke PRIVATE captraw_dcp_apply)
    set_target_properties(captraw_dcp_apply_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(
        captraw_dcp_apply_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_test(NAME captraw_dcp_apply_smoke COMMAND captraw_dcp_apply_smoke)

    add_executable(captraw_softlight_smoke tests/softlight_smoke.cpp)
    target_link_libraries(captraw_softlight_smoke PRIVATE captraw_softlight)
    set_target_properties(captraw_softlight_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_softlight_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_test(NAME captraw_softlight_smoke COMMAND captraw_softlight_smoke)

    add_executable(captraw_chmixer_smoke tests/chmixer_smoke.cpp)
    target_link_libraries(captraw_chmixer_smoke PRIVATE captraw_chmixer)
    set_target_properties(captraw_chmixer_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_chmixer_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
add_test(NAME captraw_chmixer_smoke COMMAND captraw_chmixer_smoke)

add_executable(captraw_blackwhite_smoke tests/blackwhite_smoke.cpp)
target_link_libraries(captraw_blackwhite_smoke PRIVATE captraw_bw)
set_target_properties(captraw_blackwhite_smoke PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
target_compile_options(captraw_blackwhite_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
add_test(NAME captraw_blackwhite_smoke COMMAND captraw_blackwhite_smoke)

add_executable(captraw_saturation_smoke tests/saturation_smoke.cpp)
target_link_libraries(captraw_saturation_smoke PRIVATE captraw_saturation)
set_target_properties(captraw_saturation_smoke PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
target_compile_options(captraw_saturation_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
add_test(NAME captraw_saturation_smoke COMMAND captraw_saturation_smoke)

add_executable(captraw_saturation_module_smoke tests/saturation_module_smoke.cpp)
target_link_libraries(captraw_saturation_module_smoke PRIVATE captraw_kernel captraw_saturation)
set_target_properties(captraw_saturation_module_smoke PROPERTIES
    CXX_STANDARD 17
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
)
target_compile_options(captraw_saturation_module_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
add_test(NAME captraw_saturation_module_smoke
    COMMAND captraw_saturation_module_smoke $<TARGET_FILE:captraw_saturation_module>)

add_executable(captraw_softlight_module_smoke tests/softlight_module_smoke.cpp)
    target_link_libraries(captraw_softlight_module_smoke PRIVATE captraw_kernel captraw_softlight)
    set_target_properties(captraw_softlight_module_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_softlight_module_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_test(NAME captraw_softlight_module_smoke
        COMMAND captraw_softlight_module_smoke $<TARGET_FILE:captraw_softlight_module>)

    add_executable(captraw_chmixer_module_smoke tests/chmixer_module_smoke.cpp)
    target_link_libraries(captraw_chmixer_module_smoke PRIVATE captraw_kernel captraw_chmixer)
    set_target_properties(captraw_chmixer_module_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_chmixer_module_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_test(NAME captraw_chmixer_module_smoke
        COMMAND captraw_chmixer_module_smoke $<TARGET_FILE:captraw_chmixer_module>)

    add_executable(captraw_operator_family_smoke tests/operator_family_smoke.cpp)
    target_link_libraries(captraw_operator_family_smoke PRIVATE captraw_kernel)
    set_target_properties(captraw_operator_family_smoke PROPERTIES
        CXX_STANDARD 17
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF
    )
    target_compile_options(captraw_operator_family_smoke PRIVATE ${CAPTRAW_KERNEL_WARNINGS})
    add_dependencies(captraw_operator_family_smoke
        captraw_exposure_module captraw_chmixer_module
        captraw_whitebalance_module captraw_softlight_module
        captraw_tonecurve_module captraw_saturation_module)
    add_test(NAME captraw_operator_family_smoke
        COMMAND captraw_operator_family_smoke
            $<TARGET_FILE:captraw_exposure_module>
            $<TARGET_FILE:captraw_chmixer_module>
            $<TARGET_FILE:captraw_whitebalance_module>
            $<TARGET_FILE:captraw_softlight_module>
            $<TARGET_FILE:captraw_tonecurve_module>
            $<TARGET_FILE:captraw_saturation_module>)
endif()
