/* cli/pipeline.c: see pipeline.h. */
#define _POSIX_C_SOURCE 200809L

#include "cli/pipeline.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/alloc.h"
#include "base/cache.h"
#include "base/clock.h"
#include "base/env.h"
#include "base/file.h"
#include "base/path.h"
#include "base/process.h"
#include "compiler/link/link.h"
#include "compiler/llvm/llvm_inproc.h"
#include "compiler/emit/object.h"
#include "cli/backend.h"
#include "cli/cache_keys.h"
#include "cli/clean_command.h"
#include "cli/install_layout.h"
#include "cli/link_manifest.h"
#include "compiler/emit/emit.h"
#include "ms_runtime_paths.h"

/* Last: on Windows uv.h brings in windows.h, whose MK_ALT macro would break the MIR header. */
#include <uv.h>

#ifndef MS_VERSION
#define MS_VERSION "unknown"
#endif

#if defined(_WIN32)
enum { LIST_SEPARATOR = ';' };
#else
enum { LIST_SEPARATOR = ':' };
#endif

static MsString error_text = {.low_bits = 0, .tagged = UINT64_C(1) << MS_STRING_TAG_SHIFT}; /* what `ms_pipeline_link` last reported */

/* The build's scratch files go beside the output, never in the working directory: a `--watch` run watches the directory
 * of its input, and files appearing there would rerun it forever. */
static MsSpan scratch_parent(MsSpan output) {
  const MsSpan parent = ms_path_parent(output);
  return parent.len == 0 ? ms_span_of_text(".") : parent;
}

static bool fail(MsSpan *error, const char *message, MsSpan detail) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, message);
  ms_strbuild_append(&text, detail);
  ms_string_release(&error_text);
  error_text = ms_strbuild_finish(&text);
  *error = ms_string_span(&error_text);
  return false;
}

/* The environment variable `name` or, without it, `fallback`. */
static MsSpan setting(const char *name, MsSpan fallback, MsString *storage) {
  *storage = ms_string_empty();
  if (ms_env_get(name, storage) && ms_string_span(storage).len != 0) {
    return ms_string_span(storage);
  }
  return fallback;
}

/* The shared LLVM library ms optimizes and generates code with: `MS_LLVM` names one, otherwise the one installed beside
 * ms (a build tree: the one `make build` fetched, MS_BUILD_LLVM). */
static MsSpan choose_llvm(MsSpan installed, MsString *storage) {
  const MsSpan named = setting("MS_LLVM", ms_span_of_text(""), storage);
  return named.len != 0 ? named : installed;
}

/* `MS_COUNT_OPS` set to anything but 0 counts operations in every build. */
static bool ops_from_environment(void) {
  MsString value = ms_string_empty();
  const bool set = ms_env_get("MS_COUNT_OPS", &value) && !ms_span_is_text(ms_string_span(&value), "0");
  ms_string_release(&value);
  return set;
}

/* A value of more leaves than this lives in a stack cell, so recursion through a function with a big record holds
 * the record once, not once per register it spreads over, and a copy is one `memcpy` where a leaf bag is a load and a
 * store per leaf (a 66-leaf record copied 125 times made 8000 stores in one yaml function, and LLVM spent 21 s on the
 * module). A Debug build hides the cells from LLVM (volatile leaf loads) so frames stay small; an optimized build
 * leaves them to `sroa` and `memcpyopt`. `MS_WIDE_LEAVES` sets another number (0: never). */
#define DEBUG_WIDE_LEAVES 4u
#define RELEASE_WIDE_LEAVES 8u

static uint32_t wide_leaves(bool debug) {
  MsString value = ms_string_empty();
  uint32_t number = debug ? DEBUG_WIDE_LEAVES : RELEASE_WIDE_LEAVES;
  if (ms_env_get("MS_WIDE_LEAVES", &value) && ms_string_span(&value).len != 0) {
    const MsSpan text = ms_string_span(&value);
    number = 0;
    for (size_t at = 0; at < text.len && text.ptr[at] >= '0' && text.ptr[at] <= '9'; at++) {
      number = number * 10 + (uint32_t)(text.ptr[at] - '0');
    }
  }
  ms_string_release(&value);
  return number;
}

/* `MS_POISON_SLOTS` (any non-empty value): a stack cell is filled with 0xDD where its occupant is last read, so a view
 * that outlives its slot reads garbage in every build instead of what the optimizer reuses the cell for. It changes
 * the generated code, so use it to find such bugs, not to ship. */
