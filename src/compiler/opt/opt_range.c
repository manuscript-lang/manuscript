/* Range analysis, check elimination, and interprocedural `entry_ranges` seeding. */
#include "base/parallel.h"
#include "compiler/opt/opt_range.h"

enum {
  RG_COUNTER_STEP_MAX = 1 << 16,
  RG_WIDEN_AFTER = 3,
  RG_MAX_ROUNDS = 60,
  RG_NARROW_ROUNDS = 3,
  EN_CHANGES_MAX = 4,
  EN_ROUNDS_MAX = 256,
};
#define RG_COUNTER_INIT_MAX ((int64_t)1 << 40)
#define RG_WIDEN_LIMIT ((int64_t)1 << 56)

/* ---- setup ---- */

static void rg_init_defs(RgFa *fa) {
  const MirFunc *f = fa->f;
  opt_defs(&fa->arena, f, &fa->def_inst, &fa->def_blk);
  fa->param_blk = opt_new_u32_none(&fa->arena, (size_t)fa->nv + 1);
  fa->param_idx = RG_NEW(&fa->arena, uint32_t, (size_t)fa->nv + 1);
  fa->lenof = opt_new_u32_none(&fa->arena, (size_t)fa->nv + 1);
  for (uint32_t bi = 0; bi < fa->nb; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *i = &b->insts.ptr[ii];
      if (i->res != MIR_NONE && mir_word_is(i, MWD_LEN)) fa->lenof[i->res] = fa->lengths[i->args[0]];
      /* A length read as UInt (or back as Int) is the same word, so it stays that list's length. */
      if (i->res != MIR_NONE && i->op == MOP_Conv && i->nargs == 1 && rg_tracked(f->values.ptr[i->res]) &&
          rg_tracked(f->values.ptr[i->args[0]])) {
        fa->lenof[i->res] = fa->lenof[i->args[0]];
      }
    }
    for (uint32_t pi = 0; bi != 0 && pi < b->params.len; pi++) {
      fa->param_blk[b->params.ptr[pi].value] = bi;
      fa->param_idx[b->params.ptr[pi].value] = pi;
    }
  }
}

static void rg_visit_edge(RgFa *fa, uint32_t bi, uint8_t kind, int64_t key, const MirTarget *t,
                          uint32_t *fill) {
  if (fill == NULL) fa->in_start[t->block + 1]++;
  else fa->in[fill[t->block]++] = (RgEdge){bi, kind, key, t->args, t->nargs};
}

static void rg_for_each_edge(RgFa *fa, uint32_t bi, uint32_t *fill) {
  const MirTerm *t = &fa->f->blocks.ptr[bi].term;
  if (t->kind == MT_BR) {
    rg_visit_edge(fa, bi, RG_PLAIN, 0, &t->a, fill);
  } else if (t->kind == MT_CONDBR) {
    rg_visit_edge(fa, bi, RG_THEN, 0, &t->a, fill);
    rg_visit_edge(fa, bi, RG_ELSE, 0, &t->b, fill);
  } else if (t->kind == MT_SWITCH) {
    for (uint32_t k = 0; k < t->ncases; k++) {
      rg_visit_edge(fa, bi, RG_CASE, t->cases[k].value, &t->cases[k].target, fill);
    }
    rg_visit_edge(fa, bi, RG_DEFAULT, 0, &t->b, fill);
  }
}

static void rg_init_edges(RgFa *fa) {
  fa->in_start = RG_ZNEW(&fa->arena, uint32_t, (size_t)fa->nb + 2);
  for (uint32_t r = 0; r < fa->nrpo; r++) rg_for_each_edge(fa, fa->rpo[r], NULL);
  uint32_t *fill = opt_csr_prefix(&fa->arena, fa->in_start, fa->nb);
  fa->in = RG_NEW(&fa->arena, RgEdge, (size_t)fa->in_start[fa->nb] + 1);
  for (uint32_t r = 0; r < fa->nrpo; r++) rg_for_each_edge(fa, fa->rpo[r], fill);
}

static bool rg_rcl_paired(const RgFa *fa, uint32_t bi, uint32_t li, uint32_t ci) {
  const MirValue l = fa->f->blocks.ptr[bi].params.ptr[li].value;
  const MirValue c = fa->f->blocks.ptr[bi].params.ptr[ci].value;
  for (uint32_t e = fa->in_start[bi]; e < fa->in_start[bi + 1]; e++) {
    const MirValue al = fa->in[e].args[li], ac = fa->in[e].args[ci];
    const MirInst *dl = rg_def_inst(fa, al), *dc = rg_def_inst(fa, ac);
    int64_t k = 0, one = 0;
    const bool fresh = dl != NULL &&
                       (dl->op == MOP_ListNew || (dl->op == MOP_ListLit && dl->nargs == 0)) &&
                       rg_constant(fa, ac, &k) && k == 0;
    const bool step = dl != NULL && dl->op == MOP_ListPush && dl->args[0] == l && dc != NULL &&
                      (mir_key(dc) == MOP_IAdd || mir_key(dc) == MOP_IAddChk) && dc->args[0] == c &&
                      rg_constant(fa, dc->args[1], &one) && one == 1;
    if (!fresh && !step) return false;
  }
  return true;
}

