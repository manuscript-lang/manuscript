/* driver/pipeline.c: see pipeline.h. */
#define _POSIX_C_SOURCE 200809L

#include "driver/pipeline.h"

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
#include "driver/backend.h"
#include "driver/cache_keys.h"
#include "driver/cache_root.h"
#include "driver/install_layout.h"
#include "driver/link_manifest.h"
#include "compiler/emit/emit.h"
#include "compiler/llvm/llvm_inproc.h"
#include "ms_runtime_paths.h"

#ifndef MS_VERSION
#define MS_VERSION "unknown"
#endif

static MsString error_text = {.low_bits = 0, .tagged = UINT64_C(1) << MS_STRING_TAG_SHIFT}; /* what `ms_pipeline_link` last reported */

static bool fail(MsSpan *error, const char *message, MsSpan detail) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, message);
  ms_strbuild_append(&text, detail);
  ms_string_release(&error_text);
  error_text = ms_strbuild_finish(&text);
  *error = ms_string_span(&error_text);
  return false;
}

/* What the environment variable `name` names or, without it, what `value` already holds. */
static MsSpan setting(const char *name, MsStrBuild *value) {
  MsString named = ms_string_empty();
  if (ms_env_get(name, &named) && ms_string_span(&named).len != 0) {
    ms_strbuild_clear(value);
    ms_strbuild_append(value, ms_string_span(&named));
  }
  ms_string_release(&named);
  return ms_strbuild_span(value);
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
 * module). `MS_WIDE_LEAVES` sets another number (0: never). A string and an interface are two leaves and the emitter
 * reads each as a register pair (`emit_string_op`, `call_string_clone`, the interface ops), so a number below
 * MIN_WIDE_LEAVES would hold values those ops cannot read from a cell: it is raised to the minimum. */
#define DEBUG_WIDE_LEAVES 4u
#define RELEASE_WIDE_LEAVES 8u
#define MIN_WIDE_LEAVES 2u

/* Whether the environment variable `name` is set to something. Then `*number`, when asked for, is the number its
 * value starts with (0 when it starts with none). */
static bool env_number(const char *name, uint32_t *number) {
  MsString value = ms_string_empty();
  const bool set = ms_env_get(name, &value) && ms_string_span(&value).len != 0;
  uint64_t parsed = 0;
  size_t at = 0;
  if (set && number != NULL) {
    const bool read = ms_span_take_u64(ms_string_span(&value), &at, &parsed);
    *number = !read ? 0 : parsed > UINT32_MAX ? UINT32_MAX : (uint32_t)parsed;
  }
  ms_string_release(&value);
  return set;
}

static uint32_t wide_leaves(bool debug) {
  uint32_t number = debug ? DEBUG_WIDE_LEAVES : RELEASE_WIDE_LEAVES;
  (void)env_number("MS_WIDE_LEAVES", &number);
  return number != 0 && number < MIN_WIDE_LEAVES ? MIN_WIDE_LEAVES : number;
}

/* `MS_POISON_SLOTS` (any non-empty value): a stack cell is filled with 0xDD where its occupant is last read, so a view
 * that outlives its slot reads garbage in every build instead of what the optimizer reuses the cell for. It changes
 * the generated code, so use it to find such bugs, not to ship. */
static uint32_t cl_threads_from_environment(void) {
  uint32_t threads = 0;
  (void)env_number("MS_CL_THREADS", &threads);
  return threads;
}

static bool poison_from_environment(void) { return env_number("MS_POISON_SLOTS", NULL); }

/* `MS_UNITS=1` forces single-unit compilation; `MS_UNITS>=2` forces per-file CGUs even for small Release programs.
 * Unset (`units = 0`) gives a Debug program a unit per module (driver/units.c) and uses per-file CGUs for Release programs
 * above ~128 KiB of function IR. */
enum { UNIT_BYTES = 64 << 10 };

