/* compiler/own/own_cache.c: per-module incremental ownership cache (`.msmod` bucket, `MSOW` magic).
 *
 * Each user module's ownership facts (`uses`, `last`, `taken`, `result_borrows`, `escape_kept`, `escape_held`,
 * `closers`) are cached under `SHA-256("ms-own-v2", mod_key[m], sorted transitive deps' own_summary_hash)` where
 * deps include both explicit imports and resolved cross-module function/method calls and references. In topological
 * waves, cached modules hydrate directly and are skipped by all 12 `ms_own_check` passes; when a dirty module's
 * exported ownership summary (`taken`, `result_borrows`, `escape_kept`, `escape_held`, `callee_may_hold_error`)
 * does not change, downstream modules hit the cache without re-running ownership checks (early cutoff). */
#include "compiler/own/own.h"
#include "compiler/own/own_internal.h"

#include <stdio.h>

#include "base/alloc.h"
#include "base/clock.h"
#include "base/hash.h"
#include "base/sha256.h"
#include "base/sort.h"
#include "base/strbuild.h"

enum { OWN_CACHE_VERSION = 1 };

/* ---- little-endian binary codec ---- */

static void put_u8(MsStrBuild *out, uint8_t v) { ms_strbuild_append_byte(out, v); }

static void put_u16(MsStrBuild *out, uint16_t v) {
  uint8_t b[2] = {(uint8_t)v, (uint8_t)(v >> 8)};
  ms_strbuild_append(out, ms_span_of(b, 2));
}

static void put_u32(MsStrBuild *out, uint32_t v) {
  uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  ms_strbuild_append(out, ms_span_of(b, 4));
}

static void put_u64(MsStrBuild *out, uint64_t v) {
  uint8_t b[8];
  for (unsigned i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (8 * i));
  ms_strbuild_append(out, ms_span_of(b, 8));
}

typedef struct Reader {
  const uint8_t *ptr;
  size_t len;
  size_t at;
} Reader;

static bool get_u8(Reader *r, uint8_t *v) {
  if (r->at >= r->len) return false;
  *v = r->ptr[r->at++];
  return true;
}

static bool get_u16(Reader *r, uint16_t *v) {
  if (r->len - r->at < 2) return false;
  *v = (uint16_t)((uint32_t)r->ptr[r->at] | ((uint32_t)r->ptr[r->at + 1] << 8));
  r->at += 2;
  return true;
}

static bool get_u32(Reader *r, uint32_t *v) {
  if (r->len - r->at < 4) return false;
  *v = (uint32_t)r->ptr[r->at] | ((uint32_t)r->ptr[r->at + 1] << 8) | ((uint32_t)r->ptr[r->at + 2] << 16) |
       ((uint32_t)r->ptr[r->at + 3] << 24);
  r->at += 4;
  return true;
}

static bool get_u64(Reader *r, uint64_t *v) {
  if (r->len - r->at < 8) return false;
  uint64_t acc = 0;
  for (unsigned i = 0; i < 8; i++) acc |= (uint64_t)r->ptr[r->at + i] << (8 * i);
  r->at += 8;
  *v = acc;
  return true;
}

static bool get_span(Reader *r, size_t n, MsSpan *out) {
  if (n > r->len - r->at) return false;
  *out = ms_span_of(r->ptr + r->at, n);
  r->at += n;
  return true;
}

/* ---- module id -> index lookup for cross-module MsCloser.method ---- */

typedef struct ModIdSlot {
  MsSpan id;
  uint32_t module;
} ModIdSlot;

typedef struct ModIdMap {
  ModIdSlot *slots;
  size_t cap;
} ModIdMap;