static void rg_counted_lists(const RgFa *fa, MirValue *lenof) {
  const MirFunc *f = fa->f;
  for (uint32_t bi = 1; bi < f->blocks.len; bi++) {
    if (fa->in_start[bi] == fa->in_start[bi + 1]) continue;
    const MirBlockData *blk = &f->blocks.ptr[bi];
    for (uint32_t li = 0; li < blk->params.len; li++) {
      if (mir_ty_data(fa->m, f->values.ptr[blk->params.ptr[li].value])->kind != MK_LIST) continue;
      for (uint32_t ci = 0; ci < blk->params.len; ci++) {
        if (rg_tracked(f->values.ptr[blk->params.ptr[ci].value]) && f->values.ptr[blk->params.ptr[ci].value] != MIR_BOOL && rg_rcl_paired(fa, bi, li, ci)) {
          lenof[blk->params.ptr[ci].value] = fa->lengths[blk->params.ptr[li].value];
        }
      }
    }
  }
}

static void rg_note_read(RgFa *fa, MirValue v, uint32_t pos) {
  uint32_t *slot = &fa->last_read[rg_class(fa, v)];
  *slot = *slot > pos ? *slot : pos;
}

static void rg_init_last_read(RgFa *fa) {
  fa->last_read = RG_ZNEW(&fa->arena, uint32_t, (size_t)fa->nv + 1);
  for (uint32_t r = 0; r < fa->nrpo; r++) {
    const MirBlockData *blk = &fa->f->blocks.ptr[fa->rpo[r]];
    for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
      for (uint32_t k = 0; k < blk->insts.ptr[ii].nargs; k++) {
        rg_note_read(fa, blk->insts.ptr[ii].args[k], r);
      }
    }
    if (rg_term_has_val(&blk->term)) rg_note_read(fa, blk->term.value, r);
    for (uint32_t k = 0; k < mir_term_ntargets(&blk->term); k++) {
      const MirTarget *tg = mir_term_target_const(&blk->term, k);
      for (uint32_t j = 0; j < tg->nargs; j++) rg_note_read(fa, tg->args[j], r);
    }
  }
}

static bool rg_is_element_access(MirOp op) {
  return op == MOP_ListGet || op == MOP_ListGetU || op == MOP_ListSetU ||
         op == MOP_ListAddr || op == MOP_ListAddrU;
}

static void rg_init_squares_and_accesses(RgFa *fa) {
  fa->sq_head = opt_new_u32_none(&fa->arena, (size_t)fa->nv + 1);
  fa->acc_head = opt_new_u32_none(&fa->arena, (size_t)fa->nv + 1);
  for (uint32_t bi = 0; bi < fa->nb; bi++) {
    const MirBlockData *b = &fa->f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *i = &b->insts.ptr[ii];
      if (mir_key(i) == MOP_IMulChk && i->args[0] == i->args[1]) {
        const RgSquare sq = {bi, ii, fa->sq_head[i->args[0]]};
        fa->sq_head[i->args[0]] = fa->nsq;
        OPT_PUSH(&fa->arena, fa->squares, fa->nsq, fa->csq, RgSquare, sq);
      }
      const MirInst *len = i->op == MOP_BoundsChk && i->nargs == 2 ? rg_def_inst(fa, i->args[1]) : NULL;
      if (len != NULL && mir_word_is(len, MWD_LEN) && fa->lengths[len->args[0]] != MIR_NONE) {
        const RgAccess access = {bi, ii, fa->acc_head[i->args[0]], fa->lengths[len->args[0]]};
        fa->acc_head[i->args[0]] = fa->nacc;
        OPT_PUSH(&fa->arena, fa->accesses, fa->nacc, fa->cacc, RgAccess, access);
      }
      if (rg_is_element_access((MirOp)i->op) && i->nargs >= 2 && fa->lengths[i->args[0]] != MIR_NONE) {
        const RgAccess access = {bi, ii, fa->acc_head[i->args[1]], fa->lengths[i->args[0]]};
        fa->acc_head[i->args[1]] = fa->nacc;
        OPT_PUSH(&fa->arena, fa->accesses, fa->nacc, fa->cacc, RgAccess, access);
      }
    }
  }
}

