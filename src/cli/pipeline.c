/* cli/pipeline.c: see pipeline.h. */
#define _POSIX_C_SOURCE 200809L

#include "cli/pipeline.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "base/alloc.h"
#include "base/cache.h"
#include "base/clock.h"
#include "base/dir.h"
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

/* The build's scratch files go beside the output, never in the working directory, which may be the input's own. */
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
 * module). `MS_WIDE_LEAVES` sets another number (0: never). */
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
                                    uint32_t *cached_objects, bool *any_stored, MsSpan *error) {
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
      (*cached_objects)++;
      *any_stored = true;
    }
    ms_strbuild_free(&stored_path);
  }
  ms_bytes_free(&fresh);
  return ok;
}

/* Compiles every missed LLVM CGU (and `tables_set.o` when `program->plan.multi`) into `objects[0..nobjects-1]`. */
static bool make_objects(const MsLinkRequest *request, const BackendProgram *program, MsSpan llvm, MsCache *cache,
                         MsString *scratch, MsStrBuild *objects, CacheKeyBytes *ordered_keys,
                         CacheKeyBytes *keep_keys, uint32_t *keep_count, uint32_t *cached_objects,
                         bool *all_have_keys, uint32_t *hits, uint32_t *misses, bool *any_stored, MsSpan *error) {
  const bool debug = request->build_type == MS_BUILD_DEBUG;
  const bool use_cache = cache != NULL && cache->mode != MS_CACHE_OFF && llvm.len != 0;
  if (!use_cache) {
    *all_have_keys = false;
  }
  const MsSpan triple = emit_host_triple();
  const uint32_t ncgus = program->plan.ncgus;
  const bool multi = program->plan.multi;

  CacheKeyBytes *unit_keys = ms_alloc((size_t)(ncgus + 1) * sizeof *unit_keys);
  UnitJob *jobs = ms_alloc((size_t)(ncgus + 1) * sizeof *jobs);
  uint32_t miss_count = 0;
  bool ok = true;

  for (uint32_t u = 0; u < ncgus; u++) {
    const MirCgu *cgu = &program->plan.cgus[u];
    const BackendUnit *unit = &program->units[u];
    const ObjectOptions opts = {.llvm = llvm, .speed = true, .vectorize = !debug,
                                .module = &program->module, .cgu = cgu, .tables = &cgu->tables};
    if (use_cache && unit->has_key) {
      __builtin_memcpy(unit_keys[u], unit->cache_key, MS_CACHE_KEY_LEN);
      if (ordered_keys != NULL) {
        __builtin_memcpy(ordered_keys[u], unit_keys[u], MS_CACHE_KEY_LEN);
      }
      if (unit->cache_hit && ms_string_span(&unit->cached_object).len != 0) {
        ms_strbuild_clear(&objects[u]);
        ms_strbuild_append(&objects[u], ms_string_span(&unit->cached_object));
        __builtin_memcpy(keep_keys[(*keep_count)++], unit_keys[u], MS_CACHE_KEY_LEN);
        (*cached_objects)++;
        (*hits)++;
        continue;
      }
    } else {
      *all_have_keys = false;
    }
    if (!ensure_scratch(request->output, scratch, error)) {
      ok = false;
      break;
    }
    char name[32];
    snprintf(name, sizeof name, multi ? "cgu.%u.o" : "program.o", u);
    ms_strbuild_clear(&objects[u]);
    ms_path_append_joined(&objects[u], ms_string_span(scratch), ms_span_of_text(name));
    jobs[miss_count++] = (UnitJob){.options = opts, .ir = ms_strbuild_span(&unit->ir),
                                   .object = ms_strbuild_span(&objects[u]),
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
      ms_cli_tables_set_key(ms_string_span(&cache->compiler_id), ms_cli_backend_binary_id(false, llvm), triple, "llvm",
                            table_symbols, ncgus, unit_keys[ncgus]);
      if (ordered_keys != NULL) {
        __builtin_memcpy(ordered_keys[ncgus], unit_keys[ncgus], MS_CACHE_KEY_LEN);
      }
      if (cache->mode == MS_CACHE_ON) {
        MsStrBuild cached_path = ms_strbuild_new();
        if (ms_cache_lookup(cache, ms_span_of(unit_keys[ncgus], MS_CACHE_KEY_LEN), &cached_path)) {
          ms_strbuild_clear(&objects[ncgus]);
          ms_strbuild_append(&objects[ncgus], ms_strbuild_span(&cached_path));
          ms_strbuild_free(&cached_path);
          __builtin_memcpy(keep_keys[(*keep_count)++], unit_keys[ncgus], MS_CACHE_KEY_LEN);
          (*cached_objects)++;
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
    if (program->units[u].has_key) {
      ok = verify_and_store_object(cache, unit_keys[u], jobs[j].object, &objects[u], keep_keys, keep_count,
                                   cached_objects, any_stored, error);
    }
  }
  if (ok && use_cache && tables_set_missed) {
    ok = verify_and_store_object(cache, unit_keys[ncgus], ms_strbuild_span(&objects[ncgus]), &objects[ncgus],
                                 keep_keys, keep_count, cached_objects, any_stored, error);
  }

  for (uint32_t j = 0; j < miss_count; j++) {
    ms_strbuild_free(&jobs[j].why);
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
  return (BackendOptions){.optimize = true, .unchecked = request->build_type == MS_BUILD_RELEASEFAST,
                          .compact = request->build_type == MS_BUILD_DEBUG,
                          .verify_final = request->build_type == MS_BUILD_DEBUG,
                          .tests = request->tests, .bench = request->bench,
                          .count_ops = request->count_ops || ops_from_environment(),
                          .wide_leaves = wide_leaves(request->build_type == MS_BUILD_DEBUG),
                          .poison_slots = poison_from_environment(),
                          .cranelift = request->build_type == MS_BUILD_DEBUG ? cranelift_library() : ms_span_of(NULL, 0)};
}

typedef struct LinkTools {
  MsStrBuild root;
  MsStrBuild lld_installed;
  MsStrBuild files_installed;
  MsStrBuild runtime_installed;
  MsStrBuild llvm_installed;
  MsString lld_storage;
  MsString files_storage;
  MsString runtime_storage;
  MsString llvm_storage;
  MsSpan llvm;
  MsSpan lld;
  MsSpan files;
  MsSpan runtime;
} LinkTools;

static void resolve_link_tools(bool static_libc, LinkTools *t) {
  *t = (LinkTools){
      .root = ms_strbuild_new(),
      .lld_installed = ms_strbuild_new(),
      .files_installed = ms_strbuild_new(),
      .runtime_installed = ms_strbuild_new(),
      .llvm_installed = ms_strbuild_new(),
      .lld_storage = ms_string_empty(),
      .files_storage = ms_string_empty(),
      .runtime_storage = ms_string_empty(),
      .llvm_storage = ms_string_empty(),
  };
  /* Installed beside its files, ms uses those; a build tree keeps the paths it was built with and PATH. */
  const bool installed = ms_install_root(&t->root);
  const MsSpan root_span = ms_strbuild_span(&t->root);
  MsSpan lld_fallback = ms_span_of_text("lld");
  MsSpan files_fallback = ms_span_of_text(MS_BUILD_FILES);
  MsSpan runtime_fallback = ms_span_of_text(static_libc ? MS_BUILD_RUNTIME_STATIC : MS_BUILD_RUNTIME);
  if (installed) {
    ms_install_tool(root_span, "lld", &t->lld_installed);
    ms_path_append_joined(&t->files_installed, root_span, ms_span_of_text("files"));
    (void)ms_install_runtime(root_span, static_libc, &t->runtime_installed);
    lld_fallback = ms_strbuild_span(&t->lld_installed);
    files_fallback = ms_strbuild_span(&t->files_installed);
    runtime_fallback = ms_strbuild_span(&t->runtime_installed);
    ms_install_llvm(root_span, &t->llvm_installed);
  } else {
    ms_strbuild_append_text(&t->llvm_installed, MS_BUILD_LLVM); /* a build tree: the library `make build` fetched */
  }
  t->llvm = choose_llvm(ms_strbuild_span(&t->llvm_installed), &t->llvm_storage);
  t->lld = setting("MS_LLD", lld_fallback, &t->lld_storage);
  t->files = setting("MS_FILES", files_fallback, &t->files_storage);
  t->runtime = setting("MS_RUNTIME", runtime_fallback, &t->runtime_storage);
}

static void free_link_tools(LinkTools *t) {
  ms_string_release(&t->runtime_storage);
  ms_string_release(&t->files_storage);
  ms_string_release(&t->lld_storage);
  ms_string_release(&t->llvm_storage);
  ms_strbuild_free(&t->root);
  ms_strbuild_free(&t->runtime_installed);
  ms_strbuild_free(&t->files_installed);
  ms_strbuild_free(&t->lld_installed);
  ms_strbuild_free(&t->llvm_installed);
}

static void open_cache_for_path(MsSpan entry_file, MsCacheMode mode, MsCache *cache) {
  if (mode == MS_CACHE_OFF) {
    *cache = (MsCache){.mode = MS_CACHE_OFF};
    return;
  }
  MsStrBuild cache_root = ms_strbuild_new();
  ms_cli_cache_root(entry_file, &cache_root);
  const MsSpan compiler_id = ms_cache_compiler_id(ms_span_of_text(MS_VERSION));
  ms_cache_open(cache, ms_strbuild_span(&cache_root), compiler_id, mode, ms_cache_max_bytes_from_env());
  ms_strbuild_free(&cache_root);
}

static void open_pipeline_cache(const MsLinkRequest *request, MsCache *cache) {
  MsSpan entry_file = request->source_path;
  if (entry_file.len == 0 && request->program != NULL && request->entry < request->program->modules.len) {
    entry_file = ms_names_span(request->program->names, request->program->modules.ptr[request->entry].file);
  }
  open_cache_for_path(entry_file, ms_cache_mode_from_env(), cache);
}

static void compute_link_key(const MsGraph *graph, MsSpan compiler_id, MsSpan llvm, MsBuildType build_type, bool tests,
                             bool bench, bool count_ops, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  const bool debug = build_type == MS_BUILD_DEBUG;
  BackendOptions limits = {0};
  unit_limits(&limits);
  const MsLinkKeyOptions opts = {
      .graph = graph,
      .compiler_id = compiler_id,
      .backend_path = debug ? cranelift_library() : llvm,
      .triple = emit_host_triple(),
      .build_type = (uint32_t)build_type,
      .is_cranelift = debug,
      .tests = tests,
      .bench = bench,
      .count_ops = count_ops || ops_from_environment(),
      .wide_leaves = wide_leaves(debug),
      .poison_slots = poison_from_environment(),
      .units = limits.units,
      .unit_bytes = limits.unit_bytes,
  };
  ms_cli_link_manifest_key(&opts, out_key);
}

static void append_runtime_and_extra(MsSpan runtime, const MsGraph *graph, const MsSpan *extra, size_t extra_count,
                                     MsSpanList *inputs) {
  size_t start = 0;
  for (size_t at = 0; at <= runtime.len; at++) {
    if (at == runtime.len || runtime.ptr[at] == LIST_SEPARATOR) {
      if (at > start) {
        ms_span_list_push(inputs, ms_span_of(runtime.ptr + start, at - start));
      }
      start = at + 1;
    }
  }
  for (size_t index = 0; graph != NULL && index < graph->link_count; index++) {
    ms_span_list_push(inputs, graph->link_files[index]);
  }
  for (size_t index = 0; index < extra_count; index++) {
    ms_span_list_push(inputs, extra[index]);
  }
}

static bool copy_probe_enabled(void) {
  MsString value = ms_string_empty();
  const bool on = ms_env_get("MS_COPY_PROBE", &value) && ms_string_span(&value).len != 0;
  ms_string_release(&value);
  return on;
}

bool ms_pipeline_probe_test_names(const MsLinkCacheRequest *request, MsArena *arena, MsSpanList *out_tests) {
  if (request->graph == NULL || copy_probe_enabled()) return false;
  const MsCacheMode mode = ms_cache_mode_from_env();
  if (mode != MS_CACHE_ON) return false;

  MsCache cache = {0};
  const MsSpan source = request->source_path.len > 0
                            ? request->source_path
                            : ms_pipeline_source_path(request->graph, ms_pipeline_graph_entry_index(request->graph));
  open_cache_for_path(source, mode, &cache);
  if (cache.mode != MS_CACHE_ON) {
    ms_cache_close(&cache);
    return false;
  }

  LinkTools tools;
  resolve_link_tools(request->static_libc, &tools);
  uint8_t link_key[MS_CACHE_KEY_LEN];
  compute_link_key(request->graph, ms_string_span(&cache.compiler_id), tools.llvm, request->build_type,
                   request->tests, request->bench, request->count_ops, link_key);

  MsStrBuild manifest = ms_strbuild_new();
  bool hit = ms_cache_link_lookup(&cache, ms_span_of(link_key, MS_CACHE_KEY_LEN), &manifest);
  CacheKeyBytes *obj_keys = NULL;
  uint32_t nobjects = 0;
  const size_t saved_len = out_tests->len;
  if (hit) {
    hit = ms_cli_decode_link_manifest(ms_strbuild_span(&manifest), &obj_keys, &nobjects, arena, out_tests);
  }
  ms_strbuild_free(&manifest);

  for (uint32_t u = 0; hit && u < nobjects; u++) {
    MsStrBuild probe = ms_strbuild_new();
    if (!ms_cache_lookup(&cache, ms_span_of(obj_keys[u], MS_CACHE_KEY_LEN), &probe)) {
      hit = false;
    }
    ms_strbuild_free(&probe);
  }
  ms_free(obj_keys);
  if (!hit) {
    out_tests->len = saved_len;
  }
  free_link_tools(&tools);
  ms_cache_close(&cache);
  return hit;
}

bool ms_pipeline_try_link_cached(const MsLinkCacheRequest *request, MsSpan *error) {
  *error = (MsSpan){0};
  if (request->graph == NULL || copy_probe_enabled()) return false;
  const MsCacheMode mode = ms_cache_mode_from_env();
  if (mode != MS_CACHE_ON) return false;

  const bool report = ms_build_times_enabled();
  int64_t mark = ms_clock_ns();
  MsCache cache = {0};
  const MsSpan source = request->source_path.len > 0
                            ? request->source_path
                            : ms_pipeline_source_path(request->graph, ms_pipeline_graph_entry_index(request->graph));
  open_cache_for_path(source, mode, &cache);
  if (cache.mode != MS_CACHE_ON) {
    ms_cache_close(&cache);
    return false;
  }

  LinkTools tools;
  resolve_link_tools(request->static_libc, &tools);

  uint8_t link_key[MS_CACHE_KEY_LEN];
  compute_link_key(request->graph, ms_string_span(&cache.compiler_id), tools.llvm, request->build_type,
                   request->tests, request->bench, request->count_ops, link_key);

  const MsOutputStampInputs stamp_in = {
      .link_key = link_key,
      .lld = tools.lld,
      .files = tools.files,
      .runtime = tools.runtime,
      .graph = request->graph,
      .extra_link = request->link,
      .extra_link_count = request->link_count,
      .static_libc = request->static_libc,
      .strip = request->build_type == MS_BUILD_MINSIZEREL,
      .quick = request->build_type == MS_BUILD_DEBUG,
      .output = request->output,
  };
  if (!request->temporary && ms_cli_output_stamp_hit(&cache, &stamp_in, NULL)) {
    if (report) {
      (void)fprintf(stderr, "link cache: hit (output up to date)\n");
    }
    ms_build_time_step(report, "  link-cache", &mark);
    free_link_tools(&tools);
    ms_cache_close(&cache);
    return true;
  }

  MsStrBuild manifest = ms_strbuild_new();
  bool hit = ms_cache_link_lookup(&cache, ms_span_of(link_key, MS_CACHE_KEY_LEN), &manifest);
  CacheKeyBytes *obj_keys = NULL;
  uint32_t nobjects = 0;
  if (hit) {
    hit = ms_cli_decode_link_manifest(ms_strbuild_span(&manifest), &obj_keys, &nobjects, NULL, NULL);
  }
  ms_strbuild_free(&manifest);

  MsStrBuild *objects = hit ? ms_alloc((size_t)nobjects * sizeof *objects) : NULL;
  for (uint32_t u = 0; hit && u < nobjects; u++) {
    objects[u] = ms_strbuild_new();
    if (!ms_cache_lookup(&cache, ms_span_of(obj_keys[u], MS_CACHE_KEY_LEN), &objects[u])) {
      for (uint32_t k = 0; k <= u; k++) {
        ms_strbuild_free(&objects[k]);
      }
      ms_free(objects);
      objects = NULL;
      hit = false;
      break;
    }
  }
  ms_free(obj_keys);

  if (!hit) {
    free_link_tools(&tools);
    ms_cache_close(&cache);
    return false;
  }

  if (report) {
    (void)fprintf(stderr, "link cache: hit (%u objs)\n", nobjects);
  }
  ms_build_time_step(report, "  link-cache", &mark);

  bool ok = true;
  const MsSpan out_parent = ms_path_parent(request->output);
  if (out_parent.len > 0 && !ms_dir_make_all(out_parent)) {
    MsStrBuild detail = ms_strbuild_new();
    ms_strbuild_append(&detail, out_parent);
    ms_strbuild_append_text(&detail, "; check that its parent is writable");
    ok = fail(error, "cannot create the output directory ", ms_strbuild_span(&detail));
    ms_strbuild_free(&detail);
  }
  if (ok) {
    MsSpanList inputs = {0};
    for (uint32_t u = 1; u < nobjects; u++) {
      ms_span_list_push(&inputs, ms_strbuild_span(&objects[u]));
    }
    append_runtime_and_extra(tools.runtime, request->graph, request->link, request->link_count, &inputs);
    const LinkOptions link = {.lld = tools.lld, .llvm = tools.llvm, .files = tools.files,
                              .strip = request->build_type == MS_BUILD_MINSIZEREL,
                              .quick = request->build_type == MS_BUILD_DEBUG,
                              .musl = request->static_libc};
    const LinkRequest job = {.object = ms_strbuild_span(&objects[0]), .inputs = inputs.ptr, .input_count = inputs.len,
                             .output = request->output, .temporary = request->temporary};
    MsStrBuild link_why = ms_strbuild_new();
    ok = link_executable(&link, &job, &link_why) || fail(error, "", ms_strbuild_span(&link_why));
    ms_strbuild_free(&link_why);
    ms_span_list_free(&inputs);
    ms_build_time_step(report, "link", &mark);
    if (ok && !request->temporary) {
      (void)ms_cli_output_stamp_save(&cache, &stamp_in, NULL);
    }
  }

  for (uint32_t u = 0; u < nobjects; u++) {
    ms_strbuild_free(&objects[u]);
  }
  ms_free(objects);
  free_link_tools(&tools);
  ms_cache_close(&cache);
  return ok;
}

bool ms_pipeline_link(const MsLinkRequest *request, MsSpan *error) {
  const bool report = ms_build_times_enabled();
  int64_t mark = ms_clock_ns();
  MsCache cache = {0};
  open_pipeline_cache(request, &cache);
  LinkTools tools;
  resolve_link_tools(request->static_libc, &tools);
  MsStrBuild why = ms_strbuild_new();
  BackendOptions backend = ms_pipeline_backend_options(request);
  backend.cache = &cache;
  backend.llvm = tools.llvm;
  backend.llvm_vectorize = request->build_type != MS_BUILD_DEBUG;
  unit_limits(&backend);
  BackendProgram program;
  bool ok = ms_backend_compile(request->program, request->entry, &backend, &program, &why) ||
            fail(error, "", ms_strbuild_span(&why));
  ms_build_time_step(report, "codegen", &mark);

  MsString scratch = ms_string_empty();

  const uint32_t nobjects = !ok ? 0u : (program.native ? program.nunits : program.plan.ncgus + (program.plan.multi ? 1u : 0u));
  MsStrBuild *objects = nobjects > 0 ? ms_alloc((size_t)nobjects * sizeof *objects) : NULL;
  for (uint32_t u = 0; u < nobjects; u++) {
    objects[u] = ms_strbuild_new();
  }
  CacheKeyBytes *ordered_keys = nobjects > 0 ? ms_alloc((size_t)nobjects * sizeof *ordered_keys) : NULL;
  CacheKeyBytes *keep_keys = nobjects > 0 ? ms_alloc((size_t)(nobjects + 2) * sizeof *keep_keys) : NULL;
  uint32_t keep_count = 0;
  uint32_t cached_objects = 0;
  bool all_have_keys = cache.mode != MS_CACHE_OFF && nobjects > 0;
  uint32_t cache_hits = 0;
  uint32_t cache_misses = 0;
  bool any_stored = request->mod_any_stored;

  if (ok && program.native) {
    for (uint32_t u = 0; ok && u < program.nunits; u++) {
      const BackendUnit *unit = &program.units[u];
      if (unit->has_key) {
        __builtin_memcpy(ordered_keys[u], unit->cache_key, MS_CACHE_KEY_LEN);
      } else {
        all_have_keys = false;
      }
      if (unit->cache_hit) {
        cache_hits++;
        cached_objects++;
        __builtin_memcpy(keep_keys[keep_count++], unit->cache_key, MS_CACHE_KEY_LEN);
      } else if (cache.mode != MS_CACHE_OFF) {
        cache_misses++;
      }
      if (unit->cache_stored) {
        cached_objects++;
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
  } else if (ok) {
    ok = make_objects(request, &program, tools.llvm, &cache, &scratch, objects, ordered_keys, keep_keys, &keep_count,
                      &cached_objects, &all_have_keys, &cache_hits, &cache_misses, &any_stored, error);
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
    collect_inputs(request, tools.runtime, &inputs);
    const LinkOptions link = {.lld = tools.lld, .llvm = tools.llvm, .files = tools.files,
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

  if (ok && cache.mode != MS_CACHE_OFF && request->graph != NULL && all_have_keys) {
    uint8_t link_key[MS_CACHE_KEY_LEN];
    compute_link_key(request->graph, ms_string_span(&cache.compiler_id), tools.llvm, request->build_type,
                     request->tests, request->bench, request->count_ops, link_key);
    const MsSpan link_key_span = ms_span_of(link_key, MS_CACHE_KEY_LEN);
    MsStrBuild manifest = ms_strbuild_new();
    ms_cli_encode_link_manifest(ordered_keys, nobjects, request->test_names, request->test_name_count, &manifest);
    if (cache.mode == MS_CACHE_VERIFY) {
      MsStrBuild verify_why = ms_strbuild_new();
      if (!ms_cache_link_verify_bytes(&cache, link_key_span, ms_strbuild_span(&manifest), &verify_why)) {
        ok = fail(error, "", ms_strbuild_span(&verify_why));
      }
      ms_strbuild_free(&verify_why);
    }
    if (ok && cache.writable && cached_objects == nobjects) {
      if (ms_cache_link_store(&cache, link_key_span, ms_strbuild_span(&manifest))) {
        __builtin_memcpy(keep_keys[keep_count++], link_key, MS_CACHE_KEY_LEN);
        any_stored = true;
      }
      if (!request->temporary) {
        const MsOutputStampInputs stamp_in = {
            .link_key = link_key,
            .lld = tools.lld,
            .files = tools.files,
            .runtime = tools.runtime,
            .graph = request->graph,
            .extra_link = request->link,
            .extra_link_count = request->link_count,
            .static_libc = request->static_libc,
            .strip = request->build_type == MS_BUILD_MINSIZEREL,
            .quick = request->build_type == MS_BUILD_DEBUG,
            .output = request->output,
        };
        uint8_t stamp_key[MS_CACHE_KEY_LEN];
        if (ms_cli_output_stamp_save(&cache, &stamp_in, stamp_key)) {
          __builtin_memcpy(keep_keys[keep_count++], stamp_key, MS_CACHE_KEY_LEN);
          any_stored = true;
        }
      }
    }
    ms_strbuild_free(&manifest);
  }

  const size_t mod_key_count = request->mod_keep_keys.len / MS_CACHE_KEY_LEN;
  if (ok && any_stored && (keep_count > 0 || mod_key_count > 0)) {
    const size_t total_keep = (size_t)keep_count + mod_key_count;
    MsSpan *keep_spans = ms_alloc(total_keep * sizeof *keep_spans);
    for (uint32_t i = 0; i < keep_count; i++) {
      keep_spans[i] = ms_span_of(keep_keys[i], MS_CACHE_KEY_LEN);
    }
    for (size_t i = 0; i < mod_key_count; i++) {
      keep_spans[keep_count + i] = ms_span_of(request->mod_keep_keys.ptr + i * MS_CACHE_KEY_LEN, MS_CACHE_KEY_LEN);
    }
    ms_cache_prune(&cache, keep_spans, total_keep);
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
  ms_free(ordered_keys);
  ms_free(keep_keys);
  free_link_tools(&tools);
  ms_backend_program_free(&program);
  ms_strbuild_free(&why);
  ms_cache_close(&cache);
  return ok;
}
