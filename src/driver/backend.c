/* driver/backend.c: object cache loop, lowering, MIR passes, CGU partitioning, and Cranelift/LLVM emission. */
#define _POSIX_C_SOURCE 200809L

#include "driver/driver_internal.h"

#include <stdatomic.h>
#include <uv.h>

#include "base/alloc.h"
#include "base/clock.h"
#include "base/env.h"
#include "base/file.h"
#include "base/parallel.h"
#include "base/path.h"
#include "base/progress.h"
#include "compiler/emit_cl/cranelift_inproc.h"
#include "compiler/llvm/llvm_inproc.h"
#include "compiler/lower/lower.h"
#include "compiler/mir/mir_pipeline.h"
#include "compiler/opt/opt.h"
#include "compiler/verify/verify.h"

/* ---- object cache loop (formerly objects.c) ---- */

static bool scratch_path(ObjectScratch *scratch, uint32_t unit_index, uint32_t count, MsStrBuild *path,
                         MsStrBuild *why) {
  if (ms_string_span(&scratch->dir).len == 0) {
    MsSpan parent = ms_path_parent(scratch->output);
    if (!ms_dir_make_temp(parent.len == 0 ? ms_span_of_text(".") : parent, ms_span_of_text(".ms-build-"),
                          &scratch->dir)) {
      ms_strbuild_append_text(why, "cannot make a scratch directory beside the output");
      return false;
    }
  }
  MsStrBuild name = ms_strbuild_new();
  if (count > 1)
    ms_strbuild_printf(&name, "cgu.%u.o", unit_index);
  else
    ms_strbuild_append_text(&name, "program.o");
  ms_path_append_joined(path, ms_string_span(&scratch->dir), ms_strbuild_span(&name));
  ms_strbuild_free(&name);
  return true;
}

void ms_objects_scratch_free(ObjectScratch *scratch) {
  if (ms_string_span(&scratch->dir).len != 0) ms_path_remove_tree(ms_string_span(&scratch->dir));
  ms_string_release(&scratch->dir);
  scratch->dir = ms_string_empty();
}

typedef struct ObjectLookup {
  const ObjectBackend *backend;
  const MsCache *cache;
  BackendUnit *units;
} ObjectLookup;

static void look_up_object(void *context, size_t worker, size_t unit_index) {
  const ObjectLookup *lookup = context;
  const ObjectBackend *backend = lookup->backend;
  BackendUnit *unit = &lookup->units[unit_index];
  if (unit->keyed) return;
  backend->key(backend->ctx, worker, (uint32_t)unit_index, unit->cache_key);
  unit->has_key = true;
  unit->cache_hit = lookup->cache->mode == MS_CACHE_ON &&
                    ms_cache_lookup(lookup->cache, ms_span_of(unit->cache_key, MS_CACHE_KEY_LEN), &unit->path);
}

typedef struct ObjectRound {
  const ObjectBackend *backend;
  ObjectStep *step;
  BackendUnit *units;
  const uint32_t *misses;
  MsStrBuild *diagnostics;
  bool *succeeded;
  uint32_t count;
  uint32_t cached;
  bool track_units;
  atomic_uint_fast32_t next;
  atomic_uint_fast32_t completed;
} ObjectRound;

static void run_round_worker(void *argument) {
  ObjectRound *round = argument;
  for (;;) {
    uint32_t miss_index = (uint32_t)atomic_fetch_add_explicit(&round->next, 1, memory_order_relaxed);
    if (miss_index >= round->count) return;
    uint32_t unit_index = round->misses[miss_index];
    const ObjectBackend *backend = round->backend;
    BackendUnit *unit = &round->units[unit_index];
    MsStrBuild *diagnostic = &round->diagnostics[miss_index];
    round->succeeded[miss_index] = round->step(backend->ctx, unit_index, unit, diagnostic);
    if (round->track_units) {
      uint32_t done = (uint32_t)atomic_fetch_add_explicit(&round->completed, 1, memory_order_relaxed) + 1;
      ms_progress_units("Compiling", done, round->count, round->cached);
    }
  }
}

static bool run_round(ObjectRound *round, MsStrBuild *why) {
  enum { THREAD_STACK_BYTES = 8 << 20 };
  unsigned cores = uv_available_parallelism();
  if (cores < 1) cores = 1;
  uint32_t workers = round->count < cores ? round->count : cores;
  atomic_store(&round->next, 0);
  atomic_store(&round->completed, 0);
  uv_thread_t *threads = workers > 1 ? ms_alloc((size_t)(workers - 1) * sizeof *threads) : NULL;
  bool *started = workers > 1 ? ms_alloc_zeroed((size_t)(workers - 1) * sizeof *started) : NULL;
  const uv_thread_options_t stack = {.flags = UV_THREAD_HAS_STACK_SIZE, .stack_size = THREAD_STACK_BYTES};
  for (uint32_t worker = 1; worker < workers; worker++)
    started[worker - 1] = uv_thread_create_ex(&threads[worker - 1], &stack, run_round_worker, round) == 0;
  run_round_worker(round);
  for (uint32_t worker = 1; worker < workers; worker++)
    if (started[worker - 1]) (void)uv_thread_join(&threads[worker - 1]);
  ms_free(started);
  ms_free(threads);
  /* Report the first failed unit in plan order, regardless of worker completion order. */
  for (uint32_t miss_index = 0; miss_index < round->count; miss_index++) {
    if (round->succeeded[miss_index]) continue;
    ms_strbuild_append(why, ms_strbuild_span(&round->diagnostics[miss_index]));
    return false;
  }
  return true;
}

static bool emit_missing_units(const ObjectBackend *backend, BackendUnit *units, const uint32_t *misses,
                               uint32_t miss_count, uint32_t cached, MsStrBuild *why) {
  ObjectRound round = {
      .backend = backend,
      .units = units,
      .misses = misses,
      .count = miss_count,
      .cached = cached,
      .diagnostics = ms_alloc((size_t)miss_count * sizeof *round.diagnostics),
      .succeeded = ms_alloc_zeroed((size_t)miss_count * sizeof *round.succeeded),
  };
  for (uint32_t index = 0; index < miss_count; index++) round.diagnostics[index] = ms_strbuild_new();
  /* Track live unit progress on the primary codegen step (step 1 for LLVM, step 0 for single-step Cranelift). */
  const size_t progress_step = backend->steps[1] != NULL ? 1 : 0;
  bool ok = true;
  /* Each step finishes for all misses before the next backend step starts. */
  for (size_t step = 0; ok && step < MS_COUNT_OF(backend->steps) && backend->steps[step] != NULL; step++) {
    round.step = backend->steps[step];
    round.track_units = step == progress_step;
    if (round.track_units) ms_progress_units("Compiling", 0, miss_count, cached);
    ok = run_round(&round, why);
  }
  for (uint32_t index = 0; index < miss_count; index++) ms_strbuild_free(&round.diagnostics[index]);
  ms_free(round.succeeded);
  ms_free(round.diagnostics);
  return ok;
}

