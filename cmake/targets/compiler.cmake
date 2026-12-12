ms_library(ms_mir compiler/mir
  SOURCES
    mir_callgraph.c mir_cells.c mir_verify.c mir_verify_types.c mir_persist.c mir_print.c mir_analysis.c
    mir_builder.c mir_layout.c mir_module.c
  LINK ms_base)

ms_library(ms_mirdata compiler/mirdata
  SOURCES mir_data.c mir_data_const.c mir_symbols.c mir_cgu.c
  LINK ms_mir ms_base)

ms_library(ms_mirpass compiler/mirpass
  SOURCES mir_elab.c mir_elab_emit.c mir_depth.c mir_expand.c mir_glue.c mir_lower_ops.c mir_array_ret.c
  LINK ms_mirdata ms_mir ms_base)

ms_library(ms_syntax compiler/syntax
  SOURCES
    lex.c lex_scan.c parse.c parse_decl.c parse_expr.c parse_stmt.c parse_type.c syntax.c
  LINK ms_base)

# The bundled standard library is generated from src/stdlib/ at build time.
set(std_embedded ${MS_GEN}/std_embedded.c)
file(GLOB_RECURSE std_files CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/stdlib/*.ms)
add_custom_command(
  OUTPUT ${std_embedded} ${std_embedded}.list
  COMMAND ${CMAKE_COMMAND} -DSTDLIB_DIR=${CMAKE_SOURCE_DIR}/src/stdlib -DOUTPUT=${std_embedded}
          -P ${CMAKE_SOURCE_DIR}/cmake/EmbedStdlib.cmake
  DEPENDS ${std_files} ${CMAKE_SOURCE_DIR}/cmake/EmbedStdlib.cmake
  COMMENT "Embedding src/stdlib/*.ms")
# Where each bundled function body sits, found by the real parser and checked against a whole parse (lazy parsing).
ms_executable(std_index_gen compiler/syntax SOURCES std_index_gen.c LINK ms_syntax ms_base)
set(std_bodies ${MS_GEN}/std_bodies.c)
add_custom_command(
  OUTPUT ${std_bodies}
  COMMAND std_index_gen ${CMAKE_SOURCE_DIR}/src/stdlib ${std_embedded}.list ${std_bodies}
  DEPENDS std_index_gen ${std_embedded}.list
  COMMENT "Indexing bundled function bodies")
ms_library(ms_project compiler/project
  SOURCES
    lint_config.c load.c lock.c manifest.c project.c ${std_embedded} ${std_bodies}
  LINK ms_syntax ms_base)

ms_library(ms_llvm compiler/llvm
  SOURCES
    llvm_inproc.c
  LINK ms_base)

# The two shims ms1 (tools/ms1) links: their archives stay where its scripts look for them.
ms_library(ms_llvm_shim compiler/llvm
  SOURCES
    llvm_inproc.c ${CMAKE_SOURCE_DIR}/tools/ms1/shim/llvm_shim.c
  LINK ms_base)

ms_library(ms_emit compiler/emit
  SOURCES
    emit.c emit_func.c emit_ops.c emit_vec.c emit_values.c emit_call.c emit_passes.c emit_wide.c emit_debug.c
  LINK ms_mirdata ms_mir ms_llvm ms_base)

ms_library(ms_emit_cl compiler/emit_cl
  SOURCES
    cranelift_inproc.c cl_module.c cl_func.c cl_ops.c cl_vec.c cl_call.c
  LINK ms_mirdata ms_mir ms_base)

ms_library(ms_cranelift_shim compiler/emit_cl
  SOURCES
    cranelift_inproc.c ${CMAKE_SOURCE_DIR}/tools/ms1/shim/cranelift_shim.c
  LINK ms_base)

ms_library(ms_link compiler/link
  SOURCES
    link.c link_hosts.c
  LINK ms_llvm ms_base)

ms_library(ms_check compiler/check
  SOURCES
    scope_walk.c targets.c check.c declare.c
    imports.c resolve.c methods.c implements.c types.c
    bodies.c exprs.c exprs_ops.c exprs_simd.c calls.c call_target.c call_report.c match.c
    diagnose.c externs.c
  LINK ms_base ms_syntax ms_project)

ms_library(ms_modcache compiler/modcache
  SOURCES mod_cache.c mod_codec.c
  LINK ms_base ms_syntax ms_project ms_check)

ms_library(ms_own compiler/own
  SOURCES
    borrow_marks.c borrows.c changes.c live.c look_stores.c moves.c own.c own_cache.c places.c reads.c result_borrows.c uses.c
  LINK ms_base ms_syntax ms_project ms_check ms_modcache)

ms_library(ms_opt compiler/opt
  SOURCES
    opt_copyelim.c opt_deadfn.c opt_fuse.c opt_leafinline.c
    opt_lastuse.c opt_pipeline.c opt_probe.c
    opt_range.c opt_range_eval.c opt_range_prove.c opt_simplify.c
    opt_simplify_fold.c opt_sortgen.c opt_sortthunk.c opt_strfast.c opt_strfuse.c opt_unwind.c
  LINK ms_mir ms_base m)

ms_executable(opt_unit compiler/opt SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/opt_fuse_unit.c LINK ms_opt ms_mir ms_base)
add_test(NAME opt_fuse COMMAND opt_unit)
ms_executable(opt_leafinline_unit compiler/opt SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/opt_leafinline_unit.c LINK ms_opt ms_mir ms_base)
add_test(NAME opt_leafinline COMMAND opt_leafinline_unit)

ms_executable(mir_c_abi_unit compiler/mir SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/mir_c_abi_unit.c LINK ms_mir ms_base)
add_test(NAME mir_c_abi COMMAND mir_c_abi_unit)

ms_library(ms_lower compiler/lower
  SOURCES
    lower_types.c lower_convert.c lower_vtable.c lower_scope.c lower_func.c lower_expr.c lower_stmt.c lower_field.c lower_place.c lower_call.c lower_native.c lower_c.c lower_array.c lower_simd.c
    lower_intrinsics.c lower_extern.c lower_for.c lower_close.c
    lower_list.c lower_const.c lower_closure.c
    lower_file.c
  LINK ms_base ms_syntax ms_check ms_own ms_mir)
