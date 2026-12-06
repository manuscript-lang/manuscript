# Calls C functions that take and return structs by value, built from tests/checks/c-abi/shapes.c by the C compiler, from
# a Debug (Cranelift) and a Release (LLVM) build: `cmake -DMS_C=<ms> -DCC=<C compiler> -DSOURCE=<tests/checks/c-abi>
# -DWORK=<scratch dir> -P cmake/CAbiRun.cmake`. Each build's output must equal expected.txt.
cmake_minimum_required(VERSION 3.25)
file(MAKE_DIRECTORY "${WORK}")
execute_process(COMMAND "${CC}" -c -O1 "${SOURCE}/shapes.c" -o "${WORK}/shapes.o" RESULT_VARIABLE status
  ERROR_VARIABLE err)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "cannot compile shapes.c: ${err}")
endif()
file(READ "${SOURCE}/expected.txt" expected)
foreach(build_type Debug Release)
  execute_process(COMMAND "${MS_C}" run --build-type ${build_type} --link "${WORK}/shapes.o" "${SOURCE}/main.ms"
    WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
  string(REPLACE "\r\n" "\n" out "${out}")
  if(NOT status EQUAL 0 OR NOT out STREQUAL expected)
    message(FATAL_ERROR "${build_type}: exit '${status}'\n--- expected\n${expected}--- got\n${out}${err}")
  endif()
endforeach()
