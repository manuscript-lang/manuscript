/* range: transfer function, environments, branch refinements, and edit collection. */
#include "base/sort.h"
#include "compiler/opt/opt_range.h"

enum { RGE_LEN_MAX_SHIFT = 47 }; /* no address space holds more list elements than 2^47 */

void rg_corners(RgArith op, RgItv x, RgItv y, RgWide *lo, RgWide *hi) {
  const RgWide xs[2] = {x.lo, x.hi}, ys[2] = {y.lo, y.hi};
  RgWide mn = 0, mx = 0;
  for (int k = 0; k < 4; k++) {
    const RgWide r = op == RG_MUL ? xs[k >> 1] * ys[k & 1] : xs[k >> 1] / ys[k & 1];
    if (k == 0 || r < mn) mn = r;
    if (k == 0 || r > mx) mx = r;
  }
  *lo = mn;
  *hi = mx;
}

/* ---- transfer function ---- */

static RgItv rg_type_top(MirTy ty) { return ty == MIR_BOOL ? (RgItv){0, 1} : RG_TOP; }

static bool rg_is_exact(const MirFunc *f, MirValue v) {
  return (v >> 6) < f->nexact && ((f->exact[v >> 6] >> (v & 63)) & 1) != 0;
}

static RgItv rg_wrapped(bool exact, RgWide lo, RgWide hi) {
  return exact ? rg_clamp(lo, hi) : rg_exact_itv(lo, hi);
}

static void rg_sum_range(MirOp op, RgItv x, RgItv y, RgWide *lo, RgWide *hi) {
  if (op == MOP_IAdd || op == MOP_IAddChk || op == MOP_UAddChk) {
    *lo = (RgWide)x.lo + y.lo;
    *hi = (RgWide)x.hi + y.hi;
  } else if (op == MOP_ISub || op == MOP_ISubChk) {
    *lo = (RgWide)x.lo - y.hi;
    *hi = (RgWide)x.hi - y.lo;
  } else {
    rg_corners(RG_MUL, x, y, lo, hi);
  }
}

static bool rg_eval_add_sub_mul(const RgFa *fa, const MirInst *inst, const RgEnv *env, RgItv *out) {
  RgItv x, y;
  if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y)) return false;
  const bool checked = mir_key(inst) == MOP_IAddChk || mir_key(inst) == MOP_ISubChk || mir_key(inst) == MOP_IMulChk;
  RgWide lo, hi;
  rg_sum_range(mir_key(inst), x, y, &lo, &hi);
  *out = rg_wrapped(checked || rg_is_exact(fa->f, inst->res), lo, hi);
  return true;
}

static bool rg_eval_unsigned(const RgFa *fa, const MirInst *inst, const RgEnv *env, RgItv *out) {
  RgItv x, y;
  if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y)) return false;
  if (mir_key(inst) == MOP_USubChk && x.lo >= 0) {
    /* A subtraction that does not fault never exceeds its minuend, whatever the subtrahend is. */
    const RgWide lo = y.lo >= 0 ? (RgWide)x.lo - y.hi : 0;
    *out = (RgItv){(int64_t)(lo > 0 ? lo : 0), x.hi};
    return true;
  }
  if (x.lo < 0 || y.lo < 0) { *out = RG_TOP; return true; }
  RgWide lo, hi;
  rg_sum_range(mir_key(inst), x, y, &lo, &hi);
  *out = rg_exact_itv(lo, hi);
  return true;
}

/* Unsigned `x / y` and `x % y` for a divisor below 2^63 that cannot be zero. */
static bool rg_eval_udiv(const RgFa *fa, const MirInst *inst, const RgEnv *env, RgItv *out) {
  RgItv x, y;
  *out = RG_TOP;
  if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y)) return false;
  if (y.lo < 1) return true;
  const bool nonneg = x.lo >= 0;
  if (mir_key(inst) == MOP_URemChk) *out = (RgItv){0, nonneg && x.hi < y.hi - 1 ? x.hi : y.hi - 1};
  else if (nonneg) *out = (RgItv){x.lo / y.hi, x.hi / y.lo};
  return true;
}

static bool rg_eval_div(const RgFa *fa, const MirInst *inst, const RgEnv *env, RgItv *out) {
  RgItv x, y;
  if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y)) return false;
  if (mir_key(inst) == MOP_SDiv || mir_key(inst) == MOP_SDivChk) {
    RgWide lo, hi;
    if (y.lo > 0 || y.hi < 0) { rg_corners(RG_DIV, x, y, &lo, &hi); *out = rg_clamp(lo, hi); }
    else *out = RG_TOP;
    return true;
  }
  const RgWide ylo = y.lo < 0 ? -(RgWide)y.lo : y.lo, yhi = y.hi < 0 ? -(RgWide)y.hi : y.hi;
  const RgWide m = ylo > yhi ? ylo : yhi;
  if (m == 0) { *out = RG_TOP; return true; }
  RgWide lo = -(m - 1), hi = m - 1;
  if (x.lo >= 0) { lo = 0; hi = x.hi < hi ? x.hi : hi; }
  else if (x.hi <= 0) { hi = 0; lo = x.lo > lo ? x.lo : lo; }
  *out = rg_clamp(lo, hi);
  return true;
}