static void mod_id_map_init(ModIdMap *map, const MsCheckProgram *program) {
  size_t cap = 64;
  while (cap < program->modules.len * 2 + 8) cap *= 2;
  map->slots = ms_alloc_zeroed(cap * sizeof *map->slots);
  map->cap = cap;
  for (uint32_t m = 0; m < program->modules.len; m++) {
    const MsSpan id = ms_names_span(program->names, program->modules.ptr[m].id);
    if (id.len == 0) continue;
    size_t s = (size_t)ms_hash_span(id) & (cap - 1);
    while (map->slots[s].id.len != 0) s = (s + 1) & (cap - 1);
    map->slots[s] = (ModIdSlot){.id = id, .module = m};
  }
}

static bool mod_id_map_find(const ModIdMap *map, MsSpan id, uint32_t *out) {
  if (map->cap == 0 || id.len == 0) return false;
  size_t s = (size_t)ms_hash_span(id) & (map->cap - 1);
  while (map->slots[s].id.len != 0) {
    if (ms_span_equal(map->slots[s].id, id)) {
      *out = map->slots[s].module;
      return true;
    }
    s = (s + 1) & (map->cap - 1);
  }
  return false;
}

/* ---- encode / decode MsFacts ownership columns ---- */

static void encode_u64_sparse(MsStrBuild *out, const uint64_t *arr, uint32_t n) {
  uint32_t count = 0;
  for (uint32_t i = 0; arr != NULL && i < n; i++) count += arr[i] != 0 ? 1u : 0u;
  put_u32(out, count);
  for (uint32_t i = 0; arr != NULL && i < n; i++) {
    if (arr[i] != 0) {
      put_u32(out, i);
      put_u64(out, arr[i]);
    }
  }
}

static bool decode_u64_sparse(Reader *r, uint64_t *arr, uint32_t n) {
  uint32_t count = 0;
  if (!get_u32(r, &count) || count > n) return false;
  for (uint32_t i = 0; i < count; i++) {
    uint32_t idx = 0;
    uint64_t val = 0;
    if (!get_u32(r, &idx) || !get_u64(r, &val) || idx >= n) return false;
    if (arr != NULL) arr[idx] = val;
  }
  return true;
}

static bool encode_own_facts(const MsCheckProgram *program, uint32_t module, MsStrBuild *out) {
  const MsFacts *f = &program->modules.ptr[module].facts;
  const uint32_t n = f->node_count;
  ms_strbuild_append_text(out, "MSOW");
  put_u32(out, OWN_CACHE_VERSION);
  put_u32(out, n);

  uint32_t uses_cnt = 0;
  for (uint32_t i = 0; f->uses != NULL && i < n; i++) uses_cnt += f->uses[i] != 0 ? 1u : 0u;
  put_u32(out, uses_cnt);
  for (uint32_t i = 0; f->uses != NULL && i < n; i++) {
    if (f->uses[i] != 0) {
      put_u32(out, i);
      put_u8(out, f->uses[i]);
    }
  }

  uint32_t last_cnt = 0;
  for (uint32_t i = 0; f->last != NULL && i < n; i++) last_cnt += f->last[i] != 0 ? 1u : 0u;
  put_u32(out, last_cnt);
  for (uint32_t i = 0; f->last != NULL && i < n; i++) {
    if (f->last[i] != 0) put_u32(out, i);
  }

  encode_u64_sparse(out, f->taken, n);
  encode_u64_sparse(out, f->result_borrows, n);
  encode_u64_sparse(out, f->escape_kept, n);
  encode_u64_sparse(out, f->escape_held, n);

  put_u32(out, (uint32_t)f->closers.len);
  for (size_t i = 0; i < f->closers.len; i++) {
    const MsCloser *c = &f->closers.ptr[i];
    put_u32(out, c->node);
    put_u8(out, (uint8_t)c->ref_kind);
    put_u32(out, c->local);
    put_u16(out, c->flags);
    put_u32(out, c->method.node);
    if (c->method.node != 0) {
      if (c->method.module >= program->modules.len) return false;
      const MsSpan mid = ms_names_span(program->names, program->modules.ptr[c->method.module].id);
      put_u32(out, (uint32_t)mid.len);
      ms_strbuild_append(out, mid);
    }
  }
  return true;
}