void rg_fa_init(RgFa *fa, const MirModule *m, const MirFunc *f) {
  *fa = (RgFa){.m = m, .f = f, .nv = (uint32_t)f->values.len, .nb = (uint32_t)f->blocks.len};
  fa->lengths = rg_length_origins(&fa->arena, m, f);
  rg_init_defs(fa);
  const OptDom dom = opt_dom_build(&fa->arena, f);
  fa->rpo = dom.order;
  fa->nrpo = dom.reachable;
  fa->idom = dom.idom;
  fa->dom = mir_dom_tree(&fa->arena, f, fa->rpo, fa->nrpo, fa->idom);
  fa->rpo_pos = RG_ZNEW(&fa->arena, uint32_t, (size_t)fa->nb + 1);
  for (uint32_t r = 0; r < fa->nrpo; r++) fa->rpo_pos[fa->rpo[r]] = r;
  rg_init_edges(fa);
  rg_counted_lists(fa, fa->lenof);
  rg_init_last_read(fa);
  fa->base = RG_NEW(&fa->arena, RgItv, (size_t)fa->nv + 1);
  fa->has_base = RG_ZNEW(&fa->arena, uint8_t, (size_t)fa->nv + 1);
  for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) {
    const MirValue v = f->blocks.ptr[0].params.ptr[p].value;
    if (!rg_tracked(f->values.ptr[v])) continue;
    fa->has_base[v] = 1;
    fa->base[v] = f->values.ptr[v] == MIR_BOOL ? RG_BOOL : RG_TOP;
    if (f->entry != NULL && p < f->nentry && p < f->nparams) {
      fa->base[v] = (RgItv){f->entry[2 * p], f->entry[2 * p + 1]};
    }
  }
  rg_init_squares_and_accesses(fa);
  fa->envs = RG_ZNEW(&fa->arena, RgEnv, (size_t)fa->nb + 1);
  fa->widen = RG_ZNEW(&fa->arena, uint32_t, (size_t)fa->nv + 1);
}

void rg_fa_free(RgFa *fa) {
  ms_arena_free(&fa->arena);
  ms_arena_free(&fa->gen[0]);
  ms_arena_free(&fa->gen[1]);
  ms_arena_free(&fa->tmp);
}

bool rg_list_length(const RgFa *fa, MirValue v, int64_t *out) {
  const MirInst *d = rg_def_inst(fa, fa->lengths[v]);
  if (d == NULL) return false;
  switch ((MirOp)d->op) {
  case MOP_ListLit: *out = d->nargs; return true;
  case MOP_ConstView:
    if (d->imm.tag != MI_INT) return false;
    *out = fa->m->list_consts.ptr[d->imm.i].count;
    return true;
  case MOP_ListNew: *out = 0; return true;
  default: return false;
  }
}

/* ---- block parameters and fixpoint ---- */

static bool rg_step_itv(const RgFa *fa, MirValue a, MirValue p, const RgEnv *env, RgItv *out) {
  const MirInst *i = rg_def_inst(fa, a);
  if (i == NULL) return false;
  MirValue q = MIR_NONE;
  bool neg = false;
  if ((mir_key(i) == MOP_IAdd || mir_key(i) == MOP_IAddChk || mir_key(i) == MOP_UAddChk) && (i->args[0] == p || i->args[1] == p)) {
    q = i->args[0] == p ? i->args[1] : i->args[0];
  } else if ((mir_key(i) == MOP_ISub || mir_key(i) == MOP_ISubChk || mir_key(i) == MOP_USubChk) && i->args[0] == p) {
    q = i->args[1];
    neg = true;
  } else if (i->op == MOP_Select) {
    RgItv rx = rg_point(0), ry = rg_point(0);
    if ((i->args[1] != p && !rg_step_itv(fa, i->args[1], p, NULL, &rx)) ||
        (i->args[2] != p && !rg_step_itv(fa, i->args[2], p, NULL, &ry))) {
      return false;
    }
    const int64_t x = rx.lo, y = ry.lo;
    if (x == 0 && y != 0) { *out = rg_point(y); return true; }
    if ((y == 0 || x == y) && x != 0) { *out = rg_point(x); return true; }
    return false;
  } else {
    return false;
  }
  int64_t k = 0;
  if (rg_constant(fa, q, &k)) {
    if (neg && k == INT64_MIN) return false;
    *out = rg_point(neg ? -k : k);
    return true;
  }
  RgItv r;
  if (env == NULL || !rg_get(fa, q, env, &r)) return false;
  if (!neg) { *out = r; return true; }
  if (r.hi == INT64_MIN || r.lo == INT64_MIN) return false;
  *out = (RgItv){-r.hi, -r.lo};
  return true;
}

