/* driver/units.c: a Debug build as units, one object per module, each keyed before its module is lowered. */
#define _POSIX_C_SOURCE 200809L

#include "driver/driver_internal.h"

#include <stdio.h>

#include "base/alloc.h"
#include "base/clock.h"
#include "base/sort.h"
#include "compiler/emit_cl/cranelift_inproc.h"
#include "compiler/lower/lower.h"
#include "compiler/modcache/modcache.h"
#include "compiler/opt/opt.h"

typedef struct UnitCall { MsSpan module, name; } UnitCall;
typedef struct UnitNeed { uint32_t module; MsSpan name; } UnitNeed;
typedef struct UnitFn { MsSpan name; uint32_t first, ncalls; bool known, wanted, reached; } UnitFn;

MS_LIST_DEFINE(UnitCallList, unit_call_list, UnitCall)
MS_LIST_DEFINE(UnitNeedList, unit_need_list, UnitNeed)
MS_LIST_DEFINE(UnitFnList, unit_fn_list, UnitFn)

typedef struct Unit {
  UnitFnList fns;
  UnitCallList calls;
  UnitNeedList needs;
  MsLowerExportList exports;
  uint32_t *by_node;
  MirModule mir;
  uint8_t key[MS_CACHE_KEY_LEN];
  bool listed, has_exports, queued, waiting, lowered, has_key, hit;
} Unit;

typedef struct UnitBuild {
  MsCheckProgram *program;
  const BackendOptions *options;
  MsCache *cache;
  BackendProgram *out;
  Unit *mods;
  uint32_t *used, *rank, nused, entry_module, lowerings;
  MsSpan *table_symbols;
  uint8_t (*dep_hashes)[32];
  MsScope by_id;
  MsSpan compiler_id, cranelift_id, triple;
  MsStrBuild opt_cfg;
  UnitNeedList reach;
  bool reaching;
} UnitBuild;

static MsSpan unit_id(const UnitBuild *b, uint32_t m) { return ms_names_span(b->program->names, b->program->modules.ptr[m].id); }

static bool unit_hash(const UnitBuild *b, uint32_t m, const char *what, MsSha256 *hash) {
  const MsModuleInfo *info = &b->program->modules.ptr[m];
  const BackendOptions *opt = b->options;
  bool bundled = m >= b->program->user_modules;
  if (b->cache == NULL || (!bundled && !info->has_mod_key)) return false;
  ms_sha256_init(hash);
  hash_text(hash, "ms-unit-v1"); hash_text(hash, what);
  hash_span(hash, b->compiler_id); hash_span(hash, b->cranelift_id); hash_span(hash, b->triple);
  hash_span(hash, unit_id(b, m)); hash_bool(hash, bundled);
  if (!bundled) { ms_sha256_update(hash, ms_span_of(info->mod_key, MS_CACHE_KEY_LEN)); ms_sha256_update(hash, ms_span_of(b->dep_hashes[m], 32)); }
  hash_bool(hash, m == b->entry_module); hash_bool(hash, opt->optimize); hash_bool(hash, opt->unchecked);
  hash_bool(hash, opt->count_ops); hash_bool(hash, opt->poison_slots); hash_u32(hash, opt->wide_leaves);
  hash_span(hash, ms_strbuild_span(&b->opt_cfg));
  return true;
}

static uint32_t unit_fn(Unit *unit, MsSpan name, bool add) {
  size_t lo = 0, hi = unit->fns.len;
  while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (ms_span_compare(unit->fns.ptr[mid].name, name) < 0) lo = mid + 1; else hi = mid; }
  if (lo < unit->fns.len && ms_span_equal(unit->fns.ptr[lo].name, name)) return (uint32_t)lo;
  if (!add) return UINT32_MAX;
  unit_fn_list_push(&unit->fns, (UnitFn){0});
  for (size_t i = unit->fns.len - 1; i > lo; i--) unit->fns.ptr[i] = unit->fns.ptr[i - 1];
  unit->fns.ptr[lo] = (UnitFn){.name = name};
  return (uint32_t)lo;
}

#define CALLS_HEAD "ms-unit-calls-v1\n"
#define NEEDS_HEAD "ms-unit-needs-v1\n"

