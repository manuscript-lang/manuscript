/* cli/backend.c: lowering, the MIR passes, the optimiser and the emitter, in order, over one in-memory
 * module. */
#include "cli/backend.h"

#include "base/env.h"
#include "cli/cache_keys.h"
#include "compiler/emit/emit.h"
#include "compiler/emit_cl/cl_emit.h"
#include "compiler/emit_cl/cranelift_inproc.h"
#include "compiler/lower/lower.h"
#include "compiler/mir/mir_pipeline.h"
#include "compiler/mir/mir_print.h"
#include "compiler/opt/opt.h"

static bool lower_module(MsCheckProgram *program, uint32_t entry_module, bool tests, bool bench, MirModule *module,
                         MsStrBuild *why) {
  if (tests) {
    return bench ? ms_lower_benches(program, module, why) : ms_lower_tests(program, module, why);
  }
  return ms_lower_program(program, entry_module, module, why);
}

/* The passes from lowered MIR to a finished module; `glue` and `data` are the caller's to free. */
static bool run_passes(MirModule *module, const BackendOptions *options, MirGlue *glue, MirData *data,
                       MsStrBuild *why) {
  const MirPipelineOptions pipeline = {.verify = options->verify, .verify_final = options->verify_final, .checks = true,
                                       .count_ops = options->count_ops};
  if (!mir_pipeline_prepare(module, &pipeline, why)) {
    return false;
  }
  if ((options->optimize && !mir_optimize(module, options->compact, options->verify, why)) ||
      !mir_pipeline_finish(module, &pipeline, glue, why)) {
    return false;
  }
  mir_pipeline_backend(module, glue, data);
  return true;
}

static bool emit_cranelift_cached(MirModule *module, const MirData *data, const MirGlue *glue, BackendProgram *kept,
                                  const BackendOptions *options, MsStrBuild *why) {
  const ClOptions cl = {.export_all = true, .places = true, .tables = &kept->tables};
  MsCache *cache = options->cache;
  const bool use_cache = cache != NULL && cache->mode != MS_CACHE_OFF;
  MsSpan key_span = ms_span_of(NULL, 0);
  if (use_cache) {
    ms_cli_cl_module_key(ms_string_span(&cache->compiler_id), options->cranelift, emit_host_triple(),
                         module, data, glue, &cl, kept->cache_key);
    key_span = ms_span_of(kept->cache_key, MS_CACHE_KEY_LEN);
    if (cache->mode == MS_CACHE_ON) {
      MsStrBuild cached_path = ms_strbuild_new();
      if (ms_cache_lookup(cache, key_span, &cached_path)) {
        kept->cached_object = ms_strbuild_finish(&cached_path);
        kept->native = true;
        kept->cache_hit = true;
        return true;
      }
      ms_strbuild_free(&cached_path);
    }
  }
  kept->object = ms_strbuild_new();
  kept->native = cranelift_load(options->cranelift, why) && clx_emit_module(module, data, glue, &cl, &kept->object, why);
  if (!kept->native) {
    ms_strbuild_free(&kept->object);
    kept->object = ms_strbuild_new();
    return false;
  }
  if (use_cache && cache->mode == MS_CACHE_VERIFY) {
    if (!ms_cache_verify_bytes(cache, key_span, ms_strbuild_span(&kept->object), why)) {
      ms_strbuild_free(&kept->object);
      kept->object = ms_strbuild_new();
      kept->native = false;
      return false;
    }
  }
  if (use_cache && cache->writable) {
    MsStrBuild stored_path = ms_strbuild_new();
    if (ms_cache_store(cache, key_span, ms_strbuild_span(&kept->object), &stored_path)) {
      kept->cached_object = ms_strbuild_finish(&stored_path);
      kept->cache_stored = true;
    } else {
      ms_strbuild_free(&stored_path);
    }
  }
  return true;
}

/* With `kept`, the fault tables are wanted: the table info is read before the functions are renamed and every
 * instruction carries its source place; functions stay internal, so LLVM may specialize them. */
static bool emit_program(MirModule *module, const MirData *data, const MirGlue *glue, BackendProgram *kept,
                         const BackendOptions *options, MsStrBuild *ir, uint32_t *units, MsStrBuild *why) {
  if (kept != NULL) {
    mir_table_info(&kept->arena, module, &kept->tables);
  }
  mir_name_symbols(module);
  if (options->cranelift.len != 0 && kept != NULL && !kept->native) {
    /* Cranelift writes the whole object; a program it cannot lower is an error, never an LLVM build. */
    return emit_cranelift_cached(module, data, glue, kept, options, why);
  }
  const EmitOptions emit = {.places = kept != NULL,
                          .wide_leaves = options->wide_leaves, .wide_hide = options->wide_hide,
                          .poison_slots = options->poison_slots, .units = options->units,
                          .unit_bytes = options->unit_bytes};
  if (!emit_module(module, data, glue, &emit, ir, units, why)) {
    return false;
  }
  emit_entry_main(module, kept != NULL, ir);
  return true;
}

