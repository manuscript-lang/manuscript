/* Owns checked_input.h. */
#include "tooling/checked_input.h"
#include "compiler/check/std_cache.h"

#include <stdio.h>

#include "base/cache.h"
#include "base/clock.h"
#include "base/file.h"
#include "base/message.h"
#include "base/path.h"
#include "base/sort.h"
#include "compiler/own/own.h"
#include "compiler/project/manifest.h"
#include "tooling/diag_json.h"
#include "tooling/partial.h"

#ifndef MS_VERSION
#define MS_VERSION "unknown"
#endif

static void open_mod_cache(const MsGraph *graph, bool disable, MsCache *out) {
  const MsCacheMode mode = disable ? MS_CACHE_OFF : ms_cache_mode_from_env();
  if (mode == MS_CACHE_OFF) {
    *out = (MsCache){.mode = MS_CACHE_OFF};
    return;
  }
  MsStrBuild root = ms_strbuild_new();
  if (graph->project_root.len > 0) {
    MsArena tmp = ms_arena_new();
    MsStrBuild manifest = ms_strbuild_new();
    ms_path_append_joined(&manifest, graph->project_root, ms_span_of_text("ms.toml"));
    MsWorkspace workspace = {0};
    MsProjectError err = {0};
    bool in_workspace = false;
    if (ms_workspace_find(&tmp, ms_strbuild_span(&manifest), &workspace, &in_workspace, &err) && in_workspace &&
        workspace.root.len > 0) {
      ms_cache_resolve_root(workspace.root, &root);
      ms_workspace_free(&workspace);
    } else {
      ms_cache_resolve_root(graph->project_root, &root);
    }
    ms_strbuild_free(&manifest);
    ms_arena_free(&tmp);
  } else {
    ms_cache_resolve_root(ms_span_of(NULL, 0), &root);
  }
  const MsSpan compiler_id = ms_cache_compiler_id(ms_span_of_text(MS_VERSION));
  ms_cache_open(out, ms_strbuild_span(&root), compiler_id, mode, ms_cache_max_bytes_from_env());
  ms_strbuild_free(&root);
}

static MsNames *input_names(MsCheckedInput *checked) {
  return checked->sources != NULL ? ms_sources_names(checked->sources) : &checked->names;
}

static void add_finding(MsArena *arena, FindingList *findings, MsSpan file, const char *phase, MsPos pos,
                        MsSpan message) {
  finding_list_push(findings, (Finding){.file = ms_arena_copy(arena, file), .phase = phase,
                                        .diag = {.pos = pos, .message = ms_arena_copy(arena, message)}});
}

/* A library project has no program to build. */
static void library_failure(MsArena *arena, const MsGraph *graph, FindingList *findings) {
  const MsPos pos = graph->manifest_position.line == 0 ? (MsPos){.line = 1, .column = 1} : graph->manifest_position;
  add_finding(arena, findings, graph->manifest_file, "resolution", pos,
              ms_span_of_text("library project has no executable entry; add entry = \"src/main.ms\" under [project] and "
                              "fn main() from that file, or use check, lint, or test for the library"));
}

static bool is_status_result(const MsTyTable *types, MsTy ty) {
  return ms_ty_is(types, ty, MS_BUILTIN_Result) && ms_ty_arg_count(types, ty) == 2 &&
         ms_ty_is(types, ms_ty_args(types, ty)[0], MS_BUILTIN_Nullable) &&
         ms_ty_is(types, ms_ty_args(types, ty)[1], MS_BUILTIN_Error) &&
         ms_ty_is(types, ms_ty_args(types, ms_ty_args(types, ty)[0])[0], MS_BUILTIN_Int);
}

static bool is_close_result(const MsTyTable *types, MsTy ty) {
  return ms_ty_is(types, ty, MS_BUILTIN_Result) && ms_ty_arg_count(types, ty) == 2 &&
         ms_ty_is(types, ms_ty_args(types, ty)[0], MS_BUILTIN_Void) &&
         ms_ty_is(types, ms_ty_args(types, ty)[1], MS_BUILTIN_Error);
}

