# Assembles the distribution archive for this host: `ms`, the runtime archives, the startup files and the pinned
# LLVM tools it links programs with, in the layout src/cli/install_layout.h describes.
#   -DMS_EXE=<ms> -DFILES=<startup-files dir> -DLIST=<generated/ms_runtime_list.cmake> -DSOURCE_DIR=<repo>
#   -DMS_LLVM_SHIM=<archive> -DMS_CRANELIFT_SHIM=<archive> (the C shims ms1 links) -DBINARY_DIR=<build dir> -DOS=<Linux|Darwin|Windows> -DARCH=<processor> -DOUT=<directory for the archive>
# Writes <OUT>/manuscript-<version>-<os>-<arch>.tar.gz (.zip on Windows) and its .sha256. The tools are downloaded once into <BINARY_DIR>/llvm-bundle
# and checked against the digests in cmake/toolchain/lld.lock.
cmake_minimum_required(VERSION 3.25)
include("${LIST}") # MS_RUNTIME_ARCHIVES, MS_RUNTIME_STATIC_ARCHIVES

string(TOLOWER "${OS}" os)
if(os STREQUAL "darwin")
  set(os darwin)
endif()
if(ARCH MATCHES "^(aarch64|arm64|ARM64)$")
  set(arch arm64)
else()
  set(arch amd64)
endif()
file(STRINGS "${SOURCE_DIR}/.msversion" version LIMIT_COUNT 1)
set(name "manuscript-${version}-${os}-${arch}")
set(stage "${BINARY_DIR}/package/${name}")
set(lib "${stage}/lib/ms")
file(REMOVE_RECURSE "${stage}")
file(MAKE_DIRECTORY "${stage}/bin" "${lib}/bin" "${lib}/lib" "${lib}/runtime" "${lib}/runtime-static")

get_filename_component(exe_name "${MS_EXE}" NAME)
file(COPY "${MS_EXE}" DESTINATION "${stage}/bin")
file(COPY "${FILES}/" DESTINATION "${lib}/files")
# The standard library sources, for the self-hosted compiler, which reads them from disk rather than from an embedded copy.
file(COPY "${SOURCE_DIR}/src/stdlib/" DESTINATION "${lib}/stdlib")

# The runtime archives keep their link order in `archives`, one name per line.
foreach(variant runtime runtime-static)
  if(variant STREQUAL runtime)
    set(archives ${MS_RUNTIME_ARCHIVES})
  else()
    set(archives ${MS_RUNTIME_STATIC_ARCHIVES})
  endif()
  set(order "")
  foreach(archive IN LISTS archives)
    get_filename_component(file "${archive}" NAME)
    file(COPY "${archive}" DESTINATION "${lib}/${variant}")
    string(APPEND order "${file}\n")
  endforeach()
  file(WRITE "${lib}/${variant}/archives" "${order}")
endforeach()

# The pinned lld, the shared LLVM library ms optimizes and generates code with in-process, and the shared Cranelift
# library Debug builds use, each per its cmake/toolchain lock. Reuse the tag-matched copies already fetched by
# MsLld.cmake and FetchBundle.cmake when present so packaging does not re-download them on every CI run.
include("${SOURCE_DIR}/cmake/MsLockFetch.cmake")
set(cache "${BINARY_DIR}/llvm-bundle")
set(suffix "")
if(os STREQUAL "windows")
  set(suffix ".exe")
  set(llvm_rel "bin/LLVM-C.dll")
  set(llvm_dest "${lib}/bin")
  set(cl_rel "cranelift-lib/bin/cranelift.dll")
  set(cl_dest "${lib}/bin")
elseif(os STREQUAL "darwin")
  set(llvm_rel "lib/libLLVM.dylib")
  set(llvm_dest "${lib}/lib")
  set(cl_rel "cranelift-lib/lib/libcranelift.dylib")
  set(cl_dest "${lib}/lib")
else()
  set(llvm_rel "lib/libLLVM.so")
  set(llvm_dest "${lib}/lib")
  set(cl_rel "cranelift-lib/lib/libcranelift.so")
  set(cl_dest "${lib}/lib")
endif()