static uint64_t rg_abs_u64(int64_t v) { return v < 0 ? 0 - (uint64_t)v : (uint64_t)v; }

typedef struct RgCounter {
  int ups, downs, mixed;
  bool ok, has_others;
  RgItv others;
} RgCounter;

static void rg_note_edge(const RgFa *fa, RgCounter *c, MirValue p, MirValue a, const RgEnv *env,
                         bool has_itv, RgItv itv) {
  RgItv s = RG_TOP;
  if (!rg_step_itv(fa, a, p, env, &s)) {
    if (has_itv && itv.lo >= -RG_COUNTER_INIT_MAX && itv.hi <= RG_COUNTER_INIT_MAX) {
      c->others = c->has_others ? rg_join(c->others, itv) : itv;
      c->has_others = true;
    } else {
      c->ok = false;
    }
  } else if ((s.lo != 0 || s.hi != 0) && rg_abs_u64(s.lo) <= RG_COUNTER_STEP_MAX &&
             rg_abs_u64(s.hi) <= RG_COUNTER_STEP_MAX) {
    if (s.lo >= 0) c->ups++;
    else if (s.hi <= 0) c->downs++;
    else c->mixed++;
  } else {
    c->ok = false;
  }
}

static bool rg_param_itv(RgFa *fa, uint32_t bi, uint32_t pi, RgItv *out, bool *counter) {
  const MirValue p = fa->f->blocks.ptr[bi].params.ptr[pi].value;
  RgItv acc = RG_TOP;
  bool has_acc = false;
  RgCounter c = {.ok = true};
  for (uint32_t k = fa->in_start[bi]; k < fa->in_start[bi + 1]; k++) {
    const MirValue a = fa->in[k].args[pi];
    RgEnv env = rg_edge_env(fa, rg_tmp(fa), &fa->in[k]);
    RgItv itv;
    const bool has_itv = rg_get(fa, a, &env, &itv);
    if (has_itv) {
      acc = has_acc ? rg_join(acc, itv) : itv;
      has_acc = true;
    }
    if (a != p) rg_note_edge(fa, &c, p, a, &env, has_itv, itv);
  }
  if (c.ok && c.ups + c.downs + c.mixed > 0 && c.has_others && has_acc) {
    RgItv bound = {c.others.lo, MIR_COUNTER_LIMIT};
    if (c.mixed > 0 || (c.ups > 0 && c.downs > 0)) {
      bound = (RgItv){INT64_MIN / 2, MIR_COUNTER_LIMIT};
    } else if (c.ups == 0) {
      bound = (RgItv){INT64_MIN / 2, c.others.hi};
      /* An unsigned down-counter faults below zero, so it stays non-negative. */
      if (fa->f->values.ptr[p] == MIR_UINT64) bound.lo = 0;
    }
    RgItv met;
    *out = rg_meet(acc, bound, &met) ? met : bound;
    *counter = true;
    return true;
  }
  *out = acc;
  return has_acc;
}

/* An unsigned value that grows without a counter's small steps can pass 2^63 (a `UInt` doubles to 2^64), so
   its widened upper end is "any word", not INT64_MAX. A counter cannot get there in any feasible run. */
static RgItv rg_widen_step(RgFa *fa, MirValue v, RgItv old, RgItv fresh, bool counter) {
  const RgItv joined = rg_join(old, fresh);
  if (rg_itv_eq(joined, old)) return old;
  if (++fa->widen[v] <= RG_WIDEN_AFTER) return joined;
  RgItv r = old;
  if (joined.lo < old.lo) r.lo = joined.lo >= -RG_WIDEN_LIMIT ? -RG_WIDEN_LIMIT : INT64_MIN;
  if (joined.hi > old.hi) r.hi = joined.hi <= RG_WIDEN_LIMIT ? RG_WIDEN_LIMIT : INT64_MAX;
  if (fa->f->values.ptr[v] == MIR_UINT64 && !counter && r.hi == INT64_MAX) r.lo = INT64_MIN;
  return r;
}

static bool rg_set_base(RgFa *fa, MirValue v, RgItv next) {
  if (fa->has_base[v] && rg_itv_eq(fa->base[v], next)) return false;
  fa->has_base[v] = 1;
  fa->base[v] = next;
  return true;
}

