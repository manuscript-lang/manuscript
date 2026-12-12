ms_library(ms_driver driver
  SOURCES install_layout.c cache_root.c cache_keys.c link_manifest.c objects.c units.c backend.c pipeline.c
  LINK ms_base ms_project ms_check ms_modcache ms_lower ms_mir ms_mirdata ms_mirpass ms_opt ms_llvm ms_emit ms_emit_cl ms_link)

ms_executable(ms cli
  SOURCES
    command_routes.c emit_command.c search_symbol_command.c doc_command.c search_project.c
    fault_record.c main.c check_command.c check_all_command.c fmt_command.c
    check_fix.c check_selection.c display.c files.c fmt_targets.c fmt_labels.c init_command.c
    invocation.c invocation_rules.c build_type.c build_command.c run_command.c test_command.c test_document.c
    bench_command.c test_records.c test_run.c clock.c package_cache.c
    manifest_edit.c package_commands.c package_fetch.c package_solve.c package_git.c package_validate.c help_command.c help_text.c
    clean_command.c
  LINK ms_driver ms_base ms_syntax ms_project ms_check ms_lower ms_mir ms_mirdata ms_mirpass ms_opt ms_llvm ms_emit ms_emit_cl ms_link ms_tooling ms_lsp pcre2)
file(STRINGS ${CMAKE_SOURCE_DIR}/.msversion MS_VERSION_TEXT LIMIT_COUNT 1)
target_compile_definitions(ms PRIVATE MS_VERSION="${MS_VERSION_TEXT}")

set(MS_MINGW_DIR "" CACHE PATH "llvm-mingw root for Windows links (default: the compiler's own prefix)")
include(MsRuntimePackage)
ms_add_musl_runtime()
ms_package_runtime(ms ms_runtime)
target_include_directories(ms_driver PRIVATE "${CMAKE_BINARY_DIR}/generated")
# The runtime archives of this project (not the vendored libraries): `cmake --preset stats` builds only these for the
# leak, cancel and count gates, which link programs with them and the ci build's compiler and vendored libraries.
ms_collect_archives(ms_runtime ms_runtime_archives)
list(FILTER ms_runtime_archives INCLUDE REGEX "^ms_")
add_custom_target(stats-runtime DEPENDS ${ms_runtime_archives})

# Build and run a one-line program: packaging, pipeline and linker together on this platform.
get_filename_component(MS_COMPILER_BIN "${CMAKE_C_COMPILER}" DIRECTORY)
add_test(NAME smoke_run COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DWORK=${CMAKE_BINARY_DIR}/src/cli/smoke
  -DTOOL_DIR=${MS_COMPILER_BIN} -P ${CMAKE_SOURCE_DIR}/cmake/SmokeRun.cmake)
add_test(NAME cache_run COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DWORK=${CMAKE_BINARY_DIR}/src/cli/cache-run
  -DTOOL_DIR=${MS_COMPILER_BIN} -P ${CMAKE_SOURCE_DIR}/cmake/CacheRun.cmake)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # The same program linked against musl (`--static`), the other Linux link path.
  add_test(NAME smoke_run_static COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DRUN_FLAGS=--static
    -DWORK=${CMAKE_BINARY_DIR}/src/cli/smoke-static -DTOOL_DIR=${MS_COMPILER_BIN} -P ${CMAKE_SOURCE_DIR}/cmake/SmokeRun.cmake)
endif()

# C structs passed to and returned from C functions by value, on both back ends (mir_c_abi.c).
add_test(NAME c_abi_run COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DCC=${CMAKE_C_COMPILER}
  -DSOURCE=${CMAKE_SOURCE_DIR}/tests/checks/c-abi -DWORK=${CMAKE_BINARY_DIR}/src/cli/c-abi -P ${CMAKE_SOURCE_DIR}/cmake/CAbiRun.cmake)

# A project's `[link]` files go into the executable (src/compiler/project/manifest.c).
add_test(NAME c_link_run COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DCC=${CMAKE_C_COMPILER}
  -DSOURCE=${CMAKE_SOURCE_DIR}/tests/checks/c-link -DWORK=${CMAKE_BINARY_DIR}/src/cli/c-link -P ${CMAKE_SOURCE_DIR}/cmake/CLinkRun.cmake)

# The layouts `@std/c/posix.ms` and `win32.ms` declare equal what the C compiler computes.
add_test(NAME c_layout_run COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DCC=${CMAKE_C_COMPILER}
  -DSOURCE=${CMAKE_SOURCE_DIR}/tests/checks/c-layout -DWORK=${CMAKE_BINARY_DIR}/src/cli/c-layout -P ${CMAKE_SOURCE_DIR}/cmake/CLayoutRun.cmake)

