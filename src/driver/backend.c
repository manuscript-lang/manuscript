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
#include "compiler/emit_cl/cranelift_inproc.h"
#include "compiler/llvm/llvm_inproc.h"
#include "compiler/lower/lower.h"
#include "compiler/mirpass/mir_pipeline.h"
#include "compiler/opt/opt.h"

/* ---- object cache loop (formerly objects.c) ---- */

static bool scratch_path(ObjectScratch *scratch, uint32_t u, uint32_t count, MsStrBuild *path, MsStrBuild *why) {
  if (ms_string_span(&scratch->dir).len == 0) {
    MsSpan parent = ms_path_parent(scratch->output);
    if (!ms_dir_make_temp(parent.len == 0 ? ms_span_of_text(".") : parent, ms_span_of_text(".ms-build-"), &scratch->dir)) {
      ms_strbuild_append_text(why, "cannot make a scratch directory beside the output");
      return false;
    }
  }
  MsStrBuild name = ms_strbuild_new();
  if (count > 1) ms_strbuild_printf(&name, "cgu.%u.o", u);
  else ms_strbuild_append_text(&name, "program.o");
  ms_path_append_joined(path, ms_string_span(&scratch->dir), ms_strbuild_span(&name));
  ms_strbuild_free(&name);
  return true;
}

void ms_objects_scratch_free(ObjectScratch *scratch) {
  if (ms_string_span(&scratch->dir).len != 0) ms_path_remove_tree(ms_string_span(&scratch->dir));
  ms_string_release(&scratch->dir);
  scratch->dir = ms_string_empty();
}

typedef struct Lookup { const ObjectBackend *backend; const MsCache *cache; BackendUnit *units; } Lookup;

static void look_up(void *ctx, size_t worker, size_t u) {
  const Lookup *look = ctx;
  BackendUnit *unit = &look->units[u];
  if (unit->keyed) return;
  look->backend->key(look->backend->ctx, worker, (uint32_t)u, unit->cache_key);
  unit->has_key = true;
  unit->cache_hit = look->cache->mode == MS_CACHE_ON &&
                    ms_cache_lookup(look->cache, ms_span_of(unit->cache_key, MS_CACHE_KEY_LEN), &unit->path);
}

typedef struct Round {
  const ObjectBackend *backend;
  ObjectStep *step;
  BackendUnit *units;
  const uint32_t *misses;
  MsStrBuild *whys;
  bool *oks;
  uint32_t count;
  atomic_uint_fast32_t next;
} Round;

static void run_round_worker(void *arg) {
  Round *round = arg;
  for (;;) {
    uint32_t at = (uint32_t)atomic_fetch_add_explicit(&round->next, 1, memory_order_relaxed);
    if (at >= round->count) return;
    uint32_t u = round->misses[at];
    round->oks[at] = round->step(round->backend->ctx, u, &round->units[u], &round->whys[at]);
  }
}

static bool run_round(Round *round, MsStrBuild *why) {
  enum { THREAD_STACK_BYTES = 8 << 20 };
  unsigned cores = uv_available_parallelism();
  if (cores < 1) cores = 1;
  uint32_t workers = round->count < cores ? round->count : cores;
  atomic_store(&round->next, 0);
  uv_thread_t *threads = workers > 1 ? ms_alloc((size_t)(workers - 1) * sizeof *threads) : NULL;
  bool *started = workers > 1 ? ms_alloc_zeroed((size_t)(workers - 1) * sizeof *started) : NULL;
  const uv_thread_options_t stack = {.flags = UV_THREAD_HAS_STACK_SIZE, .stack_size = THREAD_STACK_BYTES};
  for (uint32_t w = 1; w < workers; w++) started[w - 1] = uv_thread_create_ex(&threads[w - 1], &stack, run_round_worker, round) == 0;
  run_round_worker(round);
  for (uint32_t w = 1; w < workers; w++) if (started[w - 1]) (void)uv_thread_join(&threads[w - 1]);
  ms_free(started); ms_free(threads);
  for (uint32_t at = 0; at < round->count; at++) {
    if (!round->oks[at]) { ms_strbuild_append(why, ms_strbuild_span(&round->whys[at])); return false; }
  }
  return true;
}

