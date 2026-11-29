# A build whose LLVM library cannot load ends with a message that names the setting, status 1, and no crash:
# `cmake -DMS_C=<ms> -DWORK=<scratch dir> -DPROGRAM=<a large program> -P cmake/MissingToolRun.cmake`. A program large enough for four modules builds them at once, each on
# its own thread, so a failure that leaves libuv's process-wide state pointing at freed stack is hit.
cmake_minimum_required(VERSION 3.25)
file(MAKE_DIRECTORY "${WORK}")
# A Release build needs LLVM (a Debug build uses Cranelift).
set(ENV{MS_LLVM} "${WORK}/no-such-libLLVM")
execute_process(COMMAND "${MS_C}" run --build-type Release "${PROGRAM}" WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE status
  OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT status EQUAL 1)
  message(FATAL_ERROR "ms run with a missing LLVM library exited with '${status}', expected 1\n${out}${err}")
endif()
if(NOT err MATCHES "cannot load the LLVM library.*MS_LLVM")
  message(FATAL_ERROR "the error does not name the LLVM library and MS_LLVM:\n${out}${err}")
endif()

# A Debug build whose Cranelift library cannot load fails naming the path; it never falls back to LLVM.
set(ENV{MS_CRANELIFT} "${WORK}/no-such-libcranelift")
execute_process(COMMAND "${MS_C}" run --build-type Debug "${PROGRAM}" WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE status
  OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT status EQUAL 1)
  message(FATAL_ERROR "ms run with a missing Cranelift library exited with '${status}', expected 1\n${out}${err}")
endif()
if(NOT err MATCHES "no-such-libcranelift")
  message(FATAL_ERROR "the error does not name the Cranelift library:\n${out}${err}")
endif()