static bool decode_own_facts(const ModIdMap *id_map, MsCheckProgram *program, uint32_t module, MsSpan bytes) {
  MsFacts *f = &program->modules.ptr[module].facts;
  Reader r = {.ptr = bytes.ptr, .len = bytes.len, .at = 0};
  MsSpan magic = {0};
  uint32_t ver = 0, n = 0;
  if (!get_span(&r, 4, &magic) || !ms_span_is_text(magic, "MSOW")) return false;
  if (!get_u32(&r, &ver) || ver != OWN_CACHE_VERSION) return false;
  if (!get_u32(&r, &n) || n != f->node_count) return false;

  uint32_t uses_cnt = 0;
  if (!get_u32(&r, &uses_cnt) || uses_cnt > n) return false;
  for (uint32_t i = 0; i < uses_cnt; i++) {
    uint32_t idx = 0;
    uint8_t v = 0;
    if (!get_u32(&r, &idx) || !get_u8(&r, &v) || idx >= n) return false;
    if (f->uses != NULL) f->uses[idx] = v;
  }

  uint32_t last_cnt = 0;
  if (!get_u32(&r, &last_cnt) || last_cnt > n) return false;
  for (uint32_t i = 0; i < last_cnt; i++) {
    uint32_t idx = 0;
    if (!get_u32(&r, &idx) || idx >= n) return false;
    if (f->last != NULL) f->last[idx] = 1;
  }

  if (!decode_u64_sparse(&r, f->taken, n) || !decode_u64_sparse(&r, f->result_borrows, n) ||
      !decode_u64_sparse(&r, f->escape_kept, n) || !decode_u64_sparse(&r, f->escape_held, n)) {
    return false;
  }

  uint32_t closer_cnt = 0;
  if (!get_u32(&r, &closer_cnt) || closer_cnt > (r.len - r.at) / 15) return false;
  f->closers.len = 0;
  for (uint32_t i = 0; i < closer_cnt; i++) {
    MsCloser c = {0};
    uint8_t rk = 0;
    if (!get_u32(&r, &c.node) || !get_u8(&r, &rk) || !get_u32(&r, &c.local) || !get_u16(&r, &c.flags) ||
        !get_u32(&r, &c.method.node)) {
      return false;
    }
    c.ref_kind = (MsRefKind)rk;
    if (c.method.node != 0) {
      uint32_t mlen = 0;
      MsSpan mid = {0};
      if (!get_u32(&r, &mlen) || !get_span(&r, mlen, &mid) || !mod_id_map_find(id_map, mid, &c.method.module)) {
        return false;
      }
    }
    ms_closer_list_push(&f->closers, c);
  }
  return r.at == r.len;
}

static void clear_own_facts(MsFacts *f) {
  const uint32_t n = f->node_count;
  if (f->uses != NULL && n > 0) __builtin_memset(f->uses, 0, n);
  if (f->last != NULL && n > 0) __builtin_memset(f->last, 0, n);
  if (f->taken != NULL && n > 0) __builtin_memset(f->taken, 0, (size_t)n * sizeof *f->taken);
  if (f->result_borrows != NULL && n > 0) __builtin_memset(f->result_borrows, 0, (size_t)n * sizeof *f->result_borrows);
  if (f->escape_kept != NULL && n > 0) __builtin_memset(f->escape_kept, 0, (size_t)n * sizeof *f->escape_kept);
  if (f->escape_held != NULL && n > 0) __builtin_memset(f->escape_held, 0, (size_t)n * sizeof *f->escape_held);
  f->closers.len = 0;
}

/* ---- ownership summary hash & module key ---- */

static void hash_u32(MsSha256 *ctx, uint32_t v) {
  uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  ms_sha256_update(ctx, ms_span_of(b, 4));
}

static void hash_u64(MsSha256 *ctx, uint64_t v) {
  uint8_t b[8];
  for (unsigned i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (8 * i));
  ms_sha256_update(ctx, ms_span_of(b, 8));
}