static bool next_line(MsSpan text, size_t *at, MsSpan *line) {
  size_t start = *at;
  while (*at < text.len && text.ptr[*at] != '\n') (*at)++;
  if (*at >= text.len) return false;
  *line = ms_span_of(text.ptr + start, *at - start);
  (*at)++;
  return true;
}

static bool next_count(MsSpan text, size_t *at, uint32_t *count) {
  MsSpan line; uint64_t val = 0; size_t d = 0;
  if (!next_line(text, at, &line) || line.len > 9 || !ms_span_take_u64(line, &d, &val) || d != line.len) return false;
  *count = (uint32_t)val;
  return true;
}

static void calls_read(Unit *unit, MsSpan text) {
  if (!ms_span_starts_with(text, ms_span_of_text(CALLS_HEAD))) return;
  size_t at = sizeof CALLS_HEAD - 1;
  MsSpan name; uint32_t ncalls = 0;
  while (at < text.len && next_line(text, &at, &name) && next_count(text, &at, &ncalls)) {
    uint32_t first = (uint32_t)unit->calls.len;
    for (uint32_t i = 0; i < ncalls; i++) {
      UnitCall call;
      if (!next_line(text, &at, &call.module) || !next_line(text, &at, &call.name)) { unit->calls.len = first; return; }
      unit_call_list_push(&unit->calls, call);
    }
    uint32_t slot = unit_fn(unit, name, true);
    UnitFn *fn = &unit->fns.ptr[slot];
    fn->known = true; fn->first = first; fn->ncalls = ncalls;
  }
}

static Unit *unit_use(UnitBuild *b, uint32_t m) {
  Unit *unit = &b->mods[m];
  if (unit->listed) return unit;
  unit->listed = true;
  b->used[b->nused++] = m;
  MsSha256 hash;
  if (unit_hash(b, m, "calls", &hash)) {
    uint8_t key[MS_CACHE_KEY_LEN];
    finish_key(&hash, key);
    MsStrBuild text = ms_strbuild_new();
    if (ms_cache_link_lookup(b->cache, ms_span_of(key, MS_CACHE_KEY_LEN), &text))
      calls_read(unit, ms_arena_copy(&b->out->arena, ms_strbuild_span(&text)));
    ms_strbuild_free(&text);
  }
  return unit;
}

static void unit_want(UnitBuild *b, uint32_t m, MsSpan name);

static void unit_reach(UnitBuild *b, uint32_t m, MsSpan name) {
  unit_need_list_push(&b->reach, (UnitNeed){m, name});
  if (b->reaching) return;
  b->reaching = true;
  while (b->reach.len > 0) {
    UnitNeed from = b->reach.ptr[--b->reach.len];
    Unit *unit = unit_use(b, from.module);
    uint32_t at = unit_fn(unit, from.name, false);
    if (at == UINT32_MAX || unit->fns.ptr[at].reached || !unit->fns.ptr[at].known) continue;
    UnitFn fn = unit->fns.ptr[at];
    unit->fns.ptr[at].reached = true;
    for (uint32_t k = 0; k < fn.ncalls; k++) {
      UnitCall call = unit->calls.ptr[fn.first + k];
      uint32_t to = 0;
      if (!ms_modcache_find_module(b->program, &b->by_id, call.module, &to)) continue;
      if (to == from.module) unit_need_list_push(&b->reach, (UnitNeed){to, call.name});
      else unit_want(b, to, call.name);
    }
  }
  b->reaching = false;
}

static void unit_want(UnitBuild *b, uint32_t m, MsSpan name) {
  Unit *unit = unit_use(b, m);
  uint32_t at = unit_fn(unit, name, true);
  UnitFn *fn = &unit->fns.ptr[at];
  if (fn->wanted) return;
  fn->wanted = true; unit->queued = true;
  unit_reach(b, m, name);
}

