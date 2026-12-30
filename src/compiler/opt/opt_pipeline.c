/* compiler/opt/opt_pipeline.c: optimization pipeline, shared IR helpers, unwind pruning, and parallel per-function loop. */
#include <stdatomic.h>
#include <stdio.h>

#include "base/env.h"
#include "base/fatal.h"
#include "base/parallel.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/opt/opt_internal.h"

/* ---- shared IR analysis and editing helpers ---- */

void opt_sweep_dead(MirFunc *f, bool *const *dead) {
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    const bool *flags = dead[bi];
    uint32_t kept = 0;
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      if (!flags[ii]) { if (kept != ii) b->insts.ptr[kept] = b->insts.ptr[ii]; kept++; }
    }
    b->insts.len = kept;
  }
}

bool **opt_dead_flags(MsArena *arena, const MirFunc *f) {
  const size_t total = opt_total_insts(f);
  bool *buf = MS_ARENA_NEW_ARRAY(arena, bool, total + 1);
  bool **dead = MS_ARENA_NEW_ARRAY_UNINIT(arena, bool *, (size_t)f->blocks.len + 1);
  size_t off = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) { dead[bi] = buf + off; off += f->blocks.ptr[bi].insts.len; }
  return dead;
}

uint32_t opt_max_nargs(const MirFunc *f) {
  uint32_t m = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) if (b->insts.ptr[ii].nargs > m) m = b->insts.ptr[ii].nargs;
  }
  return m;
}

OptSubst opt_subst_new(MsArena *arena, uint32_t nvalues) { return (OptSubst){opt_new_u32_none(arena, nvalues), nvalues, 0}; }

void opt_subst_set(OptSubst *s, MirValue from, MirValue to) {
  if (s->to[from] == MIR_NONE) s->count++;
  s->to[from] = to;
}

void opt_subst_term(MirTerm *term, const OptSubst *s) {
  if (opt_term_has_val(term)) term->value = opt_subst_resolve(s, term->value);
  const uint32_t nt = mir_term_ntargets(term);
  for (uint32_t i = 0; i < nt; i++) {
    MirTarget *t = mir_term_target(term, i);
    for (uint32_t k = 0; k < t->nargs; k++) t->args[k] = opt_subst_resolve(s, t->args[k]);
  }
}

void opt_subst_apply(MirFunc *f, OptSubst *s) {
  if (s->count == 0) return;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      for (uint32_t k = 0; k < b->insts.ptr[ii].nargs; k++) b->insts.ptr[ii].args[k] = opt_subst_resolve(s, b->insts.ptr[ii].args[k]);
    }
    opt_subst_term(&b->term, s);
  }
  for (uint32_t k = 0; k < f->names.len; k++) f->names.ptr[k].value = opt_subst_resolve(s, f->names.ptr[k].value);
}

void *opt_grow(MsArena *a, void *arr, uint32_t n, uint32_t *cap, size_t elem) {
  const uint32_t ncap = *cap != 0 ? *cap * 2 : 8;
  void *p = ms_arena_alloc_array_uninit(a, elem, 16, ncap);
  if (n != 0) __builtin_memcpy(p, arr, (size_t)n * elem);
  *cap = ncap;
  return p;
}

void opt_block_set_insts(MirBlockData *b, const MirInst *src, uint32_t n) {
  MirInstList list = {0};
  mir_inst_list_reserve(&list, n);
  for (uint32_t i = 0; i < n; i++) mir_inst_list_push(&list, src[i]);
  mir_block_set_insts(b, &list);
}

MirTarget opt_target_clone_remap(MirModule *m, const MirTarget *t, const MirBlock *bmap, const MirValue *vmap, uint32_t nv) {
  MirTarget c = *t;
  if (bmap != NULL && bmap[c.block] != MIR_NONE) c.block = bmap[c.block];
  c.args = mir_args_copy(m, t->args, t->nargs);
  if (vmap != NULL) {
    for (uint32_t k = 0; k < c.nargs; k++) {
      if (c.args[k] < nv && vmap[c.args[k]] != MIR_NONE) c.args[k] = vmap[c.args[k]];
    }
  }
  return c;
}

