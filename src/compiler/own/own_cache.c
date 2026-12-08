/* compiler/own/own_cache.c: per-module incremental ownership cache (`.msmod` bucket, `MSOW` magic).
 *
 * Each user module's ownership facts (`uses`, `last`, `taken`, `result_borrows`, `escape_kept`, `escape_held`,
 * `closers`) are cached under `SHA-256("ms-own-v2", mod_key[m], sorted transitive deps' own_summary_hash)`. In
 * topological waves, cached modules hydrate directly and are skipped by all `ms_own_check` passes; unchanged
 * exported summaries give downstream early cutoff. */
#include "compiler/own/own.h"
#include "compiler/own/own_internal.h"

#include "base/alloc.h"
#include "base/sha256.h"
#include "base/strbuild.h"
#include "base/wire.h"

enum { OWN_CACHE_VERSION = 2 };

typedef struct OwnMethodIndex {
  uint32_t *mod_offsets;
  uint32_t *mod_methods;
  uint32_t module_count;
} OwnMethodIndex;

static void own_method_index_init(OwnMethodIndex *mi, const MsCheckProgram *program) {
  const uint32_t mc = (uint32_t)program->modules.len;
  const size_t nm = program->methods.len;
  mi->module_count = mc;
  mi->mod_offsets = ms_alloc_zeroed(((size_t)mc + 1) * sizeof *mi->mod_offsets);
  mi->mod_methods = ms_alloc_zeroed((nm + 1) * sizeof *mi->mod_methods);
  for (size_t i = 0; i < nm; i++) {
    const uint32_t m = program->methods.ptr[i].module;
    if (m < mc) mi->mod_offsets[m + 1]++;
  }
  for (uint32_t m = 0; m < mc; m++) mi->mod_offsets[m + 1] += mi->mod_offsets[m];
  uint32_t *cursor = ms_alloc_zeroed(((size_t)mc + 1) * sizeof *cursor);
  for (size_t i = 0; i < nm; i++) {
    const uint32_t m = program->methods.ptr[i].module;
    if (m >= mc) continue;
    mi->mod_methods[mi->mod_offsets[m] + cursor[m]++] = (uint32_t)i;
  }
  ms_free(cursor);
}

static void own_method_index_free(OwnMethodIndex *mi) {
  ms_free(mi->mod_offsets);
  ms_free(mi->mod_methods);
  *mi = (OwnMethodIndex){0};
}

static bool own_method_ordinal(const OwnMethodIndex *mi, const MsCheckProgram *program, uint32_t module, uint32_t node,
                               uint32_t *out_ord) {
  if (module >= mi->module_count) return false;
  const uint32_t from = mi->mod_offsets[module], to = mi->mod_offsets[module + 1];
  for (uint32_t i = from; i < to; i++) {
    const MsMethodEntry *e = &program->methods.ptr[mi->mod_methods[i]];
    if (e->source != NULL && e->source->id == node) {
      *out_ord = i - from;
      return true;
    }
  }
  return false;
}

static bool own_method_node(const OwnMethodIndex *mi, const MsCheckProgram *program, uint32_t module, uint32_t ord,
                            uint32_t *out_node) {
  if (module >= mi->module_count) return false;
  const uint32_t from = mi->mod_offsets[module], to = mi->mod_offsets[module + 1];
  if (ord >= to - from) return false;
  const MsMethodEntry *e = &program->methods.ptr[mi->mod_methods[from + ord]];
  if (e->source == NULL) return false;
  *out_node = e->source->id;
  return true;
}

/* ---- bidirectional MsFacts ownership column codec ---- */

static void u64_cols(MsFacts *f, uint64_t *cols[4]) {
  cols[0] = f->taken;
  cols[1] = f->result_borrows;
  cols[2] = f->escape_kept;
  cols[3] = f->escape_held;
}