/* Hashes all cross-module ownership facts exported by `module`: taken, result_borrows, escape_kept, escape_held,
 * and relays' `callee_may_hold_error` bits. */
static void compute_own_summary(const MsCheckProgram *program, uint32_t module, uint8_t out[MS_SHA256_HEX_LEN]) {
  const MsFacts *f = &program->modules.ptr[module].facts;
  uint8_t *err_holds = f->node_count > 0 ? ms_alloc_zeroed(f->node_count) : NULL;
  if (err_holds != NULL) ms_own_module_error_holds(program, module, err_holds, f->node_count);
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, ms_span_of_text("ms-own-sum-v2"));
  for (uint32_t i = 0; i < f->node_count; i++) {
    const uint64_t t = f->taken != NULL ? f->taken[i] : 0;
    const uint64_t rb = f->result_borrows != NULL ? f->result_borrows[i] : 0;
    const uint64_t ek = f->escape_kept != NULL ? f->escape_kept[i] : 0;
    const uint64_t eh = f->escape_held != NULL ? f->escape_held[i] : 0;
    const uint8_t er = err_holds != NULL ? err_holds[i] : 0;
    if ((t | rb | ek | eh | er) != 0) {
      hash_u32(&ctx, i);
      hash_u64(&ctx, t);
      hash_u64(&ctx, rb);
      hash_u64(&ctx, ek);
      hash_u64(&ctx, eh);
      ms_sha256_update(&ctx, ms_span_of(&er, 1));
    }
  }
  ms_free(err_holds);
  ms_sha256_finish_hex(&ctx, out);
}

/* Combined per-module ownership dependency graph: explicit imports plus resolved cross-module function/method
 * calls and references (which can cross sibling modules via global `impl` registration without an import edge). */
typedef struct OwnDeps {
  uint32_t *offsets;
  uint32_t *targets;
  size_t len;
  size_t cap;
} OwnDeps;

static void own_deps_push(OwnDeps *d, uint32_t target) {
  if (d->len == d->cap) {
    d->cap = d->cap == 0 ? 64 : d->cap * 2;
    d->targets = ms_realloc(d->targets, d->cap * sizeof *d->targets);
  }
  d->targets[d->len++] = target;
}

static void own_deps_build(OwnDeps *d, const MsCheckProgram *program, uint32_t user_modules) {
  d->offsets = ms_alloc((user_modules + 1) * sizeof *d->offsets);
  d->targets = NULL;
  d->len = 0;
  d->cap = 0;
  uint32_t *mark = ms_alloc_zeroed(user_modules * sizeof *mark);
  for (uint32_t m = 0; m < user_modules; m++) {
    const uint32_t gen = m + 1;
    mark[m] = gen;
    d->offsets[m] = (uint32_t)d->len;
    const MsModuleInfo *ci = &program->modules.ptr[m];
    for (uint32_t j = 0; ci->targets != NULL && j < ci->tree->nimports; j++) {
      const int32_t t = ci->targets[j];
      if (t >= 0 && (uint32_t)t < user_modules && mark[t] != gen) {
        mark[t] = gen;
        own_deps_push(d, (uint32_t)t);
      }
    }
    const MsFacts *f = &ci->facts;
    for (uint32_t i = 0; i < f->node_count; i++) {
      const MsCall *c = ms_facts_call(f, i);
      if (c != NULL && (c->callee.kind == MS_REF_FUNCTION || c->callee.kind == MS_REF_METHOD)) {
        const uint32_t t = c->callee.decl.module;
        if (t < user_modules && mark[t] != gen) {
          mark[t] = gen;
          own_deps_push(d, t);
        }
      }
      const MsRef *r = ms_facts_ref(f, i);
      if (r != NULL && (r->kind == MS_REF_FUNCTION || r->kind == MS_REF_METHOD)) {
        const uint32_t t = r->decl.module;
        if (t < user_modules && mark[t] != gen) {
          mark[t] = gen;
          own_deps_push(d, t);
        }
      }
    }
  }
  d->offsets[user_modules] = (uint32_t)d->len;
  ms_free(mark);
}

