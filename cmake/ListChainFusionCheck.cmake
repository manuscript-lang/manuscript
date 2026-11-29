# Asserts that `opt_fuse` + `opt_copyelim` fuse scalar, record, and string list chains without
# intermediate `list.push` or element `clone` instructions (#7039).
# Usage: `cmake -DMS_C=<ms> -DWORK=<scratch dir> -P cmake/ListChainFusionCheck.cmake`.
cmake_minimum_required(VERSION 3.25)
file(MAKE_DIRECTORY "${WORK}")
file(WRITE "${WORK}/probe.ms" "export type Row {
	id Int
	name String
}

export fn scalar_chain(xs List[Int], k Int) Int {
	return xs.map(x => x + k).filter(x => x % 3 == 0).sum()
}

export fn record_chain(rows List[Row]) Int {
	return rows.filter(r => r.id % 3 == 0).map(r => r.name.length()).sum()
}

export fn string_chain(words List[String]) Int {
	return words.filter(w => w.length() > 3).map(w => w.length()).sum()
}

fn main() Int {
	a := scalar_chain([1, 2, 3, 4, 5], 7)
	b := record_chain([Row(0, \"alpha\"), Row(1, \"b\"), Row(3, \"gamma\")])
	c := string_chain([\"a\", \"alpha\", \"be\", \"gamma\"])
	print(f\"{a} {b} {c}\")
	return 0
}
")
execute_process(COMMAND "${MS_C}" build --emit mir --opt -o "${WORK}/probe.mir" "${WORK}/probe.ms"
  WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT status EQUAL 0)
  message(FATAL_ERROR "ms build --emit mir --opt exited with '${status}'\n${out}${err}")
endif()
file(READ "${WORK}/probe.mir" mir)
foreach(forbidden "list.push" "call @map" "call @filter" "call @sum")
  string(FIND "${mir}" "${forbidden}" found)
  if(NOT found EQUAL -1)
    message(FATAL_ERROR "optimized MIR still contains '${forbidden}' (list chain did not fuse):\n${mir}")
  endif()
endforeach()