static bool poison_from_environment(void) {
  MsString value = ms_string_empty();
  const bool on = ms_env_get("MS_POISON_SLOTS", &value) && ms_string_span(&value).len != 0;
  ms_string_release(&value);
  return on;
}

/* The `MS_RUNTIME` archives followed by the request's own files, appended to `inputs`. */
static void collect_inputs(const MsLinkRequest *request, MsSpan list, MsSpanList *inputs) {
  size_t start = 0;
  for (size_t at = 0; at <= list.len; at++) {
    if (at == list.len || list.ptr[at] == LIST_SEPARATOR) {
      if (at > start) {
        ms_span_list_push(inputs, ms_span_of(list.ptr + start, at - start));
      }
      start = at + 1;
    }
  }
  for (size_t index = 0; request->graph != NULL && index < request->graph->link_count; index++) {
    ms_span_list_push(inputs, request->graph->link_files[index]); /* the project's own, then the command line's */
  }
  for (size_t index = 0; index < request->link_count; index++) {
    ms_span_list_push(inputs, request->link[index]);
  }
}

/* One CGU on its way to an object file. */
typedef struct UnitJob {
  ObjectOptions options;
  MsSpan ir;
  MsSpan object;
  ObjectCode code;
  MsStrBuild why;
  uint32_t unit_index;
  bool ok;
} UnitJob;

static void generate_unit(UnitJob *job) {
  job->ok = link_generate(&job->options, job->ir, job->object, &job->code, &job->why);
}

static void finish_unit(UnitJob *job) {
  job->ok = link_finish(&job->options, job->object, &job->code, &job->why);
}

typedef struct PhasePool {
  UnitJob *jobs;
  uint32_t count;
  void (*phase)(UnitJob *);
  atomic_uint_fast32_t next;
} PhasePool;

static void run_phase_worker(void *arg) {
  PhasePool *pool = arg;
  for (;;) {
    const uint32_t idx = (uint32_t)atomic_fetch_add_explicit(&pool->next, 1, memory_order_relaxed);
    if (idx >= pool->count) {
      return;
    }
    pool->phase(&pool->jobs[idx]);
  }
}

enum { THREAD_STACK_BYTES = 8 << 20 };

/* Runs `phase` over all `count` jobs using a bounded pool of up to `cores` threads (with 8 MiB stacks for LLVM). */
static void run_phase(UnitJob *jobs, uint32_t count, void (*phase)(UnitJob *)) {
  if (count == 0) {
    return;
  }
  unsigned cores = uv_available_parallelism();
  if (cores < 1) cores = 1;
  const uint32_t workers = count < cores ? count : cores;
  PhasePool pool = {.jobs = jobs, .count = count, .phase = phase, .next = 0};
  uv_thread_t *threads = workers > 1 ? ms_alloc((size_t)(workers - 1) * sizeof *threads) : NULL;
  bool *started = workers > 1 ? ms_alloc_zeroed((size_t)(workers - 1) * sizeof *started) : NULL;
  const uv_thread_options_t stack = {.flags = UV_THREAD_HAS_STACK_SIZE, .stack_size = THREAD_STACK_BYTES};
  for (uint32_t w = 1; w < workers; w++) {
    started[w - 1] = uv_thread_create_ex(&threads[w - 1], &stack, run_phase_worker, &pool) == 0;
  }
  run_phase_worker(&pool);
  for (uint32_t w = 1; w < workers; w++) {
    if (started[w - 1]) {
      (void)uv_thread_join(&threads[w - 1]);
    }
  }
  ms_free(started);
  ms_free(threads);
}

/* `MS_UNITS=1` forces single-unit compilation; `MS_UNITS>=2` forces per-file CGUs even for small Release programs.
 * Unset (`units = 0`) uses per-file CGUs for multi-file Debug and Release programs above ~128 KiB of function IR. */
enum { UNIT_BYTES = 64 << 10 };

static void unit_limits(BackendOptions *backend) {
  MsString value = ms_string_empty();
  const bool set = ms_env_get("MS_UNITS", &value) && ms_string_span(&value).len != 0;
  uint32_t forced = 0;
  for (size_t at = 0; set && at < ms_string_span(&value).len && ms_string_span(&value).ptr[at] >= '0' &&
                      ms_string_span(&value).ptr[at] <= '9' && forced < 1000;
       at++) {
    forced = forced * 10 + (uint32_t)(ms_string_span(&value).ptr[at] - '0');
  }
  ms_string_release(&value);
  if (set) {
    backend->units = forced < 1 ? 1 : forced;
    backend->unit_bytes = 0;
    return;
  }
  backend->units = 0;
  backend->unit_bytes = UNIT_BYTES;
}

