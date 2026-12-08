/* cli/backend.c: lowering, the MIR passes, the optimiser, per-file CGU partitioning, and emission. */
#define _POSIX_C_SOURCE 200809L

#include "cli/backend.h"

#include <stdatomic.h>

#include "base/alloc.h"
#include "base/clock.h"
#include "base/env.h"
#include "base/parallel.h"
#include "base/sha256.h"
#include "cli/cache_keys.h"
#include "compiler/emit/emit.h"
#include "compiler/emit_cl/cl_emit.h"
#include "compiler/emit_cl/cranelift_inproc.h"
#include "compiler/lower/lower.h"
#include "compiler/mir/mir_pipeline.h"
#include "compiler/opt/opt.h"

/* Last: on Windows uv.h brings in windows.h, whose MK_ALT macro would break the MIR header. */
#include <uv.h>

static bool lower_module(MsCheckProgram *program, uint32_t entry_module, bool tests, bool bench, MirModule *module,
                         MsStrBuild *why) {
  if (tests) {
    return bench ? ms_lower_benches(program, module, why) : ms_lower_tests(program, module, why);
  }
  return ms_lower_program(program, entry_module, module, why);
}

/* The passes from lowered MIR to a finished module; `data` is the caller's to free. */
static bool run_passes(MirModule *module, const BackendOptions *options, MirData *data, MsStrBuild *why) {
  const MirPipelineOptions pipeline = {.verify = options->verify, .verify_final = options->verify_final, .checks = !options->unchecked,
                                       .count_ops = options->count_ops};
  return mir_pipeline_prepare(module, &pipeline, why) &&
         (!options->optimize || mir_optimize(module, options->compact, options->verify, why)) &&
         mir_pipeline_finish(module, &pipeline, data, why);
}

typedef struct ClPool {
  const MirModule *module;
  const MirData *data;
  const MirCguPlan *plan;
  const ClOptions *cl;
  const MsSpan *table_symbols;
  BackendUnit *units;
  const uint32_t *miss_units;
  MsStrBuild *whys;
  bool *oks;
  uint32_t miss_count;
  atomic_uint_fast32_t next;
} ClPool;

static void run_cl_worker(void *arg) {
  ClPool *pool = arg;
  for (;;) {
    const uint32_t idx = (uint32_t)atomic_fetch_add_explicit(&pool->next, 1, memory_order_relaxed);
    if (idx >= pool->miss_count) {
      return;
    }
    const uint32_t u = pool->miss_units[idx];
    if (u < pool->plan->ncgus) {
      pool->oks[idx] = clx_emit_cgu(pool->module, pool->data, &pool->plan->cgus[u], pool->plan->multi, pool->cl,
                                    &pool->units[u].object, &pool->whys[idx]);
    } else {
      pool->oks[idx] = clx_emit_tables_set(pool->table_symbols, pool->plan->ncgus, &pool->units[u].object,
                                           &pool->whys[idx]);
    }
  }
}

typedef struct ClKeyPool {
  const MsCache *cache;
  MsSpan compiler_id;
  MsSpan cranelift_id;
  MsSpan triple;
  const MirModule *module;
  const MirData *data;
  const MirCguPlan *plan;
  const ClOptions *cl;
  const MsSpan *table_symbols;
  BackendUnit *units;
  MsCanonKeyScratch scratch[MS_PARALLEL_MAX_WORKERS];
} ClKeyPool;

static void cl_key_worker(void *ctx, size_t worker, size_t u) {
  ClKeyPool *p = ctx;
  BackendUnit *unit = &p->units[u];
  if (u < p->plan->ncgus) {
    ms_cli_cl_cgu_key(p->compiler_id, p->cranelift_id, p->triple, p->module, p->data, &p->plan->cgus[u],
                      p->plan->multi, p->cl, &p->scratch[worker], unit->cache_key);
  } else {
    ms_cli_tables_set_key(p->compiler_id, p->cranelift_id, p->triple, "cl", p->table_symbols, p->plan->ncgus,
                          unit->cache_key);
  }
  unit->has_key = true;
  if (p->cache->mode == MS_CACHE_ON) {
    MsStrBuild cached_path = ms_strbuild_new();
    if (ms_cache_lookup(p->cache, ms_span_of(unit->cache_key, MS_CACHE_KEY_LEN), &cached_path)) {
      unit->cached_object = ms_strbuild_finish(&cached_path);
      unit->cache_hit = true;
      return;
    }
    ms_strbuild_free(&cached_path);
  }
}