static bool materialize_object(const ObjectBackend *backend, MsCache *cache, ObjectScratch *scratch, BackendUnit *unit,
                               uint32_t unit_index, uint32_t unit_count, MsStrBuild *why) {
  MsBytes file_contents = {0};
  MsSpan object_bytes = ms_strbuild_span(&unit->object);
  bool ok = true;
  bool can_cache = unit->has_key;
  if (can_cache && backend->writes_files) {
    can_cache = ms_file_read(ms_strbuild_span(&unit->path), &file_contents);
    object_bytes = ms_bytes_span(&file_contents);
    if (!can_cache && cache->mode == MS_CACHE_VERIFY) {
      ms_strbuild_append_text(why, "MS_CACHE=verify: cannot read freshly compiled object ");
      ms_strbuild_append(why, ms_strbuild_span(&unit->path));
      ok = false;
    }
  }
  if (can_cache) {
    MsSpan key = ms_span_of(unit->cache_key, MS_CACHE_KEY_LEN);
    ok = cache->mode != MS_CACHE_VERIFY || ms_cache_verify_bytes(cache, key, object_bytes, why);
    MsStrBuild stored_path = ms_strbuild_new();
    if (ok && cache->writable && ms_cache_store(cache, key, object_bytes, &stored_path)) {
      ms_strbuild_clear(&unit->path);
      ms_strbuild_append(&unit->path, ms_strbuild_span(&stored_path));
      ms_strbuild_clear(&unit->object);
      unit->cache_stored = true;
    }
    ms_strbuild_free(&stored_path);
  }
  ms_bytes_free(&file_contents);
  /* A file backend already has a path. An in-memory object needs a stored or scratch file for the linker. */
  if (ok && ms_strbuild_span(&unit->path).len == 0) {
    ok = scratch_path(scratch, unit_index, unit_count, &unit->path, why);
    if (ok && !ms_file_write(ms_strbuild_span(&unit->path), ms_strbuild_span(&unit->object))) {
      ms_strbuild_append_text(why, "cannot write the object file");
      ok = false;
    }
  }
  return ok;
}

bool ms_objects_make(const ObjectBackend *backend, MsCache *cache, ObjectScratch *scratch, BackendUnit *units,
                     uint32_t count, MsStrBuild *why) {
  if (cache != NULL && cache->mode != MS_CACHE_OFF) {
    ObjectLookup lookup = {backend, cache, units};
    (void)ms_parallel_for(count, 4, look_up_object, &lookup);
  }

  uint32_t *misses = ms_alloc((size_t)count * sizeof *misses);
  uint32_t miss_count = 0;
  for (uint32_t unit_index = 0; unit_index < count; unit_index++)
    if (!units[unit_index].cache_hit) misses[miss_count++] = unit_index;
  bool ok = miss_count == 0 || backend->begin(backend->ctx, why);
  /* File backends need destinations before emission. In-memory backends get paths when materialized. */
  for (uint32_t index = 0; ok && backend->writes_files && index < miss_count; index++) {
    uint32_t unit_index = misses[index];
    ok = scratch_path(scratch, unit_index, count, &units[unit_index].path, why);
  }
  if (ok && miss_count > 0) ok = emit_missing_units(backend, units, misses, miss_count, count - miss_count, why);
  for (uint32_t index = 0; ok && index < miss_count; index++) {
    uint32_t unit_index = misses[index];
    ok = materialize_object(backend, cache, scratch, &units[unit_index], unit_index, count, why);
  }
  ms_free(misses);
  return ok;
}

/* ---- lowering, MIR passes, and backend compilation ---- */

static bool lower_module(MsCheckProgram *program, uint32_t entry_module, bool tests, bool bench, MirModule *module, MsStrBuild *why) {
  return tests ? (bench ? ms_lower_benches(program, module, why) : ms_lower_tests(program, module, why))
               : ms_lower_program(program, entry_module, module, why);
}

bool ms_backend_passes(MirModule *module, const BackendOptions *options, MirData *data, MsStrBuild *why) {
  MirPipelineOptions p = {.verify = options->verify, .verify_final = options->verify_final, .checks = !options->unchecked,
                          .count_ops = options->count_ops, .profile = options->profile};
  module->inline_leaves = options->cranelift.len != 0;
  module->scalar_vectors = options->cranelift.len != 0;
  return mir_pipeline_prepare(module, &p, why) && (!options->optimize || mir_optimize(module, options->verify, why)) &&
         mir_pipeline_finish(module, &p, data, why);
}

#define INTERNAL_PREFIX "internal compiler error: "

static void append_report_advice(MsStrBuild *why) {
  ms_strbuild_append_text(why, "\nThis is a bug in ms, not in your program. Please report it at "
                               "https://github.com/manuscript-lang/manuscript/issues with the code that triggers it.\n");
}

void ms_backend_advise_if_internal(MsStrBuild *why) {
  size_t at = 0;
  if (ms_span_find(ms_strbuild_span(why), ms_span_of_text(INTERNAL_PREFIX), &at)) append_report_advice(why);
}

bool ms_backend_internal_unless(bool ok, MsStrBuild *detail, MsStrBuild *why) {
  if (!ok) { ms_strbuild_append_text(why, INTERNAL_PREFIX); ms_strbuild_append(why, ms_strbuild_span(detail)); append_report_advice(why); }
  ms_strbuild_free(detail);
  return ok;
}

void ms_backend_units_new(BackendProgram *out, uint32_t count) {
  out->units = ms_alloc_zeroed((size_t)count * sizeof *out->units);
  out->nunits = count;
  for (uint32_t u = 0; u < count; u++) {
    out->units[u].ir = ms_strbuild_new(); out->units[u].object = ms_strbuild_new(); out->units[u].path = ms_strbuild_new();
  }
}

typedef struct PlanBuild {
  const MirModule *module;
  const MirData *data;
  const MirCguPlan *plan;
  const BackendOptions *options;
  ClOptions cl;
  EmitOptions emit;
  MsSpan *table_symbols;
  ObjectCode *codes;
  bool llvm;
  MsSpan compiler_id, backend_id, triple, module_src;
  uint8_t *purity;
  MsCanonKeyScratch scratch[MS_PARALLEL_MAX_WORKERS];
} PlanBuild;

static PlanBuild *plan_build_new(MirModule *module, const MirData *data, BackendProgram *kept,
                                 const BackendOptions *options, bool single_unit, bool llvm, const MsCache *cache) {
  mir_cgu_plan_build(module, data, &kept->tables, single_unit, llvm, &kept->plan);
  uint32_t unit_count = kept->plan.ncgus;
  ms_backend_units_new(kept, unit_count + (kept->plan.multi ? 1u : 0u));
  /* BackendProgram owns the plan and units. PlanBuild borrows them for emission. */
  PlanBuild *build = ms_alloc_zeroed(sizeof *build);
  build->module = module;
  build->data = data;
  build->plan = &kept->plan;
  build->options = options;
  build->llvm = llvm;
  build->table_symbols = ms_alloc((size_t)unit_count * sizeof *build->table_symbols);
  for (uint32_t unit_index = 0; unit_index < unit_count; unit_index++)
    build->table_symbols[unit_index] = kept->plan.cgus[unit_index].table_symbol;
  if (cache != NULL) {
    build->compiler_id = ms_string_span(&cache->compiler_id);
    build->backend_id = ms_cli_backend_binary_id(!llvm, llvm ? options->llvm : options->cranelift);
    build->triple = emit_host_triple();
  }
  return build;
}

