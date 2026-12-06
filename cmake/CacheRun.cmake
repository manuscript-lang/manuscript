# End-to-end check of the `.o` build cache and `ms clean` across both Release (LLVM) and Debug (Cranelift):
# cold miss -> warm hit -> MS_CACHE=verify byte match -> MS_CACHE=off -> ms clean.
cmake_minimum_required(VERSION 3.25)
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/src")
file(WRITE "${WORK}/ms.toml" "[project]\nname = \"cache_probe\"\nsource = \"src\"\nentry = \"src/main.ms\"\n")
file(WRITE "${WORK}/src/main.ms"
  "fn fib(n Int) Int {\n    if n <= 1 { return n }\n    return fib(n - 1) + fib(n - 2)\n}\n\nfn main() Int {\n    return fib(6)\n}\n")

if(WIN32)
  set(separator ";")
  set(exe_suffix ".exe")
else()
  set(separator ":")
  set(exe_suffix "")
endif()
set(path "$ENV{PATH}")
if(TOOL_DIR)
  set(path "${TOOL_DIR}${separator}${path}")
endif()
foreach(prefix /opt/homebrew/opt/llvm /usr/local/opt/llvm /opt/homebrew/opt/lld /usr/local/opt/lld)
  if(IS_DIRECTORY "${prefix}/bin")
    set(path "${prefix}/bin${separator}${path}")
  endif()
endforeach()
set(ENV{PATH} "${path}")
set(ENV{MS_BUILD_TIMES} "1")

function(run_checked label)
  execute_process(COMMAND ${ARGN} WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE status
    OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "${label} failed with status ${status}\nstdout:\n${out}\nstderr:\n${err}")
  endif()
  set(LAST_OUT "${out}" PARENT_SCOPE)
  set(LAST_ERR "${err}" PARENT_SCOPE)
endfunction()

# 1. Release (LLVM): cold miss -> warm hit -> verify -> run executable.
set(ENV{MS_CACHE} "on")
run_checked("release cold" "${MS_C}" build "${WORK}/ms.toml" --build-type Release -o "${WORK}/rel1${exe_suffix}")
if(NOT LAST_ERR MATCHES "cache: 0 hit, [1-9][0-9]* miss")
  message(FATAL_ERROR "expected cold Release miss, got stderr:\n${LAST_ERR}")
endif()
if(NOT EXISTS "${WORK}/.ms-cache")
  message(FATAL_ERROR "expected workspace-local ${WORK}/.ms-cache to exist after cold build")
endif()

run_checked("release warm" "${MS_C}" build "${WORK}/ms.toml" --build-type Release -o "${WORK}/rel2${exe_suffix}")
if(NOT LAST_ERR MATCHES "cache: [1-9][0-9]* hit, 0 miss")
  message(FATAL_ERROR "expected warm Release hit, got stderr:\n${LAST_ERR}")
endif()

set(ENV{MS_CACHE} "verify")
run_checked("release verify" "${MS_C}" build "${WORK}/ms.toml" --build-type Release -o "${WORK}/rel3${exe_suffix}")

execute_process(COMMAND "${WORK}/rel2${exe_suffix}" RESULT_VARIABLE prog_status)
if(NOT prog_status EQUAL 8)
  message(FATAL_ERROR "warm Release binary exited with ${prog_status}, expected 8")
endif()

# 2. Debug (Cranelift): cold miss -> warm hit -> verify -> run executable.
set(ENV{MS_CACHE} "on")
run_checked("debug cold" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg1${exe_suffix}")
if(NOT LAST_ERR MATCHES "cache: 0 hit, 1 miss")
  message(FATAL_ERROR "expected cold Debug miss, got stderr:\n${LAST_ERR}")
endif()

run_checked("debug warm" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg2${exe_suffix}")
if(NOT LAST_ERR MATCHES "cache: 1 hit, 0 miss")
  message(FATAL_ERROR "expected warm Debug hit, got stderr:\n${LAST_ERR}")
endif()

set(ENV{MS_CACHE} "verify")
run_checked("debug verify" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg3${exe_suffix}")

execute_process(COMMAND "${WORK}/dbg2${exe_suffix}" RESULT_VARIABLE prog_status)
if(NOT prog_status EQUAL 8)
  message(FATAL_ERROR "warm Debug binary exited with ${prog_status}, expected 8")
endif()

# 3. MS_CACHE=off bypasses cache cleanly.
set(ENV{MS_CACHE} "off")
run_checked("cache off" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/off${exe_suffix}")
if(LAST_ERR MATCHES "cache:")
  message(FATAL_ERROR "expected no cache report when MS_CACHE=off, got stderr:\n${LAST_ERR}")
endif()

# 4. ms clean rejects nonexistent target paths without deleting .ms-cache/.
set(ENV{MS_CACHE} "on")
execute_process(COMMAND "${MS_C}" clean "${WORK}/no-such-project" WORKING_DIRECTORY "${WORK}"
  RESULT_VARIABLE bad_status OUTPUT_VARIABLE bad_out ERROR_VARIABLE bad_err)
if(bad_status EQUAL 0)
  message(FATAL_ERROR "expected ms clean on nonexistent path to fail, got 0\n${bad_out}${bad_err}")
endif()
if(NOT EXISTS "${WORK}/.ms-cache")
  message(FATAL_ERROR "ms clean on nonexistent path deleted ${WORK}/.ms-cache!")
endif()

# 5. ms clean removes .ms-cache/ and is idempotent.
run_checked("clean first" "${MS_C}" clean "${WORK}/ms.toml")
if(EXISTS "${WORK}/.ms-cache")
  message(FATAL_ERROR "expected ${WORK}/.ms-cache to be removed by ms clean")
endif()
if(NOT LAST_OUT MATCHES "Cleaned ")
  message(FATAL_ERROR "expected 'Cleaned ' message from ms clean, got:\n${LAST_OUT}")
endif()

run_checked("clean second" "${MS_C}" clean "${WORK}/ms.toml")
if(NOT LAST_OUT MATCHES "Cache already clean")
  message(FATAL_ERROR "expected idempotent message from second ms clean, got:\n${LAST_OUT}")
endif()
