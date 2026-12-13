/* compiler/opt/opt_pipeline.c: optimization pipeline, shared IR helpers, unwind pruning, and parallel per-function loop. */
#include <stdatomic.h>
#include <stdio.h>

#include "base/env.h"
#include "base/fatal.h"
#include "base/parallel.h"
#include "compiler/mir/mir_verify.h"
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

bool opt_imm_eq(const MirImm *a, const MirImm *b) {
  return a->tag == b->tag && a->a == b->a && a->b == b->b && a->c == b->c && a->i == b->i;
}

bool opt_op_commutative(const MirInst *inst) {
  switch (mir_key(inst)) {
  case MOP_IAdd: case MOP_IMul: case MOP_IAddChk: case MOP_IMulChk:
  case MOP_And: case MOP_Or: case MOP_Xor: return true;
  case MOP_ICmp: return inst->imm.tag == MI_CC && (inst->imm.a == MCC_EQ || inst->imm.a == MCC_NE);
  default: return false;
  }
}

MirTarget opt_target_clone(MirModule *m, const MirTarget *t) {
  MirTarget c = *t;
  c.args = mir_args_copy(m, t->args, t->nargs);
  return c;
}

bool opt_target_eq(const MirTarget *a, const MirTarget *b) {
  return a->block == b->block && a->nargs == b->nargs &&
         (a->nargs == 0 || __builtin_memcmp(a->args, b->args, sizeof(MirValue) * a->nargs) == 0);
}

void opt_term_set_br(MirTerm *t, MirTarget target) { *t = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = target}; }

MirInst opt_inst_make(MirModule *m, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirValue res, MirLoc loc) {
  return mir_inst(op, imm, res, loc, mir_args_copy(m, args, nargs), nargs);
}

static void clone_term(MirModule *m, MirTerm *t) {
  t->a.args = mir_args_copy(m, t->a.args, t->a.nargs);
  t->b.args = mir_args_copy(m, t->b.args, t->b.nargs);
  if (t->ncases == 0) { t->cases = NULL; return; }
  MirCase *cases = MS_ARENA_NEW_ARRAY(&m->arena, MirCase, t->ncases);
  for (uint32_t i = 0; i < t->ncases; i++) {
    cases[i] = t->cases[i];
    cases[i].target.args = mir_args_copy(m, cases[i].target.args, cases[i].target.nargs);
  }
  t->cases = cases;
}

void opt_func_deep_clone(MirModule *m, const MirFunc *f, MirFunc *out) {
  mir_func_clone(f, out);
  for (uint32_t bi = 0; bi < out->blocks.len; bi++) {
    MirBlockData *b = &out->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) b->insts.ptr[ii].args = mir_args_copy(m, b->insts.ptr[ii].args, b->insts.ptr[ii].nargs);
    clone_term(m, &b->term);
  }
}

typedef struct TermFind { MirValue v; bool found; } TermFind;
static void term_find_cb(void *ctx, MirValue value) { TermFind *f = ctx; if (value == f->v) f->found = true; }
bool opt_term_uses(const MirTerm *term, MirValue v) { TermFind f = {.v = v}; mir_term_each_value(term, term_find_cb, &f); return f.found; }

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

void opt_block_replace_val(MirBlockData *b, MirValue from, MirValue to) {
  for (uint32_t i = 0; i < b->insts.len; i++) {
    MirInst *in = &b->insts.ptr[i];
    for (uint32_t a = 0; a < in->nargs; a++) if (in->args[a] == from) in->args[a] = to;
  }
  MirTerm *t = &b->term;
  if (opt_term_has_val(t) && t->value == from) t->value = to;
  const uint32_t nt = mir_term_ntargets(t);
  for (uint32_t k = 0; k < nt; k++) {
    MirTarget *tg = mir_term_target(t, k);
    for (uint32_t a = 0; a < tg->nargs; a++) if (tg->args[a] == from) tg->args[a] = to;
  }
}

int64_t opt_cmp_u32(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env; uint32_t x = 0, y = 0; __builtin_memcpy(&x, a, sizeof x); __builtin_memcpy(&y, b, sizeof y);
  return (x > y) - (x < y);
}

int64_t opt_cmp_u64(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env; uint64_t x = 0, y = 0; __builtin_memcpy(&x, a, sizeof x); __builtin_memcpy(&y, b, sizeof y);
  return (x > y) - (x < y);
}

