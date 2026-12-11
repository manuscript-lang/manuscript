/* driver/objects.c: see objects.h. */
#define _POSIX_C_SOURCE 200809L

#include "driver/objects.h"

#include <stdatomic.h>

#include "base/alloc.h"
#include "base/file.h"
#include "base/parallel.h"
#include "base/path.h"

#include <uv.h>

/* The build's scratch files go beside the output, never in the working directory, which may be the input's own. */
static bool scratch_path(ObjectScratch *scratch, uint32_t u, uint32_t count, MsStrBuild *path, MsStrBuild *why) {
  if (ms_string_span(&scratch->dir).len == 0) {
    const MsSpan parent = ms_path_parent(scratch->output);
    if (!ms_dir_make_temp(parent.len == 0 ? ms_span_of_text(".") : parent, ms_span_of_text(".ms-build-"),
                          &scratch->dir)) {
      ms_strbuild_append_text(why, "cannot make a scratch directory beside the output");
      return false;
    }
  }
  MsStrBuild name = ms_strbuild_new();
  ms_strbuild_append_text(&name, count > 1 ? "cgu." : "program.o");
  if (count > 1) {
    ms_strbuild_append_u64(&name, u);
    ms_strbuild_append_text(&name, ".o");
  }
  ms_path_append_joined(path, ms_string_span(&scratch->dir), ms_strbuild_span(&name));
  ms_strbuild_free(&name);
  return true;
}

void ms_objects_scratch_free(ObjectScratch *scratch) {
  if (ms_string_span(&scratch->dir).len != 0) {
    ms_path_remove_tree(ms_string_span(&scratch->dir));
  }
  ms_string_release(&scratch->dir);
  scratch->dir = ms_string_empty();
}

typedef struct Lookup {
  const ObjectBackend *backend;
  const MsCache *cache;
  BackendUnit *units;
} Lookup;

static void look_up(void *ctx, size_t worker, size_t u) {
  const Lookup *look = ctx;
  BackendUnit *unit = &look->units[u];
  if (unit->keyed) {
    return;
  }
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
    const uint32_t at = (uint32_t)atomic_fetch_add_explicit(&round->next, 1, memory_order_relaxed);
    if (at >= round->count) {
      return;
    }
    const uint32_t u = round->misses[at];
    round->oks[at] = round->step(round->backend->ctx, u, &round->units[u], &round->whys[at]);
  }
}

/* Runs one step on every missed unit, on up to as many threads as there are cores. The backends recurse deeply, so
 * each thread gets the 8 MiB stack the main thread has. The first unit that failed says why. */
static bool run_round(Round *round, MsStrBuild *why) {
  enum { THREAD_STACK_BYTES = 8 << 20 };
  unsigned cores = uv_available_parallelism();
  if (cores < 1) cores = 1;
  const uint32_t workers = round->count < cores ? round->count : cores;
  atomic_store(&round->next, 0);
  uv_thread_t *threads = workers > 1 ? ms_alloc((size_t)(workers - 1) * sizeof *threads) : NULL;
  bool *started = workers > 1 ? ms_alloc_zeroed((size_t)(workers - 1) * sizeof *started) : NULL;
  const uv_thread_options_t stack = {.flags = UV_THREAD_HAS_STACK_SIZE, .stack_size = THREAD_STACK_BYTES};
  for (uint32_t w = 1; w < workers; w++) {
    started[w - 1] = uv_thread_create_ex(&threads[w - 1], &stack, run_round_worker, round) == 0;
  }
  run_round_worker(round);
  for (uint32_t w = 1; w < workers; w++) {
    if (started[w - 1]) {
      (void)uv_thread_join(&threads[w - 1]);
    }
  }
  ms_free(started);
  ms_free(threads);
  for (uint32_t at = 0; at < round->count; at++) {
    if (!round->oks[at]) {
      ms_strbuild_append(why, ms_strbuild_span(&round->whys[at]));
      return false;
    }
  }
  return true;
}

/* Checks a fresh object against the cache (MS_CACHE=verify) and stores it; an object still only in memory afterwards
 * is written to the scratch directory. */
static bool settle(const ObjectBackend *backend, MsCache *cache, ObjectScratch *scratch, BackendUnit *unit, uint32_t u,
                   uint32_t count, MsStrBuild *why) {
  MsBytes file = {0};
  MsSpan bytes = ms_strbuild_span(&unit->object);
  bool ok = true;
  bool have = unit->has_key;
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
    const MsSpan key = ms_span_of(unit->cache_key, MS_CACHE_KEY_LEN);
    ok = cache->mode != MS_CACHE_VERIFY || ms_cache_verify_bytes(cache, key, bytes, why);
    MsStrBuild stored = ms_strbuild_new();
    if (ok && cache->writable && ms_cache_store(cache, key, bytes, &stored)) {
      ms_strbuild_clear(&unit->path);
      ms_strbuild_append(&unit->path, ms_strbuild_span(&stored));
      ms_strbuild_clear(&unit->object);
      unit->cache_stored = true;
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
    Lookup look = {.backend = backend, .cache = cache, .units = units};
    (void)ms_parallel_for(count, 4, look_up, &look);
  }
  uint32_t *misses = ms_alloc((size_t)count * sizeof *misses);
  uint32_t nmisses = 0;
  for (uint32_t u = 0; u < count; u++) {
    if (!units[u].cache_hit) {
      misses[nmisses++] = u;
    }
  }
  bool ok = nmisses == 0 || backend->begin(backend->ctx, why);
  for (uint32_t at = 0; ok && backend->writes_files && at < nmisses; at++) {
    ok = scratch_path(scratch, misses[at], count, &units[misses[at]].path, why);
  }
  if (ok && nmisses > 0) {
    Round round = {.backend = backend, .units = units, .misses = misses, .count = nmisses,
                   .whys = ms_alloc((size_t)nmisses * sizeof(MsStrBuild)),
                   .oks = ms_alloc_zeroed((size_t)nmisses * sizeof(bool))};
    for (uint32_t at = 0; at < nmisses; at++) {
      round.whys[at] = ms_strbuild_new();
    }
    for (size_t s = 0; ok && s < sizeof backend->steps / sizeof backend->steps[0] && backend->steps[s] != NULL; s++) {
      round.step = backend->steps[s];
      ok = run_round(&round, why);
    }
    for (uint32_t at = 0; at < nmisses; at++) {
      ms_strbuild_free(&round.whys[at]);
    }
    ms_free(round.oks);
    ms_free(round.whys);
  }
  for (uint32_t at = 0; ok && at < nmisses; at++) {
    ok = settle(backend, cache, scratch, &units[misses[at]], misses[at], count, why);
  }
  ms_free(misses);
  return ok;
}
