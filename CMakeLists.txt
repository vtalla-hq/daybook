cmake_minimum_required(VERSION 3.24)
project(daybook CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(SANITIZE "Build with AddressSanitizer and UBSan" OFF)
option(FUZZ "Build the libFuzzer targets (needs clang)" OFF)
option(TSAN "Build with ThreadSanitizer" OFF)
option(NATIVE "Tune for this machine (used for the benchmarks)" OFF)

include(FetchContent)
set(ZLIB_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(ZLIBNG_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(WITH_GTEST OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zlib_ng
  GIT_REPOSITORY https://github.com/zlib-ng/zlib-ng.git
  GIT_TAG 12731092979c6d07f42da27da673a9f6c7b13586  # 2.3.3
  SYSTEM EXCLUDE_FROM_ALL)
FetchContent_Declare(doctest
  GIT_REPOSITORY https://github.com/doctest/doctest.git
  GIT_TAG 2d0a9359a60c51affe2a9bebb1be1dca47868151  # v2.5.3
  SYSTEM EXCLUDE_FROM_ALL)
find_package(Threads REQUIRED)
FetchContent_MakeAvailable(zlib_ng doctest)

# Everything below is ours, so warnings are errors.
add_compile_options(-Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow -Werror)
if(NATIVE)
  add_compile_options(-march=native)
endif()
if(SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -O1 -g1)
  add_link_options(-fsanitize=address,undefined)
endif()

if(TSAN)
  add_compile_options(-fsanitize=thread -O1 -g1)
  add_link_options(-fsanitize=thread)
endif()

add_library(daybook src/source.cpp)
target_link_libraries(daybook PUBLIC Threads::Threads)
target_include_directories(daybook PUBLIC src)
if(TARGET zlib-ng-static)
  target_link_libraries(daybook PUBLIC zlib-ng-static)
else()
  target_link_libraries(daybook PUBLIC zlib-ng)
endif()

enable_testing()
add_library(test_main OBJECT tests/main.cpp)
target_link_libraries(test_main PUBLIC doctest::doctest)
target_compile_definitions(test_main PUBLIC DOCTEST_CONFIG_SUPER_FAST_ASSERTS)  # tests compile in seconds, not minutes
foreach(name parser book jumps backtest)
  add_executable(test_${name} tests/test_${name}.cpp)
  target_link_libraries(test_${name} daybook test_main)
  add_test(NAME ${name} COMMAND test_${name})
endforeach()

foreach(name count check split snapshot jumps backtest synth viewer_export)
  add_executable(${name} tools/${name}.cpp)
  target_link_libraries(${name} daybook)
endforeach()

target_include_directories(test_book PRIVATE bench)

add_executable(bench bench/bench.cpp)
target_link_libraries(bench daybook)
add_executable(full_day bench/full_day.cpp)
target_link_libraries(full_day daybook)
target_compile_definitions(bench PRIVATE COMPILER="${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}"
  NATIVE_BUILD=$<BOOL:${NATIVE}>)

# Written by a reviewer in another style and kept as it was, so without our warnings.
add_executable(independent_check research/independent_check.cpp)
target_compile_options(independent_check PRIVATE -w)

if(FUZZ)
  add_custom_target(fuzzers)
  foreach(name fuzz_parser fuzz_book)
    add_executable(${name} fuzz/${name}.cpp)
    target_compile_options(${name} PRIVATE -fsanitize=fuzzer)
    target_link_options(${name} PRIVATE -fsanitize=fuzzer)
    target_link_libraries(${name} daybook)
    add_dependencies(fuzzers ${name})
  endforeach()
endif()