void opt_term_set_br(MirTerm *t, MirTarget target) { *t = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = target}; }

MirInst opt_inst_make(MirModule *m, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirValue res, MirLoc loc) {
  return mir_inst(op, imm, res, loc, mir_args_copy(m, args, nargs), nargs);
}

MirTerm opt_term_clone_remap(MirModule *m, const MirTerm *src, const MirBlock *bmap, const MirValue *vmap, uint32_t nv) {
  MirTerm t = *src;
  if (vmap != NULL && opt_term_has_val(&t) && t.value < nv && vmap[t.value] != MIR_NONE) t.value = vmap[t.value];
  if (t.kind == MT_BR || t.kind == MT_CONDBR) t.a = opt_target_clone_remap(m, &src->a, bmap, vmap, nv);
  if (t.kind == MT_CONDBR || t.kind == MT_SWITCH) t.b = opt_target_clone_remap(m, &src->b, bmap, vmap, nv);
  if (t.kind == MT_SWITCH) {
    t.cases = t.ncases == 0 ? NULL : MS_ARENA_NEW_ARRAY(&m->arena, MirCase, t.ncases);
    for (uint32_t i = 0; i < t.ncases; i++) {
      t.cases[i] = (MirCase){src->cases[i].value, opt_target_clone_remap(m, &src->cases[i].target, bmap, vmap, nv)};
    }
  } else {
    t.cases = NULL;
  }
  return t;
}

void opt_func_deep_clone(MirModule *m, const MirFunc *f, MirFunc *out) {
  mir_func_clone(f, out);
  for (uint32_t bi = 0; bi < out->blocks.len; bi++) {
    MirBlockData *b = &out->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) b->insts.ptr[ii].args = mir_args_copy(m, b->insts.ptr[ii].args, b->insts.ptr[ii].nargs);
    b->term = opt_term_clone_remap(m, &b->term, NULL, NULL, 0);
  }
}

bool opt_func_has_op(const MirFunc *f, MirOp op) {
  for (uint32_t b = 0; b < f->blocks.len; b++)
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) if (f->blocks.ptr[b].insts.ptr[i].op == op) return true;
  return false;
}

void opt_defs(MsArena *arena, const MirFunc *f, const MirInst ***insts_out, MirBlock **blocks_out) {
  const size_t nv = f->values.len + 1;
  const MirInst **insts = insts_out != NULL ? MS_ARENA_NEW_ARRAY(arena, const MirInst *, nv) : NULL;
  MirBlock *blocks = blocks_out != NULL ? opt_new_u32_none(arena, nv) : NULL;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    if (blocks != NULL) for (uint32_t k = 0; k < blk->params.len; k++) blocks[blk->params.ptr[k].value] = b;
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (in->res == MIR_NONE) continue;
      if (insts != NULL) insts[in->res] = in;
      if (blocks != NULL) blocks[in->res] = b;
    }
  }
  if (insts_out != NULL) *insts_out = insts;
  if (blocks_out != NULL) *blocks_out = blocks;
}

int64_t opt_cmp_u32(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env; uint32_t x = 0, y = 0; __builtin_memcpy(&x, a, sizeof x); __builtin_memcpy(&y, b, sizeof y);
  return (x > y) - (x < y);
}

static void mark_reach(const MirFunc *f, const MirPreds *preds, MirBlock start, MirBlock stop, MirBlock *work, bool *seen) {
  uint32_t n = 1; work[0] = start;
  if (start != stop) seen[start] = true;
  while (n > 0) {
    const MirBlock b = work[--n];
    const uint32_t cnt = preds != NULL ? mir_preds_count(preds, b) : mir_term_ntargets(&f->blocks.ptr[b].term);
    for (uint32_t i = 0; i < cnt; i++) {
      const MirBlock nxt = preds != NULL ? mir_pred(preds, b, i) : mir_term_target_const(&f->blocks.ptr[b].term, i)->block;
      if (nxt != stop && !seen[nxt]) { seen[nxt] = true; work[n++] = nxt; }
    }
  }
}

