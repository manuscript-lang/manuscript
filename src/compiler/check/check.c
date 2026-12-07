/* compiler/check/check.c: the checker's entry point; runs the passes over a module graph in order. */
#include "compiler/check/fallthrough.h"
#include "compiler/check/message_fixes.h"
#include "compiler/check/order.h"
#include "compiler/check/body.h"
#include "compiler/check/constants.h"
#include "compiler/check/exports.h"
#include "compiler/check/methods.h"
#include "compiler/check/mutate.h"
#include "compiler/check/lazy_std.h"
#include "compiler/check/mod_cache.h"
#include "compiler/check/std_cache.h"
#include "compiler/check/names.h"
#include "compiler/check/returns.h"
#include "compiler/check/shadow.h"
#include "compiler/check/program.h"

static void check_graph(MsCheckProgram *program, MsNames *names, const MsGraph *graph, const MsCheckOptions *opts) {
  const bool lazy_std = opts->lazy_std;
  const bool all_std = opts->all_std;
  const MsStdCache *cache = opts->cache;
  ms_check_program_init(program, names);
  program->std_cache = cache;
  program->all_std = all_std;
  program->lazy_std = lazy_std;
  for (size_t index = 0; index < graph->count; index++) {
    const MsGraphModule *module = &graph->modules[index];
    const MsName file = ms_names_intern(names, module->name);
    const uint32_t added = ms_check_add_module(program, file, &module->syntax);
    program->modules.ptr[added].targets = module->targets;
    program->modules.ptr[added].source = module->source;
    program->modules.ptr[added].missing = module->missing;
    if (module->std_name.len != 0) {
      MsStrBuild id = ms_strbuild_new();
      ms_strbuild_append_text(&id, "@std/");
      ms_strbuild_append(&id, module->std_name);
      program->modules.ptr[added].id = ms_names_intern(names, ms_strbuild_span(&id));
      ms_strbuild_free(&id);
    }
    for (size_t p = 0; p < graph->package_count; p++) {
      const MsGraphPackage *pkg = &graph->packages[p];
      const bool prefix_match =
          pkg->prefix.len > 0 && ms_span_starts_with(module->name, pkg->prefix) &&
          (module->name.len == pkg->prefix.len || pkg->prefix.ptr[pkg->prefix.len - 1] == '/' ||
           module->name.ptr[pkg->prefix.len] == '/');
      if (!pkg->member && prefix_match) {
        program->modules.ptr[added].from_package = true;
        program->modules.ptr[added].package_effect_count = pkg->effect_count;
        if (pkg->effect_count > 0) {
          MsSpan *copy = MS_ARENA_NEW_ARRAY(&program->arena, MsSpan, pkg->effect_count);
          for (size_t e = 0; e < pkg->effect_count; e++) {
            copy[e] = ms_arena_copy(&program->arena, pkg->effects[e]);
          }
          program->modules.ptr[added].package_effects = copy;
        }
        break;
      }
    }
  }
  program->user_modules = (uint32_t)program->modules.len;
  ms_check_load_std(program);
  for (uint32_t index = 0; index < program->modules.len; index++) {
    ms_check_declare(program, index);
  }
  ms_check_index_prelude(program);
  for (uint32_t index = 0; index < program->modules.len; index++) {
    ms_check_bind_imports(program, index);
  }
  /* The standard modules may import each other, so each pass runs over all of them before the next. */
  for (uint32_t index = 0; index < program->modules.len; index++) {
    if (!ms_check_is_user_module(program, index)) {
      ms_check_type_variables(program, index);
    }
  }
  for (uint32_t index = 0; index < program->modules.len; index++) {
    if (!ms_check_is_user_module(program, index)) {
      ms_check_aliases(program, index);
    }
  }
  for (uint32_t index = 0; index < program->modules.len; index++) {
    if (!ms_check_is_user_module(program, index)) {
      ms_check_signatures(program, index);
    }
  }
  for (uint32_t index = 0; index < program->modules.len; index++) {
    if (!ms_check_is_user_module(program, index)) {
      ms_check_methods(program, index);
    }
  }
  for (uint32_t index = 0; index < program->user_modules; index++) {
    if (!ms_check_is_user_module(program, index)) {
      continue;
    }
    program->stage = MS_STAGE_IMPORTS;
    ms_check_report_imports(program, index, graph->modules[index].source);
    program->stage = MS_STAGE_DECLARATIONS;
    ms_check_type_variables(program, index);
    ms_check_aliases(program, index);
    ms_check_signatures(program, index);
    ms_check_methods(program, index);
    ms_check_constants(program, index);
    ms_check_exports(program, index);
    program->stage = MS_STAGE_SIDE;
    ms_check_mutation(program, index, graph->modules[index].source);
    ms_check_shadowing(program, index);
    const size_t before_names = program->diagnostics.len;
    ms_check_names(program, index);
    ms_check_defer(program, before_names);
    ms_check_returns(program, index);
    program->stage = MS_STAGE_DECLARATIONS;
  }
  program->stage = MS_STAGE_WALK;
  MsModCache mod_cache;
  ms_mod_cache_begin(&mod_cache, program, opts->mod_cache, opts->no_mod_cache);
  if (lazy_std) {
    ms_check_defer_std_bodies(program);
  }
  for (uint32_t index = 0; index < program->modules.len; index++) {
    if (index < program->user_modules && ms_mod_cache_try_load(&mod_cache, program, index)) {
      continue;
    }
    const size_t bindings_from = program->bindings.len;
    const size_t type_refs_from = program->type_refs.len;
    const size_t pending_bounds_from = program->pending_bounds.len;
    const size_t diags_from = program->diagnostics.len;
    const size_t ownership_from = program->ownership.len;
    ms_check_bodies(program, index, index < program->user_modules ? graph->modules[index].source : (MsSpan){0});
    if (index < program->user_modules) {
      ms_mod_cache_save(&mod_cache, program, index, bindings_from, type_refs_from, pending_bounds_from, diags_from,
                        ownership_from);
    }
  }
  ms_mod_cache_end(&mod_cache);
  if (lazy_std) {
    ms_check_restore_reached(program);
  }
  ms_check_release_rest(program);
  ms_check_flush_pending_bounds(program);
  program->stage = MS_STAGE_FINAL; /* found once every body was walked: listed after them */
  ms_check_finite_types(program);
  ms_check_finite_functions(program);
  program->stage = MS_STAGE_WALK;
  for (uint32_t index = 0; index < program->user_modules; index++) {
    if (!ms_check_is_user_module(program, index)) {
      continue;
    }
    const MsModule *tree = program->modules.ptr[index].tree;
    for (uint32_t at = 0; at < tree->ndecls; at++) {
      ms_check_fallthrough(program, index, tree->decls[at]);
    }
  }
  ms_check_order_diagnostics(program);
  ms_check_attach_message_fixes(program);
}

void ms_check_graph_with(MsCheckProgram *program, MsNames *names, const MsGraph *graph,
                         const MsCheckOptions *options) {
  const MsCheckOptions none = {0};
  const MsCheckOptions *opts = options != NULL ? options : &none;
  check_graph(program, names, graph, opts);
}