# A build whose LLVM library cannot load fails with a message naming the setting, not a crash (#6843).
add_test(NAME missing_tool COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DWORK=${CMAKE_BINARY_DIR}/src/cli/missing-tool
  -DPROGRAM=${CMAKE_SOURCE_DIR}/tools/repo-check.ms -P ${CMAKE_SOURCE_DIR}/cmake/MissingToolRun.cmake)

# A debugger stopped in a Debug build's function finds it by name and shows its parameters and the caller's line.
add_test(NAME debug_info COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DWORK=${CMAKE_BINARY_DIR}/src/cli/debug-info
  -DTOOL_DIR=${MS_COMPILER_BIN} -P ${CMAKE_SOURCE_DIR}/cmake/DebugInfoCheck.cmake)

# Fixtures that own resources, fault, recurse deeply or start threads leave nothing allocated at exit with the process-exit
# frees kept (cmake/LeakCheck.cmake); a test that fails here found a leak, not a stale baseline.
set(MS_LEAK_FIXTURES lang/records/bind-collection-resource-read-in-place lang/interfaces/interface-box-freed-with-resource
  lang/stdlib/net-close-releases-socket
  lang/closures/call-depth.test lang/faults/faulting-close-in-list-releases-buffer.test lang/lists/pipe-flow.test
  lang/stdlib/promise-semantics.test lang/interfaces/interface-views.test lang/misc/recursive-types.test lang/stdlib/tree.test
  lang/stdlib/collections.test lang/stdlib/yaml-regressions.test lang/ownership/source-borrowed-wrapper-temporary-cleanup.test lang/stdlib/map-get-or-release lang/stdlib/map-handle-values lang/stdlib/sorted-map-uncopyable-values
  lang/faults/faulting-close-releases-parts.test lang/stdlib/http-exchange-helpers.test
  lang/stdlib/http-close-drains lang/stdlib/http-fault-handler-frees-exchange-view lang/stdlib/promise-closes-captured-pipe
  lang/stdlib/cancelled-file-read-frees-buffer lang/stdlib/cancelled-dns-query-frees-state
  lang/stdlib/cancelled-serve-start-frees-handler lang/stdlib/cancelled-tls-handshake-frees-state
  lang/stdlib/dying-receiver-takes.test lang/misc/owned-array.test lang/stdlib/shared.test)
add_test(NAME leak_check COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DFIXTURES=${CMAKE_SOURCE_DIR}/tests
  "-DNAMES=${MS_LEAK_FIXTURES}" -DWORK=${CMAKE_BINARY_DIR}/src/cli/leak -P ${CMAKE_SOURCE_DIR}/cmake/LeakCheck.cmake)

# Every bundled standard-library body checks: `ms check --only types` and `--only lint` check only the bodies a program reaches.
file(WRITE ${CMAKE_BINARY_DIR}/src/cli/std-full/main.ms "fn main() Void {\n    return\n}\n")
add_test(NAME std_full COMMAND ms check --only types ${CMAKE_BINARY_DIR}/src/cli/std-full/main.ms --std)