bool *opt_blocks_between(MsArena *arena, const MirFunc *f, const MirPreds *preds, MirBlock from, MirBlock to) {
  const uint32_t nb = (uint32_t)f->blocks.len;
  bool *fwd = MS_ARENA_NEW_ARRAY(arena, bool, nb + 1), *bwd = MS_ARENA_NEW_ARRAY(arena, bool, nb + 1);
  MirBlock *work = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, nb + 1);
  mark_reach(f, NULL, from, from, work, fwd);
  mark_reach(f, preds, to, from, work, bwd);
  for (MirBlock b = 0; b < nb; b++) fwd[b] = fwd[b] && bwd[b];
  return fwd;
}

static uint32_t *opt_csr_prefix(MsArena *arena, uint32_t *start, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) start[i + 1] += start[i];
  uint32_t *fill = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)n + 1);
  if (n > 0) __builtin_memcpy(fill, start, sizeof(uint32_t) * n);
  fill[n] = n > 0 ? start[n] : 0;
  return fill;
}

OptIncoming opt_incoming_args(MsArena *arena, const MirFunc *f) {
  OptIncoming in = {.base = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->blocks.len + 1)};
  for (uint32_t b = 0; b < f->blocks.len; b++) in.base[b + 1] = in.base[b] + (uint32_t)f->blocks.ptr[b].params.len;
  const uint32_t rows = in.base[f->blocks.len];
  in.off = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)rows + 2);
  uint32_t *fill = NULL;
  for (uint32_t pass = 0; pass < 2; pass++) {
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirTerm *term = &f->blocks.ptr[b].term;
      for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
        const MirTarget *t = mir_term_target_const(term, k);
        for (uint32_t j = 0; j < t->nargs; j++) {
          const uint32_t row = in.base[t->block] + j;
          if (pass == 0) in.off[row + 1]++;
          else in.args[fill[row]++] = t->args[j];
        }
      }
    }
    if (pass == 0) { fill = opt_csr_prefix(arena, in.off, rows); in.args = MS_ARENA_NEW_ARRAY(arena, MirValue, (size_t)in.off[rows] + 1); }
  }
  return in;
}

bool opt_param_single_val(const OptIncoming *in, uint32_t row, MirValue p, const uint32_t *map, uint32_t *out) {
  if (in->off[row] == in->off[row + 1]) return false;
  *out = MIR_NONE;
  for (uint32_t a = in->off[row]; a < in->off[row + 1]; a++) {
    const MirValue v = in->args[a];
    if (v == p) continue;
    const uint32_t mv = map != NULL ? map[v] : v;
    if (mv == MIR_NONE || (*out != MIR_NONE && *out != mv)) return false;
    *out = mv;
  }
  return *out != MIR_NONE;
}

void opt_drop_block_params(MirModule *m, MirFunc *f, const uint32_t *base, const bool *drop) {
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t k = 0; k < mir_term_ntargets(&blk->term); k++) {
      MirTarget *t = mir_term_target(&blk->term, k);
      const uint32_t np = (uint32_t)f->blocks.ptr[t->block].params.len;
      uint32_t kept = 0;
      for (uint32_t j = 0; j < t->nargs; j++) kept += j >= np || !drop[base[t->block] + j];
      if (kept == t->nargs) continue;
      MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)kept + 1);
      for (uint32_t j = 0, w = 0; j < t->nargs; j++) if (j >= np || !drop[base[t->block] + j]) args[w++] = t->args[j];
      t->args = args; t->nargs = kept;
    }
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b];
    uint32_t pkept = 0;
    for (uint32_t j = 0; j < blk->params.len; j++) if (!drop[base[b] + j]) blk->params.ptr[pkept++] = blk->params.ptr[j];
    blk->params.len = pkept;
  }
}