static void unit_limits(BackendOptions *backend) {
  uint32_t forced = 0;
  const bool set = env_number("MS_UNITS", &forced);
  backend->units = !set ? 0 : forced < 1 ? 1 : forced;
  backend->unit_bytes = set ? 0 : UNIT_BYTES;
}

typedef uint8_t CacheKeyBytes[MS_CACHE_KEY_LEN];

/* The shared Cranelift library a Debug build generates code with: `MS_CRANELIFT` names one, otherwise the one installed
 * beside ms, or in a build tree the one `make build` fetched (MS_BUILD_CRANELIFT). A missing file fails the build
 * naming the path; Debug never falls back to LLVM. */
static MsSpan cranelift_library(void) {
  static MsStrBuild chosen;
  static bool known;
  if (!known) {
    known = true;
    chosen = ms_strbuild_new();
    MsStrBuild root = ms_strbuild_new();
    if (ms_install_root(&root)) {
      ms_install_cranelift(ms_strbuild_span(&root), &chosen);
    } else {
      ms_strbuild_append_text(&chosen, MS_BUILD_CRANELIFT);
    }
    ms_strbuild_free(&root);
    (void)setting("MS_CRANELIFT", &chosen);
  }
  return ms_strbuild_span(&chosen);
}

/* The CPU an LLVM build targets. `native` is the machine running ms: its name and feature list, so a cache entry made on
 * another CPU is never reused. Any other name goes to LLVM as it is, with its own feature list. A Debug build writes
 * Cranelift code and ignores it. */
static bool resolve_cpu(MsSpan requested, MsSpan llvm, MsSpan *cpu, MsSpan *features) {
  static MsStrBuild name, list;
  static bool have;
  *cpu = requested;
  *features = (MsSpan){0};
  if (!ms_span_is_text(requested, "native")) return true;
  if (!have) {
    name = ms_strbuild_new();
    list = ms_strbuild_new();
    MsStrBuild why = ms_strbuild_new();
    have = llvm_host_cpu(llvm, &name, &list, &why);
    ms_strbuild_free(&why);
    if (!have) return false;
  }
  *cpu = ms_strbuild_span(&name);
  *features = ms_strbuild_span(&list);
  return true;
}

BackendOptions ms_pipeline_backend_options(const MsLinkRequest *request) {
  /* A Release build trusts the passes; a Debug build checks the finished module once. */
  return (BackendOptions){.optimize = true, .unchecked = request->build_type == MS_BUILD_RELEASEFAST,
                          .verify_final = request->build_type == MS_BUILD_DEBUG,
                          .tests = request->tests, .bench = request->bench,
                          .count_ops = request->count_ops || ops_from_environment(),
                          .wide_leaves = wide_leaves(request->build_type == MS_BUILD_DEBUG),
                          .poison_slots = poison_from_environment(), .cl_threads = cl_threads_from_environment(),
                          .cranelift = request->build_type == MS_BUILD_DEBUG ? cranelift_library() : ms_span_of(NULL, 0)};
}

/* The tools and files a link uses: those installed beside ms, or in a build tree the ones it was built with and
 * `lld` from PATH, unless the environment names another. `llvm` is the shared LLVM library ms optimizes and generates
 * code with (a build tree: the one `make build` fetched, MS_BUILD_LLVM). */
typedef struct LinkTools {
  MsStrBuild lld_text, files_text, runtime_text, llvm_text;
  MsSpan llvm, lld, files, runtime;
} LinkTools;