static bool emit_cranelift_cgus(MirModule *module, const MirData *data, BackendProgram *kept,
                                const BackendOptions *options, MsStrBuild *why) {
  const bool single_unit = options->units == 1;
  mir_cgu_plan_build(module, data, &kept->tables, single_unit, &kept->plan);
  const bool multi = kept->plan.multi;
  const uint32_t ncgus = kept->plan.ncgus;
  const uint32_t total = ncgus + (multi ? 1u : 0u);
  kept->units = ms_alloc_zeroed((size_t)total * sizeof *kept->units);
  kept->nunits = total;
  for (uint32_t u = 0; u < total; u++) {
    kept->units[u].ir = ms_strbuild_new();
    kept->units[u].object = ms_strbuild_new();
    kept->units[u].cached_object = ms_string_empty();
  }

  MsSpan *table_symbols = NULL;
  if (multi) {
    table_symbols = ms_alloc((size_t)ncgus * sizeof *table_symbols);
    for (uint32_t u = 0; u < ncgus; u++) {
      table_symbols[u] = kept->plan.cgus[u].table_symbol;
    }
  }

  const ClOptions cl = {.export_all = true, .places = true, .wide_leaves = options->wide_leaves, .tables = &kept->tables};
  MsCache *cache = options->cache;
  const bool use_cache = cache != NULL && cache->mode != MS_CACHE_OFF;
  const MsSpan triple = emit_host_triple();

  uint32_t *miss_units = ms_alloc((size_t)total * sizeof *miss_units);
  uint32_t miss_count = 0;
  if (use_cache) {
    ClKeyPool *kpool = ms_alloc_zeroed(sizeof *kpool);
    kpool->cache = cache;
    kpool->compiler_id = ms_string_span(&cache->compiler_id);
    kpool->cranelift_id = ms_cli_backend_binary_id(true, options->cranelift);
    kpool->triple = triple;
    kpool->module = module;
    kpool->data = data;
    kpool->plan = &kept->plan;
    kpool->cl = &cl;
    kpool->table_symbols = table_symbols;
    kpool->units = kept->units;
    (void)ms_parallel_for(total, 4, cl_key_worker, kpool);
    for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
      ms_cli_canon_scratch_free(&kpool->scratch[w]);
    }
    ms_free(kpool);
    for (uint32_t u = 0; u < total; u++) {
      if (!kept->units[u].cache_hit) {
        miss_units[miss_count++] = u;
      }
    }
  } else {
    for (uint32_t u = 0; u < total; u++) {
      miss_units[miss_count++] = u;
    }
  }

  bool ok = true;
  if (miss_count > 0) {
    ok = cranelift_load(options->cranelift, why);
    if (ok) {
      MsStrBuild *whys = ms_alloc((size_t)miss_count * sizeof *whys);
      bool *oks = ms_alloc_zeroed((size_t)miss_count * sizeof *oks);
      for (uint32_t i = 0; i < miss_count; i++) {
        whys[i] = ms_strbuild_new();
      }
      ClPool pool = {.module = module, .data = data, .plan = &kept->plan, .cl = &cl,
                     .table_symbols = table_symbols, .units = kept->units, .miss_units = miss_units,
                     .whys = whys, .oks = oks, .miss_count = miss_count, .next = 0};
      unsigned cores = uv_available_parallelism();
      if (cores < 1) cores = 1;
      const uint32_t workers = miss_count < cores ? miss_count : cores;
      enum { CL_THREAD_STACK_BYTES = 8 << 20 };
      const uv_thread_options_t stack = {.flags = UV_THREAD_HAS_STACK_SIZE, .stack_size = CL_THREAD_STACK_BYTES};
      uv_thread_t *threads = workers > 1 ? ms_alloc((size_t)(workers - 1) * sizeof *threads) : NULL;
      bool *started = workers > 1 ? ms_alloc_zeroed((size_t)(workers - 1) * sizeof *started) : NULL;
      for (uint32_t w = 1; w < workers; w++) {
        started[w - 1] = uv_thread_create_ex(&threads[w - 1], &stack, run_cl_worker, &pool) == 0;
      }
      run_cl_worker(&pool);
      for (uint32_t w = 1; w < workers; w++) {
        if (started[w - 1]) {
          (void)uv_thread_join(&threads[w - 1]);
        }
      }
      ms_free(started);
      ms_free(threads);

      for (uint32_t i = 0; i < miss_count; i++) {
        if (!oks[i]) {
          if (ok) {
            ok = false;
            ms_strbuild_append(why, ms_strbuild_span(&whys[i]));
          }
        }
        ms_strbuild_free(&whys[i]);
      }
      ms_free(oks);
      ms_free(whys);
    }
    for (uint32_t i = 0; ok && use_cache && i < miss_count; i++) {
      BackendUnit *unit = &kept->units[miss_units[i]];
      const MsSpan key_span = ms_span_of(unit->cache_key, MS_CACHE_KEY_LEN);
      const MsSpan bytes = ms_strbuild_span(&unit->object);
      if (cache->mode == MS_CACHE_VERIFY && !ms_cache_verify_bytes(cache, key_span, bytes, why)) {
        ok = false;
        break;
      }
      if (cache->writable) {
        MsStrBuild stored_path = ms_strbuild_new();
        if (ms_cache_store(cache, key_span, bytes, &stored_path)) {
          unit->cached_object = ms_strbuild_finish(&stored_path);
          unit->cache_stored = true;
          ms_strbuild_clear(&unit->object);
        } else {
          ms_strbuild_free(&stored_path);
        }
      }
    }
  }

  ms_free(miss_units);
  ms_free(table_symbols);
  kept->native = ok;
  return ok;
}