static bool ensure_scratch(MsSpan output, MsString *scratch, MsSpan *error) {
  if (ms_string_span(scratch).len != 0) {
    return true;
  }
  return ms_dir_make_temp(scratch_parent(output), ms_span_of_text(".ms-build-"), scratch) ||
         fail(error, "cannot make a scratch directory beside the output", ms_span_of(NULL, 0));
}

typedef uint8_t CacheKeyBytes[MS_CACHE_KEY_LEN];

static bool verify_and_store_object(MsCache *cache, const uint8_t key[MS_CACHE_KEY_LEN], MsSpan obj_path,
                                    MsStrBuild *out_object, CacheKeyBytes *keep_keys, uint32_t *keep_count,
                                    bool *any_stored, MsSpan *error) {
  const MsSpan key_span = ms_span_of(key, MS_CACHE_KEY_LEN);
  MsBytes fresh = {0};
  if (!ms_file_read(obj_path, &fresh)) {
    if (cache->mode == MS_CACHE_VERIFY) {
      return fail(error, "MS_CACHE=verify: cannot read freshly compiled object ", obj_path);
    }
    return true;
  }
  const MsSpan bytes = ms_bytes_span(&fresh);
  bool ok = true;
  if (cache->mode == MS_CACHE_VERIFY) {
    MsStrBuild verify_why = ms_strbuild_new();
    if (!ms_cache_verify_bytes(cache, key_span, bytes, &verify_why)) {
      ok = fail(error, "", ms_strbuild_span(&verify_why));
    }
    ms_strbuild_free(&verify_why);
  }
  if (ok && cache->writable) {
    MsStrBuild stored_path = ms_strbuild_new();
    if (ms_cache_store(cache, key_span, bytes, &stored_path)) {
      ms_strbuild_clear(out_object);
      ms_strbuild_append(out_object, ms_strbuild_span(&stored_path));
      __builtin_memcpy(keep_keys[(*keep_count)++], key, MS_CACHE_KEY_LEN);
      *any_stored = true;
    }
    ms_strbuild_free(&stored_path);
  }
  ms_bytes_free(&fresh);
  return ok;
}