static bool main_result_ok(const MsTyTable *types, MsTy result) {
  return result == MS_TY_NONE || ms_ty_is(types, result, MS_BUILTIN_Int) || ms_ty_is(types, result, MS_BUILTIN_Void) ||
         is_close_result(types, result) || is_status_result(types, result);
}

/* Why `main` is not a usable entry, or empty text when it is. */
static MsSpan main_problem(MsArena *arena, const MsCheckProgram *program, const MsSymbol *main, MsPos *pos) {
  const MsTyTable *types = &program->types;
  *pos = main->decl != NULL ? main->decl->pos : (MsPos){.line = 1, .column = 1};
  if (main->decl != NULL && main->decl->kind == MS_D_CONST) {
    return ms_span_of_text("main is a constant, so rename it and declare 'fn main() Void { ... }'");
  }
  if (main->kind != MS_SYMBOL_FN || (main->decl != NULL && main->decl->kind != MS_D_FN)) {
    return ms_span_of_text("main is declared as a type, so rename it and declare 'fn main() Void { ... }'");
  }
  if (main->var_count > 0) {
    return ms_span_of_text("main cannot be generic, so remove its type parameters");
  }
  if (main->ty != MS_TY_NONE && ms_ty_param_count(types, main->ty) > 0) {
    return ms_span_of_text("main takes no parameters, so remove them (read program arguments through the standard cli "
                           "module)");
  }
  const MsTy result = main->ty == MS_TY_NONE ? MS_TY_NONE : ms_ty_result(types, main->ty);
  if (main_result_ok(types, result)) {
    return (MsSpan){0};
  }
  MsStrBuild shown = ms_strbuild_new();
  ms_ty_show(&shown, program->names, types, result);
  const MsSpan text = ms_message_format(arena, "main returns %S, so return Void, Void! (an error prints and exits 1), "
                                               "Int?!, or an Int exit status",
                                        ms_strbuild_span(&shown), (MsSpan){0});
  ms_strbuild_free(&shown);
  return text;
}

/* The entry module must declare a usable `main`; with `declared_only`, a module that declares none is left alone
 * (`ms check` of a library). */
void ms_require_main(MsArena *arena, const MsCheckProgram *program, uint32_t entry, bool declared_only,
                     FindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[entry];
  const MsSpan file = ms_names_span(program->names, module->file);
  MsName name = 0;
  const MsSymbolId *found = ms_names_find(program->names, ms_span_of_text("main"), &name)
                                ? ms_scope_get(&module->scope, name)
                                : NULL;
  if (found == NULL && declared_only) {
    return;
  }
  MsPos pos = {.line = 1, .column = 1};
  MsSpan problem = ms_span_of_text("no main function is declared, so add 'fn main() Void { ... }'");
  if (found != NULL) {
    problem = main_problem(arena, program, &program->symbols.ptr[*found], &pos);
    if (problem.len == 0) {
      return;
    }
  }
  add_finding(arena, findings, file, "type", pos,
              ms_message_format(arena, "entry must declare fn main; %S", problem, (MsSpan){0}));
}

uint32_t ms_entry_module(const MsCheckProgram *program, const MsGraph *graph) {
  for (uint32_t i = 0; i < program->user_modules; i++) {
    if (ms_span_equal(ms_names_span(program->names, program->modules.ptr[i].file), graph->entry)) {
      return i;
    }
  }
  return program->user_modules > 0 ? program->user_modules - 1 : 0;
}