static bool needs_read(UnitBuild *b, MsSpan text, UnitNeedList *needs) {
  if (!ms_span_starts_with(text, ms_span_of_text(NEEDS_HEAD))) return false;
  text = ms_arena_copy(&b->out->arena, text);
  size_t at = sizeof NEEDS_HEAD - 1;
  uint32_t count = 0;
  if (!next_count(text, &at, &count)) return false;
  for (uint32_t i = 0; i < count; i++) {
    UnitNeed need; MsSpan id;
    if (!next_line(text, &at, &id) || !next_line(text, &at, &need.name) ||
        !ms_modcache_find_module(b->program, &b->by_id, id, &need.module)) return false;
    unit_need_list_push(needs, need);
  }
  return at == text.len;
}

static void unit_take_needs(UnitBuild *b, const Unit *unit) {
  for (size_t i = 0; i < unit->needs.len; i++) unit_want(b, unit->needs.ptr[i].module, unit->needs.ptr[i].name);
}

static void unit_look(UnitBuild *b, uint32_t m) {
  Unit *unit = &b->mods[m];
  BackendUnit *obj = &b->out->units[m];
  unit->queued = unit->waiting = unit->hit = false;
  unit->needs.len = 0;
  ms_strbuild_clear(&obj->path);
  if (unit->lowered) { mir_module_free(&unit->mir); unit->lowered = false; }
  MsSha256 hash;
  unit->has_key = unit_hash(b, m, "object", &hash);
  if (unit->has_key) {
    for (size_t i = 0; i < unit->fns.len; i++) if (unit->fns.ptr[i].wanted) hash_span(&hash, unit->fns.ptr[i].name);
    finish_key(&hash, unit->key);
    MsStrBuild text = ms_strbuild_new();
    unit->hit = ms_cache_link_lookup(b->cache, ms_span_of(unit->key, MS_CACHE_KEY_LEN), &text) &&
                needs_read(b, ms_strbuild_span(&text), &unit->needs) &&
                ms_cache_lookup(b->cache, ms_span_of(unit->key, MS_CACHE_KEY_LEN), &obj->path);
    ms_strbuild_free(&text);
  }
  if (unit->hit) { unit_take_needs(b, unit); return; }
  unit->needs.len = 0; ms_strbuild_clear(&obj->path); unit->waiting = true;
}

static int64_t cmp_export_nodes(uint8_t *env, const uint8_t *l, const uint8_t *r) {
  const MsLowerExport *ex = (const void *)env;
  uint32_t a, b; __builtin_memcpy(&a, l, sizeof a); __builtin_memcpy(&b, r, sizeof b);
  return (int64_t)ex[a].node - (int64_t)ex[b].node;
}

static int64_t cmp_u32(uint8_t *env, const uint8_t *l, const uint8_t *r) {
  (void)env;
  uint32_t a, b; __builtin_memcpy(&a, l, sizeof a); __builtin_memcpy(&b, r, sizeof b);
  return (int64_t)a - (int64_t)b;
}

static const Unit *unit_exports(UnitBuild *b, uint32_t m) {
  Unit *unit = &b->mods[m];
  if (!unit->has_exports) {
    unit->has_exports = true;
    ms_lower_unit_exports(b->program, m, &b->out->arena, &unit->exports);
    size_t n = unit->exports.len;
    unit->by_node = MS_ARENA_NEW_ARRAY(&b->out->arena, uint32_t, n);
    for (uint32_t e = 0; e < n; e++) unit->by_node[e] = e;
    if (n > 1) ms_sort((uint8_t *)unit->by_node, n, sizeof *unit->by_node, cmp_export_nodes, (uint8_t *)unit->exports.ptr);
  }
  return unit;
}

static bool unit_export_name(UnitBuild *b, uint32_t m, uint32_t node, MsSpan *name) {
  const Unit *unit = unit_exports(b, m);
  size_t lo = 0, hi = unit->exports.len;
  while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (unit->exports.ptr[unit->by_node[mid]].node < node) lo = mid + 1; else hi = mid; }
  if (lo >= unit->exports.len || unit->exports.ptr[unit->by_node[lo]].node != node) return false;
  *name = unit->exports.ptr[unit->by_node[lo]].name;
  return true;
}

