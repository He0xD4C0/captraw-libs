# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 CaptRAW Contributors
if(NOT DEFINED PILOT)
  message(FATAL_ERROR "d3d11_saturation_threshold_check requires -DPILOT=...")
endif()
set(mode_args)
if(PILOT_CHAIN)
  list(APPEND mode_args --chain)
endif()
if(PILOT_CHAIN_CHMIXER)
  list(APPEND mode_args --chain-chmixer)
endif()
if(PILOT_TRIPLE_CHAIN)
  list(APPEND mode_args --triple-chain)
endif()

execute_process(
  COMMAND "${PILOT}" --elements 4097 --iterations 1 --json
  OUTPUT_VARIABLE smoke_out
  ERROR_VARIABLE smoke_err
  RESULT_VARIABLE smoke_rc
)
if(NOT smoke_rc EQUAL 0)
  message(FATAL_ERROR "D3D11 odd-size smoke failed rc=${smoke_rc}: ${smoke_err}")
endif()
if(NOT smoke_out MATCHES "\"mismatches\":0" OR
   NOT smoke_out MATCHES "\"ok\":true")
  message(FATAL_ERROR "D3D11 odd-size smoke bad output: ${smoke_out}")
endif()

foreach(run IN ITEMS 1 2 3)
  execute_process(
    COMMAND "${PILOT}" ${mode_args} --elements 1048576 --iterations 21
            --require-threshold --json
    OUTPUT_VARIABLE out
    ERROR_VARIABLE err
    RESULT_VARIABLE rc
  )
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "D3D11 threshold run ${run} failed rc=${rc}: ${err}${out}")
  endif()
  if(NOT err STREQUAL "")
    message(FATAL_ERROR "D3D11 threshold run ${run} wrote stderr: ${err}")
  endif()
  if(NOT out MATCHES "\"mismatches\":0" OR
     NOT out MATCHES "\"ok\":true" OR
     NOT out MATCHES "\"thresholdPassed\":true")
    message(FATAL_ERROR "D3D11 threshold run ${run} not passed: ${out}")
  endif()
  if(NOT out MATCHES "\"backend\":\"d3d11\"" OR
     NOT out MATCHES "\"shaderModel\":\"cs_5_0\"" OR
     NOT out MATCHES "\"requiredSpeedup\":1.5")
    message(FATAL_ERROR "D3D11 threshold run ${run} missing identity: ${out}")
  endif()
  message(STATUS "D3D11 threshold run ${run}: ${out}")
endforeach()