static bool rg_pass_params(RgFa *fa, uint32_t bi, bool narrow) {
  bool changed = false;
  const MirBlockData *blk = &fa->f->blocks.ptr[bi];
  for (uint32_t pi = 0; bi != 0 && pi < blk->params.len; pi++) {
    const MirValue v = blk->params.ptr[pi].value;
    RgItv fresh, next, met;
    bool counter = false;
    rg_tmp_reset(fa);
    if (!rg_tracked(fa->f->values.ptr[v]) || !rg_param_itv(fa, bi, pi, &fresh, &counter)) continue;
    if (!fa->has_base[v]) next = fresh;
    else if (narrow) next = rg_meet(fa->base[v], fresh, &met) ? met : fresh;
    else next = rg_widen_step(fa, v, fa->base[v], fresh, counter);
    changed = rg_set_base(fa, v, next) || changed;
  }
  return changed;
}

static bool rg_fa_pass(RgFa *fa, bool narrow) {
  bool changed = false;
  ms_arena_reset(&fa->gen[fa->round & 1]);
  for (uint32_t r = 0; r < fa->nrpo; r++) {
    const uint32_t bi = fa->rpo[r];
    rg_tmp_reset(fa);
    rg_build_env(fa, bi, &fa->envs[bi]);
    rg_tmp_reset(fa);
    changed = rg_pass_params(fa, bi, narrow) || changed;
    const MirBlockData *blk = &fa->f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
      RgItv fresh;
      if (blk->insts.ptr[ii].res != MIR_NONE && rg_eval(fa, &blk->insts.ptr[ii], &fa->envs[bi], &fresh)) {
        changed = rg_set_base(fa, blk->insts.ptr[ii].res, fresh) || changed;
      }
    }
  }
  fa->round++;
  return changed;
}

static bool rg_has_back_edge(const RgFa *fa) {
  for (uint32_t r = 0; r < fa->nrpo; r++) {
    const uint32_t bi = fa->rpo[r];
    for (uint32_t k = fa->in_start[bi]; k < fa->in_start[bi + 1]; k++) {
      if (fa->rpo_pos[fa->in[k].pred] >= r) return true;
    }
  }
  return false;
}

bool rg_fa_solve(RgFa *fa) {
  if (!rg_has_back_edge(fa)) { rg_fa_pass(fa, false); return true; }
  bool converged = false;
  for (int i = 0; i < RG_MAX_ROUNDS && !converged; i++) converged = !rg_fa_pass(fa, false);
  if (!converged) return false;
  bool narrowed_last = false;
  for (int i = 0; i < RG_NARROW_ROUNDS && (narrowed_last = rg_fa_pass(fa, true)); i++) {}
  if (narrowed_last) rg_fa_pass(fa, true);
  return true;
}

/* ---- rewriting ---- */

static void rg_apply_edits(MirModule *m, MirFunc *f, const RgEdits *edits) {
  const uint32_t words = (uint32_t)((f->values.len + 63) / 64 + 1);
  uint64_t *exact = MS_ARENA_NEW_ARRAY(&m->arena, uint64_t, words);
  if (f->nexact != 0) __builtin_memcpy(exact, f->exact, (size_t)f->nexact * sizeof *exact);
  bool terms = false;
  for (uint32_t i = 0; i < edits->n; i++) {
    const RgEdit *e = &edits->v[i];
    if (e->kind == RG_EDIT_TERM) {
      MirTerm t = e->term;
      if (t.kind == MT_SWITCH) {
        t.cases = MS_ARENA_NEW_ARRAY(&m->arena, MirCase, t.ncases);
        __builtin_memcpy(t.cases, e->term.cases, (size_t)t.ncases * sizeof(MirCase));
      }
      f->blocks.ptr[e->block].term = t;
      terms = true;
      continue;
    }
    MirInst *inst = &f->blocks.ptr[e->block].insts.ptr[e->index];
    if (e->kind == RG_EDIT_OP) {
      mir_set_op(inst, (MirOp)e->op, inst->imm);
      if (inst->op == MOP_Conv) inst->nargs = 1; /* a proven `bounds.chk` keeps just the index */
      if ((e->op == MOP_IAdd || e->op == MOP_ISub || e->op == MOP_IMul) &&
          inst->res != MIR_NONE) {
        exact[inst->res >> 6] |= UINT64_C(1) << (inst->res & 63);
      }
    } else if (e->kind == RG_EDIT_BOOL) {
      *inst = (MirInst){.op = MOP_Const, .imm = {.tag = MI_BOOL, .a = e->op}, .res = inst->res, .loc = inst->loc};
    } else {
      *inst = (MirInst){.op = MOP_Const, .imm = mir_imm_int(e->value), .res = inst->res, .loc = inst->loc};
    }
  }
  f->exact = exact;
  f->nexact = words;
  if (terms) mir_func_compact_blocks(f);
}