set(lld_bin "${BINARY_DIR}/lld/lld-${os}-${arch}/bin/lld${suffix}")
if(NOT EXISTS "${lld_bin}")
  ms_lock_fetch("${SOURCE_DIR}/cmake/toolchain/lld.lock" lld ${os} ${arch} llvm-bundle "${cache}" version)
  set(lld_bin "${cache}/lld-${os}-${arch}/bin/lld${suffix}")
endif()
file(COPY "${lld_bin}" DESTINATION "${lib}/bin")

file(STRINGS "${SOURCE_DIR}/cmake/toolchain/llvm-lib.lock" llvm_tag_line REGEX "^tag ")
string(REGEX REPLACE "^tag +" "" llvm_tag "${llvm_tag_line}")
set(llvm_work "$ENV{LLVM_LIB_WORK}")
if(NOT llvm_work)
  set(llvm_work "${SOURCE_DIR}/.artifacts/llvm-lib")
endif()
set(llvm_lib "${llvm_work}/${llvm_tag}-${os}-${arch}/${llvm_rel}")
if(NOT EXISTS "${llvm_lib}")
  ms_lock_fetch("${SOURCE_DIR}/cmake/toolchain/llvm-lib.lock" llvm-lib ${os} ${arch} llvm-bundle "${cache}" version)
  set(llvm_lib "${cache}/llvm-lib-${os}-${arch}/${llvm_rel}")
endif()
file(COPY "${llvm_lib}" DESTINATION "${llvm_dest}")

file(STRINGS "${SOURCE_DIR}/cmake/toolchain/cranelift-lib.lock" cl_tag_line REGEX "^tag ")
string(REGEX REPLACE "^tag +" "" cl_tag "${cl_tag_line}")
set(cl_work "$ENV{CRANELIFT_LIB_WORK}")
if(NOT cl_work)
  set(cl_work "${SOURCE_DIR}/.artifacts/cranelift-lib")
endif()
set(cl_lib "${cl_work}/${cl_tag}-${os}-${arch}/${cl_rel}")
if(NOT EXISTS "${cl_lib}")
  ms_lock_fetch("${SOURCE_DIR}/cmake/toolchain/cranelift-lib.lock" cranelift-lib ${os} ${arch} cranelift-bundle "${cache}" version)
  set(cl_lib "${cache}/cranelift-lib-${os}-${arch}/${cl_rel}")
endif()
file(COPY "${cl_lib}" DESTINATION "${cl_dest}")

file(COPY "${SOURCE_DIR}/LICENSE" DESTINATION "${stage}")
file(COPY "${SOURCE_DIR}/examples/hello" DESTINATION "${stage}/examples")

# The experimental self-hosted compiler (ms1/), built by the packaged `ms` so the archive carries both: `bin/ms` (C) is the
# compiler; `ms1` is a benchmark and bootstrap workload, and finds the runtime, LLVM, Cranelift and lld under `lib/ms` beside it.
#   -DMS_LLVM_SHIM=<libms_llvm_shim.a> -DMS_CRANELIFT_SHIM=<libms_cranelift_shim.a>
execute_process(
  COMMAND "${stage}/bin/ms${suffix}" build ms1/cli/ms.toml -o "${stage}/bin/ms1${suffix}" --build-type Release
    --link "${MS_LLVM_SHIM}" --link "${MS_CRANELIFT_SHIM}"
  WORKING_DIRECTORY "${SOURCE_DIR}" RESULT_VARIABLE ms1_status)
if(NOT ms1_status EQUAL 0)
  message(FATAL_ERROR "cannot build ms1 with the packaged ms")
endif()

file(MAKE_DIRECTORY "${OUT}")
if(os STREQUAL "windows")
  set(archive "${name}.zip")
  set(tar_args cf "${OUT}/${archive}" --format=zip "${name}")
else()
  set(archive "${name}.tar.gz")
  set(tar_args czf "${OUT}/${archive}" "${name}")
endif()
file(REMOVE "${OUT}/${archive}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar ${tar_args} WORKING_DIRECTORY "${BINARY_DIR}/package" RESULT_VARIABLE status)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "cannot write ${OUT}/${archive}")
endif()
file(SHA256 "${OUT}/${archive}" sum)
file(WRITE "${OUT}/${archive}.sha256" "${sum}  ${archive}\n")
message(STATUS "${OUT}/${archive}")