uint32_t opt_cache_get(const OptCache *c, const uint64_t *k, uint32_t nk) {
  for (uint32_t i = 0; i < c->n; i++) {
    bool eq = true;
    for (uint32_t j = 0; j < nk && eq; j++) eq = c->v[i].k[j] == k[j];
    if (eq) return c->v[i].val;
  }
  return MIR_NONE;
}

void opt_cache_put(MsArena *a, OptCache *c, const uint64_t *k, uint32_t nk, uint32_t val) {
  OptCacheEntry e = {.val = val};
  for (uint32_t j = 0; j < nk; j++) e.k[j] = k[j];
  OPT_PUSH(a, c->v, c->n, c->cap, OptCacheEntry, e);
}

static void mark_term_flag_cb(void *ctx, MirValue v) { ((bool *)ctx)[v] = true; }
void opt_mark_term_values(const MirTerm *t, bool *flags) { mir_term_each_value(t, mark_term_flag_cb, flags); }

OptValueUses opt_value_uses(MsArena *arena, const MirFunc *f) {
  const uint32_t nv = (uint32_t)f->values.len;
  OptValueUses u = {.off = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nv + 2),
                    .in_term = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)nv + 1),
                    .nv = nv};
  uint32_t *cur = NULL;
  for (uint32_t pass = 0; pass < 2; pass++) {
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirBlockData *blk = &f->blocks.ptr[b];
      if (pass == 0) opt_mark_term_values(&blk->term, u.in_term);
      for (uint32_t i = 0; i < blk->insts.len; i++) {
        const MirInst *in = &blk->insts.ptr[i];
        for (uint32_t k = 0; k < in->nargs; k++) {
          const MirValue v = in->args[k];
          if (v >= nv) continue;
          bool dup = false;
          for (uint32_t j = 0; j < k; j++) if (in->args[j] == v) { dup = true; break; }
          if (dup) continue;
          if (pass == 0) u.off[v + 1]++;
          else u.sites[cur[v]++] = (OptUseSite){b, i};
        }
      }
    }
    if (pass == 0) {
      cur = opt_csr_prefix(arena, u.off, nv);
      u.sites = MS_ARENA_NEW_ARRAY_UNINIT(arena, OptUseSite, (size_t)u.off[nv] + 1);
    }
  }
  return u;
}

/* ---- unwind check pruning & non-parking shield elision ---- */

typedef struct UnwindFoldCtx { MirModule *m; const bool *parks; atomic_bool changed; } UnwindFoldCtx;

static void fold_unwind_step(void *context, size_t worker, size_t fi) {
  (void)worker;
  UnwindFoldCtx *ctx = context;
  MirModule *m = ctx->m;
  MirFunc *f = &m->funcs.ptr[fi];
  bool has_unw = false;
  for (size_t bi = 0; bi < f->blocks.len && !has_unw; bi++) {
    const MirInstList *insts = &f->blocks.ptr[bi].insts;
    for (size_t k = 0; k < insts->len; k++) {
      if (opt_ext_role(m, &insts->ptr[k]) == MR_UNWINDING) { has_unw = true; break; }
    }
  }
  if (!has_unw) return;
  MsArena scratch = ms_arena_new();
  const bool *entry = mir_unwind_entries(&scratch, m, ctx->parks, f);
  bool local_changed = false;
  for (size_t bi = 0; bi < f->blocks.len; bi++) {
    MirInstList *insts = &f->blocks.ptr[bi].insts;
    MirUnwindState state = {.pending = entry[bi], .site = MIR_NONE};
    for (size_t k = 0; k < insts->len; k++) {
      const MirUnwindState before = state;
      if (!mir_unwind_step(m, f, ctx->parks, &insts->ptr[k], &state) || before.pending || before.faulted) continue;
      insts->ptr[k].op = MOP_Const;
      insts->ptr[k].imm = (MirImm){.tag = MI_BOOL, .a = 0};
      local_changed = true;
    }
  }
  ms_arena_free(&scratch);
  if (local_changed) atomic_store_explicit(&ctx->changed, true, memory_order_relaxed);
}