bool *opt_loop_body(MsArena *a, const MirFunc *f, const MirPreds *preds, MirBlock header, const MirBlock *seeds, uint32_t nseeds) {
  const uint32_t nb = (uint32_t)f->blocks.len;
  bool *body = MS_ARENA_NEW_ARRAY(a, bool, nb + 1);
  MirBlock *work = MS_ARENA_NEW_ARRAY_UNINIT(a, MirBlock, nb + 1);
  uint32_t n = 0;
  body[header] = true;
  for (uint32_t i = 0; i < nseeds; i++) if (!body[seeds[i]]) { body[seeds[i]] = true; work[n++] = seeds[i]; }
  while (n > 0) {
    const MirBlock b = work[--n];
    for (uint32_t i = 0; i < mir_preds_count(preds, b); i++) {
      const MirBlock p = mir_pred(preds, b, i);
      if (!body[p]) { body[p] = true; work[n++] = p; }
    }
  }
  return body;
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

uint32_t *opt_csr_prefix(MsArena *arena, uint32_t *start, uint32_t n) {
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

OptDom opt_dom_build(MsArena *arena, const MirFunc *f) {
  OptDom d = {.preds = mir_preds(arena, f)};
  d.reachable = mir_rpo(arena, f, &d.order);
  d.idom = mir_dominators(arena, f, d.order, d.reachable, &d.preds);
  return d;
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

bool opt_rewrite_ext_calls(MirModule *m, OptRewriteFn fn) {
  MsArena arena = ms_arena_new();
  OptCache cache = {0};
  const uint32_t original = (uint32_t)m->funcs.len;
  bool changed = false;
  for (uint32_t fi = 0; fi < original; fi++) {
    for (uint32_t bi = 0; bi < m->funcs.ptr[fi].blocks.len; bi++) {
      for (uint32_t ii = 0; ii < m->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
        if (mir_call_ext(&m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii])) changed |= fn(m, &arena, &cache, fi, bi, ii);
      }
    }
  }
  ms_arena_free(&arena);
  return changed;
}

static void mark_term_flag_cb(void *ctx, MirValue v) { ((bool *)ctx)[v] = true; }
void opt_mark_term_values(const MirTerm *t, bool *flags) { mir_term_each_value(t, mark_term_flag_cb, flags); }

/* ---- unwind check pruning (merged from opt_unwind.c) ---- */

bool opt_unwind_sites(MirModule *m) {
  MsArena arena = ms_arena_new();
  const bool *parks = mir_parking_funcs(&arena, m);
  bool changed = false;
  for (size_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    const bool *entry = mir_unwind_entries(&arena, m, parks, f);
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirInstList *insts = &f->blocks.ptr[bi].insts;
      MirUnwindState state = {.pending = entry[bi], .site = MIR_NONE};
      for (size_t k = 0; k < insts->len; k++) {
        const MirUnwindState before = state;
        if (!mir_unwind_step(m, parks, &insts->ptr[k], &state) || before.pending || before.faulted) continue;
        insts->ptr[k].op = MOP_Const;
        insts->ptr[k].imm = (MirImm){.tag = MI_BOOL, .a = 0};
        changed = true;
      }
    }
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

bool opt_for_each_func(MirModule *m, bool (*pass)(MirModule *view, MirFunc *f)) {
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

bool opt_pass_off(const char *name) {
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
    if (round == 0 && !opt_pass_off("range") && opt_range_func(view, f)) { r = true; need_simp = true; }
    if (!r) break;
    changed = true;
  }
  return changed;
}

typedef struct OptStep { const char *name; bool (*run)(MirModule *m); bool (*fn)(MirModule *view, MirFunc *f); } OptStep;
#define STEP(fn) {#fn, fn, NULL}
#define STEP_FN(name, fn) {name, NULL, fn}

static bool strfuse_step(MirModule *m) {
  bool c = !opt_pass_off("strfuse") && opt_strfuse(m);
  return c | (!opt_pass_off("appendfast") && opt_appendfast(m));
}

static bool fastpaths_step(MirModule *m) {
  bool c = !opt_pass_off("viewfast") && opt_viewfast(m);
  c |= !opt_pass_off("pushreserve") && opt_pushreserve(m);
  c |= !opt_pass_off("bytesfast") && opt_bytesfast(m);
  return c | (!opt_pass_off("strfast") && opt_strfast(m));
}

static bool opt_fuse_step(MirModule *m) {
  (void)opt_unwind_sites(m);
  (void)opt_for_each_func(m, opt_simplify_func);
  return opt_fuse(m);
}

static const OptStep early_steps[] = {
    STEP(opt_unwind_sites), STEP_FN("opt_simplify", opt_simplify_func), STEP_FN("opt_copyelim", opt_copyelim_func),
    STEP(opt_closure_spec), STEP(opt_leafinline), STEP(opt_strip_depth), STEP(opt_remove_dead),
    STEP(opt_probe), STEP(opt_splitview), STEP(opt_unwind_sites), STEP(strfuse_step),
};

static const OptStep late_steps[] = {
    STEP(strfuse_step), STEP(opt_fuse_step), STEP_FN("opt_lastuse", opt_lastuse_func),
    STEP_FN("opt_copyelim", opt_copyelim_func), STEP(opt_exit_drops), STEP(opt_bytetake),
    STEP(opt_copyelim_takes), STEP_FN("opt_simplify", opt_simplify_func), STEP(fastpaths_step),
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

bool mir_optimize(MirModule *m, bool verify, MsStrBuild *error) {
  if (!m->single_thread) mir_optimize_prepare_env();
  m->drops_cached = true;
  run_steps(m, early_steps, MS_COUNT_OF(early_steps));
  (void)opt_entry_ranges(m);
  (void)opt_for_each_func(m, function_step);
  run_steps(m, late_steps, MS_COUNT_OF(late_steps));
  if (!verify) return true;
  MirVerifyErrors errors = {0};
  const bool ok = mir_verify_module(m, false, &errors);
  if (!ok) { ms_strbuild_append_text(error, "module does not verify after optimising:\n"); format_verify_errors(&errors, error); }
  mir_verify_errors_free(&errors);
  return ok;
}