static void plan_build_free(PlanBuild *build) {
  for (size_t worker = 0; worker < MS_PARALLEL_MAX_WORKERS; worker++)
    ms_cli_canon_scratch_free(&build->scratch[worker]);
  ms_free(build->purity);
  ms_free(build->codes);
  ms_free(build->table_symbols);
  ms_free(build);
}

static void plan_key(void *ctx, size_t worker, uint32_t u, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  PlanBuild *b = ctx;
  if (u == b->plan->ncgus)
    ms_cli_tables_set_key(b->compiler_id, b->backend_id, b->triple, b->llvm ? "llvm" : "cl", b->table_symbols, u, out_key);
  else if (b->llvm)
    ms_cli_llvm_mir_cgu_key(b->compiler_id, b->backend_id, b->triple, b->module, b->data, &b->plan->cgus[u], b->plan->multi,
                            &b->emit, b->options->llvm_vectorize, b->options->cpu, b->options->features, b->purity,
                            b->module_src, &b->scratch[worker], out_key);
  else
    ms_cli_cl_cgu_key(b->compiler_id, b->backend_id, b->triple, b->module, b->data, &b->plan->cgus[u], b->plan->multi,
                      &b->cl, &b->scratch[worker], out_key);
}

static bool cl_begin(void *ctx, MsStrBuild *why) {
  MsStrBuild d = ms_strbuild_new();
  return ms_backend_internal_unless(cranelift_load(((const PlanBuild *)ctx)->options->cranelift, &d), &d, why);
}

static bool cl_emit(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  MsStrBuild d = ms_strbuild_new();
  bool ok = u == b->plan->ncgus ? clx_emit_tables_set(b->table_symbols, u, &unit->object, &d)
                                : clx_emit_cgu(b->module, b->data, &b->plan->cgus[u], b->plan->multi, &b->cl, &unit->object, &d);
  return ms_backend_internal_unless(ok, &d, why);
}

static bool llvm_begin(void *ctx, MsStrBuild *why) {
  MsStrBuild d = ms_strbuild_new();
  bool ok = llvm_load(((const PlanBuild *)ctx)->options->llvm, &d);
  if (!ok) { ms_strbuild_append_text(why, "cannot load the LLVM library (MS_LLVM names it): "); ms_strbuild_append(why, ms_strbuild_span(&d)); }
  ms_strbuild_free(&d);
  return ok;
}

static ObjectOptions llvm_obj_opts(const PlanBuild *b, uint32_t u) {
  const MirCgu *cgu = &b->plan->cgus[u];
  return (ObjectOptions){.llvm = b->options->llvm, .speed = true, .vectorize = b->options->llvm_vectorize,
                         .cpu = b->options->cpu, .features = b->options->features, .module = b->module, .cgu = cgu, .tables = &cgu->tables};
}

static bool llvm_ir(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  if (u == b->plan->ncgus) return true;
  MsStrBuild d = ms_strbuild_new();
  return ms_backend_internal_unless(emit_cgu(b->module, b->data, &b->plan->cgus[u], b->plan->multi, &b->emit, &unit->ir, &d), &d, why);
}

static bool llvm_generate(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  if (u == b->plan->ncgus) return true;
  ObjectOptions obj = llvm_obj_opts(b, u);
  return link_generate(&obj, ms_strbuild_span(&unit->ir), ms_strbuild_span(&unit->path), &b->codes[u], why);
}

static bool llvm_finish(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  if (u == b->plan->ncgus) return true;
  ObjectOptions obj = llvm_obj_opts(b, u);
  return link_finish(&obj, ms_strbuild_span(&unit->path), &b->codes[u], why);
}

static bool llvm_tables(void *ctx, uint32_t u, BackendUnit *unit, MsStrBuild *why) {
  const PlanBuild *b = ctx;
  return u != b->plan->ncgus || link_emit_tables_set(b->options->llvm, b->table_symbols, u, ms_strbuild_span(&unit->path), why);
}

static bool emit_objects(MirModule *module, const MirData *data, BackendProgram *kept, const BackendOptions *options,
                         MsStrBuild *why) {
  bool use_llvm = options->cranelift.len == 0;
  EmitOptions emit_options = {.places = true, .units = options->units, .unit_bytes = options->unit_bytes};
  MsCache *cache =
      options->cache != NULL && options->cache->mode != MS_CACHE_OFF && (!use_llvm || options->llvm.len != 0)
          ? options->cache
          : NULL;
  bool single_unit = use_llvm ? !emit_should_split_llvm(module, &emit_options) : options->units == 1;
  PlanBuild *build = plan_build_new(module, data, kept, options, single_unit, use_llvm, cache);
  if (use_llvm) {
    build->emit = emit_options;
    build->codes = ms_alloc_zeroed((size_t)kept->nunits * sizeof *build->codes);
    if (cache != NULL) {
      build->module_src = kept->plan.multi ? (MsSpan){0} : emit_module_source_name(module);
      build->purity = ms_alloc((module->funcs.len + 1) * sizeof *build->purity);
      emit_compute_purity(module, build->purity);
    }
  } else {
    build->cl =
        (ClOptions){.export_all = true, .places = true, .threads = options->cl_threads, .tables = &kept->tables};
  }
  const ObjectBackend backend =
      use_llvm ? (ObjectBackend){.ctx = build,
                                 .key = plan_key,
                                 .begin = llvm_begin,
                                 .steps = {llvm_ir, llvm_generate, llvm_finish, llvm_tables},
                                 .writes_files = true}
               : (ObjectBackend){.ctx = build, .key = plan_key, .begin = cl_begin, .steps = {cl_emit}};
  bool ok = ms_objects_make(&backend, cache, &kept->scratch, kept->units, kept->nunits, why);
  /* Release LLVM's per-unit products before freeing the array that owns them. */
  if (use_llvm)
    for (uint32_t unit_index = 0; unit_index < kept->nunits; unit_index++) link_discard(&build->codes[unit_index]);
  plan_build_free(build);
  return ok;
}