static uint32_t unit_export_named(const Unit *unit, MsSpan name) {
  size_t lo = 0, hi = unit->exports.len;
  while (lo < hi) { size_t mid = lo + (hi - lo) / 2; if (ms_span_compare(unit->exports.ptr[mid].name, name) < 0) lo = mid + 1; else hi = mid; }
  return lo < unit->exports.len && ms_span_equal(unit->exports.ptr[lo].name, name) ? (uint32_t)lo : UINT32_MAX;
}

static void unit_note_calls(UnitBuild *b, uint32_t m, const MsLowerNeedList *imports) {
  Unit *unit = &b->mods[m];
  const MirModule *mir = &unit->mir;
  uint32_t n = (uint32_t)mir->funcs.len;
  MsSpan *names = ms_alloc_zeroed((size_t)n * sizeof *names);
  uint32_t *need_of = ms_alloc_zeroed((size_t)n * sizeof *need_of), *seen = ms_alloc_zeroed((size_t)n * sizeof *seen);
  uint32_t *from = ms_alloc(((size_t)n + 1) * sizeof *from);
  MirIdList to = {0}, stack = {0};
  for (uint32_t f = 0; f < n; f++) {
    const MirFunc *fn = &mir->funcs.ptr[f];
    uint32_t e = fn->linkage == ML_EXPORT ? unit_export_named(unit, ms_names_span(&mir->names, fn->name)) : UINT32_MAX;
    if (f == mir->entry) names[f] = ms_span_of_text("main");
    else if (e != UINT32_MAX) names[f] = unit->exports.ptr[e].name;
    from[f] = (uint32_t)to.len;
    for (uint32_t blk = 0; blk < fn->blocks.len; blk++)
      for (uint32_t i = 0; i < fn->blocks.ptr[blk].insts.len; i++)
        if (fn->blocks.ptr[blk].insts.ptr[i].imm.tag == MI_FUNC) mir_idlist_push(&to, fn->blocks.ptr[blk].insts.ptr[i].imm.a);
    for (uint32_t k = 0; k < fn->ncapture_closers; k++) mir_idlist_push(&to, fn->capture_closers[k].func);
  }
  from[n] = (uint32_t)to.len;
  for (uint32_t i = 0; i < imports->len; i++) need_of[imports->ptr[i].func] = i + 1;
  bool noted = false;
  for (uint32_t root = 0; root < n; root++) {
    if (names[root].ptr == NULL) continue;
    uint32_t first = (uint32_t)unit->calls.len;
    seen[root] = root + 1;
    mir_idlist_push(&stack, root);
    while (stack.len > 0) {
      uint32_t f = stack.ptr[--stack.len];
      for (uint32_t k = from[f]; k < from[f + 1]; k++) {
        uint32_t callee = to.ptr[k];
        if (seen[callee] == root + 1) continue;
        seen[callee] = root + 1;
        if (need_of[callee] != 0) { UnitNeed nd = unit->needs.ptr[need_of[callee] - 1]; unit_call_list_push(&unit->calls, (UnitCall){unit_id(b, nd.module), nd.name}); }
        else if (names[callee].ptr != NULL && callee != mir->entry) unit_call_list_push(&unit->calls, (UnitCall){unit_id(b, m), names[callee]});
        else mir_idlist_push(&stack, callee);
      }
    }
    uint32_t at = unit_fn(unit, names[root], true), ncalls = (uint32_t)unit->calls.len - first;
    UnitFn *fn = &unit->fns.ptr[at];
    bool same = fn->known && fn->ncalls == ncalls;
    for (uint32_t k = 0; same && k < ncalls; k++)
      same = ms_span_equal(unit->calls.ptr[fn->first + k].module, unit->calls.ptr[first + k].module) &&
             ms_span_equal(unit->calls.ptr[fn->first + k].name, unit->calls.ptr[first + k].name);
    if (same) { unit->calls.len = first; continue; }
    fn->known = true; fn->first = first; fn->ncalls = ncalls; noted = true;
  }
  mir_idlist_free(&to); mir_idlist_free(&stack); ms_free(from); ms_free(seen); ms_free(need_of); ms_free(names);
  MsSha256 hash;
  if (noted && b->cache->writable && unit_hash(b, m, "calls", &hash)) {
    uint8_t key[MS_CACHE_KEY_LEN];
    finish_key(&hash, key);
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, CALLS_HEAD);
    for (size_t i = 0; i < unit->fns.len; i++) {
      const UnitFn *fn = &unit->fns.ptr[i];
      if (!fn->known) continue;
      ms_strbuild_append(&text, fn->name); ms_strbuild_printf(&text, "\n%u\n", fn->ncalls);
      for (uint32_t k = 0; k < fn->ncalls; k++) {
        ms_strbuild_append(&text, unit->calls.ptr[fn->first + k].module); ms_strbuild_append_byte(&text, '\n');
        ms_strbuild_append(&text, unit->calls.ptr[fn->first + k].name); ms_strbuild_append_byte(&text, '\n');
      }
    }
    (void)ms_cache_link_store(b->cache, ms_span_of(key, MS_CACHE_KEY_LEN), ms_strbuild_span(&text));
    ms_strbuild_free(&text);
  }
}

