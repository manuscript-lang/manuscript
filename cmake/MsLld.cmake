# Links every executable and shared library of this build with the pinned lld (cmake/toolchain/lld.lock): the same linker
# the programs ms builds are linked with, on every platform, in every preset. The release asset for the host is
# downloaded once per build directory and checked against the lock's digest; lld is one multi-call binary that picks its
# flavor from the name it is run as, so it is copied as `ld.lld` (ld64.lld on macOS), and the compiler driver is
# pointed at that copy. MS_SYSTEM_LINKER=ON keeps the compiler's own linker (a fallback for a host that cannot reach
# the release).
option(MS_SYSTEM_LINKER "Link ms with the compiler's own linker instead of the pinned lld" OFF)
if(MS_SYSTEM_LINKER OR MSVC)
  return()
endif()

string(TOLOWER "${CMAKE_HOST_SYSTEM_NAME}" ms_lld_os)
if(ms_lld_os MATCHES "^(cygwin|msys|mingw)")
  set(ms_lld_os windows)
endif()
if(CMAKE_HOST_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
  set(ms_lld_arch arm64)
else()
  set(ms_lld_arch amd64)
endif()
set(ms_lld_dir "${CMAKE_BINARY_DIR}/lld")
set(ms_lld_suffix "")
set(ms_lld_name ld.lld)
if(ms_lld_os STREQUAL "windows")
  set(ms_lld_suffix ".exe")
elseif(ms_lld_os STREQUAL "darwin")
  set(ms_lld_name ld64.lld)
endif()
set(MS_LLD "${ms_lld_dir}/${ms_lld_name}${ms_lld_suffix}")
if(NOT EXISTS "${MS_LLD}")
  include(MsLockFetch)
  ms_lock_fetch("${CMAKE_SOURCE_DIR}/cmake/toolchain/lld.lock" lld ${ms_lld_os} ${ms_lld_arch} llvm-bundle "${ms_lld_dir}" ms_lld_version)
  file(COPY_FILE "${ms_lld_dir}/lld-${ms_lld_os}-${ms_lld_arch}/bin/lld${ms_lld_suffix}" "${MS_LLD}")
  file(CHMOD "${MS_LLD}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
endif()
# Only C links: a C++ compiler another part of the build enables is not necessarily clang.
add_link_options("$<$<LINK_LANGUAGE:C>:--ld-path=${MS_LLD}>")
message(STATUS "Linking with the pinned lld: ${MS_LLD}")