static void resolve_link_tools(bool static_libc, LinkTools *t) {
  *t = (LinkTools){.lld_text = ms_strbuild_new(), .files_text = ms_strbuild_new(),
                   .runtime_text = ms_strbuild_new(), .llvm_text = ms_strbuild_new()};
  MsStrBuild root = ms_strbuild_new();
  if (ms_install_root(&root)) {
    ms_install_tool(ms_strbuild_span(&root), "lld", &t->lld_text);
    ms_path_append_joined(&t->files_text, ms_strbuild_span(&root), ms_span_of_text("files"));
    (void)ms_install_runtime(ms_strbuild_span(&root), static_libc, &t->runtime_text);
    ms_install_llvm(ms_strbuild_span(&root), &t->llvm_text);
  } else {
    ms_strbuild_append_text(&t->lld_text, "lld");
    ms_strbuild_append_text(&t->files_text, MS_BUILD_FILES);
    ms_strbuild_append_text(&t->runtime_text, static_libc ? MS_BUILD_RUNTIME_STATIC : MS_BUILD_RUNTIME);
    ms_strbuild_append_text(&t->llvm_text, MS_BUILD_LLVM);
  }
  ms_strbuild_free(&root);
  t->llvm = setting("MS_LLVM", &t->llvm_text);
  t->lld = setting("MS_LLD", &t->lld_text);
  t->files = setting("MS_FILES", &t->files_text);
  t->runtime = setting("MS_RUNTIME", &t->runtime_text);
}