static bool unit_lower(UnitBuild *b, uint32_t m, MsStrBuild *why) {
  Unit *unit = &b->mods[m];
  (void)unit_exports(b, m);
  unit->waiting = false;
  MirIdList wanted = {0};
  for (size_t i = 0; i < unit->fns.len; i++) {
    if (!unit->fns.ptr[i].wanted) continue;
    uint32_t e = unit_export_named(unit, unit->fns.ptr[i].name);
    if (e != UINT32_MAX) mir_idlist_push(&wanted, unit->exports.ptr[e].node);
  }
  if (wanted.len > 1) ms_sort((uint8_t *)wanted.ptr, wanted.len, sizeof *wanted.ptr, cmp_u32, NULL);
  mir_module_init(&unit->mir);
  unit->mir.single_thread = true; unit->lowered = true; b->lowerings++;
  MsLowerNeedList imports = {0};
  bool ok = ms_lower_unit(b->program, m, m == b->entry_module, wanted.ptr, wanted.len, &unit->mir, &imports, why);
  mir_idlist_free(&wanted);
  if (!ok) ms_backend_advise_if_internal(why);
  for (size_t i = 0; ok && i < imports.len; i++) {
    UnitNeed need = {.module = imports.ptr[i].module};
    if (unit_export_name(b, need.module, imports.ptr[i].node, &need.name)) { unit_need_list_push(&unit->needs, need); continue; }
    MsStrBuild d = ms_strbuild_new();
    ms_strbuild_append(&d, unit_id(b, m)); ms_strbuild_append_text(&d, " calls a function that the unit of ");
    ms_strbuild_append(&d, unit_id(b, need.module)); ms_strbuild_append_text(&d, " cannot define");
    ok = ms_backend_internal_unless(false, &d, why);
  }
  if (ok && unit->has_key) {
    MsSpan key = ms_span_of(unit->key, MS_CACHE_KEY_LEN);
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, NEEDS_HEAD); ms_strbuild_printf(&text, "%u\n", (uint32_t)unit->needs.len);
    for (size_t i = 0; i < unit->needs.len; i++) {
      ms_strbuild_append(&text, unit_id(b, unit->needs.ptr[i].module)); ms_strbuild_append_byte(&text, '\n');
      ms_strbuild_append(&text, unit->needs.ptr[i].name); ms_strbuild_append_byte(&text, '\n');
    }
    ok = b->cache->mode != MS_CACHE_VERIFY || ms_cache_link_verify_bytes(b->cache, key, ms_strbuild_span(&text), why);
    if (ok && b->cache->writable) (void)ms_cache_link_store(b->cache, key, ms_strbuild_span(&text));
    ms_strbuild_free(&text);
    unit_note_calls(b, m, &imports);
  }
  ms_lower_need_list_free(&imports);
  if (ok) unit_take_needs(b, unit);
  return ok;
}

