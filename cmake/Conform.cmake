# The conformance corpus and the command fixtures, replayed against the ms built here. Nothing else is needed:
# the runners are Manuscript programs (tools/conform-run.ms, tools/command-fixtures.ms) and ms runs them.
# MS runs the runners and replays the corpus and the command fixtures.
# Called as: cmake -DMS=<built ms> -DSOURCE_DIR=<repo> [-DONLY=commands] [-DENFORCE=ON] -P Conform.cmake
# Programs build as Debug (light LLVM optimization): faster than Release, same counts; the run phase repeats as Release.
# Prints `phase: passed/total` for parse, check, run and test, then `commands: passed/total`, and each failure.
# The command fixtures must all pass. The corpus phases are reported; ENFORCE makes any difference fail the run
# (turn it on when the port is complete).
foreach(required MS SOURCE_DIR)
  if(NOT ${required})
    message(FATAL_ERROR "conform: ${required} is not set")
  endif()
endforeach()

# Runs one runner and returns its `<name>: passed/total` line in `counted`, printing the failures it listed.
function(replay name)
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "MS=${COMPILER}" CONFORM_BUILD_TYPE=${BUILD_TYPE} ${REPLAY_ENV} "${MS}" run ${ARGN}
    WORKING_DIRECTORY "${SOURCE_DIR}"
    OUTPUT_VARIABLE output
    ERROR_VARIABLE errors)
  string(REGEX MATCH "${name}: ([0-9]+)/([0-9]+)" total "${output}")
  set(passed "${CMAKE_MATCH_1}")
  set(expected "${CMAKE_MATCH_2}")
  if(NOT total)
    message(FATAL_ERROR "conform: no ${name} counts\n${errors}\n${output}")
  endif()
  # The runner prints only failures (with their expected and observed under CONFORM_DIFF=1) and the counts.
  string(STRIP "${output}" output)
  message("${output}")
  set(counted "${total}" PARENT_SCOPE)
  if(passed STREQUAL expected)
    set(matches ON PARENT_SCOPE)
  else()
    set(matches OFF PARENT_SCOPE)
  endif()
endfunction()

set(all_match ON)
set(COMPILER "${MS}")
set(BUILD_TYPE Debug)
if(NOT ONLY STREQUAL "commands")
  foreach(phase IN ITEMS parse check run test)
    replay(${phase} tools/conform-run.ms -- --phase ${phase})
    message("${counted}")
    if(NOT matches)
      set(all_match OFF)
    endif()
  endforeach()
endif()

# The run phase again as Release: the optimizing pipeline (opt passes, the emitter's cell and leaf plans) is a different
# program from the Debug one, and a Release-only emit bug (IR LLVM cannot parse) passes every Debug phase above.
if(NOT ONLY STREQUAL "commands")
  set(BUILD_TYPE Release)
  replay(run tools/conform-run.ms -- --phase run)
  set(BUILD_TYPE Debug)
  message("${counted} (Release)")
  if(NOT matches)
    set(all_match OFF)
  endif()
endif()

# The fault fixtures again with each program written as three LLVM modules (large programs are; src/driver/pipeline.c), so a
# trace that crosses modules is checked on every run, not only for a program big enough to split.
if(NOT ONLY STREQUAL "commands")
  set(REPLAY_ENV MS_UNITS=3)
  replay(run tools/conform-run.ms -- --phase run --filter fault)
  unset(REPLAY_ENV)
  message("${counted} (three modules)")
  if(NOT matches)
    set(all_match OFF)
  endif()
endif()

replay(commands tools/command-fixtures.ms -- check)
message("${counted}")
if(NOT matches)
  message(FATAL_ERROR "conform: the command fixtures above do not match")
endif()

# Fixture metadata and expectation files are well formed (tools/conform.ms -- lint).
if(NOT ONLY STREQUAL "commands")
execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env "MS=${MS}" "${MS}" run tools/conform.ms -- lint
  WORKING_DIRECTORY "${SOURCE_DIR}"
  OUTPUT_VARIABLE lint_output
  RESULT_VARIABLE lint_status)
string(STRIP "${lint_output}" lint_output)
message("${lint_output}")
if(NOT lint_status EQUAL 0)
  message(FATAL_ERROR "conform: the corpus lint above found problems")
endif()
# The expectation lines a fixture states in its own file round-trip (tools/conform/expect.ms).
execute_process(
  COMMAND "${MS}" test tools/conform/expect_test.ms
  WORKING_DIRECTORY "${SOURCE_DIR}"
  OUTPUT_VARIABLE expect_output
  ERROR_VARIABLE expect_output
  RESULT_VARIABLE expect_status)
if(NOT expect_status EQUAL 0)
  message(FATAL_ERROR "conform: tools/conform/expect_test.ms failed\n${expect_output}")
endif()
# A fixture that hangs leaves its output and a dump of its processes (tools/conform/watch.ms).
execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env "MS=${MS}" "${MS}" test tools/conform/watch_test.ms
  WORKING_DIRECTORY "${SOURCE_DIR}"
  OUTPUT_VARIABLE watch_output
  ERROR_VARIABLE watch_output
  RESULT_VARIABLE watch_status)
if(NOT watch_status EQUAL 0)
  message(FATAL_ERROR "conform: tools/conform/watch_test.ms failed\n${watch_output}")
endif()
endif()
if(ENFORCE AND NOT all_match)
  message(FATAL_ERROR "conform: the corpus phases above do not match")
endif()