/* With `kept`, the fault tables are wanted: the table info is read before the functions are renamed and every
 * instruction carries its source place; single-unit builds keep functions internal so LLVM may specialize them. */
typedef struct EmitPool {
  const MirModule *module;
  const MirData *data;
  const MirCguPlan *plan;
  const EmitOptions *emit;
  BackendUnit *units;
  const uint32_t *miss_units;
  MsStrBuild *whys;
  bool *oks;
  uint32_t miss_count;
  atomic_uint_fast32_t next;
} EmitPool;

static void run_emit_worker(void *arg) {
  EmitPool *pool = arg;
  for (;;) {
    const uint32_t idx = (uint32_t)atomic_fetch_add_explicit(&pool->next, 1, memory_order_relaxed);
    if (idx >= pool->miss_count) {
      return;
    }
    const uint32_t u = pool->miss_units[idx];
    pool->oks[idx] = emit_cgu(pool->module, pool->data, &pool->plan->cgus[u], pool->plan->multi, pool->emit,
                              &pool->units[u].ir, &pool->whys[idx]);
  }
}

typedef struct LlvmKeyPool {
  const MsCache *cache;
  MsSpan compiler_id;
  MsSpan llvm_id;
  MsSpan triple;
  const MirModule *module;
  const MirData *data;
  const MirCguPlan *plan;
  const EmitOptions *emit;
  bool vectorize;
  const uint8_t *purity;
  MsSpan module_src;
  BackendUnit *units;
  MsCanonKeyScratch scratch[MS_PARALLEL_MAX_WORKERS];
} LlvmKeyPool;

static void llvm_key_worker(void *ctx, size_t worker, size_t u) {
  LlvmKeyPool *p = ctx;
  BackendUnit *unit = &p->units[u];
  ms_cli_llvm_mir_cgu_key(p->compiler_id, p->llvm_id, p->triple, p->module, p->data, &p->plan->cgus[u],
                          p->plan->multi, p->emit, true, p->vectorize, false, p->purity, p->module_src,
                          &p->scratch[worker], unit->cache_key);
  unit->has_key = true;
  if (p->cache->mode == MS_CACHE_ON) {
    MsStrBuild cached_path = ms_strbuild_new();
    if (ms_cache_lookup(p->cache, ms_span_of(unit->cache_key, MS_CACHE_KEY_LEN), &cached_path)) {
      unit->cached_object = ms_strbuild_finish(&cached_path);
      unit->cache_hit = true;
      return;
    }
    ms_strbuild_free(&cached_path);
  }
}