static bool fold_unwind_checks(MsArena *arena, MirModule *m, const bool *parks) {
  (void)arena;
  UnwindFoldCtx ctx = {.m = m, .parks = parks};
  atomic_init(&ctx.changed, false);
  ms_parallel_for(m->funcs.len, 1, fold_unwind_step, &ctx);
  return atomic_load_explicit(&ctx.changed, memory_order_relaxed);
}

static bool strip_non_parking_shields(MsArena *arena, MirModule *m, const bool *parks) {
  bool stripped = false;
  for (size_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirBlockData *b = &f->blocks.ptr[bi];
      uint32_t *dead = NULL, at = 0, count = 0;
      bool is_open = false;
      for (uint32_t i = 0; i < b->insts.len; i++) {
        const MirInst *in = &b->insts.ptr[i];
        const MirExtern *d = opt_extern_of(m, in);
        const uint8_t role = d != NULL ? d->role : (uint8_t)MR_NONE;
        if (role == MR_SHIELD_ENTER) { is_open = true; at = i; }
        else if (role == MR_SHIELD_EXIT && is_open) {
          if (dead == NULL) dead = MS_ARENA_NEW_ARRAY(arena, uint32_t, b->insts.len + 1);
          dead[count++] = at; dead[count++] = i; is_open = false; stripped = true;
        } else if (is_open && (mir_inst_parks(m, f, parks, in) || (d != NULL && (!d->leaf || role == MR_UNWINDING)))) {
          is_open = false;
        }
      }
      if (count > 0) mir_block_remove(b, dead, count);
    }
  }
  return stripped;
}