static bool c_own_facts(bool enc, const MsScope *id_scope, const OwnMethodIndex *mi, MsCheckProgram *program,
                        uint32_t module, MsStrBuild *out, MsSpan bytes) {
  MsFacts *f = &program->modules.ptr[module].facts;
  const uint32_t n = f->node_count;
  MsWireIn in = enc ? (MsWireIn){.ok = true} : ms_wire_in(bytes);
  if (enc) {
    ms_strbuild_append_text(out, "MSOW");
    ms_wire_u32(out, OWN_CACHE_VERSION);
    ms_wire_u32(out, n);
  } else {
    const MsSpan magic = ms_wire_get_bytes(&in, 4);
    if (!in.ok || !ms_span_is_text(magic, "MSOW") || ms_wire_get_u32(&in) != OWN_CACHE_VERSION ||
        ms_wire_get_u32(&in) != n) {
      return false;
    }
  }

  /* uses (sparse u8) & last (sparse implicit 1) */
  if (enc) {
    uint32_t uses_cnt = 0, last_cnt = 0;
    for (uint32_t i = 0; i < n; i++) {
      if (f->uses != NULL && f->uses[i] != 0) uses_cnt++;
      if (f->last != NULL && f->last[i] != 0) last_cnt++;
    }
    ms_wire_u32(out, uses_cnt);
    for (uint32_t i = 0; f->uses != NULL && i < n; i++) {
      if (f->uses[i] != 0) { ms_wire_u32(out, i); ms_wire_u8(out, f->uses[i]); }
    }
    ms_wire_u32(out, last_cnt);
    for (uint32_t i = 0; f->last != NULL && i < n; i++) {
      if (f->last[i] != 0) ms_wire_u32(out, i);
    }
  } else {
    const uint32_t uses_cnt = ms_wire_get_u32(&in);
    if (!in.ok || uses_cnt > n) return false;
    for (uint32_t i = 0; i < uses_cnt; i++) {
      const uint32_t idx = ms_wire_get_u32(&in);
      const uint8_t v = ms_wire_get_u8(&in);
      if (!in.ok || idx >= n) return false;
      if (f->uses != NULL) f->uses[idx] = v;
    }
    const uint32_t last_cnt = ms_wire_get_u32(&in);
    if (!in.ok || last_cnt > n) return false;
    for (uint32_t i = 0; i < last_cnt; i++) {
      const uint32_t idx = ms_wire_get_u32(&in);
      if (!in.ok || idx >= n) return false;
      if (f->last != NULL) f->last[idx] = 1;
    }
  }

  /* taken, result_borrows, escape_kept, escape_held */
  uint64_t *cols[4];
  u64_cols(f, cols);
  for (unsigned k = 0; k < 4; k++) {
    uint64_t *arr = cols[k];
    if (enc) {
      uint32_t cnt = 0;
      for (uint32_t i = 0; arr != NULL && i < n; i++) cnt += arr[i] != 0 ? 1u : 0u;
      ms_wire_u32(out, cnt);
      for (uint32_t i = 0; arr != NULL && i < n; i++) {
        if (arr[i] != 0) { ms_wire_u32(out, i); ms_wire_u64(out, arr[i]); }
      }
    } else {
      const uint32_t cnt = ms_wire_get_u32(&in);
      if (!in.ok || cnt > n) return false;
      for (uint32_t i = 0; i < cnt; i++) {
        const uint32_t idx = ms_wire_get_u32(&in);
        const uint64_t val = ms_wire_get_u64(&in);
        if (!in.ok || idx >= n) return false;
        if (arr != NULL) arr[idx] = val;
      }
    }
  }

  /* closers */
  uint32_t closer_cnt = enc ? (uint32_t)f->closers.len : ms_wire_get_u32(&in);
  if (enc) {
    ms_wire_u32(out, closer_cnt);
  } else {
    if (!in.ok || !ms_wire_rem_allows(&in, closer_cnt, 12)) return false;
    f->closers.len = 0;
  }
  for (uint32_t i = 0; i < closer_cnt; i++) {
    MsCloser c = enc ? f->closers.ptr[i] : (MsCloser){0};
    if (enc) {
      ms_wire_u32(out, c.node);
      ms_wire_u8(out, (uint8_t)c.ref_kind);
      ms_wire_u32(out, c.local);
      ms_wire_u16(out, c.flags);
      if (c.method.node != 0) {
        uint32_t ord = 0;
        if (c.method.module >= program->modules.len ||
            !own_method_ordinal(mi, program, c.method.module, c.method.node, &ord)) {
          return false;
        }
        ms_wire_u8(out, 1);
        const MsSpan mid = ms_names_span(program->names, program->modules.ptr[c.method.module].id);
        ms_wire_u32(out, (uint32_t)mid.len);
        ms_strbuild_append(out, mid);
        ms_wire_u32(out, ord);
      } else {
        ms_wire_u8(out, 0);
      }
    } else {
      c.node = ms_wire_get_u32(&in);
      c.ref_kind = (MsRefKind)ms_wire_get_u8(&in);
      c.local = ms_wire_get_u32(&in);
      c.flags = ms_wire_get_u16(&in);
      const uint8_t has_method = ms_wire_get_u8(&in);
      if (!in.ok) return false;
      if (has_method == 1) {
        const MsSpan mid = ms_wire_get_bytes(&in, ms_wire_get_u32(&in));
        const uint32_t ord = ms_wire_get_u32(&in);
        if (!in.ok || !ms_check_find_module_by_id(program, id_scope, mid, &c.method.module) ||
            !own_method_node(mi, program, c.method.module, ord, &c.method.node)) {
          return false;
        }
      } else if (has_method != 0) {
        return false;
      }
      ms_closer_list_push(&f->closers, c);
    }
  }
  return enc || in.at == in.len;
}