static bool rg_eval_bool_logic(const RgFa *fa, const MirInst *inst, const RgEnv *env, RgItv *out) {
  RgItv x, y = rg_point(0);
  if (!rg_get(fa, inst->args[0], env, &x) || (inst->op != MOP_Not && !rg_get(fa, inst->args[1], env, &y))) {
    return false;
  }
  const bool points = rg_is_point(x) && rg_is_point(y);
  *out = RG_BOOL;
  if (mir_key(inst) == MOP_And) {
    if (points) *out = rg_point(x.lo & y.lo);
    else if (x.hi == 0 || y.hi == 0) *out = rg_point(0);
  } else if (mir_key(inst) == MOP_Or) {
    if (points) *out = rg_point(x.lo | y.lo);
    else if (x.lo == 1 || y.lo == 1) *out = rg_point(1);
  } else if (mir_key(inst) == MOP_Xor) {
    if (points) *out = rg_point(x.lo ^ y.lo);
  } else if (rg_is_point(x)) {
    *out = rg_point(1 - x.lo);
  }
  return true;
}

static bool rg_eval_int_bits(const RgFa *fa, const MirInst *inst, const RgEnv *env, RgItv *out) {
  RgItv x, y;
  if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y)) return false;
  *out = RG_TOP;
  if (mir_key(inst) == MOP_And) {
    if (x.lo >= 0 && y.lo >= 0) *out = (RgItv){0, x.hi < y.hi ? x.hi : y.hi};
    else if (x.lo >= 0) *out = (RgItv){0, x.hi};
    else if (y.lo >= 0) *out = (RgItv){0, y.hi};
  } else if (x.lo >= 0 && y.lo >= 0) {
    const uint64_t m = (uint64_t)(x.hi > y.hi ? x.hi : y.hi);
    *out = (RgItv){0, m == 0 ? 0 : (int64_t)(UINT64_MAX >> __builtin_clzll(m))};
  }
  return true;
}

static bool rg_eval_shift(const RgFa *fa, const MirInst *inst, const RgEnv *env, RgItv *out) {
  RgItv x, y;
  if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y)) return false;
  *out = RG_TOP;
  if (inst->imm.a == MSH_SHL && rg_is_point(y) && y.lo >= 0 && y.lo < 63) {
    const RgWide scale = (RgWide)1 << y.lo;
    *out = rg_wrapped(rg_is_exact(fa->f, inst->res), (RgWide)x.lo * scale, (RgWide)x.hi * scale);
  } else if (inst->imm.a == MSH_SSHR && rg_is_point(y) && y.lo >= 0 && y.lo < 64) {
    *out = (RgItv){x.lo >> y.lo, x.hi >> y.lo};
  }
  return true;
}

static bool rg_int_range(const MirModule *m, MirTy ty, RgItv *out) {
  switch ((MirTyKind)mir_ty_data(m, ty)->kind) {
  case MK_INT: *out = RG_TOP; return true;
  case MK_INT8: *out = (RgItv){INT8_MIN, INT8_MAX}; return true;
  case MK_INT16: *out = (RgItv){INT16_MIN, INT16_MAX}; return true;
  case MK_INT32: *out = (RgItv){INT32_MIN, INT32_MAX}; return true;
  case MK_UINT8: *out = (RgItv){0, UINT8_MAX}; return true;
  case MK_UINT16: *out = (RgItv){0, UINT16_MAX}; return true;
  case MK_UINT32: *out = (RgItv){0, UINT32_MAX}; return true;
  default: return false;
  }
}

static bool rg_decide(const RgFa *fa, MirCc cc, MirValue a, MirValue b, RgItv x, RgItv y,
                      const RgEnv *env, bool *result) {
  bool lt, le, gt, ge;
  rg_rel_known(fa, a, b, env, &lt, &le);
  rg_rel_known(fa, b, a, env, &gt, &ge);
  const bool ilt = x.hi < y.lo, ile = x.hi <= y.lo, igt = x.lo > y.hi, ige = x.lo >= y.hi;
  const bool eq_true = (rg_is_point(x) && rg_is_point(y) && x.lo == y.lo) || rg_same_value(fa, a, b);
  const bool ne_true = ilt || igt || lt || gt;
  switch (cc) {
  case MCC_LT: *result = ilt || lt; return *result || ige || ge;
  case MCC_LE: *result = ile || le; return *result || igt || gt;
  case MCC_GT: *result = igt || gt; return *result || ile || le;
  case MCC_GE: *result = ige || ge; return *result || ilt || lt;
  case MCC_EQ: *result = eq_true; return eq_true || ne_true;
  case MCC_NE: *result = ne_true; return ne_true || eq_true;
  default: return false;
  }
}