static bool emit_llvm_cgus(const MirModule *module, const MirData *data, BackendProgram *kept,
                           const BackendOptions *options, MsStrBuild *why) {
  const EmitOptions emit = {.places = true,
                            .wide_leaves = options->wide_leaves,
                            .poison_slots = options->poison_slots, .units = options->units,
                            .unit_bytes = options->unit_bytes};
  const bool single_unit = !emit_should_split_llvm(module, &emit);
  mir_cgu_plan_build(module, data, &kept->tables, single_unit, &kept->plan);
  const uint32_t ncgus = kept->plan.ncgus;
  kept->units = ms_alloc_zeroed((size_t)ncgus * sizeof *kept->units);
  kept->nunits = ncgus;
  for (uint32_t u = 0; u < ncgus; u++) {
    kept->units[u].ir = ms_strbuild_new();
    kept->units[u].object = ms_strbuild_new();
    kept->units[u].cached_object = ms_string_empty();
  }

  MsCache *cache = options->cache;
  const bool use_cache = cache != NULL && cache->mode != MS_CACHE_OFF && options->llvm.len != 0;
  uint32_t *miss_units = ms_alloc((size_t)(ncgus + 1) * sizeof *miss_units);
  uint32_t miss_count = 0;
  if (use_cache) {
    const MsSpan triple = emit_host_triple();
    const MsSpan module_src = kept->plan.multi ? (MsSpan){0} : emit_module_source_name(module);
    uint8_t *purity = ms_alloc((module->funcs.len + 1) * sizeof *purity);
    emit_compute_purity(module, emit.wide_leaves, purity);
    LlvmKeyPool *kpool = ms_alloc_zeroed(sizeof *kpool);
    kpool->cache = cache;
    kpool->compiler_id = ms_string_span(&cache->compiler_id);
    kpool->llvm_id = ms_cli_backend_binary_id(false, options->llvm);
    kpool->triple = triple;
    kpool->module = module;
    kpool->data = data;
    kpool->plan = &kept->plan;
    kpool->emit = &emit;
    kpool->vectorize = options->llvm_vectorize;
    kpool->purity = purity;
    kpool->module_src = module_src;
    kpool->units = kept->units;
    (void)ms_parallel_for(ncgus, 4, llvm_key_worker, kpool);
    for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
      ms_cli_canon_scratch_free(&kpool->scratch[w]);
    }
    ms_free(kpool);
    ms_free(purity);
    for (uint32_t u = 0; u < ncgus; u++) {
      if (!kept->units[u].cache_hit) {
        miss_units[miss_count++] = u;
      }
    }
  } else {
    for (uint32_t u = 0; u < ncgus; u++) {
      miss_units[miss_count++] = u;
    }
  }

  bool ok = true;
  if (miss_count > 0) {
    MsStrBuild *whys = ms_alloc((size_t)miss_count * sizeof *whys);
    bool *oks = ms_alloc_zeroed((size_t)miss_count * sizeof *oks);
    for (uint32_t i = 0; i < miss_count; i++) {
      whys[i] = ms_strbuild_new();
    }
    unsigned cores = uv_available_parallelism();
    if (cores < 1) cores = 1;
    const uint32_t workers = miss_count < cores ? miss_count : cores;
    EmitPool pool = {.module = module, .data = data, .plan = &kept->plan, .emit = &emit,
                     .units = kept->units, .miss_units = miss_units, .whys = whys, .oks = oks,
                     .miss_count = miss_count, .next = 0};
    uv_thread_t *threads = workers > 1 ? ms_alloc((size_t)(workers - 1) * sizeof *threads) : NULL;
    bool *started = workers > 1 ? ms_alloc_zeroed((size_t)(workers - 1) * sizeof *started) : NULL;
    const uv_thread_options_t stack = {.flags = UV_THREAD_HAS_STACK_SIZE, .stack_size = 8 << 20};
    for (uint32_t w = 1; w < workers; w++) {
      started[w - 1] = uv_thread_create_ex(&threads[w - 1], &stack, run_emit_worker, &pool) == 0;
    }
    run_emit_worker(&pool);
    for (uint32_t w = 1; w < workers; w++) {
      if (started[w - 1]) {
        (void)uv_thread_join(&threads[w - 1]);
      }
    }
    ms_free(started);
    ms_free(threads);
    for (uint32_t i = 0; i < miss_count; i++) {
      if (!oks[i] && ok) {
        ms_strbuild_append(why, ms_strbuild_span(&whys[i]));
        ok = false;
      }
      ms_strbuild_free(&whys[i]);
    }
    ms_free(oks);
    ms_free(whys);
  }
  ms_free(miss_units);
  return ok;
}

