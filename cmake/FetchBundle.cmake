# Fetches a pinned shared library (`llvm` or `cranelift`) from manuscript-lang/<kind>-bundle into
# .artifacts/<kind>-lib (<KIND>_LIB_WORK overrides), prints its absolute path, and appends `MS_<KIND>=<path>`
# to GITHUB_ENV when set. Runs before `ms` is built (#6843).
#   cmake -DROOT=<source dir> -DARCH=<amd64|arm64> -DKIND=<llvm|cranelift> -P cmake/FetchBundle.cmake
cmake_minimum_required(VERSION 3.25)
include("${ROOT}/cmake/MsBundle.cmake")

if(NOT KIND MATCHES "^(llvm|cranelift)$")
  message(FATAL_ERROR "-DKIND must be llvm or cranelift, not '${KIND}'")
endif()
string(TOUPPER "${KIND}" upper)
ms_normalize_host("${CMAKE_HOST_SYSTEM_NAME}" "${ARCH}" os arch)
ms_bundle_info(${KIND} "${ROOT}" ${os} ${arch} lib_path lib_rel "")

if(NOT EXISTS "${lib_path}")
  string(LENGTH "/${lib_rel}" rel_len)
  string(LENGTH "${lib_path}" full_len)
  math(EXPR here_len "${full_len} - ${rel_len}")
  string(SUBSTRING "${lib_path}" 0 ${here_len} here)
  get_filename_component(work "${here}" DIRECTORY)
  ms_lock_fetch("${ROOT}/toolchain/${KIND}-lib.lock" "${KIND}-lib" ${os} ${arch} "${KIND}-bundle" "${work}" version "${here}")
  file(REMOVE "${work}/${KIND}-lib-${version}-${os}-${arch}.tar.gz")
endif()

file(REAL_PATH "${lib_path}" path)
execute_process(COMMAND "${CMAKE_COMMAND}" -E echo "${path}")
if(DEFINED ENV{GITHUB_ENV} AND NOT "$ENV{GITHUB_ENV}" STREQUAL "")
  file(APPEND "$ENV{GITHUB_ENV}" "MS_${upper}=${path}\n")
endif()