static bool compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, MirModule *module,
                    BackendProgram *kept, MsStrBuild *single_ir, MsStrBuild *why) {
  bool report = ms_build_times_enabled(); int64_t mark = ms_clock_ns();
  MirData data = {0};
  ms_progress_phase("Lowering");
  bool ok = lower_module(program, entry_module, options->tests, options->bench, module, why);
  ms_build_time_step(report, "  lower", &mark);
  if (!ok) {
    ms_backend_advise_if_internal(why);
  } else {
    MsStrBuild d = ms_strbuild_new();
    ms_progress_phase("Optimizing");
    ok = ms_backend_passes(module, options, &data, &d);
    ms_build_time_step(report, "  opt", &mark);
    if (ok) {
      mir_name_symbols(module);
      if (kept != NULL) mir_table_info(&kept->arena, module, &kept->tables);
      mir_data_name_symbols(module, &data);
      if (kept == NULL) {
        EmitOptions e = {.places = false, .units = 1};
        ok = emit_module(module, &data, &e, single_ir, &d);
        if (ok) emit_entry_main(module, false, single_ir);
      }
    }
    ok = ms_backend_internal_unless(ok, &d, why);
  }
  if (ok && kept != NULL) ok = emit_objects(module, &data, kept, options, why);
  if (ok) ms_build_time_step(report, "  emit", &mark);
  mir_data_free(&data);
  return ok;
}

bool ms_backend_mir(MsCheckProgram *program, uint32_t entry_module, bool optimize, bool tests, MsStrBuild *out, MsStrBuild *why) {
  MirModule module;
  mir_module_init(&module);
  bool ok = lower_module(program, entry_module, tests, false, &module, why);
  MsString raw = ms_string_empty();
  bool emit_raw = ok && ms_env_get("MS_EMIT_RAW", &raw) && ms_string_span(&raw).len != 0;
  ms_string_release(&raw);
  if (!emit_raw) {
    MirPipelineOptions p = {.verify = true, .checks = true};
    ok = ok && mir_pipeline_prepare(&module, &p, why) && (!optimize || mir_optimize(&module, true, why));
  }
  if (ok) mir_print_module(&module, out);
  mir_module_free(&module);
  return ok;
}

static bool divisor_constant_safe(const MirFunc *func, const MirInst *inst) {
  MirOp k = mir_key(inst);
  if (k != MOP_UDivChk && k != MOP_URemChk && k != MOP_SDivChk && k != MOP_SRemChk) return false;
  bool is_signed = k == MOP_SDivChk || k == MOP_SRemChk;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *def = &insts->ptr[i];
      if (inst->nargs < 2 || def->res != inst->args[1] || !mir_const_int(def)) continue;
      return def->imm.i != 0 && (!is_signed || def->imm.i != -1);
    }
  }
  return false;
}

static bool fault_site_line(const MirModule *m, MirLoc loc, MsSpan fname, const char *what, MsSpan only, MsStrBuild *out) {
  if (mir_loc_none(loc) || loc.file >= m->files.len) return false;
  MsSpan file = m->files.ptr[loc.file];
  size_t at = 0;
  if (only.len != 0 && !ms_span_find(file, only, &at)) return false;
  ms_strbuild_printf(out, "%.*s:%u: %.*s: %s%s\n", (int)file.len, file.ptr, loc.line, (int)fname.len, fname.ptr, what, what[0] == 'f' ? "" : " not proved");
  return true;
}

bool ms_backend_faults(MsCheckProgram *program, uint32_t entry_module, bool tests, MsSpan only, MsStrBuild *out, MsStrBuild *why) {
  MirModule module;
  mir_module_init(&module);
  MirPipelineOptions p = {.verify = true, .checks = true};
  bool ok = lower_module(program, entry_module, tests, false, &module, why) &&
            mir_pipeline_prepare(&module, &p, why) && mir_optimize(&module, true, why);
  uint32_t unproved = 0, clean = 0;
  for (size_t f = 0; ok && f < module.funcs.len; f++) {
    const MirFunc *fn = &module.funcs.ptr[f];
    if (fn->glue) continue;
    MsSpan fname = ms_names_span(&module.names, fn->name);
    uint32_t sites = 0;
    for (size_t b = 0; b < fn->blocks.len; b++) {
      const MirBlockData *blk = &fn->blocks.ptr[b];
      for (size_t i = 0; i < blk->insts.len; i++) {
        const MirInst *inst = &blk->insts.ptr[i];
        if (mir_op_has_fault_site(inst->op) && !divisor_constant_safe(fn, inst)) {
          const char *what = inst->op == MOP_Chk ? (inst->imm.a == MIC_BOUNDS ? "bounds.chk" : inst->imm.a == MIC_NARROW ? "narrow.chk" : "ibin.chk")
                                                 : mir_op_info[inst->op].name;
          sites += fault_site_line(&module, inst->loc, fname, what, only, out) ? 1u : 0u;
        }
      }
      if (blk->term.kind == MT_FAULT) sites += fault_site_line(&module, blk->term_loc, fname, "fault reachable", only, out) ? 1u : 0u;
    }
    unproved += sites;
    size_t at = 0;
    bool in_scope = only.len == 0 || (fn->loc.file < module.files.len && ms_span_find(module.files.ptr[fn->loc.file], only, &at));
    clean += sites == 0 && in_scope ? 1 : 0;
  }
  if (ok) ms_strbuild_printf(out, "%u unproved fault sites; %u functions with none\n", unproved, clean);
  mir_module_free(&module);
  return ok;
}

bool ms_backend_lean(MsCheckProgram *program, uint32_t entry_module, MsSpan only, MsStrBuild *out, MsStrBuild *why) {
  return ms_verify_emit_lean(program, entry_module, only, out, why);
}

bool ms_backend_ir(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, MsStrBuild *ir, MsStrBuild *why) {
  MirModule module;
  mir_module_init(&module);
  BackendOptions one = *options;
  one.units = 1;
  bool ok = compile(program, entry_module, &one, &module, NULL, ir, why);
  mir_module_free(&module);
  return ok;
}

bool ms_backend_compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, BackendProgram *out, MsStrBuild *why) {
  *out = (BackendProgram){.arena = ms_arena_new(), .scratch = {.output = options->output, .dir = ms_string_empty()}};
  mir_module_init(&out->module);
  return compile(program, entry_module, options, &out->module, out, NULL, why);
}

void ms_backend_program_free(BackendProgram *program) {
  for (uint32_t u = 0; u < program->nunits; u++) {
    ms_strbuild_free(&program->units[u].ir); ms_strbuild_free(&program->units[u].object); ms_strbuild_free(&program->units[u].path);
  }
  ms_free(program->units); program->units = NULL; program->nunits = 0;
  if (program->plan.cgus != NULL) mir_cgu_plan_free(&program->plan);
  mir_module_free(&program->module);
  ms_arena_free(&program->arena);
  ms_objects_scratch_free(&program->scratch);
}

/* ---- canonicalized CGU cache keys (formerly cache_keys.c) ---- */

static void hash_name(MsSha256 *ctx, const MsNames *names, MsName name) { hash_span(ctx, ms_names_span(names, name)); }

typedef struct CachedBinaryId { MsString path; uint8_t id[MS_CACHE_ID_LEN]; bool valid; } CachedBinaryId;
static CachedBinaryId llvm_id_cache = {0}, cl_id_cache = {0};