static void own_deps_free(OwnDeps *d) {
  ms_free(d->offsets);
  ms_free(d->targets);
}

typedef struct ModIdRef {
  uint32_t module;
  MsSpan id;
} ModIdRef;

static int64_t cmp_mod_id_ref(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  ModIdRef l, r;
  __builtin_memcpy(&l, a, sizeof l);
  __builtin_memcpy(&r, b, sizeof r);
  return ms_span_compare(l.id, r.id);
}

static void compute_own_key(const MsCheckProgram *program, const OwnDeps *deps, uint32_t module, uint32_t user_modules,
                            uint8_t (*summaries)[MS_SHA256_HEX_LEN], uint8_t *seen, uint32_t *stack,
                            ModIdRef *by_id, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, ms_span_of_text("ms-own-v2"));
  ms_sha256_update(&ctx, ms_span_of(program->modules.ptr[module].mod_key, MS_CACHE_KEY_LEN));

  __builtin_memset(seen, 0, user_modules);
  size_t top = 0, nclosure = 0;
  stack[top++] = module;
  seen[module] = 1;
  while (top > 0) {
    const uint32_t cur = stack[--top];
    for (uint32_t j = deps->offsets[cur]; j < deps->offsets[cur + 1]; j++) {
      const uint32_t t = deps->targets[j];
      if (t >= user_modules || seen[t]) continue;
      seen[t] = 1;
      by_id[nclosure++] = (ModIdRef){.module = t, .id = ms_names_span(program->names, program->modules.ptr[t].id)};
      stack[top++] = t;
    }
  }
  if (nclosure > 1) ms_sort((uint8_t *)by_id, nclosure, sizeof *by_id, cmp_mod_id_ref, NULL);
  hash_u32(&ctx, (uint32_t)nclosure);
  for (size_t i = 0; i < nclosure; i++) {
    hash_u32(&ctx, (uint32_t)by_id[i].id.len);
    ms_sha256_update(&ctx, by_id[i].id);
    ms_sha256_update(&ctx, ms_span_of(summaries[by_id[i].module], MS_SHA256_HEX_LEN));
  }
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&ctx, full);
  __builtin_memcpy(out_key, full, MS_CACHE_KEY_LEN);
}

/* Returns true if all direct ownership dependencies of `module` are in `done`. */
static bool deps_done(const OwnDeps *deps, uint32_t module, const uint8_t *done) {
  for (uint32_t j = deps->offsets[module]; j < deps->offsets[module + 1]; j++) {
    if (!done[deps->targets[j]]) return false;
  }
  return true;
}

static void clear_diagnostics(MsCheckProgram *program) {
  for (size_t i = 0; i < program->diagnostics.len; i++) {
    ms_string_release(&program->diagnostics.ptr[i].message);
    ms_string_release(&program->diagnostics.ptr[i].fix_text);
  }
  program->diagnostics.len = 0;
}