static bool emit_program(MirModule *module, MirData *data, BackendProgram *kept, const BackendOptions *options,
                         MsStrBuild *single_ir, MsStrBuild *why) {
  if (kept != NULL) {
    mir_table_info(&kept->arena, module, &kept->tables);
  }
  mir_name_symbols(module);
  mir_data_name_symbols(module, data);
  if (kept == NULL) {
    const EmitOptions emit = {.places = false, .wide_leaves = options->wide_leaves,
                              .poison_slots = options->poison_slots, .units = 1, .unit_bytes = 0};
    if (!emit_module(module, data, &emit, single_ir, why)) {
      return false;
    }
    emit_entry_main(module, false, single_ir);
    return true;
  }
  if (options->cranelift.len != 0) {
    /* Cranelift writes the objects; a program it cannot lower is an error, never an LLVM build. */
    return emit_cranelift_cgus(module, data, kept, options, why);
  }
  return emit_llvm_cgus(module, data, kept, options, why);
}

#define INTERNAL_PREFIX "internal compiler error: "

/* Says where to take a compiler bug. */
static void append_report_advice(MsStrBuild *why) {
  ms_strbuild_append_text(why, "\nThis is a bug in ms, not in your program. Please report it at "
                               "https://github.com/manuscript-lang/manuscript/issues with the code that triggers it.\n");
}

/* Runs the stages after lowering into a scratch buffer so a failure there is labelled as a compiler bug. */
static bool compile_stages(MirModule *module, const BackendOptions *options, MirData *data, BackendProgram *kept,
                           MsStrBuild *single_ir, bool report, int64_t *mark, MsStrBuild *why) {
  MsStrBuild detail = ms_strbuild_new();
  bool ok = run_passes(module, options, data, &detail);
  ms_build_time_step(report, "  opt", mark);
  if (ok) {
    ok = emit_program(module, data, kept, options, single_ir, &detail);
    ms_build_time_step(report, "  emit", mark);
  }
  if (!ok) {
    ms_strbuild_append_text(why, INTERNAL_PREFIX);
    ms_strbuild_append(why, ms_strbuild_span(&detail));
    append_report_advice(why);
  }
  ms_strbuild_free(&detail);
  return ok;
}

static bool compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, MirModule *module,
                    BackendProgram *kept, MsStrBuild *single_ir, MsStrBuild *why) {
  const bool report = ms_build_times_enabled();
  int64_t mark = ms_clock_ns();
  MirData data = {0};
  bool ok = lower_module(program, entry_module, options->tests, options->bench, module, why);
  ms_build_time_step(report, "  lower", &mark);
  if (!ok) {
    /* A lowering failure is a program error, unless the lowerer labelled it internal. */
    const MsSpan text = ms_strbuild_span(why);
    size_t at = 0;
    if (ms_span_find(text, ms_span_of_text(INTERNAL_PREFIX), &at)) {
      append_report_advice(why);
    }
  }
  ok = ok && compile_stages(module, options, &data, kept, single_ir, report, &mark, why);
  mir_data_free(&data);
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
  BackendOptions one = *options;
  one.units = 1;
  const bool ok = compile(program, entry_module, &one, &module, NULL, ir, why);
  mir_module_free(&module);
  return ok;
}

/* ---- per-file independent Debug compilation (cache-before-lower) ---- */

static void pf_hash_u8(MsSha256 *ctx, uint8_t v) { ms_sha256_update(ctx, ms_span_of(&v, 1)); }

static void pf_hash_u32(MsSha256 *ctx, uint32_t v) {
  const uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  ms_sha256_update(ctx, ms_span_of(b, 4));
}

static void pf_hash_span(MsSha256 *ctx, MsSpan s) {
  pf_hash_u32(ctx, (uint32_t)s.len);
  if (s.len > 0) ms_sha256_update(ctx, s);
}

static MsSpan pf_table_symbol(MsArena *arena, MsSpan tag) {
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_hex(tag, full);
  MsStrBuild buf = ms_strbuild_new();
  ms_strbuild_append_text(&buf, "ms_tables_");
  ms_strbuild_append(&buf, ms_span_of(full, 16));
  const MsSpan out = ms_arena_copy(arena, ms_strbuild_span(&buf));
  ms_strbuild_free(&buf);
  return out;
}

