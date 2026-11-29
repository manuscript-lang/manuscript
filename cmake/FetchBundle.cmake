# Fetches a pinned shared library for this host from a manuscript-lang bundle repository into .artifacts/<kind>-lib
# (<KIND>_LIB_WORK overrides it) and prints the absolute path of the library, which is what `MS_<KIND>` takes:
#   llvm       cmake/toolchain/llvm-lib.lock      from manuscript-lang/llvm-bundle       (MS_LLVM)
#   cranelift  cmake/toolchain/cranelift-lib.lock from manuscript-lang/cranelift-bundle  (MS_CRANELIFT)
# A lock holds the release tag, the version and the SHA-256 of each platform's archive. When GITHUB_ENV is set it also
# appends `MS_<KIND>=<path>` there, so the later steps of a CI job use the library. Does nothing but print when the library
# is already there.
#
#   cmake -DROOT=<source dir> -DARCH=<amd64|arm64> -DKIND=<llvm|cranelift> -P cmake/FetchBundle.cmake
#
# This is CMake and not a Manuscript program because it runs before any ms can compile one: compiling needs these
# libraries, so a Manuscript fetcher needed the thing it fetches (#6843).
cmake_minimum_required(VERSION 3.25)

if(NOT KIND MATCHES "^(llvm|cranelift)$")
  message(FATAL_ERROR "-DKIND must be llvm or cranelift, not '${KIND}'")
endif()
string(TOUPPER "${KIND}" upper)
set(kind_lib "${KIND}-lib")
set(lock_file "${ROOT}/cmake/toolchain/${kind_lib}.lock")
file(STRINGS "${lock_file}" lock)
foreach(line IN LISTS lock)
  if(line MATCHES "^tag +(.+)$")
    set(tag "${CMAKE_MATCH_1}")
  elseif(line MATCHES "^version +(.+)$")
    set(version "${CMAKE_MATCH_1}")
  elseif(line MATCHES "^([0-9a-f]+)  (.+)$")
    set(digest_${CMAKE_MATCH_2} "${CMAKE_MATCH_1}")
  endif()
endforeach()

# The library inside the extracted archive, per host.
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
  set(os darwin)
  set(library_llvm lib/libLLVM.dylib)
  set(library_cranelift cranelift-lib/lib/libcranelift.dylib)
elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Windows")
  set(os windows)
  set(library_llvm bin/LLVM-C.dll)
  set(library_cranelift cranelift-lib/bin/cranelift.dll)
else()
  set(os linux)
  set(library_llvm lib/libLLVM.so)
  set(library_cranelift cranelift-lib/lib/libcranelift.so)
endif()
set(library "${library_${KIND}}")

set(asset "${kind_lib}-${version}-${os}-${ARCH}.tar.gz")
if(NOT DEFINED digest_${asset})
  message(FATAL_ERROR "cmake/toolchain/${kind_lib}.lock has no digest for ${asset}")
endif()

if(DEFINED ENV{${upper}_LIB_WORK} AND NOT "$ENV{${upper}_LIB_WORK}" STREQUAL "")
  set(work "$ENV{${upper}_LIB_WORK}")
else()
  set(work "${ROOT}/.artifacts/${kind_lib}")
endif()
set(here "${work}/${tag}-${os}-${ARCH}")

if(NOT EXISTS "${here}/${library}")
  set(partial "${here}.tmp")
  file(REMOVE_RECURSE "${partial}")
  file(MAKE_DIRECTORY "${partial}")
  set(url "https://github.com/manuscript-lang/${KIND}-bundle/releases/download/${tag}/${asset}")
  # CI runners now and then fail to resolve github.com or drop a transfer: retry before giving up.
  foreach(attempt RANGE 1 4)
    # No EXPECTED_HASH here: with it, a failed download is a fatal error instead of a status. The digest is checked below.
    file(DOWNLOAD "${url}" "${partial}/${asset}" STATUS download TLS_VERIFY ON)
    list(GET download 0 code)
    if(code EQUAL 0)
      file(SHA256 "${partial}/${asset}" actual)
      if(actual STREQUAL digest_${asset})
        break()
      endif()
      set(download "0;digest ${actual} is not ${digest_${asset}}")
      set(code 1)
    endif()
    message(STATUS "fetch of ${url} failed (attempt ${attempt} of 4): ${download}")
    file(REMOVE "${partial}/${asset}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep ${attempt}0)
  endforeach()
  if(NOT code EQUAL 0)
    file(REMOVE_RECURSE "${partial}")
    message(FATAL_ERROR "cannot fetch ${url}: ${download}")
  endif()
  file(ARCHIVE_EXTRACT INPUT "${partial}/${asset}" DESTINATION "${partial}")
  file(REMOVE "${partial}/${asset}")
  file(REMOVE_RECURSE "${here}")
  file(RENAME "${partial}" "${here}")
endif()

file(REAL_PATH "${here}/${library}" path)
execute_process(COMMAND "${CMAKE_COMMAND}" -E echo "${path}")
if(DEFINED ENV{GITHUB_ENV} AND NOT "$ENV{GITHUB_ENV}" STREQUAL "")
  file(APPEND "$ENV{GITHUB_ENV}" "MS_${upper}=${path}\n")
endif()
