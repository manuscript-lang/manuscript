# L2-L5 targets: compiler layers, tooling, LSP, driver, `ms` CLI, runtime packaging, and `ms_lint`.

ms_library(ms_mir compiler/mir
  SOURCES mir_analysis.c mir_layout.c mir_module.c mir_data.c mir_cgu.c mir_pipeline.c mir_expand.c mir_glue.c
  LINK ms_base)
ms_library(ms_syntax compiler/syntax SOURCES lex.c parse.c parse_decl.c parse_expr.c LINK ms_base)

# Embedded standard library and lazy body index (generated from src/stdlib/*.ms).
set(std_embedded ${MS_GEN}/std_embedded.c)
file(GLOB_RECURSE std_files CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/stdlib/*.ms)
add_custom_command(
  OUTPUT ${std_embedded} ${std_embedded}.list
  COMMAND ${CMAKE_COMMAND} -DSTDLIB_DIR=${CMAKE_SOURCE_DIR}/src/stdlib -DOUTPUT=${std_embedded} -P ${CMAKE_SOURCE_DIR}/cmake/EmbedStdlib.cmake
  DEPENDS ${std_files} ${CMAKE_SOURCE_DIR}/cmake/EmbedStdlib.cmake
  COMMENT "Embedding src/stdlib/*.ms")
ms_executable(std_index_gen compiler/syntax SOURCES std_index_gen.c LINK ms_syntax ms_base)
set(std_bodies ${MS_GEN}/std_bodies.c)
add_custom_command(
  OUTPUT ${std_bodies}
  COMMAND std_index_gen ${CMAKE_SOURCE_DIR}/src/stdlib ${std_embedded}.list ${std_bodies}
  DEPENDS std_index_gen ${std_embedded}.list
  COMMENT "Indexing bundled function bodies")
ms_library(ms_project compiler/project SOURCES effects.c load.c manifest.c project.c ${std_embedded} ${std_bodies} LINK ms_syntax ms_base)

ms_library(ms_llvm compiler/llvm SOURCES llvm_inproc.c LINK ms_base)
ms_library(ms_emit compiler/emit SOURCES emit.c emit_func.c emit_ops.c emit_values.c emit_call.c LINK ms_mir ms_llvm ms_base)
ms_library(ms_emit_cl compiler/emit_cl SOURCES cranelift_inproc.c cl_module.c cl_ops.c LINK ms_mir ms_base)
ms_library(ms_link compiler/link SOURCES link.c LINK ms_base)

# Shims linked by the experimental self-hosted compiler (tools/ms1).
ms_library(ms_llvm_shim compiler/llvm SOURCES llvm_inproc.c ${CMAKE_SOURCE_DIR}/tools/ms1/shim/llvm_shim.c LINK ms_base)
ms_library(ms_cranelift_shim compiler/emit_cl SOURCES cranelift_inproc.c ${CMAKE_SOURCE_DIR}/tools/ms1/shim/cranelift_shim.c LINK ms_base)

ms_library(ms_check compiler/check
  SOURCES
    check.c imports.c resolve.c methods.c implements.c types.c
    bodies.c exprs.c exprs_ops.c match.c calls.c diagnose.c meta.c
  LINK ms_base ms_syntax ms_project)
ms_library(ms_hir compiler/hir SOURCES hir_build.c hir_match.c hir_verify.c hir_own.c hir_query.c hir_own_diag.c hir_own_check.c hir_own_inst.c LINK ms_base ms_syntax ms_project ms_check)
ms_library(ms_opt compiler/opt SOURCES opt_loop.c opt_module.c opt_own.c opt_pipeline.c opt_simplify.c opt_strfast.c LINK ms_mir ms_base m)
ms_library(ms_lower compiler/lower
  SOURCES
    lower_types.c lower_vtable.c lower_func.c lower_close.c lower_util.c lower_verify.c
    hir_lower.c hir_lower_ops.c hir_lower_call.c hir_lower_native.c hir_lower_text.c
    hir_lower_util.c hir_lower_c.c hir_lower_iter.c hir_lower_bound.c hir_lower_meta.c hir_lower_meta_ops.c
  LINK ms_base ms_syntax ms_check ms_hir ms_mir)
ms_library(ms_verify compiler/verify
  SOURCES verify_rules.c verify_lean.c verify_lean_externs.c verify_lean_types.c verify_lean_lift.c verify_lean_coll.c verify_lean_closure.c verify_lean_loop.c verify_lean_proofs.c verify_run.c
  LINK ms_base ms_syntax ms_project ms_check ms_hir ms_lower ms_mir ms_opt)

# Compiler unit tests.
ms_executable(opt_leafinline_unit compiler/opt SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/opt_leafinline_unit.c LINK ms_opt ms_mir ms_base)
add_test(NAME opt_leafinline COMMAND opt_leafinline_unit)
ms_executable(opt_own_unit compiler/opt SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/opt_own_unit.c LINK ms_opt ms_mir ms_base)
add_test(NAME opt_own COMMAND opt_own_unit)
ms_executable(mir_c_abi_unit compiler/mir SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/mir_c_abi_unit.c LINK ms_mir ms_base)
add_test(NAME mir_c_abi COMMAND mir_c_abi_unit)
ms_executable(emit_call_unit compiler/emit SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/emit_call_unit.c LINK ms_emit ms_mir ms_llvm ms_base)
add_test(NAME emit_call COMMAND emit_call_unit)
ms_executable(mir_cgu_unit compiler/mir SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/mir_cgu_unit.c LINK ms_mir ms_base)
add_test(NAME mir_cgu COMMAND mir_cgu_unit)
ms_executable(mir_parking_unit compiler/mir SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/mir_parking_unit.c LINK ms_opt ms_mir ms_base)
add_test(NAME mir_parking COMMAND mir_parking_unit)
ms_executable(hir_unit compiler/hir SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/hir_unit.c LINK ms_hir ms_check ms_project ms_syntax ms_base)
add_test(NAME hir_unit COMMAND hir_unit)
ms_executable(hir_lower_unit compiler/lower SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/hir_lower_unit.c LINK ms_lower ms_hir ms_mir ms_check ms_project ms_syntax ms_base)
add_test(NAME hir_lower_unit COMMAND hir_lower_unit)
ms_executable(verify_unit compiler/verify SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/verify_unit.c LINK ms_verify ms_opt ms_lower ms_hir ms_mir ms_check ms_project ms_syntax ms_base)
add_test(NAME verify_unit COMMAND verify_unit)

# Tooling and LSP.
ms_library(ms_tooling tooling
  SOURCES
    lint_rules.c lint.c lint_checks.c lint_imports.c lint_matches.c
    lint_idioms.c lint_terse.c inspect.c doc_comment.c
    decl_header.c guide.c guide_pages.c search_text.c occurrence.c json_value.c findings.c snippet.c checked_input.c
    format.c format_layout.c format_passes.c partial.c effects_reach.c diag_json.c
  LINK ms_base ms_syntax ms_project ms_check ms_hir)
target_compile_definitions(ms_tooling PRIVATE MS_VERSION="${MS_VERSION_TEXT}")
ms_executable(findings_unit tooling SOURCES findings_unit.c LINK ms_tooling)
add_test(NAME findings_unit COMMAND findings_unit)
ms_executable(stdlib_effects_unit tooling SOURCES stdlib_effects_unit.c LINK ms_tooling)
add_test(NAME stdlib_effects_unit COMMAND stdlib_effects_unit)
ms_executable(package_effects_unit tooling SOURCES package_effects_unit.c LINK ms_tooling)
add_test(NAME package_effects_unit COMMAND package_effects_unit)
ms_executable(guide_search_unit tooling SOURCES guide_search_unit.c LINK ms_tooling)
add_test(NAME guide_search_unit COMMAND guide_search_unit)

ms_library(ms_lsp lsp
  SOURCES
    lsp_actions.c lsp_analysis.c lsp_command.c lsp_completion.c lsp_completion_imports.c lsp_input.c
    lsp_nav.c lsp_signature.c lsp_supervisor.c lsp_symbols.c lsp_text.c lsp_workspace.c
  LINK ms_base ms_syntax ms_project ms_check ms_hir ms_tooling)
target_compile_definitions(ms_lsp PRIVATE MS_VERSION="${MS_VERSION_TEXT}")

# Driver and `ms` CLI.
ms_library(ms_driver driver SOURCES backend.c pipeline.c
  LINK ms_base ms_project ms_check ms_lower ms_mir ms_opt ms_verify ms_llvm ms_emit ms_emit_cl ms_link)
ms_executable(objects_unit driver SOURCES objects_unit.c LINK ms_driver)
add_test(NAME driver_objects COMMAND objects_unit)
ms_executable(ms cli
  SOURCES
    search_symbol_command.c search_project.c fault_record.c main.c
    check_command.c check_all_command.c fmt_command.c check_fix.c files.c
    init_command.c invocation.c build_command.c run_command.c
    test_command.c test_document.c bench_command.c test_records.c test_run.c manifest_edit.c
    package_commands.c package_fetch.c package_solve.c help_command.c
  LINK ms_driver ms_base ms_syntax ms_project ms_check ms_hir ms_lower ms_mir ms_opt ms_verify ms_llvm ms_emit ms_emit_cl ms_link ms_tooling ms_lsp pcre2)
target_compile_definitions(ms PRIVATE MS_VERSION="${MS_VERSION_TEXT}")

set(MS_MINGW_DIR "" CACHE PATH "llvm-mingw root for Windows links (default: the compiler's own prefix)")
include(MsRuntimePackage)
ms_add_musl_runtime()
ms_package_runtime(ms ms_runtime)
target_include_directories(ms_driver PRIVATE "${CMAKE_BINARY_DIR}/generated")
ms_collect_archives(ms_runtime ms_runtime_archives)
list(FILTER ms_runtime_archives INCLUDE REGEX "^ms_")
add_custom_target(stats-runtime DEPENDS ${ms_runtime_archives})

# L0 linter and C format check/fix targets.
ms_executable(ms_lint lint SOURCES main.c rules.c layers.c repo.c text.c natives.c)
add_custom_target(lint
  COMMAND ${CMAKE_COMMAND} "-DMS_LINT=$<TARGET_FILE:ms_lint>" "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
    "-DLIST_FILE=${CMAKE_BINARY_DIR}/lint-files.txt" -P "${CMAKE_SOURCE_DIR}/cmake/RunLint.cmake"
  DEPENDS ms_lint USES_TERMINAL COMMENT "Running ms_lint")

set(MS_FORMAT_DIRS runtime,base,abi)
find_program(MS_CLANG_FORMAT NAMES clang-format-18 clang-format)
foreach(fix OFF ON)
  set(target format-check)
  if(fix)
    set(target format)
  endif()
  add_custom_target(${target}
    COMMAND ${CMAKE_COMMAND} "-DCLANG_FORMAT=${MS_CLANG_FORMAT}" "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
      "-DDIRS=${MS_FORMAT_DIRS}" "-DFIX=${fix}" -P "${CMAKE_SOURCE_DIR}/cmake/FormatCheck.cmake"
    USES_TERMINAL COMMENT "Formatting C (FIX=${fix})")
endforeach()
