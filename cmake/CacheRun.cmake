# End-to-end check of the per-file `.o` build cache and `ms clean` across both Release (LLVM) and Debug (Cranelift):
# single-file + multi-file cold miss -> warm hit -> 1-file edit hitting unaffected CGUs -> MS_CACHE=verify ->
# multi-CGU fault trace -> MS_CACHE=off -> ms clean.
cmake_minimum_required(VERSION 3.25)
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/src")
file(WRITE "${WORK}/ms.toml" "[project]\nname = \"cache_probe\"\nsource = \"src\"\nentry = \"src/main.ms\"\n")
file(WRITE "${WORK}/src/a.ms"
  "export fn compute_a(n Int) Int {\n  if n <= 1 { return n }\n  return compute_a(n - 1) + compute_a(n - 2)\n}\n")
file(WRITE "${WORK}/src/b.ms"
  "export fn extra_b(k Int) String {\n  if k <= 0 { return \"initial long string literal in b.ms for cache test\" }\n  return extra_b(k - 1)\n}\n\n"
  "export fn compute_b(n Int) Int {\n  if n <= 0 {\n    s := extra_b(1)\n    return 7 + ((s.length() - s.length()).to_int() or 0)\n  }\n  return compute_b(n - 1) + n * 2\n}\n\n"
  "export fn explode(x Int) Int {\n  if x < 0 { return explode(x + 1) }\n  xs := [1, 2, 3]\n  return xs[x]\n}\n")
file(WRITE "${WORK}/src/c.ms"
  "export fn compute_c(n Int) Int {\n  if n <= 0 { return 11 }\n  return compute_c(n - 1) + n * 3\n}\n")
file(WRITE "${WORK}/src/main.ms"
  "import compute_a from \"./a.ms\"\n"
  "import compute_b, explode from \"./b.ms\"\n"
  "import compute_c from \"./c.ms\"\n"
  "import arguments from \"@std/os/env.ms\"\n\n"
  "fn main() Void {\n"
  "  a := compute_a(10)\n"
  "  b := compute_b(5)\n"
  "  c := compute_c(5)\n"
  "  if arguments().length() > 0 {\n"
  "    print(f\"{explode(99)}\")\n"
  "  }\n"
  "  print(f\"{a},{b},{c}\")\n"
  "}\n")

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
unset(ENV{MANUSCRIPT_CACHE_DIR})

function(run_checked label)
  execute_process(COMMAND ${ARGN} WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE status
    OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "${label} failed with status ${status}\nstdout:\n${out}\nstderr:\n${err}")
  endif()
  set(LAST_OUT "${out}" PARENT_SCOPE)
  set(LAST_ERR "${err}" PARENT_SCOPE)
endfunction()