static bool rg_eval_cmp(const RgFa *fa, const MirInst *inst, const RgEnv *env, RgItv top, RgItv *out) {
  if (inst->imm.tag != MI_CC || !rg_tracked(fa->f->values.ptr[inst->args[0]]) ||
      !rg_tracked(fa->f->values.ptr[inst->args[1]])) {
    *out = top;
    return true;
  }
  RgItv x, y;
  if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y)) return false;
  bool holds = false;
  *out = rg_decide(fa, (MirCc)inst->imm.a, inst->args[0], inst->args[1], x, y, env, &holds)
           ? rg_point(holds ? 1 : 0) : RG_BOOL;
  return true;
}

static RgItv rg_eval_alt_tag(const RgFa *fa, const MirInst *inst, RgItv top) {
  const MirTyData *d = mir_ty_data(fa->m, fa->f->values.ptr[inst->args[0]]);
  if (d->kind != MK_ALT) return top;
  const int64_t n = fa->m->alts.ptr[d->id].ncases;
  return (RgItv){0, n - 1 > 0 ? n - 1 : 0};
}

bool rg_eval(const RgFa *fa, const MirInst *inst, const RgEnv *env, RgItv *out) {
  if (inst->res == MIR_NONE) return false;
  const MirTy ty = fa->f->values.ptr[inst->res];
  if (!rg_tracked(ty)) return false;
  const RgItv top = rg_type_top(ty), len = {0, (int64_t)1 << RGE_LEN_MAX_SHIFT};
  int64_t n = 0;
  RgItv c, x, y, r;
  switch (mir_key(inst)) {
  case MOP_Const:
    *out = inst->imm.tag == MI_INT ? rg_point(inst->imm.i) : inst->imm.tag == MI_BOOL ? rg_point(inst->imm.a != 0 ? 1 : 0) : top;
    return true;
  case MOP_IAdd: case MOP_IAddChk: case MOP_ISub: case MOP_ISubChk: case MOP_IMul: case MOP_IMulChk:
    return rg_eval_add_sub_mul(fa, inst, env, out);
  case MOP_UAddChk: case MOP_USubChk: case MOP_UMulChk:
    return rg_eval_unsigned(fa, inst, env, out);
  case MOP_SDiv: case MOP_SDivChk: case MOP_SRem: case MOP_SRemChk:
    return rg_eval_div(fa, inst, env, out);
  case MOP_UDivChk: case MOP_URemChk:
    return rg_eval_udiv(fa, inst, env, out);
  case MOP_And: case MOP_Or: case MOP_Xor:
    return ty == MIR_BOOL ? rg_eval_bool_logic(fa, inst, env, out) : rg_eval_int_bits(fa, inst, env, out);
  case MOP_Not: return rg_eval_bool_logic(fa, inst, env, out);
  case MOP_Shift: return rg_eval_shift(fa, inst, env, out);
  case MOP_ICmp: return rg_eval_cmp(fa, inst, env, top, out);
  case MOP_Cast: *out = inst->imm.a == MCA_B2I ? (RgItv){0, 255} : top; return true;
  case MOP_Select:
    if (!rg_get(fa, inst->args[0], env, &c) || !rg_get(fa, inst->args[1], env, &x) ||
        !rg_get(fa, inst->args[2], env, &y)) return false;
    *out = rg_is_point(c) ? (c.lo != 0 ? x : y) : rg_join(x, y);
    return true;
  case MOP_Leaf:
    if (!mir_word_is(inst, MWD_LEN)) { *out = top; return true; }
    *out = rg_list_length(fa, inst->args[0], &n) ? rg_point(n) : len;
    return true;
  case MOP_StrBytes: *out = len; return true;
  case MOP_Conv:
    *out = ty == MIR_INT && rg_int_range(fa->m, fa->f->values.ptr[inst->args[0]], &r) ? r : top;
    /* Int and UInt share one word: a non-negative range carries over unchanged. */
    if (rg_tracked(ty) && rg_tracked(fa->f->values.ptr[inst->args[0]]) && rg_get(fa, inst->args[0], env, &c) && c.lo >= 0) *out = c;
    return true;
  case MOP_ClosureCap:
    *out = top;
    if (fa->f->entry != NULL && inst->imm.tag == MI_IDX && fa->f->nparams + inst->imm.a < fa->f->nentry) {
      const uint32_t slot = fa->f->nparams + inst->imm.a;
      *out = (RgItv){fa->f->entry[2 * slot], fa->f->entry[2 * slot + 1]};
    }
    return true;
  case MOP_AltTag: *out = rg_eval_alt_tag(fa, inst, top); return true;
  default: *out = top; return true;
  }
}

/* ---- environments ---- */