bool opt_unwind_sites(MirModule *m) {
  MsArena arena = ms_arena_new();
  const bool *parks = mir_parking_funcs(&arena, m);
  bool changed = fold_unwind_checks(&arena, m, parks);
  if (strip_non_parking_shields(&arena, m, parks)) {
    changed = true;
    parks = mir_parking_funcs(&arena, m);
    changed |= fold_unwind_checks(&arena, m, parks);
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- parallel per-function worker loop and switches ---- */

typedef struct FuncLoop {
  MirModule *module;
  bool (*pass)(MirModule *view, MirFunc *f);
  atomic_bool changed;
  MirModule views[MS_PARALLEL_MAX_WORKERS];
  bool started[MS_PARALLEL_MAX_WORKERS];
} FuncLoop;

static void func_loop_step(void *context, size_t worker, size_t fi) {
  FuncLoop *loop = context;
  MirFunc *f = &loop->module->funcs.ptr[fi];
  if (f->blocks.len == 0) return;
  MirModule *view = &loop->views[worker];
  if (!loop->started[worker]) { *view = *loop->module; view->arena = ms_arena_new(); loop->started[worker] = true; }
  if (loop->pass(view, f)) atomic_store(&loop->changed, true);
}

static bool opt_for_each_func(MirModule *m, bool (*pass)(MirModule *view, MirFunc *f)) {
  if (m->single_thread) {
    bool changed = false;
    for (uint32_t fi = 0; fi < m->funcs.len; fi++) if (m->funcs.ptr[fi].blocks.len != 0) changed |= pass(m, &m->funcs.ptr[fi]);
    return changed;
  }
  MsArena scratch = ms_arena_new();
  FuncLoop *loop = MS_ARENA_NEW(&scratch, FuncLoop);
  loop->module = m; loop->pass = pass;
  atomic_init(&loop->changed, false);
  (void)ms_parallel_for(m->funcs.len, 16, func_loop_step, loop);
  for (size_t worker = 0; worker < MS_PARALLEL_MAX_WORKERS; worker++) {
    if (!loop->started[worker]) continue;
    MirModule *view = &loop->views[worker];
    ms_arena_absorb(&m->arena, &view->arena);
    MirModule expected = *m; expected.arena = view->arena;
    if (!ms_span_equal(ms_span_of((const uint8_t *)&expected, sizeof expected), ms_span_of((const uint8_t *)view, sizeof *view))) {
      ms_fatal(MS_FATAL_INVARIANT, "a per-function pass changed the module");
    }
  }
  const bool changed = atomic_load(&loop->changed);
  ms_arena_free(&scratch);
  return changed;
}

static MsString off_list;
static void pass_off_load(void) { if (!ms_env_get("MS_OPT_OFF", &off_list)) off_list = ms_string_empty(); }

static bool opt_pass_off(const char *name) {
  const MsSpan list = ms_string_span(&off_list);
  for (size_t at = 0; at < list.len;) {
    size_t end = at;
    while (end < list.len && list.ptr[end] != ',') end++;
    const MsSpan part = ms_span_of(list.ptr + at, end - at);
    if (ms_span_is_text(part, name) || ms_span_is_text(part, "all")) return true;
    at = end + 1;
  }
  return false;
}

/* ---- pipeline driver ---- */

static bool function_step(MirModule *view, MirFunc *f) {
  bool changed = false, need_simp = true, need_copy = true;
  for (int round = 0; round < 3; round++) {
    bool r = false;
    if (need_simp && !opt_pass_off("simplify") && opt_simplify_func(view, f)) { r = true; need_copy = true; }
    need_simp = false;
    if (need_copy && !opt_pass_off("copyelim") && opt_copyelim_func(view, f)) { r = true; need_simp = true; }
    need_copy = false;
    if (!r) break;
    changed = true;
  }
  return changed;
}

typedef struct OptStep { const char *name; bool (*run)(MirModule *m); bool (*fn)(MirModule *view, MirFunc *f); } OptStep;
#define STEP(fn) {#fn, fn, NULL}
#define STEP_FN(name, fn) {name, NULL, fn}

static const OptStep early_steps[] = {
    STEP(opt_unwind_sites), STEP_FN("opt_simplify", opt_simplify_func), STEP_FN("opt_copyelim", opt_copyelim_func),
    STEP(opt_closure_spec), STEP(opt_leafinline), STEP(opt_strip_depth), STEP(opt_remove_dead),
    STEP(opt_unwind_sites), STEP(opt_strfuse),
};

static const OptStep late_steps[] = {
    STEP(opt_strfuse), STEP(opt_splitview), STEP(opt_unwind_sites), STEP_FN("opt_simplify", opt_simplify_func),
    STEP_FN("opt_lastuse", opt_lastuse_func), STEP_FN("opt_copyelim", opt_copyelim_func),
    STEP(opt_bytetake), STEP(opt_copyelim_takes), STEP(opt_strfast), STEP(opt_unwind_sites),
    STEP_FN("opt_loop_checks", opt_loop_checks_func), STEP_FN("opt_simplify", opt_simplify_func),
    STEP_FN("opt_known_alt_drops", opt_known_alt_drops_func),
};

static bool verify_each_step;

static void format_verify_errors(const MirVerifyErrors *errors, MsStrBuild *out) {
  for (size_t i = 0; i < errors->errors.len; i++) { mir_verify_error_text(&errors->errors.ptr[i], out); ms_strbuild_append_byte(out, '\n'); }
}

static void run_steps(MirModule *m, const OptStep *steps, size_t count) {
  for (size_t i = 0; i < count; i++) {
    if (opt_pass_off(steps[i].name)) continue;
    if (steps[i].run != NULL) (void)steps[i].run(m);
    else (void)opt_for_each_func(m, steps[i].fn);
    if (!verify_each_step) continue;
    MirVerifyErrors errors = {0};
    if (!mir_verify_module(m, false, &errors)) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_printf(&text, "module does not verify after the `%s` step:\n", steps[i].name);
      format_verify_errors(&errors, &text);
      const MsSpan r = ms_strbuild_span(&text);
      (void)fwrite(r.ptr, 1, r.len, stderr);
      ms_fatal(MS_FATAL_INVARIANT, "the optimiser broke the module");
    }
    mir_verify_errors_free(&errors);
  }
}

void mir_optimize_prepare_env(void) {
  pass_off_load();
  MsString v;
  verify_each_step = ms_env_get("MS_OPT_VERIFY", &v);
  if (verify_each_step) ms_string_release(&v);
}

void mir_optimize_config(MsStrBuild *out) {
  pass_off_load();
  const MsSpan list = ms_string_span(&off_list);
  for (unsigned s = 0; s < 32; s += 8) ms_strbuild_append_byte(out, (uint8_t)(list.len >> s));
  ms_strbuild_append(out, list);
}

static bool opt_verify_result(const MirModule *m, bool verify, const char *label, MsStrBuild *error) {
  if (!verify) return true;
  MirVerifyErrors errors = {0};
  const bool ok = mir_verify_module(m, false, &errors);
  if (!ok) {
    ms_strbuild_printf(error, "module does not verify after %s:\n", label);
    format_verify_errors(&errors, error);
  }
  mir_verify_errors_free(&errors);
  return ok;
}

bool mir_optimize(MirModule *m, bool verify, MsStrBuild *error) {
  if (!m->single_thread) mir_optimize_prepare_env();
  m->drops_cached = true;
  run_steps(m, early_steps, MS_COUNT_OF(early_steps));
  (void)opt_for_each_func(m, function_step);
  run_steps(m, late_steps, MS_COUNT_OF(late_steps));
  return opt_verify_result(m, verify, "optimising", error);
}

bool mir_optimize_local(MirModule *m, bool verify, MsStrBuild *error) {
  if (!m->single_thread) mir_optimize_prepare_env();
  m->drops_cached = true;
  (void)opt_for_each_func(m, function_step);
  if (!opt_pass_off("opt_known_alt_drops")) (void)opt_for_each_func(m, opt_known_alt_drops_func);
  return opt_verify_result(m, verify, "local optimising", error);
}

static bool opt_inst_borrows_inputs(const MirModule *m, const MirFunc *f, const MirInst *inst) {
  if (inst->res == MIR_NONE || inst->nargs == 0) return false;
  MirMode mode = MM_BORROW;
  const MirTy rty = mir_value_ty(f, inst->res);
  if (rty == MIR_PTR || (mir_ty_data(m, rty)->is_opt && mir_opt_elem(m, rty) == MIR_PTR) || mir_ty_holds_borrow_or_ref(m, rty)) return true;
  if (mir_result_mode(m, f, inst, &mode) && (mode == MM_BORROW || mir_result_views(m, f, inst))) return true;
  if (inst->op == MOP_TypeNew && inst->imm.tag == MI_TYPE) {
    const MirTypeDef *td = &m->type_defs.ptr[inst->imm.a];
    for (uint32_t fi = 0; fi < td->nfields; fi++) if (td->fields[fi].borrowed) return true;
  }
  if (inst->op == MOP_AltNew && inst->imm.tag == MI_CASE && inst->imm.a < m->alts.len &&
      inst->imm.b < m->alts.ptr[inst->imm.a].ncases) {
    const MirCaseDef *c = &m->alts.ptr[inst->imm.a].cases[inst->imm.b];
    for (uint32_t fi = 0; fi < c->nfields; fi++) if (c->fields[fi].borrowed) return true;
  }
  return inst->op == MOP_ClosureNew && inst->imm.tag == MI_FUNC && m->funcs.ptr[inst->imm.a].scoped;
}

static bool opt_is_ptr_deriv(const MirModule *m, const MirFunc *f, const MirInst *inst) {
  if (inst->res == MIR_NONE || inst->nargs < 1) return false;
  if (inst->op == MOP_PtrField || inst->op == MOP_PtrAdd || inst->op == MOP_PtrOf) return true;
  if (inst->op == MOP_Conv) {
    const MirTy rty = f->values.ptr[inst->res], aty = f->values.ptr[inst->args[0]];
    const bool rptr = rty == MIR_PTR || mir_ty_data(m, rty)->kind == MK_REF;
    const bool aptr = aty == MIR_PTR || mir_ty_data(m, aty)->kind == MK_REF;
    return rptr && aptr;
  }
  return false;
}

OptBorrows opt_borrows_of(MsArena *arena, const MirModule *m, const MirFunc *f) {
  OptBorrows br = {MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->values.len + 2), NULL};
  uint32_t *fill = NULL;
  for (uint32_t pass = 0; pass < 2; pass++) {
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirBlockData *blk = &f->blocks.ptr[b];
      for (uint32_t i = 0; i < blk->insts.len; i++) {
        const MirInst *inst = &blk->insts.ptr[i];
        if (inst->op == MOP_Store && inst->nargs >= 2) {
          if (pass == 0) br.start[inst->args[1] + 1]++; else br.list[fill[inst->args[1]]++] = inst->args[0];
          continue;
        }
        if (mir_op_is_call(inst->op) && !(inst->imm.tag == MI_EXT && m->externs.ptr[inst->imm.a].fresh)) {
          for (uint32_t p = 0; p < inst->nargs; p++) {
            const MirTy pty = f->values.ptr[inst->args[p]];
            if (pty != MIR_PTR && mir_ty_data(m, pty)->kind != MK_REF) continue;
            for (uint32_t k = 0; k < inst->nargs; k++)
              if (k != p) { if (pass == 0) br.start[inst->args[k] + 1]++; else br.list[fill[inst->args[k]]++] = inst->args[p]; }
          }
        }
        if (opt_is_ptr_deriv(m, f, inst)) {
          if (pass == 0) br.start[inst->res + 1]++; else br.list[fill[inst->res]++] = inst->args[0];
        }
        if (!opt_inst_borrows_inputs(m, f, inst)) continue;
        for (uint32_t k = 0; k < inst->nargs; k++)
          if (pass == 0) br.start[inst->args[k] + 1]++; else br.list[fill[inst->args[k]]++] = inst->res;
      }
      for (uint32_t t = 0; t < mir_term_ntargets(&blk->term); t++) {
        const MirTarget *tg = mir_term_target_const(&blk->term, t);
        const MirBlockData *dest = &f->blocks.ptr[tg->block];
        for (uint32_t k = 0; k < tg->nargs && k < dest->params.len; k++) {
          if (pass == 0) br.start[tg->args[k] + 1]++;
          else br.list[fill[tg->args[k]]++] = dest->params.ptr[k].value;
        }
      }
    }
    if (pass == 0) {
      fill = opt_csr_prefix(arena, br.start, (uint32_t)f->values.len + 1);
      if (br.start[f->values.len + 1] == 0) return br;
      br.list = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirValue, (size_t)br.start[f->values.len + 1] + 1);
    }
  }
  return br;
}

void opt_borrow_hold(const OptBorrows *br, MirValue v, uint32_t nvalues, bool *held, MirValue *stack) {
  __builtin_memset(held, 0, sizeof(bool) * ((size_t)nvalues + 1));
  uint32_t top = 0;
  stack[top++] = v;
  while (top > 0) {
    const MirValue x = stack[--top];
    if (held[x]) continue;
    held[x] = true;
    for (uint32_t k = br->start[x]; k < br->start[x + 1]; k++) stack[top++] = br->list[k];
  }
}

bool opt_held_escapes_param(const MirModule *m, const MirFunc *f, const bool *held, MirValue ignore) {
  const MirBlockData *entry = &f->blocks.ptr[0];
  for (uint32_t k = 0; k < entry->params.len; k++) {
    const MirValue pv = entry->params.ptr[k].value;
    if (pv == ignore || !held[pv]) continue;
    const MirTy pty = f->values.ptr[pv];
    if (pty == MIR_PTR || mir_ty_data(m, pty)->kind == MK_REF) return true;
  }
  return false;
}