bool ms_checked_input_load_graph(MsArena *arena, MsCheckedInput *checked, MsSpan filename, MsInputTarget target,
                                 const MsLoadOptions *extra) {
  const bool report = ms_build_times_enabled();
  checked->load_start_ns = ms_clock_ns();
  int64_t mark = checked->load_start_ns;
  const struct MsStdCache *cache = checked->all_std ? NULL : checked->std_cache;
  if (checked->sources != NULL) {
    checked->names = (MsNames){0};
  } else if (cache != NULL) {
    ms_names_init_over(&checked->names, ms_std_cache_names(cache));
  } else {
    ms_names_init(&checked->names);
  }
  MsLoadOptions load = extra != NULL ? *extra : (MsLoadOptions){0};
  load.tests = load.tests || target == MS_INPUT_TESTS;
  load.partial = ms_parse_partial;
  load.sources = checked->sources;
  ms_project_load(arena, input_names(checked), filename, &load, &checked->graph);
  ms_build_time_step(report, "  load", &mark);
  const MsGraph *graph = &checked->graph;
  if (target == MS_INPUT_PROGRAM && graph->project_root.len > 0 && graph->library && graph->diagnostic_count == 0) {
    library_failure(arena, graph, &checked->findings);
    return false;
  }
  finding_add_graph(graph, &checked->findings);
  if (checked->findings.len > 0 && !(load.recover && graph->count > 0)) {
    return false;
  }
  return true;
}

bool ms_checked_input_finish_check(MsArena *arena, MsCheckedInput *checked, MsInputTarget target,
                                   const MsLoadOptions *extra) {
  const bool report = ms_build_times_enabled();
  int64_t total_mark = checked->load_start_ns;
  int64_t mark = ms_clock_ns();
  if (checked->graph.deferred_parse) {
    ms_project_finish_parse(arena, input_names(checked), &checked->graph);
    ms_build_time_step(report, "  parse", &mark);
    finding_add_graph(&checked->graph, &checked->findings);
    if (checked->findings.len > 0) {
      return false;
    }
  }
  const struct MsStdCache *cache = checked->all_std ? NULL : checked->std_cache;
  const MsGraph *graph = &checked->graph;
  const bool recover = extra != NULL && extra->recover;
  MsCache mod_cache;
  open_mod_cache(graph, checked->all_std || recover, &mod_cache);
  const MsCheckOptions check_options = {
      .lazy_std = !checked->all_std && !checked->eager_std,
      .all_std = checked->all_std,
      .cache = cache,
      .mod_cache = mod_cache.mode != MS_CACHE_OFF ? &mod_cache : NULL,
      .no_mod_cache = checked->all_std || recover,
      .defer_mod_prune = true,
      .mod_keep_keys = mod_cache.mode != MS_CACHE_OFF ? &checked->mod_keep_keys : NULL,
      .mod_any_stored = &checked->mod_any_stored,
  };
  ms_check_graph_with(&checked->program, input_names(checked), graph, &check_options);
  ms_build_time_step(report, "  check", &mark);
  const MsOwnCacheOptions own_options = {
      .cache = mod_cache.mode != MS_CACHE_OFF ? &mod_cache : NULL,
      .defer_prune = checked->defer_cache_prune,
      .keep_keys = mod_cache.mode != MS_CACHE_OFF ? &checked->mod_keep_keys : NULL,
      .any_stored = &checked->mod_any_stored,
  };
  ms_own_check_cached(&checked->program, &own_options);
  ms_cache_close(&mod_cache);
  ms_build_time_step(report, "  own", &mark);
  ms_build_time_step(report, "frontend", &total_mark);
  checked->checked = true;
  finding_add_check(&checked->program, input_names(checked), &checked->findings);
  checked->entry = ms_entry_module(&checked->program, graph);
  if (checked->findings.len == 0 && target == MS_INPUT_PROGRAM) {
    ms_require_main(arena, &checked->program, checked->entry, false, &checked->findings);
  }
  return checked->findings.len == 0;
}

bool ms_checked_input_load(MsArena *arena, MsCheckedInput *checked, MsSpan filename, MsInputTarget target) {
  const MsLoadOptions none = {0};
  return ms_checked_input_load_with(arena, checked, filename, target, &none);
}

bool ms_checked_input_load_with(MsArena *arena, MsCheckedInput *checked, MsSpan filename, MsInputTarget target,
                                const MsLoadOptions *extra) {
  return ms_checked_input_load_graph(arena, checked, filename, target, extra) &&
         ms_checked_input_finish_check(arena, checked, target, extra);
}