static uint32_t rg_env_find(const RgEnv *e, MirValue v) {
  uint32_t lo = 0, hi = e->nent;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    if (e->ent[mid].v < v) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

void rg_env_narrow(RgEnv *e, MirValue v, RgWide lo, RgWide hi) {
  const RgItv fresh = rg_clamp(lo, hi);
  const uint32_t at = rg_env_find(e, v);
  RgItv met;
  if (at < e->nent && e->ent[at].v == v) {
    e->ent[at].itv = rg_meet(e->ent[at].itv, fresh, &met) ? met : fresh;
    return;
  }
  const RgItv itv = rg_meet(RG_TOP, fresh, &met) ? met : fresh;
  if (e->nent == e->cent) e->ent = (RgEnt *)opt_grow(e->arena, e->ent, e->nent, &e->cent, sizeof(RgEnt));
  __builtin_memmove(&e->ent[at + 1], &e->ent[at], (size_t)(e->nent - at) * sizeof(RgEnt));
  e->ent[at] = (RgEnt){v, itv};
  e->nent++;
}

static void rg_env_add_rel(RgEnv *e, MirValue a, MirValue b, bool strict, bool uns) {
  OPT_PUSH(e->arena, e->rel, e->nrel, e->crel, RgRel, ((RgRel){a, b, strict, uns}));
}

static bool rg_env_has_rel(const RgEnv *e, const RgRel *r) {
  for (uint32_t i = 0; i < e->nrel; i++) {
    if (e->rel[i].a == r->a && e->rel[i].b == r->b && e->rel[i].strict == r->strict && e->rel[i].uns == r->uns) return true;
  }
  return false;
}

static RgEnv rg_env_clone(MsArena *arena, const RgEnv *src) {
  RgEnv e = {.arena = arena};
  if (src->nent != 0) {
    e.ent = RG_NEW(arena, RgEnt, src->nent);
    __builtin_memcpy(e.ent, src->ent, (size_t)src->nent * sizeof(RgEnt));
    e.nent = e.cent = src->nent;
  }
  if (src->nrel != 0) {
    e.rel = RG_NEW(arena, RgRel, src->nrel);
    __builtin_memcpy(e.rel, src->rel, (size_t)src->nrel * sizeof(RgRel));
    e.nrel = e.crel = src->nrel;
  }
  return e;
}

/* ---- value facts and pruning ---- */

static bool rg_bconst(const RgFa *fa, MirValue v, bool *out) {
  const MirInst *i = rg_def_inst(fa, v);
  if (i == NULL || !mir_const_bool(i)) return false;
  *out = i->imm.a != 0;
  return true;
}

static RgItv rg_unsigned(MirTy ty, RgItv itv) { return ty == MIR_UINT64 && itv.lo < 0 ? RG_TOP : itv; }

bool rg_get(const RgFa *fa, MirValue v, const RgEnv *env, RgItv *out) {
  if (!fa->has_base[v]) return false;
  const MirTy ty = fa->f->values.ptr[v];
  RgItv b = fa->base[v];
  if (env->nent != 0) {
    const uint32_t at = rg_env_find(env, v);
    RgItv met;
    /* An unsigned value's narrowed upper bound (`x < n` gives [MIN, n-1]) meets its non-negative base first. */
    if (at < env->nent && env->ent[at].v == v && rg_meet(b, env->ent[at].itv, &met)) b = met;
  }
  *out = rg_unsigned(ty, b);
  return true;
}

static bool rg_prune_live(const RgFa *fa, MirValue v, uint32_t pos) {
  return fa->last_read[rg_class(fa, v)] >= pos;
}

static bool rg_prune_reach(const RgFa *fa, MirValue v, uint32_t pos) {
  if (rg_prune_live(fa, v, pos)) return true;
  const MirInst *d = rg_def_inst(fa, v);
  int64_t c = 0;
  return d != NULL && (mir_key(d) == MOP_IAdd || mir_key(d) == MOP_IAddChk || mir_key(d) == MOP_ISub ||
                       mir_key(d) == MOP_ISubChk) &&
         rg_constant(fa, d->args[1], &c) && rg_prune_live(fa, d->args[0], pos);
}

static bool rg_has_u32(const uint32_t *v, uint32_t n, uint32_t x) {
  uint32_t lo = 0, hi = n;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    if (v[mid] == x) return true;
    if (v[mid] < x) lo = mid + 1;
    else hi = mid;
  }
  return false;
}