static bool settle_unit(const ObjectBackend *backend, MsCache *cache, ObjectScratch *scratch, BackendUnit *unit,
                        uint32_t u, uint32_t count, MsStrBuild *why) {
  MsBytes file = {0};
  MsSpan bytes = ms_strbuild_span(&unit->object);
  bool ok = true, have = unit->has_key;
  if (have && backend->writes_files) {
    have = ms_file_read(ms_strbuild_span(&unit->path), &file);
    bytes = ms_bytes_span(&file);
    if (!have && cache->mode == MS_CACHE_VERIFY) {
      ms_strbuild_append_text(why, "MS_CACHE=verify: cannot read freshly compiled object ");
      ms_strbuild_append(why, ms_strbuild_span(&unit->path));
      ok = false;
    }
  }
  if (have) {
    MsSpan key = ms_span_of(unit->cache_key, MS_CACHE_KEY_LEN);
    ok = cache->mode != MS_CACHE_VERIFY || ms_cache_verify_bytes(cache, key, bytes, why);
    MsStrBuild stored = ms_strbuild_new();
    if (ok && cache->writable && ms_cache_store(cache, key, bytes, &stored)) {
      ms_strbuild_clear(&unit->path); ms_strbuild_append(&unit->path, ms_strbuild_span(&stored));
      ms_strbuild_clear(&unit->object); unit->cache_stored = true;
    }
    ms_strbuild_free(&stored);
  }
  ms_bytes_free(&file);
  if (ok && ms_strbuild_span(&unit->path).len == 0) {
    ok = scratch_path(scratch, u, count, &unit->path, why);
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
    Lookup look = {backend, cache, units};
    (void)ms_parallel_for(count, 4, look_up, &look);
  }
  uint32_t *misses = ms_alloc((size_t)count * sizeof *misses), nmisses = 0;
  for (uint32_t u = 0; u < count; u++) if (!units[u].cache_hit) misses[nmisses++] = u;
  bool ok = nmisses == 0 || backend->begin(backend->ctx, why);
  for (uint32_t at = 0; ok && backend->writes_files && at < nmisses; at++)
    ok = scratch_path(scratch, misses[at], count, &units[misses[at]].path, why);
  if (ok && nmisses > 0) {
    Round round = {.backend = backend, .units = units, .misses = misses, .count = nmisses,
                   .whys = ms_alloc((size_t)nmisses * sizeof(MsStrBuild)), .oks = ms_alloc_zeroed((size_t)nmisses * sizeof(bool))};
    for (uint32_t at = 0; at < nmisses; at++) round.whys[at] = ms_strbuild_new();
    for (size_t s = 0; ok && s < MS_COUNT_OF(backend->steps) && backend->steps[s] != NULL; s++) {
      round.step = backend->steps[s]; ok = run_round(&round, why);
    }
    for (uint32_t at = 0; at < nmisses; at++) ms_strbuild_free(&round.whys[at]);
    ms_free(round.oks); ms_free(round.whys);
  }
  for (uint32_t at = 0; ok && at < nmisses; at++) ok = settle_unit(backend, cache, scratch, &units[misses[at]], misses[at], count, why);
  ms_free(misses);
  return ok;
}

/* ---- lowering, MIR passes, and backend compilation ---- */

static bool lower_module(MsCheckProgram *program, uint32_t entry_module, bool tests, bool bench, MirModule *module, MsStrBuild *why) {
  return tests ? (bench ? ms_lower_benches(program, module, why) : ms_lower_tests(program, module, why))
               : ms_lower_program(program, entry_module, module, why);
}

bool ms_backend_passes(MirModule *module, const BackendOptions *options, MirData *data, MsStrBuild *why) {
  MirPipelineOptions p = {.verify = options->verify, .verify_final = options->verify_final, .checks = !options->unchecked, .count_ops = options->count_ops};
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
  uint32_t ncgus = kept->plan.ncgus;
  ms_backend_units_new(kept, ncgus + (kept->plan.multi ? 1u : 0u));
  PlanBuild *b = ms_alloc_zeroed(sizeof *b);
  b->module = module; b->data = data; b->plan = &kept->plan; b->options = options; b->llvm = llvm;
  b->table_symbols = ms_alloc((size_t)ncgus * sizeof *b->table_symbols);
  for (uint32_t u = 0; u < ncgus; u++) b->table_symbols[u] = kept->plan.cgus[u].table_symbol;
  if (cache != NULL) {
    b->compiler_id = ms_string_span(&cache->compiler_id);
    b->backend_id = ms_cli_backend_binary_id(!llvm, llvm ? options->llvm : options->cranelift);
    b->triple = emit_host_triple();
  }
  return b;
}