/* Compiles every missed LLVM CGU (and `tables_set.o` when `program->plan.multi`) into `objects[0..nobjects-1]`. */
static bool make_objects(const MsLinkRequest *request, const BackendProgram *program, MsSpan llvm, MsCache *cache,
                         MsString *scratch, MsStrBuild *objects, MsObjectKey *obj_keys, CacheKeyBytes *keep_keys,
                         uint32_t *keep_count,
                         uint32_t *hits, uint32_t *misses, bool *any_stored, MsSpan *error) {
  const bool debug = request->build_type == MS_BUILD_DEBUG;
  const bool use_cache = cache != NULL && cache->mode != MS_CACHE_OFF;
  const MsSpan triple = emit_host_triple();
  const uint32_t ncgus = program->plan.ncgus;
  const bool multi = program->plan.multi;

  CacheKeyBytes *unit_keys = ms_alloc((size_t)(ncgus + 1) * sizeof *unit_keys);
  UnitJob *jobs = ms_alloc((size_t)(ncgus + 1) * sizeof *jobs);
  uint32_t miss_count = 0;
  bool ok = true;

  for (uint32_t u = 0; u < ncgus; u++) {
    const MirCgu *cgu = &program->plan.cgus[u];
    const ObjectOptions opts = {.llvm = llvm, .speed = true, .debug = debug, .vectorize = !debug,
                                .module = &program->module, .cgu = cgu, .tables = &cgu->tables};
    const MsSpan ir_span = ms_strbuild_span(&program->units[u].ir);
    if (use_cache) {
      ms_cli_llvm_cgu_key(ms_string_span(&cache->compiler_id), llvm, triple, &opts, cgu, ir_span, unit_keys[u]);
      if (cache->mode == MS_CACHE_ON) {
        MsStrBuild cached_path = ms_strbuild_new();
        if (ms_cache_lookup(cache, ms_span_of(unit_keys[u], MS_CACHE_KEY_LEN), &cached_path)) {
          ms_strbuild_clear(&objects[u]);
          ms_strbuild_append(&objects[u], ms_strbuild_span(&cached_path));
          ms_strbuild_free(&cached_path);
          __builtin_memcpy(keep_keys[(*keep_count)++], unit_keys[u], MS_CACHE_KEY_LEN);
          (*hits)++;
          continue;
        }
        ms_strbuild_free(&cached_path);
      }
    }
    if (!ensure_scratch(request->output, scratch, error)) {
      ok = false;
      break;
    }
    char name[32];
    snprintf(name, sizeof name, multi ? "cgu.%u.o" : "program.o", u);
    ms_strbuild_clear(&objects[u]);
    ms_path_append_joined(&objects[u], ms_string_span(scratch), ms_span_of_text(name));
    jobs[miss_count++] = (UnitJob){.options = opts, .ir = ir_span, .object = ms_strbuild_span(&objects[u]),
                                   .why = ms_strbuild_new(), .unit_index = u};
    (*misses)++;
  }

  MsSpan *table_symbols = NULL;
  bool tables_set_missed = false;
  if (ok && multi) {
    table_symbols = ms_alloc((size_t)ncgus * sizeof *table_symbols);
    for (uint32_t u = 0; u < ncgus; u++) {
      table_symbols[u] = program->plan.cgus[u].table_symbol;
    }
    bool hit = false;
    if (use_cache) {
      ms_cli_tables_set_key(ms_string_span(&cache->compiler_id), llvm, triple, "llvm", table_symbols, ncgus,
                            unit_keys[ncgus]);
      if (cache->mode == MS_CACHE_ON) {
        MsStrBuild cached_path = ms_strbuild_new();
        if (ms_cache_lookup(cache, ms_span_of(unit_keys[ncgus], MS_CACHE_KEY_LEN), &cached_path)) {
          ms_strbuild_clear(&objects[ncgus]);
          ms_strbuild_append(&objects[ncgus], ms_strbuild_span(&cached_path));
          ms_strbuild_free(&cached_path);
          __builtin_memcpy(keep_keys[(*keep_count)++], unit_keys[ncgus], MS_CACHE_KEY_LEN);
          (*hits)++;
          hit = true;
        } else {
          ms_strbuild_free(&cached_path);
        }
      }
    }
    if (!hit) {
      ok = ensure_scratch(request->output, scratch, error);
      if (ok) {
        ms_strbuild_clear(&objects[ncgus]);
        ms_path_append_joined(&objects[ncgus], ms_string_span(scratch), ms_span_of_text("tables_set.o"));
        tables_set_missed = true;
        (*misses)++;
      }
    }
  }

  if (ok && (miss_count > 0 || tables_set_missed)) {
    MsStrBuild load_why = ms_strbuild_new();
    const bool loaded = llvm_load(llvm, &load_why);
    if (!loaded) {
      ok = fail(error, "cannot load the LLVM library (MS_LLVM names it): ", ms_strbuild_span(&load_why));
    }
    ms_strbuild_free(&load_why);
  }

  if (ok && miss_count > 0) {
    /* LLVM's code generator reads process-wide options that differ between the phases, so no CGU starts phase two
     * before all have finished phase one. */
    run_phase(jobs, miss_count, generate_unit);
    bool generated = true;
    for (uint32_t j = 0; j < miss_count; j++) {
      generated = generated && jobs[j].ok;
    }
    if (generated) {
      run_phase(jobs, miss_count, finish_unit);
    } else {
      for (uint32_t j = 0; j < miss_count; j++) {
        link_discard(&jobs[j].code);
      }
    }
    for (uint32_t j = 0; j < miss_count; j++) {
      if (!jobs[j].ok) {
        ok = fail(error, "", ms_strbuild_span(&jobs[j].why));
        break;
      }
    }
  }

  if (ok && tables_set_missed) {
    MsStrBuild ts_why = ms_strbuild_new();
    if (!link_emit_tables_set(llvm, table_symbols, ncgus, ms_strbuild_span(&objects[ncgus]), &ts_why)) {
      ok = fail(error, "", ms_strbuild_span(&ts_why));
    }
    ms_strbuild_free(&ts_why);
  }

  for (uint32_t j = 0; ok && use_cache && j < miss_count; j++) {
    const uint32_t u = jobs[j].unit_index;
    ok = verify_and_store_object(cache, unit_keys[u], jobs[j].object, &objects[u], keep_keys, keep_count, any_stored,
                                 error);
  }
  if (ok && use_cache && tables_set_missed) {
    ok = verify_and_store_object(cache, unit_keys[ncgus], ms_strbuild_span(&objects[ncgus]), &objects[ncgus],
                                 keep_keys, keep_count, any_stored, error);
  }

  for (uint32_t j = 0; j < miss_count; j++) {
    ms_strbuild_free(&jobs[j].why);
  }
  for (uint32_t u = 0; use_cache && u < ncgus + (multi ? 1u : 0u); u++) {
    __builtin_memcpy(obj_keys[u], unit_keys[u], MS_CACHE_KEY_LEN);
  }
  ms_free(table_symbols);
  ms_free(jobs);
  ms_free(unit_keys);
  return ok;
}