static void rg_prune(RgFa *fa, RgEnv *env, uint32_t bi) {
  if (env->nent == 0 && env->nrel == 0) return;
  const uint32_t pos = fa->rpo_pos[bi];
  uint32_t kept = 0;
  for (uint32_t i = 0; i < env->nent; i++) {
    if (rg_prune_live(fa, env->ent[i].v, pos)) env->ent[kept++] = env->ent[i];
  }
  env->nent = kept;
  if (env->nrel == 0) return;
  uint32_t *starts = RG_NEW(rg_tmp(fa), uint32_t, (size_t)env->nrel + 1), nstarts = 0;
  for (uint32_t i = 0; i < env->nrel; i++) {
    if (rg_prune_reach(fa, env->rel[i].b, pos)) starts[nstarts++] = rg_class(fa, env->rel[i].a);
  }
  ms_sort((uint8_t *)starts, nstarts, sizeof *starts, opt_cmp_u32, NULL);
  kept = 0;
  for (uint32_t i = 0; i < env->nrel; i++) {
    const RgRel *r = &env->rel[i];
    if (rg_prune_reach(fa, r->b, pos) ||
        (rg_prune_live(fa, r->a, pos) && rg_has_u32(starts, nstarts, rg_class(fa, r->b)))) {
      env->rel[kept++] = *r;
    }
  }
  env->nrel = kept;
}

/* ---- edges and conditions ---- */

static void rg_apply_edge(RgFa *fa, RgEnv *env, uint32_t p, const RgEdge *e) {
  const MirTerm *t = &fa->f->blocks.ptr[p].term;
  if (t->kind == MT_CONDBR && (e->kind == RG_THEN || e->kind == RG_ELSE)) {
    rg_refine_cond(fa, t->value, e->kind == RG_THEN, env);
  } else if (t->kind == MT_SWITCH && e->kind == RG_CASE && fa->f->values.ptr[t->value] == MIR_INT) {
    rg_env_narrow(env, t->value, e->key, e->key);
  }
}

RgEnv rg_edge_env(RgFa *fa, MsArena *arena, const RgEdge *e) {
  RgEnv env = rg_env_clone(arena, &fa->envs[e->pred]);
  rg_apply_edge(fa, &env, e->pred, e);
  return env;
}

static const RgEdge *rg_entry_edge(const RgFa *fa, uint32_t bi) {
  const RgEdge *entry = NULL;
  for (uint32_t k = fa->in_start[bi]; k < fa->in_start[bi + 1]; k++) {
    if (mir_tree_dominates(&fa->dom, bi, fa->in[k].pred)) continue;
    if (entry != NULL) return NULL;
    entry = &fa->in[k];
  }
  return entry;
}

void rg_build_env(RgFa *fa, uint32_t bi, RgEnv *out) {
  MsArena *arena = &fa->gen[fa->round & 1];
  if (bi == 0) { *out = (RgEnv){.arena = arena}; return; }
  const RgEnv *parent = &fa->envs[fa->idom[bi]];
  if (parent->nent == 0 && parent->nrel == 0) {
    *out = (RgEnv){.arena = arena};
  } else {
    *out = rg_env_clone(arena, parent);
    rg_prune(fa, out, bi);
  }
  const RgEdge *edge = fa->in_start[bi + 1] - fa->in_start[bi] == 1 ? &fa->in[fa->in_start[bi]]
                                                                      : rg_entry_edge(fa, bi);
  if (edge != NULL) rg_apply_edge(fa, out, edge->pred, edge);
}

static bool rg_refine_param(RgFa *fa, MirValue cond, bool truth, RgEnv *env) {
  if (fa->param_blk[cond] == MIR_NONE) return false;
  const uint32_t bi = fa->param_blk[cond], pi = fa->param_idx[cond];
  const uint32_t n = fa->in_start[bi + 1] - fa->in_start[bi];
  for (uint32_t k = fa->in_start[bi]; k < fa->in_start[bi + 1]; k++) {
    if (fa->rpo_pos[fa->in[k].pred] >= fa->rpo_pos[bi]) return true;
  }
  if (n == 0) return true;
  const RgEdge *viable = NULL;
  uint32_t nviable = 0;
  for (uint32_t k = fa->in_start[bi]; k < fa->in_start[bi + 1]; k++) {
    bool b = false;
    if (!rg_bconst(fa, fa->in[k].args[pi], &b) || b == truth) {
      viable = viable != NULL ? viable : &fa->in[k];
      nviable++;
    }
  }
  if (nviable != 1) return true;
  RgEnv e = rg_edge_env(fa, rg_tmp(fa), viable);
  rg_refine_cond(fa, viable->args[pi], truth, &e);
  for (uint32_t i = 0; i < e.nent; i++) rg_env_narrow(env, e.ent[i].v, e.ent[i].itv.lo, e.ent[i].itv.hi);
  for (uint32_t i = 0; i < e.nrel; i++) {
    if (!rg_env_has_rel(env, &e.rel[i])) rg_env_add_rel(env, e.rel[i].a, e.rel[i].b, e.rel[i].strict, e.rel[i].uns);
  }
  return true;
}