static void pf_file_key(MsSpan compiler_id, MsSpan cranelift_id, MsSpan triple, const MsModuleInfo *info,
                        const uint8_t dep_hash[32], bool is_entry, const BackendOptions *options, MsSpan opt_cfg,
                        uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, ms_span_of_text("ms-file-obj-v1"));
  pf_hash_span(&ctx, compiler_id);
  pf_hash_span(&ctx, cranelift_id);
  pf_hash_span(&ctx, triple);
  ms_sha256_update(&ctx, ms_span_of(info->mod_key, MS_CACHE_KEY_LEN));
  ms_sha256_update(&ctx, ms_span_of(info->own_key, MS_CACHE_KEY_LEN));
  ms_sha256_update(&ctx, ms_span_of(dep_hash, 32));
  pf_hash_u8(&ctx, is_entry ? 1 : 0);
  pf_hash_u8(&ctx, options->optimize ? 1 : 0);
  pf_hash_u8(&ctx, options->compact ? 1 : 0);
  pf_hash_u8(&ctx, options->unchecked ? 1 : 0);
  pf_hash_u8(&ctx, options->count_ops ? 1 : 0);
  pf_hash_u8(&ctx, options->poison_slots ? 1 : 0);
  pf_hash_u32(&ctx, options->wide_leaves);
  pf_hash_span(&ctx, opt_cfg);
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&ctx, full);
  __builtin_memcpy(out_key, full, MS_CACHE_KEY_LEN);
}

typedef struct PerFilePool {
  const BackendOptions *options;
  MirModule *mods;
  const uint32_t *miss_files;
  const MsSpan *tags;
  const MsSpan *table_symbols;
  uint32_t nfiles;
  uint32_t entry_module;
  uint32_t miss_count;
  bool tables_miss;
  BackendUnit *units;
  MsStrBuild *whys;
  bool *oks;
  atomic_uint_fast32_t next;
} PerFilePool;

static void run_per_file_worker(void *arg) {
  PerFilePool *p = arg;
  const uint32_t total_jobs = p->miss_count + (p->tables_miss ? 1u : 0u);
  for (;;) {
    const uint32_t idx = (uint32_t)atomic_fetch_add_explicit(&p->next, 1, memory_order_relaxed);
    if (idx >= total_jobs) return;
    if (idx == p->miss_count) {
      p->oks[idx] = clx_emit_tables_set(p->table_symbols, p->nfiles, &p->units[p->nfiles].object, &p->whys[idx]);
      continue;
    }
    const uint32_t m = p->miss_files[idx];
    MirModule *mod = &p->mods[idx];
    MirData data = {0};
    bool ok = run_passes(mod, p->options, &data, &p->whys[idx]);
    if (ok) {
      MirTableInfo tables = {0};
      MsArena table_arena = ms_arena_new();
      mir_table_info(&table_arena, mod, &tables);
      mir_name_symbols(mod);
      mir_data_name_symbols(mod, &data);
      MirCguPlan plan = {0};
      mir_cgu_plan_build_file(mod, &data, &tables, p->tags[m], m == p->entry_module, &plan);
      const ClOptions cl = {.export_all = false, .per_file = true, .places = true,
                            .wide_leaves = p->options->wide_leaves, .tables = &tables};
      ok = clx_emit_cgu(mod, &data, &plan.cgus[0], true, &cl, &p->units[m].object, &p->whys[idx]);
      mir_cgu_plan_free(&plan);
      ms_arena_free(&table_arena);
    }
    mir_data_free(&data);
    mir_module_free(mod);
    p->oks[idx] = ok;
  }
}

static bool can_use_per_file_debug(const MsCheckProgram *program, const BackendOptions *options) {
  if (options->cranelift.len == 0 || options->units == 1 || options->tests || options->bench) return false;
  if (program->user_modules <= 1 || program->user_modules > program->modules.len) return false;
  if (options->cache != NULL && options->cache->mode != MS_CACHE_OFF) {
    for (uint32_t m = 0; m < program->user_modules; m++) {
      if (!program->modules.ptr[m].has_mod_key || !program->modules.ptr[m].has_own_key) return false;
    }
  }
  return true;
}