static bool rg_record_facts(RgFa *fa, MirModule *m, MirFunc *f) {
  uint32_t n = 0;
  MirFact *facts = MS_ARENA_NEW_ARRAY(&fa->tmp, MirFact, (size_t)fa->nv + 1);
  for (uint32_t v = 0; v < fa->nv; v++) {
    const bool known = f->values.ptr[v] == MIR_INT || (f->values.ptr[v] == MIR_UINT64 && fa->has_base[v] && fa->base[v].lo >= 0);
    if (!known || !fa->has_base[v] || fa->param_blk[v] == MIR_NONE) continue;
    RgItv x = fa->base[v];
    if (x.lo <= -RG_WIDEN_LIMIT) x.lo = INT64_MIN;
    if (x.hi >= RG_WIDEN_LIMIT) x.hi = INT64_MAX;
    if (x.lo != INT64_MIN || x.hi != INT64_MAX) facts[n++] = (MirFact){v, x.lo, x.hi};
  }
  bool same = n == f->nfacts;
  for (uint32_t i = 0; same && i < n; i++) {
    same = facts[i].value == f->facts[i].value && facts[i].lo == f->facts[i].lo &&
           facts[i].hi == f->facts[i].hi;
  }
  if (same) return false;
  f->facts = n != 0 ? MS_ARENA_NEW_ARRAY(&m->arena, MirFact, n) : NULL;
  if (n != 0) __builtin_memcpy(f->facts, facts, sizeof(MirFact) * n);
  f->nfacts = n;
  return true;
}

static bool rg_has_work(const MirFunc *f) {
  if (f->entry != NULL) return true;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *blk = &f->blocks.ptr[bi];
    if (blk->term.kind == MT_CONDBR || blk->term.kind == MT_SWITCH) return true;
    for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
      switch (mir_key(&blk->insts.ptr[ii])) {
      case MOP_Leaf: case MOP_IAddChk: case MOP_ISubChk: case MOP_IMulChk:
      case MOP_UAddChk: case MOP_USubChk: case MOP_UMulChk:
      case MOP_SDivChk: case MOP_SRemChk: case MOP_ListGet: case MOP_ListAddr: case MOP_ICmp:
        return true;
      default: break;
      }
    }
  }
  return false;
}

bool opt_range_func(MirModule *m, MirFunc *f) {
  if (!rg_has_work(f)) return false;
  RgFa fa;
  rg_fa_init(&fa, m, f);
  RgEdits edits = {0};
  const bool solved = rg_fa_solve(&fa);
  if (solved) rg_collect_edits(&fa, &edits);
  bool changed = edits.n != 0;
  if (changed) rg_apply_edits(m, f, &edits);
  if (solved && f->entry != NULL) changed = rg_record_facts(&fa, m, f) || changed;
  rg_fa_free(&fa);
  return changed;
}

/* ---- entry_ranges seeding ---- */

typedef struct EntryCx {
  MirModule *m;
  bool *unsafe, *tracked, *has_tracked_call, *dirty, *reached;
  int64_t **tab;
  uint8_t **moves;
} EntryCx;

static uint32_t en_slot_count(const MirFunc *f) { return f->nparams + f->ncaptures; }
static MirTy en_slot_type(const MirFunc *f, uint32_t s) {
  return s < f->nparams ? f->params[s].ty : f->captures[s - f->nparams];
}
static bool en_slot_tracked(const MirFunc *f, uint32_t s) {
  const MirTy ty = en_slot_type(f, s);
  return !(f->kind == MFK_CLOSURE && s < f->nparams) && (ty == MIR_INT || ty == MIR_BOOL || ty == MIR_UINT64);
}
static RgItv en_slot_top(const MirFunc *f, uint32_t s) {
  return en_slot_type(f, s) == MIR_BOOL ? RG_BOOL : RG_TOP;
}

static void en_mark_unsafe(EntryCx *cx) {
  const MirModule *m = cx->m;
  opt_external_roots(m, cx->unsafe);
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    const MirFunc *f = &m->funcs.ptr[i];
    for (uint32_t k = 0; k < f->ncapture_closers; k++) cx->unsafe[f->capture_closers[k].func] = true;
    if (f->has_slot_result) cx->unsafe[f->slot_result] = true;
    if (f->has_close_exit) {
      cx->unsafe[f->close_exit[0]] = true;
      cx->unsafe[f->close_exit[1]] = true;
    }
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t k = 0; k < f->blocks.ptr[b].insts.len; k++) {
        const MirInst *in = &f->blocks.ptr[b].insts.ptr[k];
        if (in->imm.tag != MI_FUNC) continue;
        const bool closure = m->funcs.ptr[in->imm.a].kind == MFK_CLOSURE;
        if (!(mir_call_fn(in) && !closure) && !(in->op == MOP_ClosureNew && closure)) {
          cx->unsafe[in->imm.a] = true;
        }
      }
    }
  }
}