static bool rg_arm_can(const RgFa *fa, MirValue v, MirCc cc, int64_t k, bool truth, uint32_t depth) {
  int64_t c = 0;
  if (rg_constant(fa, v, &c)) return mir_cc_holds(cc, c, k) == truth;
  const MirInst *d = rg_def_inst(fa, v);
  if (d != NULL && d->op == MOP_Select && depth > 0) {
    return rg_arm_can(fa, d->args[1], cc, k, truth, depth - 1) ||
           rg_arm_can(fa, d->args[2], cc, k, truth, depth - 1);
  }
  return true;
}

static void rg_refine_select(RgFa *fa, MirValue v, MirCc cc, int64_t k, bool truth, RgEnv *env,
                             uint32_t depth) {
  const MirInst *d = rg_def_inst(fa, v);
  if (d == NULL || d->op != MOP_Select || depth == 0) return;
  const bool cx = rg_arm_can(fa, d->args[1], cc, k, truth, 3);
  const bool cy = rg_arm_can(fa, d->args[2], cc, k, truth, 3);
  if (cx != cy) {
    rg_refine_cond(fa, d->args[0], cx, env);
    rg_refine_select(fa, cx ? d->args[1] : d->args[2], cc, k, truth, env, depth - 1);
  }
}

static bool rg_narrow_step(const RgFa *fa, MirValue *v, RgWide *lo, RgWide *hi, RgEnv *env) {
  const MirInst *i = rg_def_inst(fa, *v);
  if (i == NULL || (mir_key(i) != MOP_IAddChk && mir_key(i) != MOP_ISubChk)) return false;
  int64_t k0 = 0, k1 = 0;
  const bool c0 = rg_constant(fa, i->args[0], &k0), c1 = rg_constant(fa, i->args[1], &k1);
  if (c0 == c1) return false;
  MirValue p = c1 ? i->args[0] : i->args[1];
  RgWide plo = *lo + k1, phi = *hi + k1;
  if (mir_key(i) == MOP_IAddChk) { plo = *lo - (c1 ? k1 : k0); phi = *hi - (c1 ? k1 : k0); }
  else if (!c1) { plo = (RgWide)k0 - *hi; phi = (RgWide)k0 - *lo; }
  rg_env_narrow(env, p, plo, phi);
  *v = p; *lo = plo; *hi = phi;
  return true;
}

static void rg_narrow_back(const RgFa *fa, RgEnv *env, MirValue v, RgWide lo, RgWide hi) {
  rg_env_narrow(env, v, lo, hi);
  for (int step = 0; step < 3 && rg_narrow_step(fa, &v, &lo, &hi, env); step++) {}
}

static void rg_refine_ne(const RgFa *fa, RgEnv *env, MirValue a, RgItv ia, RgItv ib) {
  if (!rg_is_point(ib)) return;
  if (ia.lo == ib.lo) rg_narrow_back(fa, env, a, (RgWide)ia.lo + 1, INT64_MAX);
  else if (ia.hi == ib.lo) rg_narrow_back(fa, env, a, INT64_MIN, (RgWide)ia.hi - 1);
}

/* Both sides below 2^63 make the unsigned order the signed order. */
static MirCc rg_signed_cc(MirCc cc, RgItv ia, RgItv ib) {
  if (cc < MCC_ULT || ia.lo < 0 || ib.lo < 0) return cc;
  return cc == MCC_ULT ? MCC_LT : cc == MCC_ULE ? MCC_LE : cc == MCC_UGT ? MCC_GT : MCC_GE;
}

static void rg_refine_cmp(RgFa *fa, MirCc cc, MirValue a, MirValue b, RgEnv *env) {
  RgItv ia, ib;
  if (!rg_get(fa, a, env, &ia) || !rg_get(fa, b, env, &ib)) return;
  cc = rg_signed_cc(cc, ia, ib);
  if (cc >= MCC_ULT) {
    const bool flip = cc == MCC_UGT || cc == MCC_UGE;
    rg_env_add_rel(env, flip ? b : a, flip ? a : b, cc == MCC_ULT || cc == MCC_UGT, true);
    if (cc == MCC_ULT && ib.lo >= 0) rg_env_narrow(env, a, 0, (RgWide)ib.hi - 1);
    else if (cc == MCC_ULE && ib.lo >= 0) rg_env_narrow(env, a, 0, ib.hi);
    else if (cc == MCC_UGT && ia.lo >= 0) rg_env_narrow(env, b, 0, (RgWide)ia.hi - 1);
    else if (cc == MCC_UGE && ia.lo >= 0) rg_env_narrow(env, b, 0, ia.hi);
    return;
  }
  if (cc == MCC_GT || cc == MCC_GE) {
    MirValue t = a; a = b; b = t;
    RgItv it = ia; ia = ib; ib = it;
    cc = cc == MCC_GT ? MCC_LT : MCC_LE;
  }
  if (cc == MCC_LT || cc == MCC_LE) {
    const RgWide adj = cc == MCC_LT ? 1 : 0;
    rg_narrow_back(fa, env, a, INT64_MIN, (RgWide)ib.hi - adj);
    rg_narrow_back(fa, env, b, (RgWide)ia.lo + adj, INT64_MAX);
    rg_env_add_rel(env, a, b, cc == MCC_LT, false);
  } else if (cc == MCC_EQ) {
    rg_narrow_back(fa, env, a, ib.lo, ib.hi);
    rg_narrow_back(fa, env, b, ia.lo, ia.hi);
    rg_env_add_rel(env, a, b, false, false);
    rg_env_add_rel(env, b, a, false, false);
  } else if (cc == MCC_NE) {
    rg_refine_ne(fa, env, a, ia, ib);
    rg_refine_ne(fa, env, b, ib, ia);
  }
}

