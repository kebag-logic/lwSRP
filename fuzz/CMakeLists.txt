# SPDX-License-Identifier: Apache-2.0
#
# MRP receive-path fuzz harnesses (doc/fuzzing.md).
#
# A separate project, so that the library build and its unit target are
# unchanged. Configure it with Clang, which supplies libFuzzer:
#   cmake -S fuzz -B "$FUZZ_WORK/build" -DCMAKE_C_COMPILER=clang
#   cmake --build "$FUZZ_WORK/build"
# LWSRP_MILAN and LWSRP_SCALE select the same build options as the library
# build (../CMakeLists.txt); use one build directory per combination.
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
set(LWSRP_SCALE_DEFINITIONS LWSRP_TIMER_SLOTS=64u LWSRP_ATTR_BUCKETS=16u LWSRP_TX_MERGE=1)
set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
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