#define INTERNAL_PREFIX "internal compiler error: "

/* Says where to take a compiler bug. */
static void append_report_advice(MsStrBuild *why) {
  ms_strbuild_append_text(why, "\nThis is a bug in ms, not in your program. Please report it at "
                               "https://github.com/manuscript-lang/manuscript/issues with the code that triggers it.\n");
}

/* Runs the stages after lowering into a scratch buffer so a failure there is labelled as a compiler bug. */
static bool compile_stages(MirModule *module, const BackendOptions *options, MirGlue *glue, MirData *data,
                           BackendProgram *kept, MsStrBuild *ir, uint32_t *units, MsStrBuild *why) {
  MsStrBuild detail = ms_strbuild_new();
  bool ok = run_passes(module, options, glue, data, &detail) &&
            emit_program(module, data, glue, kept, options, ir, units, &detail);
  if (!ok) {
    ms_strbuild_append_text(why, INTERNAL_PREFIX);
    ms_strbuild_append(why, ms_strbuild_span(&detail));
    append_report_advice(why);
  }
  ms_strbuild_free(&detail);
  return ok;
}

static bool compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, MirModule *module,
                    BackendProgram *kept, MsStrBuild *ir, uint32_t *units, MsStrBuild *why) {
  MirGlue glue = {0};
  MirData data = {0};
  bool ok = lower_module(program, entry_module, options->tests, options->bench, module, why);
  if (!ok) {
    /* A lowering failure is a program error, unless the lowerer labelled it internal. */
    const MsSpan text = ms_strbuild_span(why);
    size_t at = 0;
    if (ms_span_find(text, ms_span_of_text(INTERNAL_PREFIX), &at)) {
      append_report_advice(why);
    }
  }
  ok = ok && compile_stages(module, options, &glue, &data, kept, ir, units, why);
  mir_data_free(&data);
  mir_glue_free(&glue);
  return ok;
}

bool ms_backend_mir(MsCheckProgram *program, uint32_t entry_module, bool optimize, bool tests, MsStrBuild *out,
                    MsStrBuild *why) {
  MirModule module;
  mir_module_init(&module);
  bool ok = lower_module(program, entry_module, tests, false, &module, why);
  MsString raw = ms_string_empty();
  if (ok && ms_env_get("MS_EMIT_RAW", &raw) && ms_string_span(&raw).len != 0) {
    mir_print_module(&module, out); /* what lowering made, before elaboration: its scope markers and unwind exits */
    ms_string_release(&raw);
    mir_module_free(&module);
    return true;
  }
  ms_string_release(&raw);
  const MirPipelineOptions pipeline = {.verify = true, .checks = true};
  ok = ok && mir_pipeline_prepare(&module, &pipeline, why);
  ok = ok && (!optimize || mir_optimize(&module, false, true, why));
  if (ok) {
    mir_print_module(&module, out);
  }
  mir_module_free(&module);
  return ok;
}

bool ms_backend_ir(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, MsStrBuild *ir,
                   MsStrBuild *why) {
  MirModule module;
  mir_module_init(&module);
  uint32_t units = 1;
  BackendOptions one = *options; /* `ir` is one builder */
  one.units = 1;
  const bool ok = compile(program, entry_module, &one, &module, NULL, ir, &units, why);
  mir_module_free(&module);
  return ok;
}

bool ms_backend_compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options,
                        MsStrBuild *ir, uint32_t *units, BackendProgram *out, MsStrBuild *why) {
  mir_module_init(&out->module);
  out->arena = ms_arena_new();
  out->tables = (MirTableInfo){0};
  out->object = ms_strbuild_new();
  out->cached_object = ms_string_empty();
  __builtin_memset(out->cache_key, 0, sizeof out->cache_key);
  out->native = false;
  out->cache_hit = false;
  out->cache_stored = false;
  *units = 1;
  return compile(program, entry_module, options, &out->module, out, ir, units, why);
}

void ms_backend_program_free(BackendProgram *program) {
  ms_strbuild_free(&program->object);
  ms_string_release(&program->cached_object);
  mir_module_free(&program->module);
  ms_arena_free(&program->arena);
}