MsSpan ms_cli_backend_binary_id(bool is_cranelift, MsSpan path) {
  CachedBinaryId *slot = is_cranelift ? &cl_id_cache : &llvm_id_cache;
  if (slot->valid && ms_span_equal(ms_string_span(&slot->path), path)) return ms_span_of(slot->id, MS_CACHE_ID_LEN);
  uint8_t id[MS_CACHE_ID_LEN];
  if (!ms_cache_binary_id(path, id)) {
    uint8_t full[MS_SHA256_HEX_LEN];
    ms_sha256_hex(path, full);
    __builtin_memcpy(id, full, MS_CACHE_ID_LEN);
  }
  ms_string_release(&slot->path);
  slot->path = ms_string_from_span(path);
  __builtin_memcpy(slot->id, id, MS_CACHE_ID_LEN);
  slot->valid = true;
  return ms_span_of(slot->id, MS_CACHE_ID_LEN);
}

void ms_cli_canon_scratch_free(MsCanonKeyScratch *sc) {
  for (int k = 0; k < MS_CANON_KINDS; k++) { ms_free(sc->stamp[k]); ms_free(sc->local[k]); }
  *sc = (MsCanonKeyScratch){0};
}

static void canon_scratch_ensure(MsCanonKeyScratch *sc, const MirModule *m) {
  if (sc->ready) return;
  size_t counts[MS_CANON_KINDS] = {m->types.kinds.len, m->type_defs.len, m->alts.len, m->ifaces.len};
  for (int k = 0; k < MS_CANON_KINDS; k++) {
    sc->stamp[k] = ms_alloc_zeroed((counts[k] + 1) * sizeof *sc->stamp[k]);
    sc->local[k] = ms_alloc((counts[k] + 1) * sizeof *sc->local[k]);
  }
  sc->ready = true;
}

static uint32_t local_file(const MirModule *m, const MirCgu *cgu, uint32_t file) {
  return file < m->files.len ? cgu->file_map[file] : MIR_NONE;
}

static void hash_cgu_loc(MsSha256 *ctx, const MirModule *m, const MirCgu *cgu, MirLoc loc) {
  hash_u32(ctx, local_file(m, cgu, loc.file)); hash_u32(ctx, loc.line); hash_u32(ctx, loc.col); hash_u32(ctx, loc.scope);
}

static void hash_cgu_table_inputs(MsSha256 *ctx, const MirModule *m, const MirCgu *cgu) {
  const MirTableInfo *t = &cgu->tables;
  hash_u32(ctx, cgu->nfiles);
  for (uint32_t i = 0; i < cgu->nfiles; i++) hash_span(ctx, cgu->files[i]);
  hash_u32(ctx, cgu->nfuncs);
  for (uint32_t li = 0; li < cgu->nfuncs; li++) {
    const MirFunc *fn = &m->funcs.ptr[cgu->funcs[li]];
    hash_name(ctx, &m->names, fn->name); hash_u32(ctx, local_file(m, cgu, fn->loc.file));
    hash_u32(ctx, fn->loc.line); hash_span(ctx, t->display[li]);
  }
  hash_u32(ctx, t->nscopes);
  for (uint32_t i = 0; i < t->nscopes; i++) {
    hash_name(ctx, &m->names, t->scopes[i].name); hash_u32(ctx, t->scopes[i].file);
    hash_u32(ctx, t->scopes[i].parent); hash_u32(ctx, t->scopes[i].call_line);
  }
}

void ms_cli_tables_set_key(MsSpan compiler_id, MsSpan backend_id, MsSpan triple, const char *backend_tag,
                           const MsSpan *table_symbols, uint32_t count, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-tables-set-v1"); hash_text(&ctx, backend_tag);
  hash_span(&ctx, compiler_id); hash_span(&ctx, backend_id); hash_span(&ctx, triple);
  hash_u32(&ctx, count);
  for (uint32_t i = 0; i < count; i++) hash_span(&ctx, table_symbols[i]);
  finish_key(&ctx, out_key);
}

typedef struct CanonHash {
  MsSha256 *ctx;
  const MirModule *module;
  const MirData *data;
  const MirCgu *cgu;
  bool multi;
  MsCanonKeyScratch *sc;
  uint32_t gen, next[MS_CANON_KINDS];
} CanonHash;

static bool canon_first(CanonHash *h, int kind, uint32_t id, size_t count) {
  bool seen = id < count && h->sc->stamp[kind][id] == h->gen;
  if (id >= count || seen) { hash_u8(h->ctx, seen ? 1 : 0); hash_u32(h->ctx, seen ? h->sc->local[kind][id] : id); return false; }
  h->sc->stamp[kind][id] = h->gen; h->sc->local[kind][id] = h->next[kind]++; hash_u8(h->ctx, 2);
  return true;
}

static void hash_ty_canon(CanonHash *h, MirTy ty);

static void hash_func_id_canon(CanonHash *h, uint32_t id) {
  if (id < h->module->funcs.len) { hash_u8(h->ctx, 1); hash_name(h->ctx, &h->module->names, h->module->funcs.ptr[id].name); }
  else { hash_u8(h->ctx, 0); hash_u32(h->ctx, id); }
}

static void hash_data_sym_id_canon(CanonHash *h, uint32_t id) {
  if (id < h->data->syms.len) { hash_u8(h->ctx, 1); hash_span(h->ctx, h->data->syms.ptr[id].name); }
  else { hash_u8(h->ctx, 0); hash_u32(h->ctx, id); }
}

static void hash_mir_ref_canon(CanonHash *h, MirRef ref) {
  hash_u32(h->ctx, (uint32_t)ref.kind);
  if (ref.kind == MREF_DATA) hash_data_sym_id_canon(h, ref.index);
  else if (ref.kind == MREF_FUNC) hash_func_id_canon(h, ref.index);
  else hash_span(h->ctx, ref.runtime);
}

static void hash_fields_canon(CanonHash *h, const MirField *f, uint32_t n) {
  hash_u32(h->ctx, n);
  for (uint32_t i = 0; i < n; i++) { hash_name(h->ctx, &h->module->names, f[i].name); hash_ty_canon(h, f[i].ty); hash_bool(h->ctx, f[i].borrowed); }
}

static void hash_type_def_canon(CanonHash *h, uint32_t id) {
  if (!canon_first(h, MS_CANON_TYPE_DEF, id, h->module->type_defs.len)) return;
  const MirTypeDef *td = &h->module->type_defs.ptr[id];
  hash_name(h->ctx, &h->module->names, td->name);
  hash_bool(h->ctx, td->opaque); hash_bool(h->ctx, td->native); hash_bool(h->ctx, td->bytes);
  hash_bool(h->ctx, td->decimal); hash_bool(h->ctx, td->ip); hash_bool(h->ctx, td->cidr); hash_bool(h->ctx, td->c_struct); hash_bool(h->ctx, td->c_packed); hash_bool(h->ctx, td->c_union); hash_bool(h->ctx, td->c_array);
  hash_bool(h->ctx, td->seq_elem1 != 0); if (td->seq_elem1 != 0) hash_ty_canon(h, td->seq_elem1 - 1);
  hash_bool(h->ctx, td->map_key1 != 0); if (td->map_key1 != 0) hash_ty_canon(h, td->map_key1 - 1);
  hash_bool(h->ctx, td->map_val1 != 0); if (td->map_val1 != 0) hash_ty_canon(h, td->map_val1 - 1);
  hash_fields_canon(h, td->fields, td->nfields);
  hash_fields_canon(h, td->union_members, td->nunion_members);
}