static bool compile_per_file_debug(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options,
                                   BackendProgram *out, MsStrBuild *why) {
  const bool report = ms_build_times_enabled();
  int64_t mark = ms_clock_ns();
  const uint32_t n = program->user_modules;
  const uint32_t total = n + 1;
  out->units = ms_alloc_zeroed((size_t)total * sizeof *out->units);
  out->nunits = total;
  for (uint32_t u = 0; u < total; u++) {
    out->units[u].ir = ms_strbuild_new();
    out->units[u].object = ms_strbuild_new();
    out->units[u].cached_object = ms_string_empty();
  }

  MsSpan *tags = ms_alloc((size_t)n * sizeof *tags);
  MsSpan *table_symbols = ms_alloc((size_t)n * sizeof *table_symbols);
  for (uint32_t m = 0; m < n; m++) {
    tags[m] = ms_names_span(program->names, program->modules.ptr[m].id);
    table_symbols[m] = pf_table_symbol(&out->arena, tags[m]);
  }

  MsCache *cache = options->cache;
  const bool use_cache = cache != NULL && cache->mode != MS_CACHE_OFF;
  uint32_t *miss_files = ms_alloc((size_t)n * sizeof *miss_files);
  uint32_t miss_count = 0;
  bool tables_miss = true;

  uint8_t *referenced_fns = ms_lower_referenced_fns(program, entry_module);

  if (use_cache) {
    uint8_t (*dep_hashes)[32] = ms_alloc_zeroed((size_t)n * sizeof *dep_hashes);
    ms_lower_file_dep_hashes(program, referenced_fns, dep_hashes);
    const MsSpan compiler_id = ms_string_span(&cache->compiler_id);
    const MsSpan cranelift_id = ms_cli_backend_binary_id(true, options->cranelift);
    const MsSpan triple = emit_host_triple();
    MsStrBuild opt_cfg = ms_strbuild_new();
    mir_optimize_config(&opt_cfg);
    for (uint32_t m = 0; m < n; m++) {
      pf_file_key(compiler_id, cranelift_id, triple, &program->modules.ptr[m], dep_hashes[m], m == entry_module,
                  options, ms_strbuild_span(&opt_cfg), out->units[m].cache_key);
      out->units[m].has_key = true;
      if (cache->mode == MS_CACHE_ON) {
        MsStrBuild cached_path = ms_strbuild_new();
        if (ms_cache_lookup(cache, ms_span_of(out->units[m].cache_key, MS_CACHE_KEY_LEN), &cached_path)) {
          out->units[m].cached_object = ms_strbuild_finish(&cached_path);
          out->units[m].cache_hit = true;
          continue;
        }
        ms_strbuild_free(&cached_path);
      }
      miss_files[miss_count++] = m;
    }
    ms_cli_tables_set_key(compiler_id, cranelift_id, triple, "cl", table_symbols, n, out->units[n].cache_key);
    out->units[n].has_key = true;
    if (cache->mode == MS_CACHE_ON) {
      MsStrBuild cached_path = ms_strbuild_new();
      if (ms_cache_lookup(cache, ms_span_of(out->units[n].cache_key, MS_CACHE_KEY_LEN), &cached_path)) {
        out->units[n].cached_object = ms_strbuild_finish(&cached_path);
        out->units[n].cache_hit = true;
        tables_miss = false;
      } else {
        ms_strbuild_free(&cached_path);
      }
    }
    ms_strbuild_free(&opt_cfg);
    ms_free(dep_hashes);
  } else {
    for (uint32_t m = 0; m < n; m++) miss_files[miss_count++] = m;
  }

  bool ok = true;
  MirModule *mods = miss_count > 0 ? ms_alloc_zeroed((size_t)miss_count * sizeof *mods) : NULL;
  uint32_t lowered = 0;
  for (uint32_t i = 0; ok && i < miss_count; i++) {
    const uint32_t m = miss_files[i];
    mir_module_init(&mods[i]);
    mods[i].single_thread = true;
    lowered = i + 1;
    ok = ms_lower_file(program, m, m == entry_module, referenced_fns, &mods[i], why);
  }
  ms_free(referenced_fns);
  ms_build_time_step(report, "  lower", &mark);
  if (!ok) {
    for (uint32_t i = 0; i < lowered; i++) mir_module_free(&mods[i]);
    const MsSpan text = ms_strbuild_span(why);
    size_t at = 0;
    if (ms_span_find(text, ms_span_of_text(INTERNAL_PREFIX), &at)) append_report_advice(why);
  }

  const uint32_t total_jobs = miss_count + (tables_miss ? 1u : 0u);
  if (ok && total_jobs > 0) {
    ok = cranelift_load(options->cranelift, why);
    if (!ok) {
      for (uint32_t i = 0; i < lowered; i++) mir_module_free(&mods[i]);
    }
  }
  if (ok && total_jobs > 0) {
    mir_optimize_prepare_env();
    MsStrBuild *whys = ms_alloc((size_t)total_jobs * sizeof *whys);
    bool *oks = ms_alloc_zeroed((size_t)total_jobs * sizeof *oks);
    for (uint32_t i = 0; i < total_jobs; i++) whys[i] = ms_strbuild_new();
    PerFilePool pool = {.options = options, .mods = mods, .miss_files = miss_files, .tags = tags,
                        .table_symbols = table_symbols, .nfiles = n, .entry_module = entry_module,
                        .miss_count = miss_count, .tables_miss = tables_miss, .units = out->units,
                        .whys = whys, .oks = oks, .next = 0};
    unsigned cores = uv_available_parallelism();
    if (cores < 1) cores = 1;
    const uint32_t workers = total_jobs < cores ? total_jobs : cores;
    enum { PF_THREAD_STACK_BYTES = 8 << 20 };
    const uv_thread_options_t stack = {.flags = UV_THREAD_HAS_STACK_SIZE, .stack_size = PF_THREAD_STACK_BYTES};
    uv_thread_t *threads = workers > 1 ? ms_alloc((size_t)(workers - 1) * sizeof *threads) : NULL;
    bool *started = workers > 1 ? ms_alloc_zeroed((size_t)(workers - 1) * sizeof *started) : NULL;
    for (uint32_t w = 1; w < workers; w++) {
      started[w - 1] = uv_thread_create_ex(&threads[w - 1], &stack, run_per_file_worker, &pool) == 0;
    }
    run_per_file_worker(&pool);
    for (uint32_t w = 1; w < workers; w++) {
      if (started[w - 1]) (void)uv_thread_join(&threads[w - 1]);
    }
    ms_free(started);
    ms_free(threads);
    for (uint32_t i = 0; i < total_jobs; i++) {
      if (!oks[i] && ok) {
        ok = false;
        ms_strbuild_append_text(why, INTERNAL_PREFIX);
        ms_strbuild_append(why, ms_strbuild_span(&whys[i]));
        append_report_advice(why);
      }
      ms_strbuild_free(&whys[i]);
    }
    ms_free(oks);
    ms_free(whys);
    ms_build_time_step(report, "  opt+emit", &mark);

    for (uint32_t i = 0; ok && use_cache && i < total_jobs; i++) {
      const uint32_t u = i < miss_count ? miss_files[i] : n;
      BackendUnit *unit = &out->units[u];
      const MsSpan key_span = ms_span_of(unit->cache_key, MS_CACHE_KEY_LEN);
      const MsSpan bytes = ms_strbuild_span(&unit->object);
      if (cache->mode == MS_CACHE_VERIFY && !ms_cache_verify_bytes(cache, key_span, bytes, why)) {
        ok = false;
        break;
      }
      if (cache->writable) {
        MsStrBuild stored_path = ms_strbuild_new();
        if (ms_cache_store(cache, key_span, bytes, &stored_path)) {
          unit->cached_object = ms_strbuild_finish(&stored_path);
          unit->cache_stored = true;
          ms_strbuild_clear(&unit->object);
        } else {
          ms_strbuild_free(&stored_path);
        }
      }
    }
  }

  ms_free(mods);
  ms_free(miss_files);
  ms_free(table_symbols);
  ms_free(tags);
  out->native = ok;
  return ok;
}

bool ms_backend_compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options,
                        BackendProgram *out, MsStrBuild *why) {
  mir_module_init(&out->module);
  out->arena = ms_arena_new();
  out->tables = (MirTableInfo){0};
  out->plan = (MirCguPlan){0};
  out->units = NULL;
  out->nunits = 0;
  out->native = false;
  if (can_use_per_file_debug(program, options)) {
    return compile_per_file_debug(program, entry_module, options, out, why);
  }
  return compile(program, entry_module, options, &out->module, out, NULL, why);
}

void ms_backend_program_free(BackendProgram *program) {
  for (uint32_t u = 0; u < program->nunits; u++) {
    ms_strbuild_free(&program->units[u].ir);
    ms_strbuild_free(&program->units[u].object);
    ms_string_release(&program->units[u].cached_object);
  }
  ms_free(program->units);
  program->units = NULL;
  program->nunits = 0;
  if (program->plan.cgus != NULL) {
    mir_cgu_plan_free(&program->plan);
  }
  mir_module_free(&program->module);
  ms_arena_free(&program->arena);
}