static void units_rank(UnitBuild *b) {
  const MsCheckProgram *prog = b->program;
  uint32_t n = (uint32_t)prog->modules.len, nprelude = 0, next = 1;
  uint32_t *prelude = ms_alloc((size_t)n * sizeof *prelude), (*stack)[2] = ms_alloc((size_t)n * sizeof *stack);
  uint8_t *seen = ms_alloc_zeroed(n);
  for (uint32_t m = 0; m < n; m++) if (ms_check_is_prelude_module(prog, m)) prelude[nprelude++] = m;
  for (uint32_t turn = 0; turn <= n; turn++) {
    uint32_t root = turn < n ? n - 1 - turn : b->entry_module;
    size_t depth = 0;
    if (!seen[root] && (turn == n || root != b->entry_module)) { seen[root] = 1; stack[depth][0] = root; stack[depth++][1] = 0; }
    while (depth > 0) {
      uint32_t m = stack[depth - 1][0], edge = stack[depth - 1][1]++;
      const MsModuleInfo *info = &prog->modules.ptr[m];
      uint32_t nimp = info->tree->nimports, nedges = nimp + (ms_check_is_prelude_module(prog, m) ? 0 : nprelude);
      if (edge >= nedges) { b->rank[m] = next++; depth--; continue; }
      uint32_t to = m;
      if (edge < nimp) {
        const MsSymbolId *bound = ms_scope_get(&info->imports, info->tree->imports[edge].local);
        if (bound != NULL && *bound != 0) to = prog->symbols.ptr[*bound].module;
      } else to = prelude[edge - nimp];
      if (to < n && !seen[to]) { seen[to] = 1; stack[depth][0] = to; stack[depth++][1] = 0; }
    }
  }
  ms_free(seen); ms_free(stack); ms_free(prelude);
}

static uint32_t unit_next(const UnitBuild *b, bool queued) {
  uint32_t next = UINT32_MAX;
  for (uint32_t at = 0; at < b->nused; at++) {
    uint32_t m = b->used[at];
    if ((queued ? b->mods[m].queued : b->mods[m].waiting) && (next == UINT32_MAX || b->rank[m] > b->rank[next])) next = m;
  }
  return next;
}

static bool unit_begin(void *ctx, MsStrBuild *why) {
  if (!cranelift_load(((const UnitBuild *)ctx)->options->cranelift, why)) return false;
  mir_optimize_prepare_env();
  return true;
}

static bool unit_emit(void *ctx, uint32_t u, BackendUnit *object, MsStrBuild *why) {
  UnitBuild *b = ctx;
  MsStrBuild d = ms_strbuild_new();
  if (u == b->nused) return ms_backend_internal_unless(clx_emit_tables_set(b->table_symbols, u, &object->object, &d), &d, why);
  uint32_t m = b->used[u];
  MirModule *mod = &b->mods[m].mir;
  MirData data = {0};
  bool ok = ms_backend_passes(mod, b->options, &data, &d);
  if (ok) {
    MirTableInfo tables = {0};
    MsArena ta = ms_arena_new();
    mir_table_info(&ta, mod, &tables);
    mir_name_symbols(mod); mir_data_name_symbols(mod, &data);
    MirCguPlan plan = {0};
    mir_cgu_plan_build_file(mod, &data, &tables, unit_id(b, m), m == b->entry_module, &plan);
    ClOptions cl = {.export_all = false, .per_file = true, .places = true, .wide_leaves = b->options->wide_leaves, .tables = &tables};
    ok = clx_emit_cgu(mod, &data, &plan.cgus[0], true, &cl, &object->object, &d);
    mir_cgu_plan_free(&plan); ms_arena_free(&ta);
  }
  mir_data_free(&data); mir_module_free(mod); b->mods[m].lowered = false;
  return ms_backend_internal_unless(ok, &d, why);
}

static void tables_key(void *ctx, size_t worker, uint32_t u, uint8_t out_key[MS_CACHE_KEY_LEN]) {
  (void)worker;
  const UnitBuild *b = ctx;
  ms_cli_tables_set_key(b->compiler_id, b->cranelift_id, b->triple, "cl", b->table_symbols, u, out_key);
}