static void hash_alt_def_canon(CanonHash *h, uint32_t id) {
  if (!canon_first(h, MS_CANON_ALT, id, h->module->alts.len)) return;
  const MirAltDef *alt = &h->module->alts.ptr[id];
  hash_name(h->ctx, &h->module->names, alt->name); hash_u8(h->ctx, alt->std);
  hash_u64(h->ctx, alt->borrowed); hash_bool(h->ctx, alt->opaque); hash_u32(h->ctx, alt->ncases);
  for (uint32_t j = 0; j < alt->ncases; j++) {
    hash_name(h->ctx, &h->module->names, alt->cases[j].name);
    hash_fields_canon(h, alt->cases[j].fields, alt->cases[j].nfields);
  }
}

static void hash_iface_def_canon(CanonHash *h, uint32_t id) {
  if (!canon_first(h, MS_CANON_IFACE, id, h->module->ifaces.len)) return;
  const MirIfaceDef *iface = &h->module->ifaces.ptr[id];
  hash_name(h->ctx, &h->module->names, iface->name); hash_u8(h->ctx, iface->std); hash_u32(h->ctx, iface->nmethods);
  for (uint32_t j = 0; j < iface->nmethods; j++) {
    const MirMethodSig *sig = &iface->methods[j];
    hash_name(h->ctx, &h->module->names, sig->name); hash_u64(h->ctx, sig->owned);
    hash_bool(h->ctx, sig->consumes); hash_bool(h->ctx, sig->ret_borrowed);
    hash_ty_canon(h, sig->ret); hash_u32(h->ctx, sig->nparams);
    for (uint32_t k = 0; k < sig->nparams; k++) hash_ty_canon(h, sig->params[k]);
  }
}

static void hash_ty_canon(CanonHash *h, MirTy ty) {
  hash_u32(h->ctx, mir_ty_scope(ty));
  MirTy base = mir_ty_unscoped(ty);
  if (!canon_first(h, MS_CANON_TY, base, h->module->types.kinds.len)) return;
  const MirTyData *td = h->module->types.kinds.ptr[base];
  hash_u8(h->ctx, td->kind); hash_u8(h->ctx, td->obj_class); hash_bool(h->ctx, td->ret_borrowed);
  hash_name(h->ctx, &h->module->names, td->name); hash_u64(h->ctx, td->owned);
  switch ((MirTyKind)td->kind) {
  case MK_TYPE: hash_type_def_canon(h, td->id); break;
  case MK_ALTERNATIVE: hash_alt_def_canon(h, td->id); break;
  case MK_IFACE: hash_iface_def_canon(h, td->id); break;
  case MK_REF: hash_ty_canon(h, td->elem); break;
  case MK_ARRAY: case MK_VEC: hash_ty_canon(h, td->elem); hash_u32(h->ctx, td->id); break;
  case MK_FN: hash_ty_canon(h, td->elem); hash_u32(h->ctx, td->nargs); for (uint32_t j = 0; j < td->nargs; j++) hash_ty_canon(h, td->args[j]); break;
  case MK_OBJ: hash_u32(h->ctx, td->nargs); for (uint32_t j = 0; j < td->nargs; j++) hash_ty_canon(h, td->args[j]); break;
  default: break;
  }
}

static void hash_extern_fields(CanonHash *h, const MirExtern *ext) {
  hash_name(h->ctx, &h->module->names, ext->name); hash_ty_canon(h, ext->ret);
  /* The optimizer consumes fresh before this point. Only its resulting MIR reaches either emitter. */
  hash_bool(h->ctx, ext->noreturn); hash_bool(h->ctx, ext->pure);
  hash_bool(h->ctx, ext->leaf); hash_bool(h->ctx, ext->reads); hash_bool(h->ctx, ext->views);
  hash_bool(h->ctx, ext->variadic); hash_u32(h->ctx, ext->nfixed); hash_bool(h->ctx, ext->indirect);
  hash_bool(h->ctx, ext->c_abi); hash_u8(h->ctx, ext->role); hash_u32(h->ctx, ext->nparams);
  for (uint32_t j = 0; j < ext->nparams; j++) { hash_ty_canon(h, ext->params[j].ty); hash_u8(h->ctx, ext->params[j].mode); }
}

static void hash_extern_canon(CanonHash *h, uint32_t ext_id) {
  if (ext_id >= h->module->externs.len) { hash_u8(h->ctx, 0); hash_u32(h->ctx, ext_id); return; }
  hash_u8(h->ctx, 1);
  hash_extern_fields(h, &h->module->externs.ptr[ext_id]);
  uint32_t resolved = ext_id;
  MsName target = h->module->externs.ptr[ext_id].name;
  if (h->multi) {
    for (uint32_t i = 0; i < h->cgu->nref_externs && h->cgu->ref_externs[i] != ext_id; i++) {
      if (h->module->externs.ptr[h->cgu->ref_externs[i]].name == target) { resolved = h->cgu->ref_externs[i]; break; }
    }
  } else {
    for (uint32_t e = 0; e < ext_id; e++) if (h->module->externs.ptr[e].name == target) { resolved = e; break; }
  }
  hash_bool(h->ctx, resolved != ext_id);
  if (resolved != ext_id) hash_extern_fields(h, &h->module->externs.ptr[resolved]);
}

static void hash_target(MsSha256 *ctx, const MirTarget *t) {
  hash_u32(ctx, t->block); hash_u32(ctx, t->nargs);
  for (uint32_t i = 0; i < t->nargs; i++) hash_u32(ctx, t->args[i]);
}