void ms_own_check_cached(MsCheckProgram *program, const MsOwnCacheOptions *options) {
  MsCache *store = options != NULL ? options->cache : NULL;
  const uint32_t user_modules = program->user_modules < program->modules.len
                                    ? program->user_modules
                                    : (uint32_t)program->modules.len;
  if (store == NULL || store->mode == MS_CACHE_OFF || user_modules == 0 ||
      program->diagnostics.len != 0 || program->ownership.len != 0) {
    ms_own_check(program);
    return;
  }

  /* Verify all user modules have a check mod_key; otherwise fall back cleanly to uncached own. */
  for (uint32_t m = 0; m < user_modules; m++) {
    if (!program->modules.ptr[m].has_mod_key) {
      ms_own_check(program);
      return;
    }
  }

  OwnDeps deps = {0};
  own_deps_build(&deps, program, user_modules);
  uint8_t (*summaries)[MS_SHA256_HEX_LEN] = ms_alloc_zeroed(user_modules * sizeof *summaries);
  uint8_t (*keys)[MS_CACHE_KEY_LEN] = ms_alloc_zeroed(user_modules * sizeof *keys);
  uint8_t *seen = ms_alloc_zeroed(user_modules);
  uint32_t *stack = ms_alloc(user_modules * sizeof *stack);
  ModIdRef *by_id = ms_alloc(user_modules * sizeof *by_id);

  if (store->mode == MS_CACHE_VERIFY) {
    ms_own_check(program);
    if (program->diagnostics.len == 0) {
      for (uint32_t m = 0; m < user_modules; m++) {
        compute_own_summary(program, m, summaries[m]);
      }
      for (uint32_t m = 0; m < user_modules; m++) {
        compute_own_key(program, &deps, m, user_modules, summaries, seen, stack, by_id, keys[m]);
        __builtin_memcpy(program->modules.ptr[m].own_key, keys[m], MS_CACHE_KEY_LEN);
        program->modules.ptr[m].has_own_key = true;
        MsStrBuild enc = ms_strbuild_new();
        if (encode_own_facts(program, m, &enc)) {
          const MsSpan key = ms_span_of(keys[m], MS_CACHE_KEY_LEN);
          MsStrBuild why = ms_strbuild_new();
          if (!ms_cache_mod_verify_bytes(store, key, ms_strbuild_span(&enc), &why)) {
            ms_check_report(program, m, (MsPos){.line = 1, .column = 1, .offset = 0}, MS_CHECK_TYPE,
                            ms_strbuild_finish(&why));
          } else {
            ms_strbuild_free(&why);
            if (store->writable) (void)ms_cache_mod_store(store, key, ms_strbuild_span(&enc));
          }
        }
        ms_strbuild_free(&enc);
      }
    }
    ms_free(by_id); ms_free(stack); ms_free(seen); ms_free(keys); ms_free(summaries);
    own_deps_free(&deps);
    return;
  }

  /* MS_CACHE_ON: first run ownership on reached bundled stdlib modules (m >= user_modules). */
  if (program->modules.len > user_modules) {
    for (uint32_t m = 0; m < user_modules; m++) program->modules.ptr[m].own_cached = true;
    ms_own_check(program);
    for (uint32_t m = 0; m < user_modules; m++) program->modules.ptr[m].own_cached = false;
    for (uint32_t m = user_modules; m < program->modules.len; m++) program->modules.ptr[m].own_cached = true;
  }

  ModIdMap id_map = {0};
  mod_id_map_init(&id_map, program);
  uint8_t *done = ms_alloc_zeroed(user_modules);
  uint8_t *wave = ms_alloc_zeroed(user_modules);
  uint8_t *key_valid = ms_alloc_zeroed(user_modules);
  uint32_t hits = 0, misses = 0, stored = 0, remaining = user_modules;

  while (remaining > 0 && program->diagnostics.len == 0) {
    /* Greedily hydrate every ready module that hits the own cache in topological order. */
    bool hydrated = true;
    while (hydrated && remaining > 0) {
      hydrated = false;
      for (uint32_t m = 0; m < user_modules; m++) {
        if (done[m] || !deps_done(&deps, m, done)) continue;
        compute_own_key(program, &deps, m, user_modules, summaries, seen, stack, by_id, keys[m]);
        key_valid[m] = 1;
        MsStrBuild raw = ms_strbuild_new();
        const bool ok = ms_cache_mod_lookup(store, ms_span_of(keys[m], MS_CACHE_KEY_LEN), &raw) &&
                        decode_own_facts(&id_map, program, m, ms_strbuild_span(&raw));
        ms_strbuild_free(&raw);
        if (ok) {
          program->modules.ptr[m].own_cached = true;
          compute_own_summary(program, m, summaries[m]);
          done[m] = 1;
          hits++;
          remaining--;
          hydrated = true;
        } else {
          clear_own_facts(&program->modules.ptr[m].facts);
        }
      }
    }
    if (remaining == 0) break;

    /* Batch all ready misses into one `ms_own_check` wave. */
    __builtin_memset(wave, 0, user_modules);
    uint32_t wave_count = 0;
    for (uint32_t m = 0; m < user_modules; m++) {
      if (!done[m] && deps_done(&deps, m, done)) {
        wave[m] = 1;
        wave_count++;
      }
    }
    const bool cyclic = wave_count == 0;
    if (cyclic) {
      /* Cross-module mutual-call cycle (via global `impl` methods): run remaining modules together without caching. */
      for (uint32_t m = 0; m < user_modules; m++) {
        if (!done[m]) wave[m] = 1;
      }
    }
    for (uint32_t m = 0; m < user_modules; m++) {
      program->modules.ptr[m].own_cached = !wave[m];
    }
    ms_own_check(program);
    if (program->diagnostics.len != 0) break;
    for (uint32_t m = 0; m < user_modules; m++) {
      if (!wave[m]) continue;
      program->modules.ptr[m].own_cached = true;
      compute_own_summary(program, m, summaries[m]);
      done[m] = 1;
      misses++;
      remaining--;
      if (!cyclic && store->writable && key_valid[m]) {
        MsStrBuild enc = ms_strbuild_new();
        if (encode_own_facts(program, m, &enc)) {
          if (ms_cache_mod_store(store, ms_span_of(keys[m], MS_CACHE_KEY_LEN), ms_strbuild_span(&enc))) stored++;
        }
        ms_strbuild_free(&enc);
      }
    }
  }

  for (uint32_t m = 0; m < program->modules.len; m++) {
    program->modules.ptr[m].own_cached = false;
  }

  /* If any wave emitted diagnostics, replay full uncached `ms_own_check` so multi-module diagnostics and
   * unused-binding suppression match uncached execution identically. */
  if (program->diagnostics.len != 0) {
    clear_diagnostics(program);
    for (uint32_t m = 0; m < program->modules.len; m++) {
      clear_own_facts(&program->modules.ptr[m].facts);
    }
    ms_own_check(program);
  }

  if (program->diagnostics.len == 0) {
    for (uint32_t m = 0; m < user_modules; m++) {
      if (key_valid[m]) {
        __builtin_memcpy(program->modules.ptr[m].own_key, keys[m], MS_CACHE_KEY_LEN);
        program->modules.ptr[m].has_own_key = true;
      }
    }
  }

  if (options != NULL) {
    if (options->any_stored != NULL && stored > 0) *options->any_stored = true;
    if (options->keep_keys != NULL && program->diagnostics.len == 0) {
      for (uint32_t m = 0; m < user_modules; m++) {
        if (key_valid[m]) ms_strbuild_append(options->keep_keys, ms_span_of(keys[m], MS_CACHE_KEY_LEN));
      }
    }
    if (!options->defer_prune && options->any_stored != NULL && *options->any_stored && store->writable &&
        options->keep_keys != NULL) {
      const MsSpan all = ms_strbuild_span(options->keep_keys);
      const size_t nkeys = all.len / MS_CACHE_KEY_LEN;
      MsSpan *keep = ms_alloc((nkeys + 1) * sizeof *keep);
      for (size_t i = 0; i < nkeys; i++) keep[i] = ms_span_of(all.ptr + i * MS_CACHE_KEY_LEN, MS_CACHE_KEY_LEN);
      ms_cache_prune(store, keep, nkeys);
      ms_free(keep);
    }
  }
  if (ms_build_times_enabled() && (hits > 0 || misses > 0)) {
    (void)fprintf(stderr, "own cache: %u hit, %u miss\n", hits, misses);
  }
  ms_free(key_valid);
  ms_free(wave);
  ms_free(done);
  ms_free(id_map.slots);
  ms_free(by_id);
  ms_free(stack);
  ms_free(seen);
  ms_free(keys);
  ms_free(summaries);
  own_deps_free(&deps);
}