void rg_refine_cond(RgFa *fa, MirValue cond, bool truth, RgEnv *env) {
  if (rg_refine_param(fa, cond, truth, env)) return;
  const MirInst *inst = rg_def_inst(fa, cond);
  if (inst == NULL) return;
  if (inst->op == MOP_ICmp && inst->imm.tag == MI_CC) {
    MirCc cc = (MirCc)inst->imm.a;
    RgItv ia, ib;
    if (rg_get(fa, inst->args[0], env, &ia) && rg_get(fa, inst->args[1], env, &ib)) {
      cc = rg_signed_cc(cc, ia, ib);
    }
    int64_t k = 0;
    if (cc < MCC_ULT && rg_constant(fa, inst->args[1], &k)) {
      rg_refine_select(fa, inst->args[0], cc, k, truth, env, 4);
    }
    rg_refine_cmp(fa, truth ? cc : mir_cc_negated(cc), inst->args[0], inst->args[1], env);
  } else if (inst->op == MOP_Select) {
    bool bx = false, by = false;
    const bool hx = rg_bconst(fa, inst->args[1], &bx), hy = rg_bconst(fa, inst->args[2], &by);
    if ((hx && bx != truth) || (hy && by != truth)) {
      const bool take_x = !(hx && bx != truth);
      rg_refine_cond(fa, inst->args[0], take_x, env);
      rg_refine_cond(fa, inst->args[take_x ? 1 : 2], truth, env);
    }
  } else if (inst->op == MOP_Not) {
    rg_refine_cond(fa, inst->args[0], !truth, env);
  } else if ((mir_key(inst) == MOP_And && truth) || (mir_key(inst) == MOP_Or && !truth)) {
    rg_refine_cond(fa, inst->args[0], truth, env);
    rg_refine_cond(fa, inst->args[1], truth, env);
  }
}

/* ---- edits ---- */

typedef struct RgSite {
  RgFa *fa;
  RgEdits *out;
  uint32_t bi, ii;
  const MirInst *inst;
  const RgEnv *env;
} RgSite;

static void rg_push_edit(RgFa *fa, RgEdits *out, RgEdit e) {
  OPT_PUSH(&fa->arena, out->v, out->n, out->cap, RgEdit, e);
}

static void rg_edit_op(const RgSite *s, MirOp op) {
  rg_push_edit(s->fa, s->out, (RgEdit){.kind = RG_EDIT_OP, .op = (uint8_t)op, .block = s->bi, .index = s->ii});
}

/* Whether an unsigned compare on the path showed `lo <= hi` (the two sides may be equal constants). */
static bool rg_unsigned_le(const RgFa *fa, MirValue lo, MirValue hi, const RgEnv *env) {
  for (uint32_t i = 0; i < env->nrel; i++) {
    const RgRel *r = &env->rel[i];
    int64_t k = 0, l = 0;
    const bool a_ok = r->a == lo || (rg_constant(fa, r->a, &k) && rg_constant(fa, lo, &l) && k == l);
    const bool b_ok = r->b == hi || (rg_constant(fa, r->b, &k) && rg_constant(fa, hi, &l) && k == l);
    if (r->uns && a_ok && b_ok) return true;
  }
  return false;
}

static void rg_edit_arith(const RgSite *s, bool is_signed) {
  RgItv x, y;
  if (mir_key(s->inst) == MOP_USubChk && rg_unsigned_le(s->fa, s->inst->args[1], s->inst->args[0], s->env)) {
    rg_edit_op(s, MOP_ISub);
    return;
  }
  if (!rg_get(s->fa, s->inst->args[0], s->env, &x) || !rg_get(s->fa, s->inst->args[1], s->env, &y)) return;
  if (!is_signed && (x.lo < 0 || y.lo < 0)) return;
  RgWide lo, hi;
  const MirOp raw = mir_key(s->inst);
  rg_sum_range(raw, x, y, &lo, &hi);
  const bool safe = raw == MOP_USubChk ? x.lo >= y.hi
                    : (rg_fits(lo, hi) || (is_signed && rg_flat_index_fits(s->fa, s->inst, s->bi, s->ii, s->env)));
  if (!safe) return;
  MirOp op = MOP_IMul;
  if (raw == MOP_IAddChk || raw == MOP_UAddChk) op = MOP_IAdd;
  else if (raw == MOP_ISubChk || raw == MOP_USubChk) op = MOP_ISub;
  rg_edit_op(s, op);
}

