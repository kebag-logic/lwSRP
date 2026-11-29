# SPDX-License-Identifier: Apache-2.0
#
# MRP receive-path fuzz harnesses (doc/fuzzing.md). Issue: kebag-logic/lwSRP#24.
#
# A separate project, so that the library build and its unit target are
# unchanged. Configure it with Clang, which supplies libFuzzer:
#   cmake -S fuzz -B "$FUZZ_WORK/build" -DCMAKE_C_COMPILER=clang
#   cmake --build "$FUZZ_WORK/build"
# LWSRP_MILAN and LWSRP_SCALE select the same build options as the library
# build (../CMakeLists.txt). LWSRP_FUZZ_END_STATION adds the five end-station
# switches of doc/tester.md (Test the end-station switches) and drives the
# stateful harnesses with one-port participants. Use one build directory per
# combination; fuzz/run_job.sh names the three option sets it runs.
# Outputs: fuzz_mrpdu, fuzz_msrp, fuzz_mvrp and fuzz_mmrp, one libFuzzer
# binary per receive path, and make_seeds, which writes their seed corpora.
cmake_minimum_required(VERSION 3.20)
project(lwsrp_fuzz LANGUAGES C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
  message(FATAL_ERROR "The harnesses need Clang's libFuzzer: configure with -DCMAKE_C_COMPILER=clang")
endif()
option(LWSRP_MILAN "Use Milan rapid MSRP withdrawal" OFF)
option(LWSRP_SCALE "Use the timer wheel, lookup buckets and merged build" OFF)
option(LWSRP_FUZZ_END_STATION "Add the end-station switches, with one-port participants" OFF)
set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
# The scale definitions come from the library build's own line, so that the
# fuzz build cannot drift from the option set it claims to test.
file(STRINGS "${ROOT}/CMakeLists.txt" scale_line REGEX "^set\\(LWSRP_SCALE_DEFINITIONS ")
list(LENGTH scale_line scale_lines)
if(NOT scale_lines EQUAL 1)
  message(FATAL_ERROR "../CMakeLists.txt must set LWSRP_SCALE_DEFINITIONS on exactly one line")
endif()
cmake_language(EVAL CODE "${scale_line}")
# doc/tester.md, Test the end-station switches: each switch at 1.
set(LWSRP_END_STATION_DEFINITIONS LWSRP_ONE_PORT_MAP=1 LWSRP_LEAN_VALIDATE=1 LWSRP_RAPID_REPLACE=1
    LWSRP_LEAN_COPY=1 LWSRP_LEAN_TX=1)
# Every sanitizer finding stops the run, so libFuzzer keeps its reproducer.
set(SANITIZERS -fsanitize=address,undefined -fno-sanitize-recover=all)
add_compile_options(-Wall -Wextra -Wpedantic -Werror -g -O1 -fno-omit-frame-pointer ${SANITIZERS})
add_link_options(${SANITIZERS})

# The library as shipped, less its hosted allocation port: fuzz_alloc.c
# replaces it to count allocations and inject failures.
add_library(fuzz_lwsrp STATIC
  "${ROOT}/src/ports/timer.c" "${ROOT}/src/core/mrp_mad.c" "${ROOT}/src/core/mrp_pdu.c"
  "${ROOT}/src/modules/mvrp.c" "${ROOT}/src/modules/mmrp.c" "${ROOT}/src/modules/msrp.c"
  fuzz_alloc.c)
target_include_directories(fuzz_lwsrp PUBLIC "${ROOT}/src/include" "${ROOT}/src")
target_compile_definitions(fuzz_lwsrp PUBLIC LWSRP_MILAN=$<BOOL:${LWSRP_MILAN}>)
if(LWSRP_SCALE)
  target_compile_definitions(fuzz_lwsrp PUBLIC ${LWSRP_SCALE_DEFINITIONS})
endif()
if(LWSRP_FUZZ_END_STATION)
  target_compile_definitions(fuzz_lwsrp PUBLIC ${LWSRP_END_STATION_DEFINITIONS} MRP_FUZZ_PORTS=1u)
endif()
target_compile_options(fuzz_lwsrp PRIVATE -fsanitize=fuzzer-no-link)

function(fuzz_harness name)
  add_executable(${name} ${ARGN})
  target_link_libraries(${name} PRIVATE fuzz_lwsrp)
  target_compile_options(${name} PRIVATE -fsanitize=fuzzer)
  target_link_options(${name} PRIVATE -fsanitize=fuzzer)
endfunction()

fuzz_harness(fuzz_mrpdu fuzz_mrpdu.c)
fuzz_harness(fuzz_msrp fuzz_msrp.c mrp_driver.c)
fuzz_harness(fuzz_mvrp fuzz_mvrp.c mrp_driver.c)
fuzz_harness(fuzz_mmrp fuzz_mmrp.c mrp_driver.c)

add_executable(make_seeds make_seeds.c)
target_link_libraries(make_seeds PRIVATE fuzz_lwsrp)