/* The shared Cranelift library a Debug build generates code with: `MS_CRANELIFT` names one, otherwise the one installed
 * beside ms, or in a build tree the one `make build` fetched (MS_BUILD_CRANELIFT). A missing file fails the build
 * naming the path; Debug never falls back to LLVM. */
static MsSpan cranelift_library(void) {
  static MsString chosen;
  static bool known;
  if (known) {
    return ms_string_span(&chosen);
  }
  known = true;
  MsString named = ms_string_empty();
  if (ms_env_get("MS_CRANELIFT", &named) && ms_string_span(&named).len != 0) {
    chosen = named;
    return ms_string_span(&chosen);
  }
  ms_string_release(&named);
  MsStrBuild path = ms_strbuild_new();
  MsStrBuild root = ms_strbuild_new();
  if (ms_install_root(&root)) {
    ms_install_cranelift(ms_strbuild_span(&root), &path);
  } else {
    ms_strbuild_append_text(&path, MS_BUILD_CRANELIFT);
  }
  chosen = ms_strbuild_finish(&path);
  ms_strbuild_free(&root);
  return ms_string_span(&chosen);
}

BackendOptions ms_pipeline_backend_options(const MsLinkRequest *request) {
  /* A Release build trusts the passes; a Debug build checks the finished module once. */
  return (BackendOptions){.optimize = true, .compact = request->build_type == MS_BUILD_DEBUG,
                          .verify_final = request->build_type == MS_BUILD_DEBUG,
                          .tests = request->tests, .bench = request->bench,
                          .count_ops = request->count_ops || ops_from_environment(),
                          .wide_leaves = wide_leaves(request->build_type == MS_BUILD_DEBUG),
                          .wide_hide = request->build_type == MS_BUILD_DEBUG,
                          .poison_slots = poison_from_environment(),
                          .cranelift = request->build_type == MS_BUILD_DEBUG ? cranelift_library() : ms_span_of(NULL, 0)};
}

static void open_pipeline_cache(const MsLinkRequest *request, MsCache *cache) {
  const MsCacheMode mode = ms_cache_mode_from_env();
  if (mode == MS_CACHE_OFF) {
    *cache = (MsCache){.mode = MS_CACHE_OFF};
    return;
  }
  MsSpan entry_file = request->source_path;
  if (entry_file.len == 0 && request->program != NULL && request->entry < request->program->modules.len) {
    entry_file = ms_names_span(request->program->names, request->program->modules.ptr[request->entry].file);
  }
  MsStrBuild cache_root = ms_strbuild_new();
  ms_cli_cache_root(entry_file, &cache_root);
  const MsSpan compiler_id = ms_cache_compiler_id(ms_span_of_text(MS_VERSION));
  ms_cache_open(cache, ms_strbuild_span(&cache_root), compiler_id, mode, ms_cache_max_bytes_from_env());
  ms_strbuild_free(&cache_root);
}

/* The shared LLVM library of this run: `MS_LLVM`, else the one installed beside ms (a build tree: the one `make build`
 * fetched). `installed` and `storage` hold the text and are the caller's to release. */
static MsSpan llvm_library(MsStrBuild *installed, MsString *storage) {
  MsStrBuild root = ms_strbuild_new();
  if (ms_install_root(&root)) {
    ms_install_llvm(ms_strbuild_span(&root), installed);
  } else {
    ms_strbuild_append_text(installed, MS_BUILD_LLVM);
  }
  ms_strbuild_free(&root);
  return choose_llvm(ms_strbuild_span(installed), storage);
}

/* The back-end options of a build: `ms_pipeline_backend_options` and the unit split. */
static BackendOptions program_backend(const MsLinkRequest *request) {
  BackendOptions backend = ms_pipeline_backend_options(request);
  unit_limits(&backend);
  return backend;
}

/* The key of the whole-program build of `request`, or false when none can be made: the cache is off, or the graph has
 * diagnostics (a build that fails is never cached). */