static void clear_own_facts(MsFacts *f) {
  const uint32_t n = f->node_count;
  if (f->uses != NULL && n > 0) __builtin_memset(f->uses, 0, n);
  if (f->last != NULL && n > 0) __builtin_memset(f->last, 0, n);
  uint64_t *cols[4];
  u64_cols(f, cols);
  for (unsigned k = 0; k < 4; k++) {
    if (cols[k] != NULL && n > 0) __builtin_memset(cols[k], 0, (size_t)n * sizeof *cols[k]);
  }
  f->closers.len = 0;
}

/* ---- ownership summary hash & dependency graph ---- */

static void hash_summary_node(MsSha256 *ctx, const uint64_t *const cols[4], const uint8_t *err_holds, uint32_t node,
                              uint8_t tag, uint32_t ord, MsSpan name) {
  uint64_t vals[4], any = err_holds != NULL ? err_holds[node] : 0;
  for (unsigned k = 0; k < 4; k++) {
    vals[k] = cols[k] != NULL ? cols[k][node] : 0;
    any |= vals[k];
  }
  if (any == 0) return;
  ms_sha256_u8(ctx, tag);
  if (tag == 2) ms_sha256_u32(ctx, ord);
  ms_sha256_span(ctx, name);
  for (unsigned k = 0; k < 4; k++) ms_sha256_u64(ctx, vals[k]);
  ms_sha256_u8(ctx, err_holds != NULL ? err_holds[node] : 0);
}

/* Keyed by canonical declaration identity (exported `fn` name and `impl` method ordinal + name), never raw AST
 * node IDs, so editing statements inside bodies does not shift node IDs and invalidate downstream modules. */
static void compute_own_summary(const OwnMethodIndex *mi, const MsCheckProgram *program, uint32_t module,
                                uint8_t out[MS_SHA256_HEX_LEN]) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  const MsFacts *f = &info->facts;
  uint8_t *err_holds = f->node_count > 0 ? ms_alloc_zeroed(f->node_count) : NULL;
  if (err_holds != NULL) ms_own_module_error_holds(program, module, err_holds, f->node_count);
  const uint64_t *const cols[4] = {f->taken, f->result_borrows, f->escape_kept, f->escape_held};
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, ms_span_of_text("ms-own-sum-v3"));
  const MsModule *tree = info->tree;
  for (uint32_t d = 0; tree != NULL && d < tree->ndecls; d++) {
    const MsDecl *decl = tree->decls[d];
    if (decl->kind != MS_D_FN || !decl->is_exported || decl->id >= f->node_count) continue;
    hash_summary_node(&ctx, cols, err_holds, decl->id, 1, 0, ms_names_span(program->names, decl->u.fn.name));
  }
  if (module < mi->module_count) {
    const uint32_t from = mi->mod_offsets[module], to = mi->mod_offsets[module + 1];
    for (uint32_t k = from; k < to; k++) {
      const MsMethodEntry *entry = &program->methods.ptr[mi->mod_methods[k]];
      if (entry->source == NULL || entry->source->id >= f->node_count) continue;
      hash_summary_node(&ctx, cols, err_holds, entry->source->id, 2, k - from,
                        ms_names_span(program->names, entry->name));
    }
  }
  ms_free(err_holds);
  ms_sha256_finish_hex(&ctx, out);
}

typedef struct OwnDeps {
  uint32_t *offsets, *targets;
  size_t len, cap;
} OwnDeps;

static void add_dep(OwnDeps *d, uint32_t t, uint32_t limit, uint32_t *mark, uint32_t gen) {
  if (t >= limit || mark[t] == gen) return;
  mark[t] = gen;
  if (d->len == d->cap) {
    d->cap = d->cap == 0 ? 64 : d->cap * 2;
    d->targets = ms_realloc(d->targets, d->cap * sizeof *d->targets);
  }
  d->targets[d->len++] = t;
}