bool ms_units_compile(MsCheckProgram *program, uint32_t entry_module, const BackendOptions *options, BackendProgram *out, MsStrBuild *why) {
  bool report = ms_build_times_enabled(); int64_t mark = ms_clock_ns();
  uint32_t n = (uint32_t)program->modules.len;
  ms_backend_units_new(out, n + 1);
  UnitBuild b = {.program = program, .options = options, .out = out, .entry_module = entry_module,
                 .cache = options->cache != NULL && options->cache->mode != MS_CACHE_OFF ? options->cache : NULL,
                 .mods = ms_alloc_zeroed((size_t)n * sizeof *b.mods), .used = ms_alloc((size_t)n * sizeof *b.used),
                 .table_symbols = ms_alloc((size_t)n * sizeof *b.table_symbols), .opt_cfg = ms_strbuild_new(),
                 .rank = ms_alloc_zeroed((size_t)n * sizeof *b.rank)};
  ms_modcache_id_scope(program, &b.by_id);
  if (b.cache != NULL) {
    b.dep_hashes = ms_alloc_zeroed((size_t)program->user_modules * sizeof *b.dep_hashes);
    ms_lower_unit_dep_hashes(program, b.dep_hashes);
    b.compiler_id = ms_string_span(&b.cache->compiler_id);
    b.cranelift_id = ms_cli_backend_binary_id(true, options->cranelift);
    b.triple = emit_host_triple();
    mir_optimize_config(&b.opt_cfg);
  }
  units_rank(&b);
  unit_use(&b, b.entry_module)->queued = true;
  unit_reach(&b, b.entry_module, ms_span_of_text("main"));
  bool ok = true;
  for (;;) {
    uint32_t next = unit_next(&b, true);
    if (next != UINT32_MAX) { unit_look(&b, next); continue; }
    next = unit_next(&b, false);
    if (next == UINT32_MAX) break;
    if (!unit_lower(&b, next, why)) { ok = false; break; }
  }
  if (report) (void)fprintf(stderr, "units: %u of %u modules, %u lowered\n", b.nused, n, b.lowerings);
  ms_build_time_step(report, "  lower", &mark);
  if (ok) {
    b.nused = 0;
    for (uint32_t m = 0; m < n; m++) if (b.mods[m].listed) b.used[b.nused++] = m;
    BackendUnit *packed = ms_alloc_zeroed((size_t)(b.nused + 1) * sizeof *packed);
    for (uint32_t u = 0; u < b.nused; u++) {
      const Unit *unit = &b.mods[b.used[u]];
      packed[u] = out->units[b.used[u]]; out->units[b.used[u]] = (BackendUnit){0};
      __builtin_memcpy(packed[u].cache_key, unit->key, MS_CACHE_KEY_LEN);
      packed[u].has_key = unit->has_key; packed[u].cache_hit = unit->hit; packed[u].keyed = true;
      b.table_symbols[u] = mir_cgu_table_symbol(&out->arena, unit_id(&b, b.used[u]));
    }
    packed[b.nused].ir = ms_strbuild_new(); packed[b.nused].object = ms_strbuild_new(); packed[b.nused].path = ms_strbuild_new();
    for (uint32_t u = 0; u < out->nunits; u++) { ms_strbuild_free(&out->units[u].ir); ms_strbuild_free(&out->units[u].object); ms_strbuild_free(&out->units[u].path); }
    ms_free(out->units); out->units = packed; out->nunits = b.nused + 1;
    const ObjectBackend backend = {.ctx = &b, .key = tables_key, .begin = unit_begin, .steps = {unit_emit}};
    ok = ms_objects_make(&backend, b.cache, &out->scratch, out->units, out->nunits, why);
    ms_build_time_step(report, "  opt+emit", &mark);
  }
  for (uint32_t m = 0; m < n; m++) {
    if (b.mods[m].lowered) mir_module_free(&b.mods[m].mir);
    unit_fn_list_free(&b.mods[m].fns); ms_lower_export_list_free(&b.mods[m].exports);
    unit_need_list_free(&b.mods[m].needs); unit_call_list_free(&b.mods[m].calls);
  }
  unit_need_list_free(&b.reach); ms_scope_free(&b.by_id);
  ms_free(b.mods); ms_free(b.used); ms_free(b.rank); ms_free(b.dep_hashes);
  ms_strbuild_free(&b.opt_cfg); ms_free(b.table_symbols);
  return ok;
}