static void free_link_tools(LinkTools *t) {
  ms_strbuild_free(&t->runtime_text);
  ms_strbuild_free(&t->files_text);
  ms_strbuild_free(&t->lld_text);
  ms_strbuild_free(&t->llvm_text);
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

/* The key a build's `.mslink` manifest and output stamp are filed under. */
static void compute_link_key(const MsLinkCacheRequest *job, const MsCache *cache, const LinkTools *tools,
                             uint8_t out_key[MS_CACHE_KEY_LEN]) {
  const bool debug = job->build_type == MS_BUILD_DEBUG;
  BackendOptions limits = {0};
  unit_limits(&limits);
  if (!debug) (void)resolve_cpu(job->cpu, tools->llvm, &limits.cpu, &limits.features);
  const MsLinkKeyOptions opts = {
      .graph = job->graph,
      .compiler_id = ms_string_span(&cache->compiler_id),
      .backend_path = debug ? cranelift_library() : tools->llvm,
      .triple = emit_host_triple(),
      .build_type = (uint32_t)job->build_type,
      .is_cranelift = debug,
      .tests = job->tests,
      .bench = job->bench,
      .count_ops = job->count_ops || ops_from_environment(),
      .wide_leaves = wide_leaves(debug),
      .poison_slots = poison_from_environment(),
      .units = limits.units,
      .unit_bytes = limits.unit_bytes,
      .cpu = limits.cpu,
      .features = limits.features,
  };
  ms_cli_link_manifest_key(&opts, out_key);
}

static MsOutputStampInputs stamp_inputs(const MsLinkCacheRequest *job, const LinkTools *tools, const uint8_t *link_key) {
  return (MsOutputStampInputs){
      .link_key = link_key,
      .lld = tools->lld,
      .files = tools->files,
      .runtime = tools->runtime,
      .graph = job->graph,
      .extra_link = job->link,
      .extra_link_count = job->link_count,
      .static_libc = job->static_libc,
      .strip = job->build_type == MS_BUILD_MINSIZEREL,
      .quick = job->build_type == MS_BUILD_DEBUG,
      .output = job->output,
  };
}

/* Links `inputs` (the program's object files, the first its own) with the `MS_RUNTIME` archives, the project's link
 * files and the command line's, in that order. Frees `inputs`. */
static bool link_objects(const MsLinkCacheRequest *job, const LinkTools *tools, MsSpanList *inputs, MsSpan *error) {
  size_t at = 0;
  MsSpan archive;
  while (ms_path_list_next(tools->runtime, &at, &archive)) {
    ms_span_list_push(inputs, archive);
  }
  for (size_t index = 0; job->graph != NULL && index < job->graph->link_count; index++) {
    ms_span_list_push(inputs, job->graph->link_files[index]);
  }
  for (size_t index = 0; index < job->link_count; index++) {
    ms_span_list_push(inputs, job->link[index]);
  }
  const LinkOptions link = {.lld = tools->lld, .llvm = tools->llvm, .files = tools->files,
                            .strip = job->build_type == MS_BUILD_MINSIZEREL,
                            .quick = job->build_type == MS_BUILD_DEBUG, .musl = job->static_libc};
  const LinkRequest request = {.object = inputs->ptr[0], .inputs = inputs->ptr + 1, .input_count = inputs->len - 1,
                               .output = job->output, .temporary = job->temporary};
  MsStrBuild why = ms_strbuild_new();
  const bool ok = link_executable(&link, &request, &why) || fail(error, "", ms_strbuild_span(&why));
  ms_strbuild_free(&why);
  ms_span_list_free(inputs);
  return ok;
}

/* Opens the cache `request` links from and resolves its tools and link key. False (nothing open) when the build cannot
 * be answered from the cache. */
static bool open_link_cache(const MsLinkCacheRequest *request, MsCache *cache, LinkTools *tools,
                            uint8_t link_key[MS_CACHE_KEY_LEN]) {
  if (request->graph == NULL || env_number("MS_COPY_PROBE", NULL) || ms_cache_mode_from_env() != MS_CACHE_ON) {
    return false;
  }
  const MsSpan source = request->source_path.len > 0
                            ? request->source_path
                            : ms_pipeline_source_path(request->graph, ms_pipeline_graph_entry_index(request->graph));
  *cache = (MsCache){0};
  open_cache_for_path(source, MS_CACHE_ON, cache);
  if (cache->mode != MS_CACHE_ON) {
    ms_cache_close(cache);
    return false;
  }
  resolve_link_tools(request->static_libc, tools);
  compute_link_key(request, cache, tools, link_key);
  return true;
}

static void free_paths(MsStrBuild *paths, uint32_t count) {
  for (uint32_t u = 0; u < count; u++) {
    ms_strbuild_free(&paths[u]);
  }
  ms_free(paths);
}

/* The cached object files the manifest under `link_key` names, in link order, as a new array for `free_paths`; with
 * `out_tests`, its test names too. False, with neither, unless every object is there. */
static bool cached_link_objects(const MsCache *cache, const uint8_t link_key[MS_CACHE_KEY_LEN], MsArena *arena,
                                MsSpanList *out_tests, MsStrBuild **paths, uint32_t *count) {
  const size_t saved_tests = out_tests != NULL ? out_tests->len : 0;
  MsStrBuild manifest = ms_strbuild_new();
  CacheKeyBytes *keys = NULL;
  *count = 0;
  bool hit = ms_cache_link_lookup(cache, ms_span_of(link_key, MS_CACHE_KEY_LEN), &manifest) &&
             ms_cli_decode_link_manifest(ms_strbuild_span(&manifest), &keys, count, arena, out_tests);
  ms_strbuild_free(&manifest);
  *paths = hit ? ms_alloc((size_t)*count * sizeof **paths) : NULL;
  for (uint32_t u = 0; hit && u < *count; u++) {
    (*paths)[u] = ms_strbuild_new();
  }
  for (uint32_t u = 0; hit && u < *count; u++) {
    hit = ms_cache_lookup(cache, ms_span_of(keys[u], MS_CACHE_KEY_LEN), &(*paths)[u]);
  }
  ms_free(keys);
  if (!hit) {
    free_paths(*paths, *paths != NULL ? *count : 0);
    *paths = NULL;
    if (out_tests != NULL) {
      out_tests->len = saved_tests;
    }
  }
  return hit;
}

bool ms_pipeline_probe_test_names(const MsLinkCacheRequest *request, MsArena *arena, MsSpanList *out_tests) {
  MsCache cache;
  LinkTools tools;
  uint8_t link_key[MS_CACHE_KEY_LEN];
  if (!open_link_cache(request, &cache, &tools, link_key)) return false;
  MsStrBuild *paths = NULL;
  uint32_t nobjects = 0;
  const bool hit = cached_link_objects(&cache, link_key, arena, out_tests, &paths, &nobjects);
  free_paths(paths, hit ? nobjects : 0);
  free_link_tools(&tools);
  ms_cache_close(&cache);
  return hit;
}

bool ms_pipeline_try_link_cached(const MsLinkCacheRequest *request, MsSpan *error) {
  *error = (MsSpan){0};
  const bool report = ms_build_times_enabled();
  int64_t mark = ms_clock_ns();
  MsCache cache;
  LinkTools tools;
  uint8_t link_key[MS_CACHE_KEY_LEN];
  if (!open_link_cache(request, &cache, &tools, link_key)) return false;

  const MsOutputStampInputs stamp_in = stamp_inputs(request, &tools, link_key);
  MsStrBuild *paths = NULL;
  uint32_t nobjects = 0;
  bool ok = true;
  bool hit = !request->temporary && ms_cli_output_stamp_hit(&cache, &stamp_in);
  if (hit) {
    if (report) {
      (void)fprintf(stderr, "link cache: hit (output up to date)\n");
    }
    ms_build_time_step(report, "  link-cache", &mark);
  } else if (cached_link_objects(&cache, link_key, NULL, NULL, &paths, &nobjects)) {
    hit = true;
    if (report) {
      (void)fprintf(stderr, "link cache: hit (%u objs)\n", nobjects);
    }
    ms_build_time_step(report, "  link-cache", &mark);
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
      for (uint32_t u = 0; u < nobjects; u++) {
        ms_span_list_push(&inputs, ms_strbuild_span(&paths[u]));
      }
      ok = link_objects(request, &tools, &inputs, error);
      ms_build_time_step(report, "link", &mark);
      uint8_t stamp_key[MS_CACHE_KEY_LEN];
      if (ok && !request->temporary) {
        (void)ms_cli_output_stamp_save(&cache, &stamp_in, stamp_key);
      }
    }
    free_paths(paths, nobjects);
  }
  free_link_tools(&tools);
  ms_cache_close(&cache);
  return hit && ok;
}