function(check_fault_trace label binary)
  execute_process(COMMAND "${binary}" boom WORKING_DIRECTORY "${WORK}" RESULT_VARIABLE status
    OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(status EQUAL 0)
    message(FATAL_ERROR "${label}: expected fault exit status, got 0")
  endif()
  set(combined "${out}${err}")
  if(NOT combined MATCHES "src[/\\\\]b\\.ms:" OR NOT combined MATCHES "in explode" OR NOT combined MATCHES "in main")
    message(FATAL_ERROR "${label}: expected multi-CGU fault trace naming src/b.ms, explode, and main; got:\n${combined}")
  endif()
endfunction()

# 1. Debug (Cranelift per-file CGUs): cold miss -> warm hit -> 1-file edit hits unaffected CGUs -> verify -> fault trace.
set(ENV{MS_CACHE} "on")
unset(ENV{MS_UNITS})
run_checked("debug cold" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg1${exe_suffix}")
if(NOT LAST_ERR MATCHES "cache: 0 hit, ([2-9]|[1-9][0-9]+) miss")
  message(FATAL_ERROR "expected multi-CGU cold Debug miss, got stderr:\n${LAST_ERR}")
endif()
if(NOT LAST_ERR MATCHES "mod cache: 0 hit, 4 miss")
  message(FATAL_ERROR "expected cold mod cache (0 hit, 4 miss), got stderr:\n${LAST_ERR}")
endif()
if(NOT EXISTS "${WORK}/.ms-cache")
  message(FATAL_ERROR "expected workspace-local ${WORK}/.ms-cache to exist after cold build")
endif()

run_checked("debug warm" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg2${exe_suffix}")
if(NOT LAST_ERR MATCHES "link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)")
  message(FATAL_ERROR "expected warm Debug link cache hit, got stderr:\n${LAST_ERR}")
endif()
if(LAST_ERR MATCHES "ms build:   check" OR LAST_ERR MATCHES "ms build: codegen")
  message(FATAL_ERROR "warm Debug link cache hit should skip check and codegen, got stderr:\n${LAST_ERR}")
endif()

run_checked("debug run" "${WORK}/dbg2${exe_suffix}")
if(NOT LAST_OUT MATCHES "55,37,56")
  message(FATAL_ERROR "warm Debug binary printed '${LAST_OUT}', expected '55,37,56'")
endif()
check_fault_trace("debug fault trace" "${WORK}/dbg2${exe_suffix}")

# ms run also hits the warm .mslink cache.
run_checked("debug ms run warm" "${MS_C}" run "${WORK}/ms.toml" --build-type Debug)
if(NOT LAST_ERR MATCHES "link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)")
  message(FATAL_ERROR "expected ms run warm link cache hit, got stderr:\n${LAST_ERR}")
endif()
if(NOT LAST_OUT MATCHES "55,37,56")
  message(FATAL_ERROR "warm ms run printed '${LAST_OUT}', expected '55,37,56'")
endif()

# Rebuilding to the same output path hits the output stamp and skips lld.
run_checked("debug output stamp hit" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg2${exe_suffix}")
if(NOT LAST_ERR MATCHES "link cache: hit \\(output up to date\\)")
  message(FATAL_ERROR "expected output stamp hit on unchanged output, got stderr:\n${LAST_ERR}")
endif()
if(LAST_ERR MATCHES "ms build:   lld")
  message(FATAL_ERROR "output stamp hit should skip lld, got stderr:\n${LAST_ERR}")
endif()

# Mutating the output file invalidates the output stamp and re-links from cached .o files.
file(WRITE "${WORK}/dbg2${exe_suffix}" "tampered")
run_checked("debug output tamper relink" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg2${exe_suffix}")
if(NOT LAST_ERR MATCHES "link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)")
  message(FATAL_ERROR "expected tampered output to miss stamp and relink from cached objs, got stderr:\n${LAST_ERR}")
endif()
run_checked("debug repaired run" "${WORK}/dbg2${exe_suffix}")
if(NOT LAST_OUT MATCHES "55,37,56")
  message(FATAL_ERROR "repaired Debug binary printed '${LAST_OUT}', expected '55,37,56'")
endif()

# MS_OPT_OFF changes optimizer configuration and must miss the previous .mslink key.
set(ENV{MS_OPT_OFF} "const_fold")
run_checked("debug MS_OPT_OFF miss" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg_opt_off${exe_suffix}")
if(LAST_ERR MATCHES "link cache: hit")
  message(FATAL_ERROR "expected MS_OPT_OFF to miss previous .mslink, got stderr:\n${LAST_ERR}")
endif()
unset(ENV{MS_OPT_OFF})

# ms test also hits the warm .mslink cache (including --list) without re-checking.
file(WRITE "${WORK}/src/a_test.ms"
  "import compute_a from \"./a.ms\"\n"
  "import expect_equal from \"@std/test/test.ms\"\n"
  "test \"compute_a works\" {\n  expect_equal(compute_a(10), 55)?\n}\n")
run_checked("ms test cold" "${MS_C}" test "${WORK}/ms.toml")
if(NOT LAST_OUT MATCHES "1 tests, 0 failed")
  message(FATAL_ERROR "cold ms test output unexpected:\n${LAST_OUT}")
endif()
run_checked("ms test warm" "${MS_C}" test "${WORK}/ms.toml")
if(NOT LAST_ERR MATCHES "link cache: hit \\([1-9][0-9]* objs\\)")
  message(FATAL_ERROR "expected warm ms test link cache hit, got stderr:\n${LAST_ERR}")
endif()
if(LAST_ERR MATCHES "ms build:   check" OR LAST_ERR MATCHES "ms build: codegen")
  message(FATAL_ERROR "warm ms test link cache hit should skip check and codegen, got stderr:\n${LAST_ERR}")
endif()
run_checked("ms test warm list" "${MS_C}" test "${WORK}/ms.toml" --list)
if(NOT LAST_OUT MATCHES "src/a_test\\.ms::compute_a works")
  message(FATAL_ERROR "warm ms test --list missing test name:\n${LAST_OUT}")
endif()
file(REMOVE "${WORK}/src/a_test.ms")

# Corrupt .mslink falls back cleanly to warm .msmod + .o hits and heals .mslink.
file(GLOB_RECURSE link_files "${WORK}/.ms-cache/*.mslink")
if(NOT link_files)
  message(FATAL_ERROR "expected .mslink files under ${WORK}/.ms-cache")
endif()
foreach(lf IN LISTS link_files)
  file(WRITE "${lf}" "CORRUPT_MSLINK_BYTES")
endforeach()
run_checked("corrupt mslink recovery" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg2b${exe_suffix}")
if(NOT LAST_ERR MATCHES "cache: ([2-9]|[1-9][0-9]+) hit, 0 miss" OR NOT LAST_ERR MATCHES "mod cache: 4 hit, 0 miss")
  message(FATAL_ERROR "expected corrupt .mslink to fall back to warm .msmod + .o hits, got stderr:\n${LAST_ERR}")
endif()
run_checked("healed mslink warm" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg2c${exe_suffix}")
if(NOT LAST_ERR MATCHES "link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)")
  message(FATAL_ERROR "expected healed .mslink to hit, got stderr:\n${LAST_ERR}")
endif()

# Edit only b.ms (new long string literal + return value): misses .mslink, every other unit (a.ms, c.ms, main.ms, the
# standard-library modules they call, tables_set) must hit, AND early cutoff must keep a.ms, c.ms, and main.ms hitting `.msmod` (3 hit, 1 miss)!
file(WRITE "${WORK}/src/b.ms"
  "export fn extra_b(k Int) String {\n  if k <= 0 { return \"edited long string literal in b.ms shifting data ids\" }\n  return extra_b(k - 1)\n}\n\n"
  "export fn compute_b(n Int) Int {\n  if n <= 0 {\n    s := extra_b(1)\n    return 8 + ((s.length() - s.length()).to_int() or 0)\n  }\n  return compute_b(n - 1) + n * 2\n}\n\n"
  "export fn explode(x Int) Int {\n  if x < 0 { return explode(x + 1) }\n  xs := [1, 2, 3]\n  return xs[x]\n}\n")
run_checked("debug 1-file edit" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg3${exe_suffix}")
if(NOT LAST_ERR MATCHES "\ncache: ([4-9]|[1-9][0-9]+) hit, 1 miss" OR NOT LAST_ERR MATCHES "units: [0-9]+ of [0-9]+ modules, 1 lowered")
  message(FATAL_ERROR "expected exact 1-file Debug miss (every other unit hit, 1 miss) after editing b.ms, got stderr:\n${LAST_ERR}")
endif()
if(NOT LAST_ERR MATCHES "mod cache: 3 hit, 1 miss")
  message(FATAL_ERROR "expected mod cache early cutoff (3 hit, 1 miss) after body-only edit, got stderr:\n${LAST_ERR}")
endif()
run_checked("debug edited run" "${WORK}/dbg3${exe_suffix}")
if(NOT LAST_OUT MATCHES "55,38,56")
  message(FATAL_ERROR "edited Debug binary printed '${LAST_OUT}', expected '55,38,56'")
endif()

set(ENV{MS_CACHE} "verify")
run_checked("debug verify" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/dbg4${exe_suffix}")

# 1b. Per-file Debug: editing a generic function body in a dependency invalidates the caller's .o,
# and cross-file interface matching works via vtable type_id with CL_LOCAL vtables.
set(ENV{MS_CACHE} "on")
set(GEN_WORK "${WORK}/gen_probe")
file(MAKE_DIRECTORY "${GEN_WORK}/src")
file(WRITE "${GEN_WORK}/ms.toml" "[project]\nname = \"gen_probe\"\nsource = \"src\"\nentry = \"src/main.ms\"\n")
file(WRITE "${GEN_WORK}/src/b.ms"
  "export interface Same {\n  fn same(other Self) Bool\n}\n"
  "export type Box { value Int }\n"
  "fn Box.same(other Box) Bool { return self.value == other.value }\n"
  "export fn make_same(v Int) Same { return Box(value: v) }\n"
  "export fn pick[T](x T, n Int) Int { return n + 1 }\n")
file(WRITE "${GEN_WORK}/src/main.ms"
  "import Same, Box, make_same, pick from \"./b.ms\"\n"
  "fn main() Void {\n  a := pick(42, 10)\n  b Same := Box(value: 7)\n  ok := b.same(make_same(7))\n  print(f\"{a},{ok}\")\n}\n")
run_checked("gen_probe cold" "${MS_C}" build "${GEN_WORK}/ms.toml" --build-type Debug -o "${GEN_WORK}/g1${exe_suffix}")
run_checked("gen_probe run 1" "${GEN_WORK}/g1${exe_suffix}")
if(NOT LAST_OUT MATCHES "11,true")
  message(FATAL_ERROR "gen_probe 1 printed '${LAST_OUT}', expected '11,true'")
endif()
file(WRITE "${GEN_WORK}/src/b.ms"
  "export interface Same {\n  fn same(other Self) Bool\n}\n"
  "export type Box { value Int }\n"
  "fn Box.same(other Box) Bool { return self.value == other.value }\n"
  "export fn make_same(v Int) Same { return Box(value: v) }\n"
  "export fn pick[T](x T, n Int) Int { return n + 9 }\n")
run_checked("gen_probe generic body edit" "${MS_C}" build "${GEN_WORK}/ms.toml" --build-type Debug -o "${GEN_WORK}/g2${exe_suffix}")
run_checked("gen_probe run 2" "${GEN_WORK}/g2${exe_suffix}")
if(NOT LAST_OUT MATCHES "19,true")
  message(FATAL_ERROR "gen_probe 2 printed '${LAST_OUT}', expected '19,true' (stale caller .o after generic body edit)")
endif()

# 1c. Per-file Debug: shifting AST node IDs in a dependency that exports a borrowing function and a
# close() method must NOT invalidate downstream own_cache or .o files, and hydrated closers must still run.
set(SHIFT_WORK "${WORK}/shift_probe")
file(MAKE_DIRECTORY "${SHIFT_WORK}/src")
file(WRITE "${SHIFT_WORK}/ms.toml" "[project]\nname = \"shift_probe\"\nsource = \"src\"\nentry = \"src/main.ms\"\n")
file(WRITE "${SHIFT_WORK}/src/lib.ms"
  "export type Pair { label String }\n"
  "export type Handle { id Int }\n"
  "export fn bump(n Int) Int {\n  return n + 1\n}\n"
  "export fn first_label(hold p &Pair) &String {\n  return p.label\n}\n"
  "fn move Handle.close() Void! {\n  print(f\"closed:{self.id}\")\n}\n")
file(WRITE "${SHIFT_WORK}/src/main.ms"
  "import Pair, Handle, bump, first_label from \"./lib.ms\"\n"
  "fn main() Void! {\n  h := Handle(id: 7)\n  p := Pair(label: \"ok\")\n  print(f\"{bump(1)},{first_label(p)},{h.id}\")\n}\n")
run_checked("shift_probe cold" "${MS_C}" build "${SHIFT_WORK}/ms.toml" --build-type Debug -o "${SHIFT_WORK}/s1${exe_suffix}")
run_checked("shift_probe run 1" "${SHIFT_WORK}/s1${exe_suffix}")
if(NOT LAST_OUT MATCHES "2,ok" OR NOT LAST_OUT MATCHES "closed:7")
  message(FATAL_ERROR "shift_probe 1 printed '${LAST_OUT}', expected '2,ok' and 'closed:7'")
endif()
# Insert new statements into bump() above first_label() and Handle.close(), shifting their AST node IDs.
file(WRITE "${SHIFT_WORK}/src/lib.ms"
  "export type Pair { label String }\n"
  "export type Handle { id Int }\n"
  "export fn bump(n Int) Int {\n  var t = n\n  t = t + 1\n  return t + 1\n}\n"
  "export fn first_label(hold p &Pair) &String {\n  return p.label\n}\n"
  "fn move Handle.close() Void! {\n  print(f\"closed:{self.id}\")\n}\n")
run_checked("shift_probe node-shift edit" "${MS_C}" build "${SHIFT_WORK}/ms.toml" --build-type Debug -o "${SHIFT_WORK}/s2${exe_suffix}")
if(NOT LAST_ERR MATCHES "mod cache: 1 hit, 1 miss")
  message(FATAL_ERROR "expected mod cache 1 hit, 1 miss after body shift in lib.ms, got stderr:\n${LAST_ERR}")
endif()
if(NOT LAST_ERR MATCHES "own cache: 1 hit, 1 miss")
  message(FATAL_ERROR "expected own cache 1 hit, 1 miss after AST node-ID shift in lib.ms, got stderr:\n${LAST_ERR}")
endif()
if(NOT LAST_ERR MATCHES "\ncache: ([2-9]|[1-9][0-9]+) hit, 1 miss" OR NOT LAST_ERR MATCHES "units: [0-9]+ of [0-9]+ modules, 1 lowered")
  message(FATAL_ERROR "expected exact 1-file .o miss (every other unit hit, 1 miss) after AST node-ID shift in lib.ms, got stderr:\n${LAST_ERR}")
endif()
run_checked("shift_probe run 2" "${SHIFT_WORK}/s2${exe_suffix}")
if(NOT LAST_OUT MATCHES "3,ok" OR NOT LAST_OUT MATCHES "closed:7")
  message(FATAL_ERROR "shift_probe 2 printed '${LAST_OUT}', expected '3,ok' and 'closed:7'")
endif()

# 1d. Debug units: the standard library's modules are units too, so an edit lowers the edited file alone, though the
# modules it uses import each other (`@std/os/fs.ms` and `@std/string.ms`); and one cache serves two programs that
# use different functions of the same module, each with the object it needs.
set(ENV{MANUSCRIPT_CACHE_DIR} "${WORK}/unit-cache")
set(UNIT_WORK "${WORK}/unit_probe")
file(MAKE_DIRECTORY "${UNIT_WORK}")
set(UNIT_ONE "import (\n\texists from \"@std/os/fs.ms\",\n)\n\nfn main() Void {\n\tmissing := exists(\"no-such-file\").is_error()\n\tprint(f\"{missing},{\" a \".trim()}\")\n}\n")
file(WRITE "${UNIT_WORK}/one.ms" "${UNIT_ONE}")
file(WRITE "${UNIT_WORK}/two.ms" "fn main() Void {\n\tparts := \"a,b,c\".split(\",\")\n\tprint(f\"{parts.length()},{\"Ab\".upper()}\")\n}\n")
run_checked("unit_probe one cold" "${MS_C}" build "${UNIT_WORK}/one.ms" --build-type Debug -o "${UNIT_WORK}/one${exe_suffix}")
string(REPLACE "\" a \"" "\" b \"" UNIT_ONE "${UNIT_ONE}")
file(WRITE "${UNIT_WORK}/one.ms" "${UNIT_ONE}")
run_checked("unit_probe one edit" "${MS_C}" build "${UNIT_WORK}/one.ms" --build-type Debug -o "${UNIT_WORK}/one${exe_suffix}")
if(NOT LAST_ERR MATCHES "units: [0-9]+ of [0-9]+ modules, 1 lowered" OR NOT LAST_ERR MATCHES "\ncache: [1-9][0-9]* hit, 1 miss")
  message(FATAL_ERROR "expected an edit of a one-file program to lower and compile that file alone, got stderr:\n${LAST_ERR}")
endif()
run_checked("unit_probe one run" "${UNIT_WORK}/one${exe_suffix}")
if(NOT LAST_OUT MATCHES "false,b")
  message(FATAL_ERROR "unit_probe one printed '${LAST_OUT}', expected 'false,b'")
endif()
run_checked("unit_probe two" "${MS_C}" build "${UNIT_WORK}/two.ms" --build-type Debug -o "${UNIT_WORK}/two${exe_suffix}")
run_checked("unit_probe two run" "${UNIT_WORK}/two${exe_suffix}")
if(NOT LAST_OUT MATCHES "3,AB")
  message(FATAL_ERROR "unit_probe two printed '${LAST_OUT}', expected '3,AB'")
endif()
set(ENV{MS_CACHE} "verify")
# The fresh build keeps the executable's file name, in another directory: a Mach-O UUID is a hash of the linked image
# and of the output's file name, so two names give two files from the same code.
file(MAKE_DIRECTORY "${UNIT_WORK}/fresh")
run_checked("unit_probe one verify" "${MS_C}" build "${UNIT_WORK}/one.ms" --build-type Debug -o "${UNIT_WORK}/fresh/one${exe_suffix}")
run_checked("unit_probe two verify" "${MS_C}" build "${UNIT_WORK}/two.ms" --build-type Debug -o "${UNIT_WORK}/fresh/two${exe_suffix}")
set(ENV{MS_CACHE} "on")
file(SHA256 "${UNIT_WORK}/one${exe_suffix}" unit_cached)
file(SHA256 "${UNIT_WORK}/fresh/one${exe_suffix}" unit_fresh)
if(NOT unit_cached STREQUAL unit_fresh)
  message(FATAL_ERROR "a build from cached units and a build that compiled every unit made different programs")
endif()
# Damaged unit entries cost a rebuild, never a failed build: a call to a function no module has is not followed
# into the program, and a needs entry cut short is not taken as whole.
file(GLOB_RECURSE unit_entries "${WORK}/unit-cache/*.mslink")
foreach(entry IN LISTS unit_entries)
  file(READ "${entry}" entry_text)
  if(entry_text MATCHES "^ms-unit-calls-v1\n")
    file(APPEND "${entry}" "main\n1\n@std/string.ms\nno_such_function.0000000000000000\n")
  elseif(entry_text MATCHES "^ms-unit-needs-v1\n[1-9]")
    string(REGEX REPLACE "[^\n]*\n[^\n]*\n$" "" entry_text "${entry_text}")
    file(WRITE "${entry}" "${entry_text}")
  endif()
endforeach()
string(REPLACE "\" b \"" "\" c \"" UNIT_ONE "${UNIT_ONE}")
file(WRITE "${UNIT_WORK}/one.ms" "${UNIT_ONE}")
run_checked("unit_probe damaged entries" "${MS_C}" build "${UNIT_WORK}/one.ms" --build-type Debug -o "${UNIT_WORK}/one_d${exe_suffix}")
run_checked("unit_probe damaged run" "${UNIT_WORK}/one_d${exe_suffix}")
if(NOT LAST_OUT MATCHES "false,c")
  message(FATAL_ERROR "unit_probe with damaged cache entries printed '${LAST_OUT}', expected 'false,c'")
endif()
run_checked("unit_probe healed" "${MS_C}" build "${UNIT_WORK}/one.ms" --build-type Debug -o "${UNIT_WORK}/one_h${exe_suffix}")
run_checked("unit_probe healed run" "${UNIT_WORK}/one_h${exe_suffix}")
if(NOT LAST_OUT MATCHES "false,c")
  message(FATAL_ERROR "unit_probe after damaged cache entries printed '${LAST_OUT}', expected 'false,c'")
endif()
unset(ENV{MANUSCRIPT_CACHE_DIR})

# 2. Release (LLVM per-file CGUs with MS_UNITS=2): cold miss -> warm .mslink hit -> deleted .o fallback -> 1-file edit -> verify.
set(ENV{MS_CACHE} "on")
set(ENV{MS_UNITS} "2")
run_checked("release cold" "${MS_C}" build "${WORK}/ms.toml" --build-type Release -o "${WORK}/rel1${exe_suffix}")
if(NOT LAST_ERR MATCHES "cache: 0 hit, ([2-9]|[1-9][0-9]+) miss")
  message(FATAL_ERROR "expected multi-CGU cold Release miss, got stderr:\n${LAST_ERR}")
endif()

run_checked("release warm" "${MS_C}" build "${WORK}/ms.toml" --build-type Release -o "${WORK}/rel2${exe_suffix}")
if(NOT LAST_ERR MATCHES "link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)")
  message(FATAL_ERROR "expected warm Release link cache hit, got stderr:\n${LAST_ERR}")
endif()
run_checked("release run" "${WORK}/rel2${exe_suffix}")
if(NOT LAST_OUT MATCHES "55,38,56")
  message(FATAL_ERROR "warm Release binary printed '${LAST_OUT}', expected '55,38,56'")
endif()
check_fault_trace("release fault trace" "${WORK}/rel2${exe_suffix}")

# Deleting one cached .o referenced by .mslink forces .mslink to fall back and recompile only that object.
file(GLOB_RECURSE all_links "${WORK}/.ms-cache/*.mslink")
foreach(lf IN LISTS all_links)
  file(READ "${lf}" ldata)
  string(REGEX MATCH "[0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f][0-9a-f]" first_key "${ldata}")
  file(GLOB_RECURSE matching_objs "${WORK}/.ms-cache/*/${first_key}.o")
  foreach(mo IN LISTS matching_objs)
    file(REMOVE "${mo}")
  endforeach()
endforeach()
run_checked("release missing obj fallback" "${MS_C}" build "${WORK}/ms.toml" --build-type Release -o "${WORK}/rel2b${exe_suffix}")
if(LAST_ERR MATCHES "link cache: hit")
  message(FATAL_ERROR "expected .mslink miss after removing a referenced .o, got stderr:\n${LAST_ERR}")
endif()
if(NOT LAST_ERR MATCHES "cache: ([2-9]|[1-9][0-9]+) hit, 1 miss")
  message(FATAL_ERROR "expected only 1 object miss after deleting one .o, got stderr:\n${LAST_ERR}")
endif()

file(WRITE "${WORK}/src/b.ms"
  "export fn extra_b(k Int) String {\n  if k <= 0 { return \"second edited long string literal in b.ms for release check\" }\n  return extra_b(k - 1)\n}\n\n"
  "export fn compute_b(n Int) Int {\n  if n <= 0 {\n    s := extra_b(1)\n    return 9 + ((s.length() - s.length()).to_int() or 0)\n  }\n  return compute_b(n - 1) + n * 2\n}\n\n"
  "export fn explode(x Int) Int {\n  if x < 0 { return explode(x + 1) }\n  xs := [1, 2, 3]\n  return xs[x]\n}\n")
run_checked("release 1-file edit" "${MS_C}" build "${WORK}/ms.toml" --build-type Release -o "${WORK}/rel3${exe_suffix}")
if(NOT LAST_ERR MATCHES "cache: [3-9][0-9]* hit, [1-9][0-9]* miss")
  message(FATAL_ERROR "expected partial per-file Release hit after editing b.ms, got stderr:\n${LAST_ERR}")
endif()
run_checked("release edited run" "${WORK}/rel3${exe_suffix}")
if(NOT LAST_OUT MATCHES "55,39,56")
  message(FATAL_ERROR "edited Release binary printed '${LAST_OUT}', expected '55,39,56'")
endif()

# A caller's argument is the range every call of compute_b passes, which the emitter hands LLVM as an assumption in
# compute_b's own unit: editing main.ms alone must rebuild b.ms's unit too (a key that missed it linked a stale object).
file(READ "${WORK}/src/main.ms" main_text)
string(REPLACE "compute_b(5)" "compute_b(7)" main_text "${main_text}")
file(WRITE "${WORK}/src/main.ms" "${main_text}")
run_checked("release caller range edit" "${MS_C}" build "${WORK}/ms.toml" --build-type Release -o "${WORK}/rel5${exe_suffix}")
if(NOT LAST_ERR MATCHES "cache: [0-9]+ hit, ([2-9]|[1-9][0-9]+) miss")
  message(FATAL_ERROR "expected the callee's unit to rebuild when a caller's argument range changes, got stderr:\n${LAST_ERR}")
endif()

set(ENV{MS_CACHE} "verify")
run_checked("release verify" "${MS_C}" build "${WORK}/ms.toml" --build-type Release -o "${WORK}/rel4${exe_suffix}")

# 2b. Corrupt `.msmod` files cleanly fall back to live check and heal the cache; signature edits invalidate downstream.
set(ENV{MS_CACHE} "on")
unset(ENV{MS_UNITS})
file(GLOB_RECURSE mod_files "${WORK}/.ms-cache/*.msmod")
if(NOT mod_files)
  message(FATAL_ERROR "expected .msmod files under ${WORK}/.ms-cache")
endif()
foreach(mf IN LISTS mod_files)
  file(WRITE "${mf}" "CORRUPT_MSMD_BYTES")
endforeach()
run_checked("corrupt msmod recovery" "${MS_C}" check --only types "${WORK}/ms.toml")
if(NOT LAST_ERR MATCHES "mod cache: 0 hit, 4 miss")
  message(FATAL_ERROR "expected corrupt .msmod to miss and fall back (0 hit, 4 miss), got stderr:\n${LAST_ERR}")
endif()
if(NOT LAST_ERR MATCHES "own cache: 0 hit, 4 miss")
  message(FATAL_ERROR "expected corrupt own cache entries to miss and fall back (0 hit, 4 miss), got stderr:\n${LAST_ERR}")
endif()
run_checked("healed msmod warm" "${MS_C}" check --only types "${WORK}/ms.toml")
if(NOT LAST_ERR MATCHES "mod cache: 4 hit, 0 miss")
  message(FATAL_ERROR "expected healed .msmod to hit (4 hit, 0 miss), got stderr:\n${LAST_ERR}")
endif()
if(NOT LAST_ERR MATCHES "own cache: 4 hit, 0 miss")
  message(FATAL_ERROR "expected healed own cache entries to hit (4 hit, 0 miss), got stderr:\n${LAST_ERR}")
endif()

# Signature change in c.ms (adds a default parameter) must invalidate the modules that import c.ms (main.ms) and no others: a.ms and b.ms do not read it.
file(WRITE "${WORK}/src/c.ms"
  "export BONUS Int := 1\n\n"
  "export interface Stepper {\n  fn step() Void\n}\n\n"
  "export fn compute_c(n Int, bonus Int = 0) Int {\n  if n <= 0 { return 11 + bonus }\n  return compute_c(n - 1, bonus: bonus) + n * 3\n}\n")
run_checked("signature change invalidation" "${MS_C}" check --only types "${WORK}/ms.toml")
if(NOT LAST_ERR MATCHES "mod cache: 2 hit, 2 miss")
  message(FATAL_ERROR "expected signature change to invalidate mod cache (2 hit, 2 miss: c.ms and its importer main.ms), got stderr:\n${LAST_ERR}")
endif()

# Editing only a constant's type annotation (`Int` -> `Int32`) must invalidate downstream.
file(WRITE "${WORK}/src/c.ms"
  "export BONUS Int32 := 1\n\n"
  "export interface Stepper {\n  fn step() Void\n}\n\n"
  "export fn compute_c(n Int, bonus Int = 0) Int {\n  if n <= 0 { return 11 + bonus }\n  return compute_c(n - 1, bonus: bonus) + n * 3\n}\n")
run_checked("const type annotation invalidation" "${MS_C}" check --only types "${WORK}/ms.toml")
if(NOT LAST_ERR MATCHES "mod cache: 2 hit, 2 miss")
  message(FATAL_ERROR "expected const type annotation edit to invalidate mod cache (2 hit, 2 miss: c.ms and its importer main.ms), got stderr:\n${LAST_ERR}")
endif()

# Editing only an interface operation's receiver modifier (`fn` -> `var fn`) must invalidate downstream.
file(WRITE "${WORK}/src/c.ms"
  "export BONUS Int32 := 1\n\n"
  "export interface Stepper {\n  var fn step() Void\n}\n\n"
  "export fn compute_c(n Int, bonus Int = 0) Int {\n  if n <= 0 { return 11 + bonus }\n  return compute_c(n - 1, bonus: bonus) + n * 3\n}\n")
run_checked("interface receiver flag invalidation" "${MS_C}" check --only types "${WORK}/ms.toml")
if(NOT LAST_ERR MATCHES "mod cache: 2 hit, 2 miss")
  message(FATAL_ERROR "expected interface receiver-flag edit to invalidate mod cache (2 hit, 2 miss: c.ms and its importer main.ms), got stderr:\n${LAST_ERR}")
endif()

# A private function added to c.ms changes no API: only c.ms itself is checked again, main.ms hits both mod and own caches.
file(READ "${WORK}/src/c.ms" c_text)
file(WRITE "${WORK}/src/c.ms" "${c_text}\nfn private_probe() Int {\n  return 1\n}\n")
run_checked("private function keeps importers cached" "${MS_C}" check --only types "${WORK}/ms.toml")
if(NOT LAST_ERR MATCHES "mod cache: 3 hit, 1 miss")
  message(FATAL_ERROR "expected a private function to leave the importer cached (3 hit, 1 miss), got stderr:\n${LAST_ERR}")
endif()
if(NOT LAST_ERR MATCHES "own cache: 3 hit, 1 miss")
  message(FATAL_ERROR "expected a private function to leave the importer own-cached (3 hit, 1 miss), got stderr:\n${LAST_ERR}")
endif()

# An exported constant's type comes from its initializer, which may name a private constant: editing the private one
# must re-check the importer (a stale hit would replay "X is Int" and hide the new type error).
set(CONST_WORK "${WORK}/const_probe")
file(MAKE_DIRECTORY "${CONST_WORK}/src")
file(WRITE "${CONST_WORK}/ms.toml" "[project]\nname = \"const_probe\"\nsource = \"src\"\nentry = \"src/main.ms\"\n")
file(WRITE "${CONST_WORK}/src/b.ms" "PRIV := 1\nexport X := PRIV\n")
file(WRITE "${CONST_WORK}/src/main.ms"
  "import X from \"./b.ms\"\nfn f() Int { return X }\nfn main() Void { print(f\"{f()}\") }\n")
run_checked("private constant warm" "${MS_C}" check --only types "${CONST_WORK}/ms.toml")
file(WRITE "${CONST_WORK}/src/b.ms" "PRIV := \"s\"\nexport X := PRIV\n")
execute_process(COMMAND "${MS_C}" check --only types "${CONST_WORK}/ms.toml" WORKING_DIRECTORY "${CONST_WORK}"
  RESULT_VARIABLE const_status OUTPUT_VARIABLE const_out ERROR_VARIABLE const_err)
if(const_status EQUAL 0)
  message(FATAL_ERROR "expected a type error after a private constant changed type under an exported constant, got success (stale mod cache hit)\n${const_out}${const_err}")
endif()

# A body-only edit that makes the callee keep a parameter its signature only borrows is an error in the callee, and
# must be reported although the importer's ownership facts are still cached.
set(OWN_WORK "${WORK}/own_probe")
file(MAKE_DIRECTORY "${OWN_WORK}/src")
file(WRITE "${OWN_WORK}/ms.toml" "[project]\nname = \"own_probe\"\nsource = \"src\"\nentry = \"src/main.ms\"\n")
file(WRITE "${OWN_WORK}/src/b.ms"
  "export fn use_list(xs &List[Int]) UInt {\n  return xs.length()\n}\n")
file(WRITE "${OWN_WORK}/src/main.ms"
  "import use_list from \"./b.ms\"\n"
  "fn main() Void {\n  xs := [1, 2, 3]\n  a := use_list(xs)\n  b := xs.length()\n  print(f\"{a + b}\")\n}\n")
run_checked("own body cold" "${MS_C}" check --only types "${OWN_WORK}/ms.toml")
run_checked("own body warm" "${MS_C}" check --only types "${OWN_WORK}/ms.toml")
if(NOT LAST_ERR MATCHES "own cache: 2 hit, 0 miss")
  message(FATAL_ERROR "expected warm own_probe to hit own cache (2 hit, 0 miss), got stderr:\n${LAST_ERR}")
endif()
file(WRITE "${OWN_WORK}/src/b.ms"
  "export fn use_list(xs &List[Int]) UInt {\n  bag := [xs]\n  return bag.length()\n}\n")
execute_process(COMMAND "${MS_C}" check --only types "${OWN_WORK}/ms.toml" WORKING_DIRECTORY "${OWN_WORK}"
  RESULT_VARIABLE own_status OUTPUT_VARIABLE own_out ERROR_VARIABLE own_err)
if(own_status EQUAL 0)
  message(FATAL_ERROR "expected an ownership error after callee started taking xs, got success (stale own cache hit)\n${own_out}${own_err}")
endif()

# Ownership facts are stored under the module key, so a signature edit that changes only ownership (a parameter
# becomes `move`) must re-run the importer's ownership: a stale hit would hide the use after the move.
file(WRITE "${OWN_WORK}/src/b.ms"
  "export fn use_list(xs &List[Int]) UInt {\n  return xs.length()\n}\n")
run_checked("own signature cold" "${MS_C}" check --only types "${OWN_WORK}/ms.toml")
run_checked("own signature warm" "${MS_C}" check --only types "${OWN_WORK}/ms.toml")
if(NOT LAST_ERR MATCHES "own cache: 2 hit, 0 miss")
  message(FATAL_ERROR "expected warm own_probe to hit own cache (2 hit, 0 miss), got stderr:\n${LAST_ERR}")
endif()
file(WRITE "${OWN_WORK}/src/b.ms"
  "export fn use_list(xs List[Int]) UInt {\n  return xs.length()\n}\n")
execute_process(COMMAND "${MS_C}" check --only types "${OWN_WORK}/ms.toml" WORKING_DIRECTORY "${OWN_WORK}"
  RESULT_VARIABLE own_status OUTPUT_VARIABLE own_out ERROR_VARIABLE own_err)
if(own_status EQUAL 0)
  message(FATAL_ERROR "expected an ownership error after the callee's parameter became `move`, got success (stale own cache hit)\n${own_out}${own_err}")
endif()

# A `&` written inside a result (`&Error!`, held by a list that can hold an `Error`) or on a field is read by ownership only: each must change the
# importer's key, or a stale hit hides the finding (the field case used to compile a use after a move).
function(expect_own_error label dir)
  execute_process(COMMAND "${MS_C}" check --only types "${dir}/ms.toml" WORKING_DIRECTORY "${dir}"
    RESULT_VARIABLE status OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(status EQUAL 0)
    message(FATAL_ERROR "${label}: expected an ownership error, got success (stale cache hit)\n${out}${err}")
  endif()
endfunction()
set(REF_WORK "${WORK}/ref_probe")
file(MAKE_DIRECTORY "${REF_WORK}/src")
file(WRITE "${REF_WORK}/ms.toml" "[project]\nname = \"ref_probe\"\nsource = \"src\"\nentry = \"src/main.ms\"\n")
file(WRITE "${REF_WORK}/src/b.ms"
  "export fn first(hold xs &List[Error]) Error! {\n  if xs.length() == 0 { return error(Error(\"empty\")) }\n  return ok(xs[0].clone())\n}\n")
file(WRITE "${REF_WORK}/src/main.ms"
  "import first from \"./b.ms\"\n"
  "fn pick(failures List[Error]) String! {\n  failure := first(failures)?\n  return ok(failure.message.clone())\n}\n"
  "fn main() Void {\n  print(pick([Error(\"a\")]).get_or(\"none\"))\n}\n")
run_checked("result ref cold" "${MS_C}" check --only types "${REF_WORK}/ms.toml")
run_checked("result ref warm" "${MS_C}" check --only types "${REF_WORK}/ms.toml")
file(WRITE "${REF_WORK}/src/b.ms"
  "export fn first(hold xs &List[Error]) &Error! {\n  if xs.length() == 0 { return error(Error(\"empty\")) }\n  return ok(xs[0])\n}\n")
expect_own_error("a result that became `&Error!`" "${REF_WORK}")

set(FIELD_WORK "${WORK}/field_probe")
file(MAKE_DIRECTORY "${FIELD_WORK}/src")
file(WRITE "${FIELD_WORK}/ms.toml" "[project]\nname = \"field_probe\"\nsource = \"src\"\nentry = \"src/main.ms\"\n")
file(WRITE "${FIELD_WORK}/src/b.ms" "export type Cursor {\n  items &List[String]\n  at Int\n}\n")
file(WRITE "${FIELD_WORK}/src/main.ms"
  "import Cursor from \"./b.ms\"\n"
  "fn main() Void {\n  names := [\"a\"]\n  c := Cursor(names, 0)\n  print(f\"{c.items.length()}\")\n  print(f\"{names.length()}\")\n}\n")
run_checked("field ref cold" "${MS_C}" check --only types "${FIELD_WORK}/ms.toml")
run_checked("field ref warm" "${MS_C}" check --only types "${FIELD_WORK}/ms.toml")
file(WRITE "${FIELD_WORK}/src/b.ms" "export type Cursor {\n  items List[String]\n  at Int\n}\n")
expect_own_error("a field that stopped being `&`" "${FIELD_WORK}")

# A finding in one module stops later passes for the others, so nothing may be stored from that run: once a.ms is
# fixed, the finding it was hiding in b.ms must still be reported.
set(GATE_WORK "${WORK}/gate_probe")
file(MAKE_DIRECTORY "${GATE_WORK}/src")
file(WRITE "${GATE_WORK}/ms.toml" "[project]\nname = \"gate_probe\"\nsource = \"src\"\nentry = \"src/main.ms\"\n")
file(WRITE "${GATE_WORK}/src/a.ms"
  "type Counter {\n  n Int\n}\n\nfn var Counter.inc() Int {\n  self.n = self.n + 1\n  return self.n\n}\n\n"
  "export fn bad() fn() Int {\n  var c = Counter(0)\n  return c.inc\n}\n")
file(WRITE "${GATE_WORK}/src/b.ms"
  "export fn relay(v &Int!) Int! {\n  x := v?\n  return ok(x)\n}\n")
file(WRITE "${GATE_WORK}/src/main.ms"
  "import bad from \"./a.ms\"\nimport relay from \"./b.ms\"\n"
  "fn main() Void {\n  f := bad()\n  print(f\"{f()}\")\n  print(f\"{relay(ok(1)).get_or(0)}\")\n}\n")
expect_own_error("an escaping method value" "${GATE_WORK}")
file(WRITE "${GATE_WORK}/src/a.ms" "export fn bad() fn() Int {\n  return () => 1\n}\n")
expect_own_error("the finding the first one was hiding" "${GATE_WORK}")

set(ENV{MS_CACHE} "verify")
run_checked("mod and own cache verify after edits" "${MS_C}" check --only types "${WORK}/ms.toml")

# Restore c.ms for clean/off tests below.
file(WRITE "${WORK}/src/c.ms"
  "export fn compute_c(n Int) Int {\n  if n <= 0 { return 11 }\n  return compute_c(n - 1) + n * 3\n}\n")

# 3. MS_CACHE=off bypasses cache cleanly.
unset(ENV{MS_UNITS})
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

# 6. MANUSCRIPT_CACHE_DIR redirects all project caches to one shared directory (for CI/monorepos)
# without creating <project>/.ms-cache/.
set(ENV{MANUSCRIPT_CACHE_DIR} "${WORK}/shared-ci-cache")
set(ENV{MS_CACHE} "on")
run_checked("override cold" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/ov1${exe_suffix}")
if(EXISTS "${WORK}/.ms-cache")
  message(FATAL_ERROR "MANUSCRIPT_CACHE_DIR should prevent creating ${WORK}/.ms-cache")
endif()
if(NOT EXISTS "${WORK}/shared-ci-cache")
  message(FATAL_ERROR "expected MANUSCRIPT_CACHE_DIR ${WORK}/shared-ci-cache to be populated")
endif()
run_checked("override warm" "${MS_C}" build "${WORK}/ms.toml" --build-type Debug -o "${WORK}/ov2${exe_suffix}")
if(NOT LAST_ERR MATCHES "link cache: hit \\(([2-9]|[1-9][0-9]+) objs\\)")
  message(FATAL_ERROR "expected warm link cache hit under MANUSCRIPT_CACHE_DIR, got stderr:\n${LAST_ERR}")
endif()
run_checked("override clean" "${MS_C}" clean "${WORK}/ms.toml")
if(EXISTS "${WORK}/shared-ci-cache")
  message(FATAL_ERROR "expected ms clean to remove MANUSCRIPT_CACHE_DIR ${WORK}/shared-ci-cache")
endif()
unset(ENV{MANUSCRIPT_CACHE_DIR})
