# Root C build of Manuscript (see src/README.md).
# CMake owns C compilation, linking, C unit tests, and pre-`ms` toolchain bootstrap only.
# Post-`ms` verification (E2E checks, conformance, repo/docs/count checks) lives in tools/*.ms.
cmake_minimum_required(VERSION 3.25)
project(manuscript LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")
include(MsBundle)
include(MsTarget)
include(MsSysroot)
include(MsLld)

# Program links use lld without libgcc/compiler-rt, so disable out-of-line aarch64 atomic helpers.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
  set(MS_ATOMIC_FLAGS -mno-outline-atomics)
  string(APPEND CMAKE_C_FLAGS " -mno-outline-atomics")
endif()
# Keep frame pointers in every preset so fault traces walk through runtime frames.
if(NOT MSVC)
  string(APPEND CMAKE_C_FLAGS " -fno-omit-frame-pointer")
endif()
# Reserve 64 MiB stack on Windows (address space only; default 1 MiB overflows on deep checker recursion).
if(WIN32 AND NOT MSVC)
  add_link_options("LINKER:--stack,67108864")
endif()

option(MS_STATS "Compile the runtime's counters in" OFF)
if(MS_STATS)
  add_compile_definitions(MS_STATS=1)
endif()
set(MS_MUSL_BUILD_DIR "${CMAKE_BINARY_DIR}/musl")
file(STRINGS ${CMAKE_SOURCE_DIR}/.msversion MS_VERSION_TEXT LIMIT_COUNT 1)

find_program(MS_CCACHE ccache)
if(MS_CCACHE)
  set(CMAKE_C_COMPILER_LAUNCHER "${MS_CCACHE}")
endif()

enable_testing()
include(targets/third_party)
include(targets/runtime)
if(MS_LIBC STREQUAL "musl")
  return() # inner `--static` build holds the runtime archives only
endif()
include(targets/compiler)

# Pre-`ms` bootstrap: fetch pinned LLVM and Cranelift shared library bundles (toolchain/{llvm,cranelift}-lib.lock).
ms_normalize_host("${CMAKE_SYSTEM_NAME}" "${CMAKE_SYSTEM_PROCESSOR}" "" MS_BUNDLE_ARCH)
foreach(kind llvm cranelift)
  add_custom_target(${kind}-lib
    COMMAND ${CMAKE_COMMAND} "-DROOT=${CMAKE_SOURCE_DIR}" "-DARCH=${MS_BUNDLE_ARCH}" "-DKIND=${kind}"
      -P "${CMAKE_SOURCE_DIR}/cmake/FetchBundle.cmake"
    USES_TERMINAL)
endforeach()