static bool program_key(const MsLinkRequest *request, const BackendOptions *backend, const MsCache *cache, MsSpan llvm,
                        MsObjectKey key) {
  const MsGraph *graph = request->graph;
  if (cache->mode == MS_CACHE_OFF || graph == NULL || graph->diagnostic_count != 0 || graph->count == 0) {
    return false;
  }
  const bool cranelift = backend->cranelift.len != 0;
  ms_cli_program_key(ms_string_span(&cache->compiler_id), cranelift ? backend->cranelift : llvm, cranelift ? "cl" : "llvm",
                     emit_host_triple(), backend, graph, key);
  return true;
}

/* The objects the manifest stored for `key` lists, in link order, when every one is still cached (their mtimes are
 * refreshed); `*count` of them, in a new array the caller frees. NULL otherwise. Only in ON mode. */
static MsStrBuild *manifest_objects(const MsCache *cache, const MsObjectKey key, uint32_t *count) {
  MsStrBuild text = ms_strbuild_new();
  MsObjectKey *keys = NULL;
  MsStrBuild *objects = NULL;
  *count = 0;
  if (ms_cache_link_lookup(cache, ms_span_of(key, MS_CACHE_KEY_LEN), &text) &&
      ms_link_manifest_parse(ms_strbuild_span(&text), &keys, count)) {
    objects = ms_alloc((size_t)*count * sizeof *objects);
    uint32_t found = 0;
    while (found < *count) {
      objects[found] = ms_strbuild_new();
      if (!ms_cache_lookup(cache, ms_span_of(keys[found], MS_CACHE_KEY_LEN), &objects[found])) {
        ms_strbuild_free(&objects[found]);
        break;
      }
      found++;
    }
    if (found < *count) {
      for (uint32_t i = 0; i < found; i++) {
        ms_strbuild_free(&objects[i]);
      }
      ms_free(objects);
      objects = NULL;
    }
  }
  ms_free(keys);
  ms_strbuild_free(&text);
  return objects;
}

/* Whether every object is a file of the cache (a scratch object, which a read-only cache leaves, has no key to list). */
static bool all_cached(const MsCache *cache, const MsStrBuild *objects, uint32_t count) {
  for (uint32_t u = 0; u < count; u++) {
    if (!ms_span_starts_with(ms_strbuild_span(&objects[u]), ms_string_span(&cache->obj_dir))) {
      return false;
    }
  }
  return true;
}

/* Stores the manifest of a finished build; `MS_CACHE=verify` instead checks it against the stored one. */
static bool store_manifest(MsCache *cache, const MsObjectKey key, const MsObjectKey *obj_keys, uint32_t count,
                           bool *stored, MsSpan *error) {
  MsStrBuild text = ms_strbuild_new();
  ms_link_manifest_format(obj_keys, count, &text);
  const MsSpan key_span = ms_span_of(key, MS_CACHE_KEY_LEN);
  MsStrBuild why = ms_strbuild_new();
  bool ok = ms_cache_link_verify_bytes(cache, key_span, ms_strbuild_span(&text), &why) ||
            fail(error, "", ms_strbuild_span(&why));
  if (ok && cache->mode != MS_CACHE_OFF && cache->writable && ms_cache_link_store(cache, key_span, ms_strbuild_span(&text))) {
    *stored = true;
  }
  ms_strbuild_free(&why);
  ms_strbuild_free(&text);
  return ok;
}

bool ms_pipeline_cached(const MsLinkRequest *request) {
  MsCache cache = {0};
  open_pipeline_cache(request, &cache);
  const BackendOptions backend = program_backend(request);
  MsString llvm_storage;
  MsStrBuild llvm_installed = ms_strbuild_new();
  const MsSpan llvm = llvm_library(&llvm_installed, &llvm_storage);
  MsObjectKey key;
  uint32_t count = 0;
  MsStrBuild *objects = cache.mode == MS_CACHE_ON && program_key(request, &backend, &cache, llvm, key)
                            ? manifest_objects(&cache, key, &count)
                            : NULL;
  for (uint32_t i = 0; objects != NULL && i < count; i++) {
    ms_strbuild_free(&objects[i]);
  }
  ms_free(objects);
  ms_string_release(&llvm_storage);
  ms_strbuild_free(&llvm_installed);
  ms_cache_close(&cache);
  return objects != NULL;
}