static void hash_inst_canon(CanonHash *h, const MirInst *inst) {
  hash_u8(h->ctx, inst->op); hash_u32(h->ctx, inst->res);
  hash_cgu_loc(h->ctx, h->module, h->cgu, inst->loc);
  hash_u8(h->ctx, inst->imm.tag); hash_u32(h->ctx, inst->nargs);
  for (uint32_t j = 0; j < inst->nargs; j++) hash_u32(h->ctx, inst->args[j]);
  switch ((MirOp)inst->op) {
  case MOP_Const:
    if (mir_lit_str(inst)) {
      uint32_t id = inst->imm.a;
      hash_span(h->ctx, ms_names_span(&h->module->strings, id));
      if (id < h->data->strings.len) hash_data_sym_id_canon(h, h->data->strings.ptr[id]);
      return;
    }
    if (mir_lit_view(inst)) {
      uint32_t id = (uint32_t)inst->imm.i;
      hash_u32(h->ctx, 2);
      if (id < h->data->list_consts.len && h->data->list_consts.ptr[id] < h->data->syms.len) {
        hash_data_sym_id_canon(h, h->data->list_consts.ptr[id]);
      } else if (id < h->module->list_consts.len) mir_hash_const_view(h->ctx, &h->module->list_consts.ptr[id]);
      return;
    }
    if (mir_lit_bytes(inst)) {
      uint32_t id = (uint32_t)inst->imm.i;
      hash_u32(h->ctx, 1);
      if (id < h->module->blobs.len) hash_span(h->ctx, h->module->blobs.ptr[id]);
      if (id < h->data->blobs.len) hash_data_sym_id_canon(h, h->data->blobs.ptr[id]);
      return;
    }
    break;
  default: break;
  }
  switch ((MirImmTag)inst->imm.tag) {
  case MI_NONE: hash_u32(h->ctx, inst->imm.a); hash_u32(h->ctx, inst->imm.b); hash_u32(h->ctx, inst->imm.c); break;
  case MI_STR: hash_span(h->ctx, ms_names_span(&h->module->strings, inst->imm.a)); break;
  case MI_FUNC: hash_func_id_canon(h, inst->imm.a); break;
  case MI_EXT: hash_extern_canon(h, inst->imm.a); break;
  case MI_TY: hash_ty_canon(h, (MirTy)inst->imm.a); hash_u32(h->ctx, inst->imm.b); hash_u32(h->ctx, inst->imm.c); if (mir_has_static_ref(inst)) hash_mir_ref_canon(h, mir_static_ref(h->data, inst)); break;
  case MI_TYPE: case MI_FIELD: hash_type_def_canon(h, inst->imm.a); hash_u32(h->ctx, inst->imm.b); hash_u32(h->ctx, inst->imm.c); break;
  case MI_TYPEMASK:
    hash_type_def_canon(h, inst->imm.a); hash_u32(h->ctx, inst->imm.c);
    if (inst->imm.c == 0) hash_u32(h->ctx, inst->imm.b);
    else for (uint32_t w = 0; w < inst->imm.c && (size_t)inst->imm.b + w < h->module->field_masks.len; w++) hash_u64(h->ctx, h->module->field_masks.ptr[inst->imm.b + w]);
    break;
  case MI_CASE: case MI_ALTFIELD: case MI_ALTMASK:
    hash_alt_def_canon(h, inst->imm.a); hash_u32(h->ctx, inst->imm.b); hash_u32(h->ctx, inst->imm.c); hash_u64(h->ctx, (uint64_t)inst->imm.i);
    if (inst->op == MOP_AltNew) hash_data_sym_id_canon(h, mir_data_unit(h->data, inst->imm.a, inst->imm.b));
    break;
  case MI_VTABLE: if (inst->imm.a < h->data->vtables.len) hash_data_sym_id_canon(h, h->data->vtables.ptr[inst->imm.a]); hash_u32(h->ctx, inst->imm.b); break;
  case MI_METHOD: hash_iface_def_canon(h, inst->imm.a); hash_u32(h->ctx, inst->imm.b); break;
  default: hash_u32(h->ctx, inst->imm.a); hash_u32(h->ctx, inst->imm.b); hash_u32(h->ctx, inst->imm.c); hash_u64(h->ctx, (uint64_t)inst->imm.i); break;
  }
}

static void hash_func_canon(CanonHash *h, const MirFunc *fn) {
  hash_name(h->ctx, &h->module->names, fn->name); hash_name(h->ctx, &h->module->names, fn->display);
  hash_u32(h->ctx, fn->nparams);
  for (uint32_t i = 0; i < fn->nparams; i++) {
    hash_ty_canon(h, fn->params[i].ty); hash_u8(h->ctx, fn->params[i].mode);
    if (fn->params[i].mode == MM_VAR) {
      hash_bool(h->ctx, fn->var_pointees != NULL);
      if (fn->var_pointees != NULL) hash_ty_canon(h, fn->var_pointees[i]);
    }
  }
  hash_ty_canon(h, fn->ret); hash_bool(h->ctx, fn->ret_borrowed); hash_bool(h->ctx, fn->ret_view);
  /* slot_result is a lowering-only index. Any generated call already names its callee in the body. */
  hash_bool(h->ctx, fn->closer);
  hash_u32(h->ctx, fn->ncapture_closers);
  for (uint32_t i = 0; i < fn->ncapture_closers; i++) { hash_u32(h->ctx, fn->capture_closers[i].capture); hash_func_id_canon(h, fn->capture_closers[i].func); }
  hash_bool(h->ctx, fn->scoped); hash_bool(h->ctx, fn->keeps_scoped); hash_bool(h->ctx, fn->glue); hash_bool(h->ctx, fn->deny_clone); hash_bool(h->ctx, fn->c_abi);
  hash_u8(h->ctx, fn->linkage); hash_u8(h->ctx, fn->kind); hash_u8(h->ctx, fn->inline_hint);
  hash_u32(h->ctx, fn->ncaptures);
  for (uint32_t i = 0; i < fn->ncaptures; i++) hash_ty_canon(h, fn->captures[i]);
  hash_cgu_loc(h->ctx, h->module, h->cgu, fn->loc);
  hash_u64(h->ctx, (uint64_t)fn->scopes.len);
  for (size_t i = 0; i < fn->scopes.len; i++) {
    hash_name(h->ctx, &h->module->names, fn->scopes.ptr[i].name); hash_u32(h->ctx, local_file(h->module, h->cgu, fn->scopes.ptr[i].file));
    hash_u32(h->ctx, fn->scopes.ptr[i].parent); hash_u32(h->ctx, fn->scopes.ptr[i].call_line);
  }
  hash_u64(h->ctx, (uint64_t)fn->names.len);
  for (size_t i = 0; i < fn->names.len; i++) {
    hash_u32(h->ctx, fn->names.ptr[i].value); hash_name(h->ctx, &h->module->names, fn->names.ptr[i].name);
    hash_bool(h->ctx, fn->names.ptr[i].param); hash_u32(h->ctx, fn->names.ptr[i].scope);
  }
  hash_u64(h->ctx, (uint64_t)fn->values.len);
  for (size_t i = 0; i < fn->values.len; i++) hash_ty_canon(h, fn->values.ptr[i]);
  hash_u64(h->ctx, (uint64_t)fn->blocks.len);
  for (size_t b = 0; b < fn->blocks.len; b++) {
    const MirBlockData *blk = &fn->blocks.ptr[b];
    hash_bool(h->ctx, blk->cold); hash_cgu_loc(h->ctx, h->module, h->cgu, blk->term_loc);
    hash_u64(h->ctx, (uint64_t)blk->params.len);
    for (size_t i = 0; i < blk->params.len; i++) { hash_u32(h->ctx, blk->params.ptr[i].value); hash_u8(h->ctx, blk->params.ptr[i].mode); }
    hash_u64(h->ctx, (uint64_t)blk->insts.len);
    for (size_t i = 0; i < blk->insts.len; i++) hash_inst_canon(h, &blk->insts.ptr[i]);
    hash_u8(h->ctx, blk->term.kind); hash_u32(h->ctx, blk->term.value); hash_u8(h->ctx, blk->term.fault);
    hash_target(h->ctx, &blk->term.a); hash_target(h->ctx, &blk->term.b); hash_u32(h->ctx, blk->term.ncases);
    for (uint32_t i = 0; i < blk->term.ncases; i++) { hash_u64(h->ctx, (uint64_t)blk->term.cases[i].value); hash_target(h->ctx, &blk->term.cases[i].target); }
  }
}