static void own_deps_build(OwnDeps *d, const MsCheckProgram *program, uint32_t user_modules) {
  d->offsets = ms_alloc((user_modules + 1) * sizeof *d->offsets);
  uint32_t *mark = ms_alloc_zeroed(user_modules * sizeof *mark);
  for (uint32_t m = 0; m < user_modules; m++) {
    const uint32_t gen = m + 1;
    mark[m] = gen;
    d->offsets[m] = (uint32_t)d->len;
    const MsModuleInfo *ci = &program->modules.ptr[m];
    for (uint32_t j = 0; ci->targets != NULL && j < ci->tree->nimports; j++) {
      if (ci->targets[j] >= 0) add_dep(d, (uint32_t)ci->targets[j], user_modules, mark, gen);
    }
    const MsFacts *f = &ci->facts;
    for (uint32_t i = 0; i < f->node_count; i++) {
      const MsCall *c = ms_facts_call(f, i);
      if (c != NULL && (c->callee.kind == MS_REF_FUNCTION || c->callee.kind == MS_REF_METHOD)) {
        add_dep(d, c->callee.decl.module, user_modules, mark, gen);
      }
      const MsRef *r = ms_facts_ref(f, i);
      if (r != NULL && (r->kind == MS_REF_FUNCTION || r->kind == MS_REF_METHOD)) {
        add_dep(d, r->decl.module, user_modules, mark, gen);
      }
    }
  }
  d->offsets[user_modules] = (uint32_t)d->len;
  ms_free(mark);
}

