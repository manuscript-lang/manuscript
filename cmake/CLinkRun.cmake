# Builds a project whose ms.toml [link] names native objects made by the C compiler (one in `[link]`, one in the table of the host OS), from a Debug (Cranelift) and a
# Release (LLVM) build: `cmake -DMS_C=<ms> -DCC=<C compiler> -DSOURCE=<tests/checks/c-link> -DWORK=<scratch dir>
# -P cmake/CLinkRun.cmake`. Each build's output must equal expected.txt.
cmake_minimum_required(VERSION 3.25)
file(REMOVE_RECURSE "${WORK}")
file(COPY "${SOURCE}/" DESTINATION "${WORK}")
execute_process(COMMAND "${CC}" -c -O1 "${WORK}/native/greet.c" -o "${WORK}/native/greet.o" RESULT_VARIABLE status
  ERROR_VARIABLE err)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "cannot compile greet.c: ${err}")
endif()
execute_process(COMMAND "${CC}" -c -O1 "${WORK}/native/extra.c" -o "${WORK}/native/extra.o" RESULT_VARIABLE status
  ERROR_VARIABLE err)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "cannot compile extra.c: ${err}")
endif()
# The table of the OS running the test names a real file; the table of another OS names none.
if(CMAKE_HOST_WIN32)
  set(host windows)
  set(other linux)
elseif(CMAKE_HOST_APPLE)
  set(host macos)
  set(other windows)
else()
  set(host linux)
  set(other windows)
endif()
file(APPEND "${WORK}/ms.toml" "\n[link.${host}]\nfiles = [\"native/extra.o\"]\n\n[link.${other}]\nfiles = [\"native/missing.o\"]\n")
file(READ "${SOURCE}/expected.txt" expected)
foreach(build_type Debug Release)
  execute_process(COMMAND "${MS_C}" run --build-type ${build_type} ms.toml
    WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
  string(REPLACE "\r\n" "\n" out "${out}")
  if(NOT status EQUAL 0 OR NOT out STREQUAL expected)
    message(FATAL_ERROR "${build_type}: exit '${status}'\n--- expected\n${expected}--- got\n${out}${err}")
  endif()
endforeach()