bool ms_pipeline_link(const MsLinkRequest *request, MsSpan *error) {
  const bool report = ms_build_times_enabled();
  int64_t mark = ms_clock_ns();
  MsCache cache = {0};
  MsSpan entry_file = request->source_path;
  if (entry_file.len == 0 && request->program != NULL && request->entry < request->program->modules.len) {
    entry_file = ms_names_span(request->program->names, request->program->modules.ptr[request->entry].file);
  }
  open_cache_for_path(entry_file, ms_cache_mode_from_env(), &cache);
  LinkTools tools;
  resolve_link_tools(request->static_libc, &tools);
  MsStrBuild why = ms_strbuild_new();
  BackendOptions backend = ms_pipeline_backend_options(request);
  backend.cache = &cache;
  backend.llvm = tools.llvm;
  backend.output = request->output;
  backend.llvm_vectorize = request->build_type != MS_BUILD_DEBUG;
  const bool cpu_ok = request->build_type == MS_BUILD_DEBUG || resolve_cpu(request->cpu, tools.llvm, &backend.cpu, &backend.features) ||
                      (ms_strbuild_append_text(&why, "cannot read the CPU of this machine for --cpu native"), false);
  unit_limits(&backend);
  BackendProgram program;
  bool ok = (cpu_ok && ms_backend_compile(request->program, request->entry, &backend, &program, &why)) ||
            fail(error, "", ms_strbuild_span(&why));
  ms_build_time_step(report, "codegen", &mark);

  const uint32_t nobjects = ok ? program.nunits : 0u;
  MsSpanList keep = {0}; /* the keys of what this build uses, which a prune leaves in the cache */
  uint8_t link_key[MS_CACHE_KEY_LEN], stamp_key[MS_CACHE_KEY_LEN];
  bool all_have_keys = cache.mode != MS_CACHE_OFF && nobjects > 0;
  uint32_t cache_hits = 0;
  uint32_t cache_misses = 0;
  bool any_stored = request->mod_any_stored;
  for (uint32_t u = 0; u < nobjects; u++) {
    const BackendUnit *unit = &program.units[u];
    all_have_keys = all_have_keys && unit->has_key;
    if (unit->cache_hit || unit->cache_stored) {
      ms_span_list_push(&keep, ms_span_of(unit->cache_key, MS_CACHE_KEY_LEN));
    }
    cache_hits += unit->cache_hit ? 1u : 0u;
    cache_misses += unit->cache_hit ? 0u : 1u;
    any_stored = any_stored || unit->cache_stored;
  }
  const size_t cached_objects = keep.len;
  if (ok && report && cache.mode != MS_CACHE_OFF) {
    (void)fprintf(stderr, "cache: %u hit, %u miss\n", cache_hits, cache_misses);
  }
  ms_build_time_step(report, "object", &mark);

  /* What the link, its manifest and the output stamp read from the request. */
  const MsLinkCacheRequest job = {.graph = request->graph, .build_type = request->build_type, .output = request->output,
                                  .link = request->link, .link_count = request->link_count,
                                  .static_libc = request->static_libc, .cpu = request->cpu, .tests = request->tests, .bench = request->bench,
                                  .temporary = request->temporary, .count_ops = request->count_ops};
  if (ok && nobjects > 0) {
    MsSpanList inputs = {0};
    for (uint32_t u = 0; u < nobjects; u++) {
      ms_span_list_push(&inputs, ms_strbuild_span(&program.units[u].path));
    }
    ok = link_objects(&job, &tools, &inputs, error);
  }
  ms_build_time_step(report, "link", &mark);

  if (ok && cache.mode != MS_CACHE_OFF && request->graph != NULL && all_have_keys) {
    compute_link_key(&job, &cache, &tools, link_key);
    const MsSpan link_key_span = ms_span_of(link_key, MS_CACHE_KEY_LEN);
    MsStrBuild manifest = ms_strbuild_new();
    ms_cli_encode_link_manifest(program.units, nobjects, request->test_names, request->test_name_count, &manifest);
    if (cache.mode == MS_CACHE_VERIFY) {
      MsStrBuild verify_why = ms_strbuild_new();
      if (!ms_cache_link_verify_bytes(&cache, link_key_span, ms_strbuild_span(&manifest), &verify_why)) {
        ok = fail(error, "", ms_strbuild_span(&verify_why));
      }
      ms_strbuild_free(&verify_why);
    }
    if (ok && cache.writable && cached_objects == nobjects) {
      if (ms_cache_link_store(&cache, link_key_span, ms_strbuild_span(&manifest))) {
        ms_span_list_push(&keep, link_key_span);
        any_stored = true;
      }
      if (!request->temporary) {
        const MsOutputStampInputs stamp_in = stamp_inputs(&job, &tools, link_key);
        if (ms_cli_output_stamp_save(&cache, &stamp_in, stamp_key)) {
          ms_span_list_push(&keep, ms_span_of(stamp_key, MS_CACHE_KEY_LEN));
          any_stored = true;
        }
      }
    }
    ms_strbuild_free(&manifest);
  }

  for (size_t at = 0; at + MS_CACHE_KEY_LEN <= request->mod_keep_keys.len; at += MS_CACHE_KEY_LEN) {
    ms_span_list_push(&keep, ms_span_of(request->mod_keep_keys.ptr + at, MS_CACHE_KEY_LEN));
  }
  if (ok && any_stored && keep.len > 0) {
    ms_cache_prune(&cache, keep.ptr, keep.len);
  }
  ms_span_list_free(&keep);
  free_link_tools(&tools);
  ms_backend_program_free(&program);
  ms_strbuild_free(&why);
  ms_cache_close(&cache);
  return ok;
}