static void rg_edit_inst(const RgSite *s) {
  RgItv x, y;
  int64_t n = 0;
  switch (mir_key(s->inst)) {
  case MOP_Leaf:
    if (mir_word_is(s->inst, MWD_LEN) && rg_list_length(s->fa, s->inst->args[0], &n)) {
      rg_push_edit(s->fa, s->out, (RgEdit){.kind = RG_EDIT_INT, .block = s->bi, .index = s->ii, .value = n});
    }
    break;
  case MOP_IAddChk: case MOP_ISubChk: case MOP_IMulChk: rg_edit_arith(s, true); break;
  case MOP_UAddChk: case MOP_USubChk: case MOP_UMulChk: rg_edit_arith(s, false); break;
  case MOP_SDivChk: case MOP_SRemChk:
    if (rg_get(s->fa, s->inst->args[0], s->env, &x) && rg_get(s->fa, s->inst->args[1], s->env, &y) &&
        (y.lo > 0 || y.hi < 0) && (!(y.lo <= -1 && -1 <= y.hi) || x.lo > INT64_MIN)) {
      rg_edit_op(s, mir_key(s->inst) == MOP_SDivChk ? MOP_SDiv : MOP_SRem);
    }
    break;
  case MOP_BoundsChk: {
    const MirInst *len = rg_def_inst(s->fa, s->inst->args[1]);
    if (len != NULL && mir_word_is(len, MWD_LEN) && rg_get(s->fa, s->inst->args[0], s->env, &x) &&
        rg_index_in_bounds(s->fa, s->inst->args[0], len->args[0], s->bi, s->ii, s->env)) {
      rg_edit_op(s, MOP_Conv);
      /* The fault site that tests the proven check can no longer fire. */
      const MirBlockData *blk = &s->fa->f->blocks.ptr[s->bi];
      for (uint32_t k = s->ii + 1; k < blk->insts.len; k++) {
        const MirInst *site = &blk->insts.ptr[k];
        if (site->op == MOP_FaultSite && site->args[0] == s->inst->res) {
          rg_push_edit(s->fa, s->out, (RgEdit){.kind = RG_EDIT_BOOL, .op = 0, .block = s->bi, .index = k});
        }
      }
    }
    break;
  }
  case MOP_ICmp:
    if (s->inst->res != MIR_NONE && s->fa->has_base[s->inst->res] && rg_is_point(s->fa->base[s->inst->res])) {
      rg_push_edit(s->fa, s->out, (RgEdit){.kind = RG_EDIT_BOOL, .op = s->fa->base[s->inst->res].lo != 0,
                                           .block = s->bi, .index = s->ii});
    }
    break;
  default: break;
  }
}

static bool rg_fold_term(RgFa *fa, const MirTerm *t, const RgEnv *env, MirTerm *out) {
  RgItv v;
  if (t->kind == MT_CONDBR && rg_get(fa, t->value, env, &v) && rg_is_point(v)) {
    *out = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = v.lo != 0 ? t->a : t->b};
    return true;
  }
  if (t->kind != MT_SWITCH || !rg_get(fa, t->value, env, &v)) return false;
  if (rg_is_point(v)) {
    const MirTarget *hit = &t->b;
    for (uint32_t k = 0; k < t->ncases; k++) {
      if (t->cases[k].value == v.lo) { hit = &t->cases[k].target; break; }
    }
    *out = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = *hit};
    return true;
  }
  MirCase *kept = RG_ZNEW(&fa->arena, MirCase, t->ncases + 1);
  uint32_t n = 0;
  for (uint32_t k = 0; k < t->ncases; k++) {
    if (v.lo <= t->cases[k].value && t->cases[k].value <= v.hi) kept[n++] = t->cases[k];
  }
  if (n == t->ncases) return false;
  *out = n == 0 ? (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = t->b} : *t;
  if (n != 0) { out->cases = kept; out->ncases = n; }
  return true;
}

void rg_collect_edits(RgFa *fa, RgEdits *out) {
  for (uint32_t r = 0; r < fa->nrpo; r++) {
    const uint32_t bi = fa->rpo[r];
    const MirBlockData *blk = &fa->f->blocks.ptr[bi];
    const RgEnv *env = &fa->envs[bi];
    for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
      rg_tmp_reset(fa);
      const RgSite site = {fa, out, bi, ii, &blk->insts.ptr[ii], env};
      rg_edit_inst(&site);
    }
    rg_tmp_reset(fa);
    MirTerm folded;
    if (rg_fold_term(fa, &blk->term, env, &folded)) {
      rg_push_edit(fa, out, (RgEdit){.kind = RG_EDIT_TERM, .block = bi, .term = folded});
    }
  }
  rg_tmp_reset(fa);
}