static void compute_own_key(const MsCheckProgram *program, const OwnDeps *deps, uint32_t module, uint32_t user_modules,
                            const uint8_t (*summaries)[MS_SHA256_HEX_LEN], uint8_t *seen, uint32_t *stack,
                            MsModIdItem *by_id, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, ms_span_of_text("ms-own-v3"));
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
      by_id[nclosure++] = (MsModIdItem){.module = t, .id = ms_names_span(program->names, program->modules.ptr[t].id)};
      stack[top++] = t;
    }
  }
  ms_check_hash_sorted_mods(&ctx, by_id, nclosure, summaries);
  uint8_t full[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&ctx, full);
  __builtin_memcpy(out_key, full, MS_CACHE_KEY_LEN);
}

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
                                    ? program->user_modules : (uint32_t)program->modules.len;
  if (store == NULL || store->mode == MS_CACHE_OFF || user_modules == 0 ||
      program->diagnostics.len != 0 || program->ownership.len != 0) {
    ms_own_check(program);
    return;
  }
  for (uint32_t m = 0; m < user_modules; m++) {
    if (!program->modules.ptr[m].has_mod_key) { ms_own_check(program); return; }
  }

  OwnDeps deps = {0};
  own_deps_build(&deps, program, user_modules);
  OwnMethodIndex method_index = {0};
  own_method_index_init(&method_index, program);
  uint8_t (*summaries)[MS_SHA256_HEX_LEN] = ms_alloc_zeroed(user_modules * sizeof *summaries);
  uint8_t (*keys)[MS_CACHE_KEY_LEN] = ms_alloc_zeroed(user_modules * sizeof *keys);
  uint8_t *seen = ms_alloc_zeroed(user_modules);
  uint32_t *stack = ms_alloc(user_modules * sizeof *stack);
  MsModIdItem *by_id = ms_alloc(user_modules * sizeof *by_id);

  if (store->mode == MS_CACHE_VERIFY) {
    ms_own_check(program);
    if (program->diagnostics.len == 0) {
      for (uint32_t m = 0; m < user_modules; m++) compute_own_summary(&method_index, program, m, summaries[m]);
      for (uint32_t m = 0; m < user_modules; m++) {
        compute_own_key(program, &deps, m, user_modules, (const uint8_t (*)[64])summaries, seen, stack, by_id, keys[m]);
        __builtin_memcpy(program->modules.ptr[m].own_key, keys[m], MS_CACHE_KEY_LEN);
        program->modules.ptr[m].has_own_key = true;
        MsStrBuild enc = ms_strbuild_new();
        if (c_own_facts(true, NULL, &method_index, program, m, &enc, (MsSpan){0})) {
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
    own_method_index_free(&method_index);
    ms_free(deps.offsets); ms_free(deps.targets);
    return;
  }

  if (program->modules.len > user_modules) {
    for (uint32_t m = 0; m < user_modules; m++) program->modules.ptr[m].own_cached = true;
    ms_own_check(program);
    for (uint32_t m = 0; m < program->modules.len; m++) program->modules.ptr[m].own_cached = m >= user_modules;
  }

  MsScope id_scope = {0};
  ms_check_build_mod_id_scope(program, &id_scope);
  uint8_t *done = ms_alloc_zeroed(user_modules), *wave = ms_alloc_zeroed(user_modules);
  bool *key_valid = ms_alloc_zeroed(user_modules * sizeof *key_valid);
  uint32_t hits = 0, misses = 0, stored = 0, remaining = user_modules;

  while (remaining > 0 && program->diagnostics.len == 0) {
    bool hydrated = true;
    while (hydrated && remaining > 0) {
      hydrated = false;
      for (uint32_t m = 0; m < user_modules; m++) {
        if (done[m] || !deps_done(&deps, m, done)) continue;
        compute_own_key(program, &deps, m, user_modules, (const uint8_t (*)[64])summaries, seen, stack, by_id, keys[m]);
        key_valid[m] = true;
        MsStrBuild raw = ms_strbuild_new();
        const bool ok = ms_cache_mod_lookup(store, ms_span_of(keys[m], MS_CACHE_KEY_LEN), &raw) &&
                        c_own_facts(false, &id_scope, &method_index, program, m, NULL, ms_strbuild_span(&raw));
        ms_strbuild_free(&raw);
        if (ok) {
          program->modules.ptr[m].own_cached = true;
          compute_own_summary(&method_index, program, m, summaries[m]);
          done[m] = 1; hits++; remaining--; hydrated = true;
        } else {
          clear_own_facts(&program->modules.ptr[m].facts);
        }
      }
    }
    if (remaining == 0) break;

    __builtin_memset(wave, 0, user_modules);
    uint32_t wave_count = 0;
    for (uint32_t m = 0; m < user_modules; m++) {
      if (!done[m] && deps_done(&deps, m, done)) { wave[m] = 1; wave_count++; }
    }
    const bool cyclic = wave_count == 0;
    for (uint32_t m = 0; m < user_modules; m++) {
      if (cyclic && !done[m]) wave[m] = 1;
      program->modules.ptr[m].own_cached = !wave[m];
    }
    ms_own_check(program);
    if (program->diagnostics.len != 0) break;
    for (uint32_t m = 0; m < user_modules; m++) {
      if (!wave[m]) continue;
      program->modules.ptr[m].own_cached = true;
      compute_own_summary(&method_index, program, m, summaries[m]);
      done[m] = 1; misses++; remaining--;
      if (!cyclic && store->writable && key_valid[m]) {
        MsStrBuild enc = ms_strbuild_new();
        if (c_own_facts(true, NULL, &method_index, program, m, &enc, (MsSpan){0}) &&
            ms_cache_mod_store(store, ms_span_of(keys[m], MS_CACHE_KEY_LEN), ms_strbuild_span(&enc))) {
          stored++;
        }
        ms_strbuild_free(&enc);
      }
    }
  }

  for (uint32_t m = 0; m < program->modules.len; m++) program->modules.ptr[m].own_cached = false;
  if (program->diagnostics.len != 0) {
    clear_diagnostics(program);
    for (uint32_t m = 0; m < program->modules.len; m++) clear_own_facts(&program->modules.ptr[m].facts);
    ms_own_check(program);
  }
  if (program->diagnostics.len == 0) {
    for (uint32_t m = 0; m < user_modules; m++) {
      if (!key_valid[m]) {
        compute_own_key(program, &deps, m, user_modules, (const uint8_t (*)[64])summaries, seen, stack, by_id, keys[m]);
      }
      __builtin_memcpy(program->modules.ptr[m].own_key, keys[m], MS_CACHE_KEY_LEN);
      program->modules.ptr[m].has_own_key = true;
    }
  }
  if (options != NULL) {
    ms_check_cache_finish(store, "own", hits, misses, (const uint8_t (*)[32])keys, key_valid, user_modules,
                          options->defer_prune, program->diagnostics.len == 0 ? options->keep_keys : NULL,
                          options->any_stored, stored > 0);
  } else {
    ms_check_cache_finish(store, "own", hits, misses, (const uint8_t (*)[32])keys, key_valid, user_modules, true, NULL,
                          NULL, stored > 0);
  }
  ms_free(key_valid); ms_free(wave); ms_free(done); ms_scope_free(&id_scope);
  ms_free(by_id); ms_free(stack); ms_free(seen); ms_free(keys); ms_free(summaries);
  own_method_index_free(&method_index);
  ms_free(deps.offsets); ms_free(deps.targets);
}
