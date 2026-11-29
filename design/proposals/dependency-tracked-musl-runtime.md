# Dependency-Tracked `runtime_musl` Build

- Status: **Implemented** (skeptical review incorporated)
- Owner: Chinmay Kulkarni
- Created: 2026-11-29

## Summary

Replace `ExternalProject_Add(runtime_musl ... BUILD_ALWAYS 1)` in `cmake/MsRuntimePackage.cmake` with two dependency-tracked `add_custom_command` stamp targets (`.ms-configured` and `.ms-built`), so incremental outer Linux builds skip invoking the inner musl CMake/Ninja build unless build configuration, CMake definitions, or runtime/third-party inputs actually changed.

## Motivation

`ms_add_musl_runtime()` (`cmake/MsRuntimePackage.cmake:159-172`, called from `cmake/targets/cli.cmake:16`) currently configures `runtime_musl` using `ExternalProject_Add` with `BUILD_ALWAYS 1`. Every incremental `cmake --build` invocation on Linux — even after editing a single file under `src/compiler/` or `src/cli/`, or running `--target lint` — unconditionally spawns a sub-build in `build/musl` and re-evaluates all inner musl targets (`openssl`, `curl`, `libpsl`, `libuv`, `mimalloc`, `ms_core`, `ms_std_*`).

Because `MS_LIBC=musl` builds only the static archives under `src/abi/`, `src/base/`, `src/runtime/`, and `src/third_party/` (`CMakeLists.txt:47-52`), outer Ninja already sees every source and CMake file that affects `runtime_musl`.

## Design

Keep the `runtime_musl` target name, Linux/glibc guard (`if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR MS_LIBC STREQUAL "musl")`), and `add_dependencies(${executable} runtime_musl)` contract in `ms_package_runtime()` (`cmake/MsRuntimePackage.cmake:78`).

Replace `ExternalProject_Add(runtime_musl ...)` inside `ms_add_musl_runtime()` with:

1. **Configure stamp** (`${MS_MUSL_BUILD_DIR}/.ms-configured`):
   - Runs `${CMAKE_COMMAND} -E rm -f "${musl_configure_stamp}" "${musl_build_stamp}"`, configures `${CMAKE_SOURCE_DIR}` into `${MS_MUSL_BUILD_DIR}` with `-G "${CMAKE_GENERATOR}"`, `-DMS_LIBC=musl`, `-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}`, `-DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}`, `-DMS_SYSTEM_LINKER=${MS_SYSTEM_LINKER}`, `-DMS_STATS=${MS_STATS}`, plus `-DCMAKE_C_COMPILER_LAUNCHER=${CMAKE_C_COMPILER_LAUNCHER}` (when non-empty) and `-DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM}` (when defined), and touches `.ms-configured`.
   - Tracks all inner configure inputs (NOT runtime `.c`/`.h` edits) via `DEPENDS`:
     - `CMakeLists.txt`, `cmake/toolchain/lld.lock`, `src/third_party/c-libs.lock`
     - `cmake/MsTarget.cmake`, `cmake/MsSysroot.cmake`, `cmake/MsLld.cmake`, `cmake/EmbedBlob.cmake`
     - `cmake/targets/{abi,base,runtime,third_party,openssl,libpsl,curl}.cmake`
     - `${CMAKE_BINARY_DIR}/generated/musl-configure-args` written with `file(GENERATE)` so flag/compiler changes invalidate the stamp even if `${MS_MUSL_BUILD_DIR}` is deleted.

2. **Build stamp** (`${MS_MUSL_BUILD_DIR}/.ms-built`):
   - Collects inputs with `file(GLOB_RECURSE musl_inputs CONFIGURE_DEPENDS ...)`:
     - `${CMAKE_SOURCE_DIR}/src/abi/*.c`, `*.h`
     - `${CMAKE_SOURCE_DIR}/src/base/*.c`, `*.h`
     - `${CMAKE_SOURCE_DIR}/src/runtime/*.c`, `*.h`
     - `${CMAKE_SOURCE_DIR}/src/runtime/std/tzdata.bin`
     - `${CMAKE_SOURCE_DIR}/src/third_party/libpsl_data/suffixes_dafsa.h`
     - `${CMAKE_SOURCE_DIR}/src/third_party/c-libs.lock`
     - CMake and C/header files of the directly compiled vendored libraries (`mimalloc`, `llhttp`, `pcre2`, `zlib`, `libuv`, `nghttp2`, `libpsl`), excluding `src/third_party/llhttp/libllhttp.pc` (generated at configure time).
   - Writes the sorted `${musl_inputs}` list to `${CMAKE_BINARY_DIR}/generated/musl-inputs` via `file(GENERATE)` and lists `"${musl_configure_stamp}"`, `"${CMAKE_BINARY_DIR}/generated/musl-inputs"`, and `${musl_inputs}` in `DEPENDS` — catching both file additions and deletions (e.g., `src/runtime/sys/posix/*.c`) even if `${MS_MUSL_BUILD_DIR}` is deleted.
   - Runs `${CMAKE_COMMAND} -E rm -f "${musl_build_stamp}"`, `${CMAKE_COMMAND} --build "${MS_MUSL_BUILD_DIR}"`, and touches `.ms-built`.
   - `add_custom_target(runtime_musl DEPENDS "${musl_build_stamp}")`.

Omit `USES_TERMINAL` (matching existing `USES_TERMINAL_BUILD OFF`), ensure `${MS_MUSL_BUILD_DIR}` exists at configure time for `file(GENERATE)` via `file(MAKE_DIRECTORY "${MS_MUSL_BUILD_DIR}")`, and preserve Ninja `--target clean` removing both stamps.

## Alternatives Considered

1. **Do nothing (`BUILD_ALWAYS 1`)**: Simple, but runs `cmake --build build/musl` unconditionally on every outer build regardless of what changed.
2. **Track only `src/{abi,base,runtime}` and `c-libs.lock` without `.ms-inputs` or `libpsl_data`**: Misses `lld.lock`, `MS_SYSTEM_LINKER`, `MS_STATS`, `suffixes_dafsa.h`, and file deletions in `src/runtime/sys/posix/`. Adding those explicitly is tiny and eliminates silent staleness.

## Verification

1. On macOS: verify `cmake --preset ci && cmake --build --preset ci` configures and builds cleanly with zero regressions.
2. Audit every `CMakeLists.txt` (`1–55`) include and inner runtime input by inspection; flag Linux CI (`MS_LIBC=musl`, `smoke_run_static`, and incremental rebuild checks) before merge.