static void plan_build_free(PlanBuild *b) {
  for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) ms_cli_canon_scratch_free(&b->scratch[w]);
  ms_free(b->purity); ms_free(b->codes); ms_free(b->table_symbols); ms_free(b);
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

static bool emit_objects(MirModule *module, const MirData *data, BackendProgram *kept, const BackendOptions *options, MsStrBuild *why) {
  bool llvm = options->cranelift.len == 0;
  EmitOptions emit = {.places = true, .wide_leaves = options->wide_leaves, .poison_slots = options->poison_slots,
                      .units = options->units, .unit_bytes = options->unit_bytes};
  MsCache *cache = options->cache != NULL && options->cache->mode != MS_CACHE_OFF && (!llvm || options->llvm.len != 0) ? options->cache : NULL;
  bool single = llvm ? !emit_should_split_llvm(module, &emit) : options->units == 1;
  PlanBuild *b = plan_build_new(module, data, kept, options, single, llvm, cache);
  if (llvm) {
    b->emit = emit;
    b->codes = ms_alloc_zeroed((size_t)kept->nunits * sizeof *b->codes);
    if (cache != NULL) {
      b->module_src = kept->plan.multi ? (MsSpan){0} : emit_module_source_name(module);
      b->purity = ms_alloc((module->funcs.len + 1) * sizeof *b->purity);
      emit_compute_purity(module, emit.wide_leaves, b->purity);
    }
  } else {
    b->cl = (ClOptions){.export_all = true, .places = true, .threads = options->cl_threads, .wide_leaves = options->wide_leaves, .tables = &kept->tables};
  }
  const ObjectBackend be = llvm ? (ObjectBackend){.ctx = b, .key = plan_key, .begin = llvm_begin, .steps = {llvm_ir, llvm_generate, llvm_finish, llvm_tables}, .writes_files = true}
                                : (ObjectBackend){.ctx = b, .key = plan_key, .begin = cl_begin, .steps = {cl_emit}};
  bool ok = ms_objects_make(&be, cache, &kept->scratch, kept->units, kept->nunits, why);
  if (llvm) for (uint32_t u = 0; u < kept->nunits; u++) link_discard(&b->codes[u]);
  plan_build_free(b);
  return ok;
}

static bool compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, MirModule *module,
                    BackendProgram *kept, MsStrBuild *single_ir, MsStrBuild *why) {
  bool report = ms_build_times_enabled(); int64_t mark = ms_clock_ns();
  MirData data = {0};
  bool ok = lower_module(program, entry_module, options->tests, options->bench, module, why);
  ms_build_time_step(report, "  lower", &mark);
  if (!ok) {
    ms_backend_advise_if_internal(why);
  } else {
    MsStrBuild d = ms_strbuild_new();
    ok = ms_backend_passes(module, options, &data, &d);
    ms_build_time_step(report, "  opt", &mark);
    if (ok) {
      if (kept != NULL) mir_table_info(&kept->arena, module, &kept->tables);
      mir_name_symbols(module);
      mir_data_name_symbols(module, &data);
      if (kept == NULL) {
        EmitOptions e = {.places = false, .wide_leaves = options->wide_leaves, .poison_slots = options->poison_slots, .units = 1};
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
        if (mir_op_has_fault_site(blk->insts.ptr[i].op) && !divisor_constant_safe(fn, &blk->insts.ptr[i]))
          sites += fault_site_line(&module, blk->insts.ptr[i].loc, fname, mir_op_info[blk->insts.ptr[i].op].name, only, out) ? 1u : 0u;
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
  if (options->cranelift.len != 0 && options->units != 1 && !options->tests && !options->bench)
    return ms_units_compile(program, entry_module, options, out, why);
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