static bool en_join_slot(EntryCx *cx, uint32_t callee, uint32_t slot, RgItv x) {
  const MirFunc *g = &cx->m->funcs.ptr[callee];
  int64_t *t = cx->tab[callee];
  if (t[2 * slot] > t[2 * slot + 1]) {
    t[2 * slot] = x.lo;
    t[2 * slot + 1] = x.hi;
    return true;
  }
  const RgItv old = {t[2 * slot], t[2 * slot + 1]};
  RgItv now = rg_join(old, x);
  if (rg_itv_eq(now, old)) return false;
  if (++cx->moves[callee][slot] > EN_CHANGES_MAX) {
    const RgItv top = en_slot_top(g, slot);
    if (now.lo < old.lo) now.lo = top.lo;
    if (now.hi > old.hi) now.hi = top.hi;
  }
  t[2 * slot] = now.lo;
  t[2 * slot + 1] = now.hi;
  return true;
}

typedef struct EntryUpdate {
  uint32_t callee, slot;
  RgItv itv;
} EntryUpdate;

typedef struct EntryUpdates {
  EntryUpdate *v;
  uint32_t n, cap;
} EntryUpdates;

typedef struct EntryPool {
  const MirModule *m;
  const bool *unsafe, *tracked;
  const uint32_t *work;
  EntryUpdates *out;
  MsArena arenas[MS_PARALLEL_MAX_WORKERS];
  bool started[MS_PARALLEL_MAX_WORKERS];
} EntryPool;

static void en_worker(void *context, size_t worker, size_t index) {
  EntryPool *pool = context;
  if (!pool->started[worker]) {
    pool->arenas[worker] = ms_arena_new();
    pool->started[worker] = true;
  }
  MsArena *arena = &pool->arenas[worker];
  const MirModule *m = pool->m;
  const MirFunc *f = &m->funcs.ptr[pool->work[index]];
  EntryUpdates u = {0};
  RgFa fa;
  rg_fa_init(&fa, m, f);
  const bool solved = rg_fa_solve(&fa);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t k = 0; k < blk->insts.len; k++) {
      const MirInst *in = &blk->insts.ptr[k];
      if (in->imm.tag != MI_FUNC || (!mir_call_fn(in) && in->op != MOP_ClosureNew)) continue;
      const uint32_t g = in->imm.a;
      if (pool->unsafe[g] || !pool->tracked[g]) continue;
      const MirFunc *callee = &m->funcs.ptr[g];
      const uint32_t base = mir_call_fn(in) ? 0 : callee->nparams;
      bool pushed = false;
      for (uint32_t a = 0; a < in->nargs && base + a < en_slot_count(callee); a++) {
        if (!en_slot_tracked(callee, base + a)) continue;
        RgItv x = RG_TOP;
        if (!solved || !rg_get(&fa, in->args[a], &fa.envs[b], &x)) x = en_slot_top(callee, base + a);
        const EntryUpdate item = {g, base + a, x};
        OPT_PUSH(arena, u.v, u.n, u.cap, EntryUpdate, item);
        pushed = true;
      }
      if (!pushed) {
        const EntryUpdate item = {g, UINT32_MAX, RG_TOP};
        OPT_PUSH(arena, u.v, u.n, u.cap, EntryUpdate, item);
      }
    }
  }
  rg_fa_free(&fa);
  pool->out[index] = u;
}

