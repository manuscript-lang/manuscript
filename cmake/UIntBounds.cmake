# Natural UInt loops keep every list read unchecked: the optimized MIR of tests/checks/uint-bounds has no
# checked `list.get` (the range analysis proves each index below the length).
execute_process(COMMAND ${MS_C} build --emit mir --opt ${SOURCE} -o ${WORK}.mir
  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "ms build --emit mir failed:\n${out}${err}")
endif()
file(READ ${WORK}.mir mir)
string(REGEX MATCHALL "[^\n]* = list\\.get [^\n]*" checked "${mir}")
list(LENGTH checked count)
if(NOT count EQUAL 0)
  string(REPLACE ";" "\n" shown "${checked}")
  message(FATAL_ERROR "${count} list reads kept their bounds check:\n${shown}")
endif()
string(REGEX MATCHALL " list\\.get\\.u " proven "${mir}")
list(LENGTH proven proven_count)
if(proven_count LESS 5)
  message(FATAL_ERROR "expected the UInt loops to read through list.get.u, found ${proven_count}")
endif()