void ms_checked_input_test_names(MsArena *arena, const MsCheckedInput *checked, bool benches, MsSpanList *names) {
  const MsCheckProgram *program = &checked->program;
  for (uint32_t m = 0; m < program->user_modules; m++) {
    const MsModuleInfo *module = &program->modules.ptr[m];
    const MsSpan file = ms_names_span(program->names, module->file);
    for (uint32_t d = 0; d < module->tree->ndecls; d++) {
      const MsDecl *decl = module->tree->decls[d];
      if (decl->kind == MS_D_TEST && decl->u.test.bench == benches) {
        ms_span_list_push(names, ms_message_format(arena, "%S::%S", file, decl->u.test.name));
      }
    }
  }
}

int ms_checked_input_report(const MsCheckedInput *checked) {
  FindingList sorted = {0};
  for (size_t i = 0; i < checked->findings.len; i++) {
    finding_list_push(&sorted, checked->findings.ptr[i]);
  }
  MsStrBuild err = ms_strbuild_new();
  finding_terminal_text(&err, checked->graph.source_root, &sorted, false);
  const MsSpan text = ms_strbuild_span(&err);
  (void)fwrite(text.ptr, 1, text.len, stderr);
  ms_strbuild_free(&err);
  finding_list_free(&sorted);
  return 1;
}

MsSpan ms_checked_input_diagnostics_json(MsArena *arena, const MsCheckedInput *checked) {
  MsStrBuild out = ms_strbuild_new();
  for (size_t i = 0; i < checked->findings.len; i++) {
    ms_strbuild_append_text(&out, i == 0 ? "" : ",\n");
    ms_json_diag(&out, checked->findings.ptr[i].file, checked->findings.ptr[i].phase, &checked->findings.ptr[i].diag);
  }
  const MsSpan entries = ms_message_take_builder(arena, &out);
  return entries;
}

int ms_checked_input_report_json(const MsCheckedInput *checked) {
  MsArena arena = ms_arena_new();
  const MsSpan entries = ms_checked_input_diagnostics_json(&arena, checked);
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append_text(&out, "{\n  \"format\": 1,\n  \"diagnostics\": [");
  if (entries.len > 0) {
    ms_strbuild_append_byte(&out, '\n');
    ms_strbuild_append(&out, entries);
    ms_strbuild_append_text(&out, "\n  ]\n}\n");
  } else {
    ms_strbuild_append_text(&out, "]\n}\n");
  }
  const MsSpan text = ms_strbuild_span(&out);
  (void)fwrite(text.ptr, 1, text.len, stdout);
  ms_strbuild_free(&out);
  ms_arena_free(&arena);
  return 1;
}

void ms_checked_input_free(MsCheckedInput *checked) {
  finding_list_free(&checked->findings);
  ms_strbuild_free(&checked->mod_keep_keys);
  if (checked->checked) {
    ms_check_program_free(&checked->program);
  }
  ms_names_free(&checked->names);
}

MsSpan ms_checked_input_working_directory(MsArena *arena, const MsCheckedInput *checked, MsSpan filename) {
  MsSpan directory = checked->graph.project_root.len > 0 ? checked->graph.project_root : ms_path_parent(filename);
  if (directory.len == 0) {
    directory = ms_span_of_text(".");
  }
  return ms_arena_copy(arena, directory);
}

MsSpan ms_checked_input_source_root(MsArena *arena, const MsCheckedInput *checked, MsSpan input) {
  const MsSpan directory = ms_checked_input_working_directory(arena, checked, input);
  if (ms_path_is_absolute(directory)) {
    return directory;
  }
  MsString current = ms_string_empty();
  if (!ms_dir_current(&current)) {
    return directory;
  }
  const bool here = directory.len == 1 && directory.ptr[0] == '.';
  const MsSpan absolute = here ? ms_arena_copy(arena, ms_string_span(&current))
                               : ms_message_format(arena, "%S/%S", ms_string_span(&current), directory);
  ms_string_release(&current);
  return absolute;
}