static void hash_mir_cgu_canon(MsSha256 *ctx, const MirModule *module, const MirData *data, const MirCgu *cgu,
                               bool multi, const uint8_t *func_pure, MsCanonKeyScratch *sc) {
  canon_scratch_ensure(sc, module);
  CanonHash h = {.ctx = ctx, .module = module, .data = data, .cgu = cgu, .multi = multi, .sc = sc, .gen = ++sc->gen};
  if (cgu->defines_main) { hash_bool(ctx, module->entry < module->funcs.len); if (module->entry < module->funcs.len) hash_func_id_canon(&h, module->entry); }
  const uint32_t *const bodies[2] = {cgu->funcs, cgu->avail_funcs}, nbodies[2] = {cgu->nfuncs, cgu->navail_funcs};
  for (int list = 0; list < 2; list++) {
    hash_u32(ctx, nbodies[list]);
    for (uint32_t i = 0; i < nbodies[list]; i++) {
      uint32_t gfi = bodies[list][i];
      if (func_pure != NULL) { hash_bool(ctx, func_pure[gfi] != 0); hash_bool(ctx, module->entry == gfi); }
      hash_func_canon(&h, &module->funcs.ptr[gfi]);
    }
  }
  hash_u32(ctx, cgu->nref_funcs);
  for (uint32_t ri = 0; ri < cgu->nref_funcs; ri++) {
    uint32_t gfi = cgu->ref_funcs[ri];
    const MirFunc *fn = &module->funcs.ptr[gfi];
    hash_name(ctx, &module->names, fn->name);
    if (func_pure != NULL) { hash_bool(ctx, func_pure[gfi] != 0); hash_u8(ctx, fn->linkage); hash_bool(ctx, module->entry == gfi); }
    hash_ty_canon(&h, fn->ret); hash_bool(ctx, fn->ret_borrowed); hash_bool(ctx, fn->ret_view);
    hash_u8(ctx, fn->kind); hash_u32(ctx, fn->ncapture_closers); hash_bool(ctx, fn->deny_clone); hash_bool(ctx, fn->c_abi); hash_u32(ctx, fn->nparams);
    for (uint32_t p = 0; p < fn->nparams; p++) {
      hash_ty_canon(&h, fn->params[p].ty); hash_u8(ctx, fn->params[p].mode);
      if (fn->params[p].mode == MM_VAR) {
        hash_bool(ctx, fn->var_pointees != NULL);
        if (fn->var_pointees != NULL) hash_ty_canon(&h, fn->var_pointees[p]);
      }
    }
    hash_u32(ctx, fn->ncaptures);
    for (uint32_t c = 0; c < fn->ncaptures; c++) hash_ty_canon(&h, fn->captures[c]);
  }
  if (multi) {
    hash_u32(ctx, cgu->nref_externs);
    for (uint32_t ei = 0; ei < cgu->nref_externs; ei++) hash_extern_canon(&h, cgu->ref_externs[ei]);
  } else {
    hash_u64(ctx, (uint64_t)module->externs.len);
    for (size_t ei = 0; ei < module->externs.len; ei++) hash_extern_canon(&h, (uint32_t)ei);
  }
  uint32_t nsyms = cgu->defines_data ? (uint32_t)data->syms.len : cgu->nref_data;
  hash_u32(ctx, nsyms);
  for (uint32_t i = 0; i < nsyms; i++) {
    const MirDataSym *sym = &data->syms.ptr[cgu->defines_data ? i : cgu->ref_data[i]];
    hash_span(ctx, sym->name); hash_u32(ctx, sym->size); hash_u32(ctx, sym->align); hash_bool(ctx, sym->writable);
    bool contents = cgu->defines_data || (func_pure != NULL && !sym->writable && sym->nrelocs > 0);
    for (uint32_t r = 0; contents && !cgu->defines_data && r < sym->nrelocs; r++) contents = sym->relocs[r].to.kind == MREF_FUNC;
    if (!contents) continue;
    hash_span(ctx, sym->bytes); hash_u32(ctx, sym->nrelocs);
    for (uint32_t r = 0; r < sym->nrelocs; r++) { hash_u32(ctx, sym->relocs[r].offset); hash_mir_ref_canon(&h, sym->relocs[r].to); }
  }
}

void ms_cli_cl_cgu_key(MsSpan compiler_id, MsSpan cranelift_id, MsSpan triple, const MirModule *module, const MirData *data,
                       const MirCgu *cgu, bool multi, const ClOptions *options, MsCanonKeyScratch *scratch, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-cl-cgu-v2"); hash_span(&ctx, compiler_id); hash_span(&ctx, cranelift_id); hash_span(&ctx, triple);
  hash_bool(&ctx, multi); hash_bool(&ctx, options->export_all); hash_bool(&ctx, options->places);
  hash_span(&ctx, cgu->table_symbol); hash_bool(&ctx, cgu->defines_data); hash_bool(&ctx, cgu->defines_main);
  hash_cgu_table_inputs(&ctx, module, cgu);
  hash_mir_cgu_canon(&ctx, module, data, cgu, multi, NULL, scratch);
  finish_key(&ctx, out_key);
}

void ms_cli_llvm_mir_cgu_key(MsSpan compiler_id, MsSpan llvm_id, MsSpan triple, const MirModule *module, const MirData *data,
                             const MirCgu *cgu, bool multi, const EmitOptions *emit_opts, bool opt_vectorize, MsSpan cpu,
                             MsSpan features, const uint8_t *func_pure, MsSpan module_source_name, MsCanonKeyScratch *scratch,
                             uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  hash_text(&ctx, "ms-llvm-mir-cgu-v1"); hash_span(&ctx, compiler_id); hash_span(&ctx, llvm_id); hash_span(&ctx, triple);
  hash_bool(&ctx, emit_host_windows()); hash_bool(&ctx, multi); hash_bool(&ctx, emit_opts->places);
  hash_bool(&ctx, opt_vectorize);
  hash_span(&ctx, cpu); hash_span(&ctx, features); hash_span(&ctx, cgu->table_symbol); hash_span(&ctx, cgu->tag);
  if (!multi) hash_span(&ctx, module_source_name);
  hash_bool(&ctx, cgu->defines_data); hash_bool(&ctx, cgu->defines_main);
  hash_cgu_table_inputs(&ctx, module, cgu);
  hash_mir_cgu_canon(&ctx, module, data, cgu, multi, func_pure, scratch);
  finish_key(&ctx, out_key);
}