bool opt_entry_ranges(MirModule *m) {
  const size_t n = m->funcs.len;
  MsArena arena = ms_arena_new();
  EntryCx cx = {
    .m = m,
    .unsafe = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1),
    .tracked = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1),
    .has_tracked_call = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1),
    .dirty = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1),
    .reached = MS_ARENA_NEW_ARRAY(&arena, bool, n + 1),
    .tab = MS_ARENA_NEW_ARRAY(&arena, int64_t *, n + 1),
    .moves = MS_ARENA_NEW_ARRAY(&arena, uint8_t *, n + 1),
  };
  for (size_t i = 0; i < n; i++) {
    const MirFunc *f = &m->funcs.ptr[i];
    const uint32_t slots = en_slot_count(f);
    cx.dirty[i] = true;
    for (uint32_t s = 0; s < slots && !cx.tracked[i]; s++) cx.tracked[i] = en_slot_tracked(f, s);
    cx.tab[i] = MS_ARENA_NEW_ARRAY(&arena, int64_t, 2 * (size_t)slots + 2);
    cx.moves[i] = MS_ARENA_NEW_ARRAY(&arena, uint8_t, (size_t)slots + 1);
    for (uint32_t s = 0; s < slots; s++) {
      cx.tab[i][2 * s] = 1;
      cx.tab[i][2 * s + 1] = 0;
    }
  }
  en_mark_unsafe(&cx);
  for (size_t i = 0; i < n; i++) {
    const MirFunc *f = &m->funcs.ptr[i];
    for (uint32_t b = 0; b < f->blocks.len && !cx.has_tracked_call[i]; b++) {
      const MirBlockData *blk = &f->blocks.ptr[b];
      for (uint32_t k = 0; k < blk->insts.len; k++) {
        const MirInst *in = &blk->insts.ptr[k];
        if (in->imm.tag == MI_FUNC && (mir_call_fn(in) || in->op == MOP_ClosureNew) &&
            !cx.unsafe[in->imm.a] && cx.tracked[in->imm.a]) {
          cx.has_tracked_call[i] = true;
          break;
        }
      }
    }
  }
  uint32_t *work = MS_ARENA_NEW_ARRAY(&arena, uint32_t, n + 1);
  EntryUpdates *out = MS_ARENA_NEW_ARRAY(&arena, EntryUpdates, n + 1);
  bool progress = true;
  for (int round = 0; round < EN_ROUNDS_MAX && progress; round++) {
    progress = false;
    uint32_t nwork = 0;
    MsArena round_arena = ms_arena_new();
    for (uint32_t fi = 0; fi < n; fi++) {
      if (!cx.dirty[fi] || (cx.tracked[fi] && !cx.unsafe[fi] && !cx.reached[fi])) continue;
      cx.dirty[fi] = false;
      progress = true;
      if (!cx.has_tracked_call[fi]) continue;
      MirFunc *f = &m->funcs.ptr[fi];
      const uint32_t slots = en_slot_count(f);
      int64_t *seed = MS_ARENA_NEW_ARRAY(&round_arena, int64_t, 2 * (size_t)slots + 2);
      for (uint32_t s = 0; s < slots; s++) {
        const bool known = !cx.unsafe[fi] && cx.tab[fi][2 * s] <= cx.tab[fi][2 * s + 1];
        const RgItv x = known ? (RgItv){cx.tab[fi][2 * s], cx.tab[fi][2 * s + 1]} : en_slot_top(f, s);
        seed[2 * s] = x.lo;
        seed[2 * s + 1] = x.hi;
      }
      f->entry = seed;
      f->nentry = slots;
      work[nwork++] = fi;
    }
    if (nwork > 0) {
      EntryPool *pool = MS_ARENA_NEW(&round_arena, EntryPool);
      pool->m = m;
      pool->unsafe = cx.unsafe;
      pool->tracked = cx.tracked;
      pool->work = work;
      pool->out = out;
      if (m->single_thread) {
        for (uint32_t idx = 0; idx < nwork; idx++) en_worker(pool, 0, idx);
      } else {
        (void)ms_parallel_for(nwork, 4, en_worker, pool);
      }
      for (uint32_t idx = 0; idx < nwork; idx++) {
        m->funcs.ptr[work[idx]].entry = NULL;
        m->funcs.ptr[work[idx]].nentry = 0;
        const EntryUpdates *u = &out[idx];
        for (uint32_t k = 0; k < u->n; k++) {
          cx.reached[u->v[k].callee] = true;
          if (u->v[k].slot != UINT32_MAX && en_join_slot(&cx, u->v[k].callee, u->v[k].slot, u->v[k].itv)) {
            cx.dirty[u->v[k].callee] = true;
          }
        }
      }
      for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
        if (pool->started[w]) ms_arena_free(&pool->arenas[w]);
      }
    }
    ms_arena_free(&round_arena);
  }
  const bool settled = !progress;
  bool any = false;
  for (uint32_t fi = 0; settled && fi < n; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    const uint32_t slots = en_slot_count(f);
    if (cx.unsafe[fi] || !cx.reached[fi] || slots == 0) continue;
    int64_t *out_tab = MS_ARENA_NEW_ARRAY(&m->arena, int64_t, 2 * (size_t)slots);
    bool narrowed = false;
    for (uint32_t s = 0; s < slots; s++) {
      const RgItv top = en_slot_top(f, s);
      RgItv x = {cx.tab[fi][2 * s], cx.tab[fi][2 * s + 1]};
      if (!en_slot_tracked(f, s) || x.lo > x.hi) x = top;
      narrowed = narrowed || !rg_itv_eq(x, top);
      out_tab[2 * s] = x.lo;
      out_tab[2 * s + 1] = x.hi;
    }
    if (narrowed) { f->entry = out_tab; f->nentry = slots; any = true; }
  }
  ms_arena_free(&arena);
  return any;
}