bool ms_pipeline_link(const MsLinkRequest *request, MsSpan *error) {
  const bool report = ms_build_times_enabled();
  int64_t mark = ms_clock_ns();
  MsCache cache = {0};
  open_pipeline_cache(request, &cache);
  MsStrBuild why = ms_strbuild_new();
  BackendOptions backend = program_backend(request);
  backend.cache = &cache;
  MsString llvm_storage;
  MsStrBuild llvm_installed = ms_strbuild_new();
  const MsSpan llvm = llvm_library(&llvm_installed, &llvm_storage);
  /* The objects of an unchanged program are in the cache: the manifest stored for its key lists them, and the program
   * need not even have been checked. */
  MsObjectKey prog_key;
  const bool keyed = program_key(request, &backend, &cache, llvm, prog_key);
  uint32_t manifest_count = 0;
  MsStrBuild *manifest = keyed && cache.mode == MS_CACHE_ON ? manifest_objects(&cache, prog_key, &manifest_count) : NULL;
  BackendProgram program = {0};
  bool compiled = false;
  bool ok = true;
  if (manifest != NULL) {
    if (report) {
      (void)fprintf(stderr, "link cache: hit (%u objects)\n", manifest_count);
    }
  } else if (request->program == NULL) {
    ok = fail(error, "the cached objects of this program are gone; build it again", ms_span_of(NULL, 0));
  } else {
    ok = ms_backend_compile(request->program, request->entry, &backend, &program, &why) ||
         fail(error, "", ms_strbuild_span(&why));
    compiled = true;
  }
  ms_build_time_step(report, "codegen", &mark);

  MsString lld_storage, files_storage, runtime_storage;
  MsStrBuild lld_installed = ms_strbuild_new();
  MsStrBuild files_installed = ms_strbuild_new(), runtime_installed = ms_strbuild_new();
  MsString scratch = ms_string_empty();
  /* Installed beside its files, ms uses those; a build tree keeps the paths it was built with and PATH. */
  MsStrBuild root = ms_strbuild_new();
  const bool installed = ms_install_root(&root);
  const MsSpan root_span = ms_strbuild_span(&root);
  MsSpan lld_fallback = ms_span_of_text("lld");
  MsSpan files_fallback = ms_span_of_text(MS_BUILD_FILES);
  MsSpan runtime_fallback = ms_span_of_text(request->static_libc ? MS_BUILD_RUNTIME_STATIC : MS_BUILD_RUNTIME);
  if (installed) {
    ms_install_tool(root_span, "lld", &lld_installed);
    ms_path_append_joined(&files_installed, root_span, ms_span_of_text("files"));
    (void)ms_install_runtime(root_span, request->static_libc, &runtime_installed);
    lld_fallback = ms_strbuild_span(&lld_installed);
    files_fallback = ms_strbuild_span(&files_installed);
    runtime_fallback = ms_strbuild_span(&runtime_installed);
  }
  const MsSpan lld = setting("MS_LLD", lld_fallback, &lld_storage);
  const MsSpan files = setting("MS_FILES", files_fallback, &files_storage);
  const MsSpan runtime = setting("MS_RUNTIME", runtime_fallback, &runtime_storage);

  const uint32_t nobjects = !ok                ? 0u
                            : manifest != NULL ? manifest_count
                            : program.native   ? program.nunits
                                               : program.plan.ncgus + (program.plan.multi ? 1u : 0u);
  MsStrBuild *objects = nobjects > 0 ? ms_alloc((size_t)nobjects * sizeof *objects) : NULL;
  for (uint32_t u = 0; u < nobjects; u++) {
    objects[u] = ms_strbuild_new();
  }
  CacheKeyBytes *keep_keys = nobjects > 0 ? ms_alloc((size_t)(nobjects + 1) * sizeof *keep_keys) : NULL;
  MsObjectKey *obj_keys = nobjects > 0 ? ms_alloc_zeroed((size_t)nobjects * sizeof *obj_keys) : NULL; /* by object, for the manifest */
  for (uint32_t u = 0; manifest != NULL && u < nobjects; u++) {
    ms_strbuild_free(&objects[u]);
    objects[u] = manifest[u]; /* the cached paths move over */
  }
  ms_free(manifest);
  uint32_t keep_count = 0;
  uint32_t cache_hits = 0;
  uint32_t cache_misses = 0;
  bool any_stored = false;

  if (ok && compiled && program.native) {
    for (uint32_t u = 0; ok && u < program.nunits; u++) {
      const BackendUnit *unit = &program.units[u];
      __builtin_memcpy(obj_keys[u], unit->cache_key, MS_CACHE_KEY_LEN);
      if (unit->cache_hit) {
        cache_hits++;
        __builtin_memcpy(keep_keys[keep_count++], unit->cache_key, MS_CACHE_KEY_LEN);
      } else if (cache.mode != MS_CACHE_OFF) {
        cache_misses++;
      }
      if (unit->cache_stored) {
        __builtin_memcpy(keep_keys[keep_count++], unit->cache_key, MS_CACHE_KEY_LEN);
        any_stored = true;
      }
      if (ms_string_span(&unit->cached_object).len != 0) {
        ms_strbuild_append(&objects[u], ms_string_span(&unit->cached_object));
      } else {
        ok = ensure_scratch(request->output, &scratch, error);
        if (ok) {
          char name[32];
          snprintf(name, sizeof name, program.nunits > 1 ? "cgu.%u.o" : "program.o", u);
          ms_path_append_joined(&objects[u], ms_string_span(&scratch), ms_span_of_text(name));
          ok = ms_file_write(ms_strbuild_span(&objects[u]), ms_strbuild_span(&unit->object)) ||
               fail(error, "cannot write the object file", ms_span_of(NULL, 0));
        }
      }
    }
  } else if (ok && compiled) {
    ok = make_objects(request, &program, llvm, &cache, &scratch, objects, obj_keys, keep_keys, &keep_count, &cache_hits,
                      &cache_misses, &any_stored, error);
  }
  if (ok && report && cache.mode != MS_CACHE_OFF) {
    (void)fprintf(stderr, "cache: %u hit, %u miss\n", cache_hits, cache_misses);
  }
  ms_build_time_step(report, "object", &mark);

  MsSpanList inputs = {0};
  for (uint32_t u = 1; ok && u < nobjects; u++) {
    ms_span_list_push(&inputs, ms_strbuild_span(&objects[u]));
  }
  if (ok && nobjects > 0) {
    collect_inputs(request, runtime, &inputs);
    const LinkOptions link = {.lld = lld, .llvm = llvm, .files = files,
                              .strip = request->build_type == MS_BUILD_MINSIZEREL,
                              .quick = request->build_type == MS_BUILD_DEBUG,
                              .musl = request->static_libc};
    const LinkRequest job = {.object = ms_strbuild_span(&objects[0]), .inputs = inputs.ptr, .input_count = inputs.len,
                             .output = request->output, .temporary = request->temporary};
    MsStrBuild link_why = ms_strbuild_new();
    ok = link_executable(&link, &job, &link_why) || fail(error, "", ms_strbuild_span(&link_why));
    ms_strbuild_free(&link_why);
  }
  ms_span_list_free(&inputs);
  ms_build_time_step(report, "link", &mark);

  if (ok && compiled && keyed && nobjects > 0 && all_cached(&cache, objects, nobjects)) {
    ok = store_manifest(&cache, prog_key, obj_keys, nobjects, &any_stored, error);
    if (any_stored) {
      __builtin_memcpy(keep_keys[keep_count++], prog_key, MS_CACHE_KEY_LEN);
    }
  }

  if (ok && any_stored && keep_count > 0) {
    MsSpan *keep_spans = ms_alloc((size_t)keep_count * sizeof *keep_spans);
    for (uint32_t i = 0; i < keep_count; i++) {
      keep_spans[i] = ms_span_of(keep_keys[i], MS_CACHE_KEY_LEN);
    }
    ms_cache_prune(&cache, keep_spans, keep_count);
    ms_free(keep_spans);
  }
  if (ms_string_span(&scratch).len != 0) {
    ms_path_remove_tree(ms_string_span(&scratch));
  }
  ms_string_release(&scratch);
  for (uint32_t u = 0; u < nobjects; u++) {
    ms_strbuild_free(&objects[u]);
  }
  ms_free(objects);
  ms_free(obj_keys);
  ms_free(keep_keys);
  ms_string_release(&runtime_storage);
  ms_strbuild_free(&root);
  ms_strbuild_free(&runtime_installed);
  ms_strbuild_free(&files_installed);
  ms_strbuild_free(&lld_installed);
  ms_string_release(&files_storage);
  ms_string_release(&lld_storage);
  ms_string_release(&llvm_storage);
  ms_strbuild_free(&llvm_installed);
  if (compiled) {
    ms_backend_program_free(&program);
  }
  ms_strbuild_free(&why);
  ms_cache_close(&cache);
  return ok;
}