# A standard-library file opened from a checkout is the bundled module, not a second copy of it: no type is declared
# twice, and the file follows the library's rules (reserved natives, prelude methods) rather than a program's.
file(GLOB_RECURSE MS_STD_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/stdlib/*.ms)
add_test(NAME std_checkout COMMAND ms check --only types ${MS_STD_FILES})

# The library's own tests (`*_test.ms`) may import `@std/internal/`, which programs cannot: they need runtime hooks no public API offers.
file(GLOB_RECURSE MS_STD_TESTS CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/stdlib/*_test.ms)
add_test(NAME std_selftest COMMAND ms test ${MS_STD_TESTS})

# `ms add`, `ms install` and `ms remove` against a local git repository.
add_test(NAME package_run COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DWORK=${CMAKE_BINARY_DIR}/src/cli/package
  -P ${CMAKE_SOURCE_DIR}/cmake/PackageRun.cmake)

# `ms bench` end to end: a real bench block is built and run, and the report's shape is checked.
add_test(NAME bench_run COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DWORK=${CMAKE_BINARY_DIR}/src/cli/bench
  -DTOOL_DIR=${MS_COMPILER_BIN} -P ${CMAKE_SOURCE_DIR}/cmake/BenchRun.cmake)

# `ms build` does not verify the module, `ms build --emit` does after every pass: the map calls that lower to inline probes verify.
add_test(NAME mir_verify COMMAND ms build --emit mir --opt ${CMAKE_SOURCE_DIR}/tests/checks/mir-verify/map-calls.ms -o ${CMAKE_BINARY_DIR}/src/cli/map-calls.mir)

# Natural UInt loops are proven in bounds: no `bounds.chk` survives in their optimized MIR.
add_test(NAME uint_bounds COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DSOURCE=${CMAKE_SOURCE_DIR}/tests/checks/uint-bounds/main.ms
  -DWORK=${CMAKE_BINARY_DIR}/src/cli/uint-bounds -P ${CMAKE_SOURCE_DIR}/cmake/UIntBounds.cmake)

# `ms search` over many files searches every one.
add_test(NAME search_many COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DWORK=${CMAKE_BINARY_DIR}/src/cli/search-many
  -P ${CMAKE_SOURCE_DIR}/cmake/SearchMany.cmake)

# A command whose standard output cannot be written fails. Only Linux has /dev/full to write to.
if(EXISTS /dev/full)
  add_test(NAME stdout_full COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -P ${CMAKE_SOURCE_DIR}/cmake/StdoutFull.cmake)
endif()

# The same on every platform with a pipe whose reader closes: the child exits nonzero (a write error, or SIGPIPE).
add_test(NAME stdout_closed COMMAND ms run ${CMAKE_SOURCE_DIR}/tools/stdout-closed-check.ms WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(stdout_closed PROPERTIES ENVIRONMENT "MS=$<TARGET_FILE:ms>")

# Every identifier of every stdlib module asked through `ms lsp`: no jump lands on the wrong text, and hover stays available.
add_test(NAME lsp_sweep COMMAND ms run ${CMAKE_SOURCE_DIR}/tools/lsp-sweep.ms WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(lsp_sweep PROPERTIES ENVIRONMENT "MS=$<TARGET_FILE:ms>")

# The editor shows what `ms check --only types` prints: a sample of the conformance fixtures gets the same diagnostics from `ms lsp`.
add_test(NAME lsp_parity COMMAND ms run ${CMAKE_SOURCE_DIR}/tools/lsp-parity.ms WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(lsp_parity PROPERTIES ENVIRONMENT "MS=$<TARGET_FILE:ms>")

# Generated fuzz programs use the current syntax: valid seeds type-check, and injected errors fail checking.
add_test(NAME fuzz_syntax COMMAND ms run ${CMAKE_SOURCE_DIR}/tools/fuzz-syntax-selftest.ms
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(fuzz_syntax PROPERTIES ENVIRONMENT "MS=$<TARGET_FILE:ms>")

# Loading shared libraries at run time (@std/c/dl.ms): a `CFn` from `Ptr.to_fn`, called with LLVM (Release) and Cranelift (Debug).
foreach(build_type Release Debug)
  add_test(NAME dl_${build_type} COMMAND ms test ${CMAKE_SOURCE_DIR}/tests/checks/dl/dl_test.ms --build-type ${build_type}
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
endforeach()

# The embedded-example check (docs-check) accepts a current example and rejects one in a removed syntax.
add_test(NAME example_check_accepts_current COMMAND ms run ${CMAKE_SOURCE_DIR}/tools/example-check.ms -- tests/checks/examples/current.md
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
add_test(NAME example_check_rejects_stale COMMAND ms run ${CMAKE_SOURCE_DIR}/tools/example-check.ms -- tests/checks/examples/stale.md
  WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(example_check_accepts_current example_check_rejects_stale PROPERTIES ENVIRONMENT "MS=$<TARGET_FILE:ms>")
set_tests_properties(example_check_rejects_stale PROPERTIES WILL_FAIL TRUE)

# Replays recorded language-server sessions (tests/lsp/<case>) over standard input and output.
file(GLOB MS_LSP_CASES LIST_DIRECTORIES true ${CMAKE_SOURCE_DIR}/tests/lsp/*)
foreach(case IN LISTS MS_LSP_CASES)
  if(IS_DIRECTORY ${case})
    get_filename_component(case_name ${case} NAME)
    add_test(NAME lsp_${case_name} COMMAND ${CMAKE_COMMAND} -DMS_C=$<TARGET_FILE:ms> -DCASE=${case}
      -DWORK=${CMAKE_BINARY_DIR}/src/cli/lsp-${case_name} -P ${CMAKE_SOURCE_DIR}/cmake/LspSession.cmake)
  endif()
endforeach()
