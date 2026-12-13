/* Range analysis, transfer/refinement, and check elimination. */
#include "base/sort.h"
#include "compiler/opt/opt_internal.h"

enum {
  RG_COUNTER_STEP_MAX = 1 << 16,
  RG_WIDEN_AFTER = 3,
  RG_MAX_ROUNDS = 60,
  RG_NARROW_ROUNDS = 3,
  RGE_LEN_MAX_SHIFT = 47, /* no address space holds more list elements than 2^47 */
};
#define RG_COUNTER_INIT_MAX ((int64_t)1 << 40)
#define RG_WIDEN_LIMIT ((int64_t)1 << 56)

static bool rg_const(const RgFa *fa, MirValue v, int64_t *out) { return v < fa->nv && opt_is_ic(fa->def_inst, v, out); }
static bool rg_bconst(const RgFa *fa, MirValue v, bool *out) { return v < fa->nv && opt_is_bc(fa->def_inst, v, out); }
static RgItv rg_type_top(MirTy ty) { return ty == MIR_BOOL ? RG_BOOL : RG_TOP; }
static bool rg_is_exact(const MirFunc *f, MirValue v) { return (v >> 6) < f->nexact && ((f->exact[v >> 6] >> (v & 63)) & 1) != 0; }
static RgItv rg_wrapped(bool exact, RgWide lo, RgWide hi) { return exact ? rg_clamp(lo, hi) : rg_exact_itv(lo, hi); }
static uint64_t rg_abs_u64(int64_t v) { return v < 0 ? 0 - (uint64_t)v : (uint64_t)v; }

void rg_corners(RgArith op, RgItv x, RgItv y, RgWide *lo, RgWide *hi) {
  const RgWide xs[2] = {x.lo, x.hi}, ys[2] = {y.lo, y.hi};
  RgWide mn = 0, mx = 0;
  for (int k = 0; k < 4; k++) {
    const RgWide r = op == RG_MUL ? xs[k >> 1] * ys[k & 1] : xs[k >> 1] / ys[k & 1];
    if (k == 0 || r < mn) mn = r;
    if (k == 0 || r > mx) mx = r;
  }
  *lo = mn; *hi = mx;
}

/* ---- environments & value queries ---- */

static uint32_t rg_env_find(const RgEnv *e, MirValue v) {
  uint32_t lo = 0, hi = e->nent;
  while (lo < hi) { const uint32_t mid = lo + (hi - lo) / 2; if (e->ent[mid].v < v) lo = mid + 1; else hi = mid; }
  return lo;
}

void rg_env_narrow(RgEnv *e, MirValue v, RgWide lo, RgWide hi) {
  const RgItv fresh = rg_clamp(lo, hi);
  const uint32_t at = rg_env_find(e, v);
  RgItv met;
  if (at < e->nent && e->ent[at].v == v) { e->ent[at].itv = rg_meet(e->ent[at].itv, fresh, &met) ? met : fresh; return; }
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

bool rg_get(const RgFa *fa, MirValue v, const RgEnv *env, RgItv *out) {
  if (!fa->has_base[v]) return false;
  RgItv b = fa->base[v];
  if (env->nent != 0) {
    const uint32_t at = rg_env_find(env, v);
    RgItv met;
    if (at < env->nent && env->ent[at].v == v && rg_meet(b, env->ent[at].itv, &met)) b = met;
  }
  *out = fa->f->values.ptr[v] == MIR_UINT64 && b.lo < 0 ? RG_TOP : b;
  return true;
}

bool rg_list_length(const RgFa *fa, MirValue v, int64_t *out) {
  const MirInst *d = rg_def_inst(fa, fa->lengths[v]);
  if (d == NULL) return false;
  if (d->op == MOP_ListLit) { *out = d->nargs; return true; }
  if (d->op == MOP_ConstView && d->imm.tag == MI_INT) { *out = fa->m->list_consts.ptr[d->imm.i].count; return true; }
  if (d->op == MOP_ListNew) { *out = 0; return true; }
  return false;
}

/* ---- transfer function ---- */

static void rg_sum_range(MirOp op, RgItv x, RgItv y, RgWide *lo, RgWide *hi) {
  if (op == MOP_IAdd || op == MOP_IAddChk || op == MOP_UAddChk) { *lo = (RgWide)x.lo + y.lo; *hi = (RgWide)x.hi + y.hi; }
  else if (op == MOP_ISub || op == MOP_ISubChk) { *lo = (RgWide)x.lo - y.hi; *hi = (RgWide)x.hi - y.lo; }
  else rg_corners(RG_MUL, x, y, lo, hi);
}

static bool rg_eval_arith(const RgFa *fa, const MirInst *inst, const RgEnv *env, bool uns, RgItv *out) {
  RgItv x, y;
  if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y)) return false;
  const MirOp op = mir_key(inst);
  if (uns) {
    if (op == MOP_USubChk && x.lo >= 0) {
      const RgWide lo = y.lo >= 0 ? (RgWide)x.lo - y.hi : 0;
      *out = (RgItv){(int64_t)(lo > 0 ? lo : 0), x.hi};
      return true;
    }
    if (x.lo < 0 || y.lo < 0) { *out = RG_TOP; return true; }
  }
  RgWide lo, hi;
  rg_sum_range(op, x, y, &lo, &hi);
  const bool checked = op == MOP_IAddChk || op == MOP_ISubChk || op == MOP_IMulChk;
  *out = uns ? rg_exact_itv(lo, hi) : rg_wrapped(checked || rg_is_exact(fa->f, inst->res), lo, hi);
  return true;
}

static bool rg_eval_div(const RgFa *fa, const MirInst *inst, const RgEnv *env, bool uns, RgItv *out) {
  RgItv x, y;
  *out = RG_TOP;
  if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y)) return false;
  const MirOp op = mir_key(inst);
  if (uns) {
    if (y.lo < 1) return true;
    if (op == MOP_URemChk) *out = (RgItv){0, x.lo >= 0 && x.hi < y.hi - 1 ? x.hi : y.hi - 1};
    else if (x.lo >= 0) *out = (RgItv){x.lo / y.hi, x.hi / y.lo};
    return true;
  }
  if (op == MOP_SDiv || op == MOP_SDivChk) {
    RgWide lo, hi;
    if (y.lo > 0 || y.hi < 0) { rg_corners(RG_DIV, x, y, &lo, &hi); *out = rg_clamp(lo, hi); }
    return true;
  }
  const RgWide ylo = y.lo < 0 ? -(RgWide)y.lo : y.lo, yhi = y.hi < 0 ? -(RgWide)y.hi : y.hi;
  const RgWide m = ylo > yhi ? ylo : yhi;
  if (m == 0) return true;
  RgWide lo = -(m - 1), hi = m - 1;
  if (x.lo >= 0) { lo = 0; hi = x.hi < hi ? x.hi : hi; }
  else if (x.hi <= 0) { hi = 0; lo = x.lo > lo ? x.lo : lo; }
  *out = rg_clamp(lo, hi);
  return true;
}

static bool rg_eval_bits(const RgFa *fa, const MirInst *inst, const RgEnv *env, bool is_bool, RgItv *out) {
  RgItv x, y = rg_point(0);
  if (!rg_get(fa, inst->args[0], env, &x) || (inst->op != MOP_Not && !rg_get(fa, inst->args[1], env, &y))) return false;
  const MirOp op = mir_key(inst);
  if (is_bool) {
    const bool pts = rg_is_point(x) && rg_is_point(y);
    *out = RG_BOOL;
    if (op == MOP_And) { if (pts) *out = rg_point(x.lo & y.lo); else if (x.hi == 0 || y.hi == 0) *out = rg_point(0); }
    else if (op == MOP_Or) { if (pts) *out = rg_point(x.lo | y.lo); else if (x.lo == 1 || y.lo == 1) *out = rg_point(1); }
    else if (op == MOP_Xor) { if (pts) *out = rg_point(x.lo ^ y.lo); }
    else if (rg_is_point(x)) *out = rg_point(1 - x.lo);
    return true;
  }
  *out = RG_TOP;
  if (op == MOP_And) {
    if (x.lo >= 0 && y.lo >= 0) *out = (RgItv){0, x.hi < y.hi ? x.hi : y.hi};
    else if (x.lo >= 0) *out = (RgItv){0, x.hi};
    else if (y.lo >= 0) *out = (RgItv){0, y.hi};
  } else if (x.lo >= 0 && y.lo >= 0) {
    const uint64_t m = (uint64_t)(x.hi > y.hi ? x.hi : y.hi);
    *out = (RgItv){0, m == 0 ? 0 : (int64_t)(UINT64_MAX >> __builtin_clzll(m))};
  }
  return true;
}

static bool rg_decide(const RgFa *fa, MirCc cc, MirValue a, MirValue b, RgItv x, RgItv y, const RgEnv *env, bool *res) {
  bool lt, le, gt, ge;
  rg_rel_known(fa, a, b, env, &lt, &le);
  rg_rel_known(fa, b, a, env, &gt, &ge);
  const bool ilt = x.hi < y.lo, ile = x.hi <= y.lo, igt = x.lo > y.hi, ige = x.lo >= y.hi;
  const bool eq = (rg_is_point(x) && rg_is_point(y) && x.lo == y.lo) || rg_same_value(fa, a, b);
  const bool ne = ilt || igt || lt || gt;
  switch (cc) {
  case MCC_LT: *res = ilt || lt; return *res || ige || ge;
  case MCC_LE: *res = ile || le; return *res || igt || gt;
  case MCC_GT: *res = igt || gt; return *res || ile || le;
  case MCC_GE: *res = ige || ge; return *res || ilt || lt;
  case MCC_EQ: *res = eq; return eq || ne;
  case MCC_NE: *res = ne; return ne || eq;
  default: return false;
  }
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

static bool rg_eval(const RgFa *fa, const MirInst *inst, const RgEnv *env, RgItv *out) {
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
    return rg_eval_arith(fa, inst, env, false, out);
  case MOP_UAddChk: case MOP_USubChk: case MOP_UMulChk:
    return rg_eval_arith(fa, inst, env, true, out);
  case MOP_SDiv: case MOP_SDivChk: case MOP_SRem: case MOP_SRemChk:
    return rg_eval_div(fa, inst, env, false, out);
  case MOP_UDivChk: case MOP_URemChk:
    return rg_eval_div(fa, inst, env, true, out);
  case MOP_And: case MOP_Or: case MOP_Xor: case MOP_Not:
    return rg_eval_bits(fa, inst, env, ty == MIR_BOOL, out);
  case MOP_Shift:
    if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y)) return false;
    *out = RG_TOP;
    if (inst->imm.a == MSH_SHL && rg_is_point(y) && y.lo >= 0 && y.lo < 63) {
      const RgWide sc = (RgWide)1 << y.lo;
      *out = rg_wrapped(rg_is_exact(fa->f, inst->res), (RgWide)x.lo * sc, (RgWide)x.hi * sc);
    } else if (inst->imm.a == MSH_SSHR && rg_is_point(y) && y.lo >= 0 && y.lo < 64) {
      *out = (RgItv){x.lo >> y.lo, x.hi >> y.lo};
    }
    return true;
  case MOP_ICmp: {
    if (inst->imm.tag != MI_CC || !rg_tracked(fa->f->values.ptr[inst->args[0]]) || !rg_tracked(fa->f->values.ptr[inst->args[1]])) {
      *out = top; return true;
    }
    if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y)) return false;
    bool holds = false;
    *out = rg_decide(fa, (MirCc)inst->imm.a, inst->args[0], inst->args[1], x, y, env, &holds) ? rg_point(holds ? 1 : 0) : RG_BOOL;
    return true;
  }
  case MOP_Cast: *out = inst->imm.a == MCA_B2I ? (RgItv){0, 255} : top; return true;
  case MOP_Select:
    if (!rg_get(fa, inst->args[0], env, &c) || !rg_get(fa, inst->args[1], env, &x) || !rg_get(fa, inst->args[2], env, &y)) return false;
    *out = rg_is_point(c) ? (c.lo != 0 ? x : y) : rg_join(x, y);
    return true;
  case MOP_Leaf:
    *out = !mir_word_is(inst, MWD_LEN) ? top : rg_list_length(fa, inst->args[0], &n) ? rg_point(n) : len;
    return true;
  case MOP_StrBytes: *out = len; return true;
  case MOP_Conv:
    *out = ty == MIR_INT && rg_int_range(fa->m, fa->f->values.ptr[inst->args[0]], &r) ? r : top;
    if (rg_tracked(fa->f->values.ptr[inst->args[0]]) && rg_get(fa, inst->args[0], env, &c) && c.lo >= 0) *out = c;
    return true;
  case MOP_ClosureCap:
    *out = top;
    if (fa->f->entry != NULL && inst->imm.tag == MI_IDX && fa->f->nparams + inst->imm.a < fa->f->nentry) {
      const uint32_t slot = fa->f->nparams + inst->imm.a;
      *out = (RgItv){fa->f->entry[2 * slot], fa->f->entry[2 * slot + 1]};
    }
    return true;
  case MOP_AltTag: {
    const MirTyData *d = mir_ty_data(fa->m, fa->f->values.ptr[inst->args[0]]);
    const int64_t nc = d->kind == MK_ALT ? (int64_t)fa->m->alts.ptr[d->id].ncases - 1 : -1;
    *out = d->kind == MK_ALT ? (RgItv){0, nc > 0 ? nc : 0} : top;
    return true;
  }
  default: *out = top; return true;
  }
}

/* ---- pruning & branch refinement ---- */

static bool rg_prune_live(const RgFa *fa, MirValue v, uint32_t pos) { return fa->last_read[rg_class(fa, v)] >= pos; }

static bool rg_prune_reach(const RgFa *fa, MirValue v, uint32_t pos) {
  if (rg_prune_live(fa, v, pos)) return true;
  const MirInst *d = rg_def_inst(fa, v);
  int64_t c = 0;
  return d != NULL && (mir_key(d) == MOP_IAdd || mir_key(d) == MOP_IAddChk || mir_key(d) == MOP_ISub || mir_key(d) == MOP_ISubChk) &&
         rg_const(fa, d->args[1], &c) && rg_prune_live(fa, d->args[0], pos);
}

static bool rg_has_u32(const uint32_t *v, uint32_t n, uint32_t x) {
  uint32_t lo = 0, hi = n;
  while (lo < hi) { const uint32_t m = lo + (hi - lo) / 2; if (v[m] == x) return true; if (v[m] < x) lo = m + 1; else hi = m; }
  return false;
}

static void rg_prune(RgFa *fa, RgEnv *env, uint32_t bi) {
  if (env->nent == 0 && env->nrel == 0) return;
  const uint32_t pos = fa->rpo_pos[bi];
  uint32_t kept = 0;
  for (uint32_t i = 0; i < env->nent; i++) if (rg_prune_live(fa, env->ent[i].v, pos)) env->ent[kept++] = env->ent[i];
  env->nent = kept;
  if (env->nrel == 0) return;
  uint32_t *starts = RG_NEW(rg_tmp(fa), uint32_t, (size_t)env->nrel + 1), nstarts = 0;
  for (uint32_t i = 0; i < env->nrel; i++) if (rg_prune_reach(fa, env->rel[i].b, pos)) starts[nstarts++] = rg_class(fa, env->rel[i].a);
  ms_sort((uint8_t *)starts, nstarts, sizeof *starts, opt_cmp_u32, NULL);
  kept = 0;
  for (uint32_t i = 0; i < env->nrel; i++) {
    const RgRel *r = &env->rel[i];
    if (rg_prune_reach(fa, r->b, pos) || (rg_prune_live(fa, r->a, pos) && rg_has_u32(starts, nstarts, rg_class(fa, r->b)))) {
      env->rel[kept++] = *r;
    }
  }
  env->nrel = kept;
}

static void rg_refine_cond(RgFa *fa, MirValue cond, bool truth, RgEnv *env);

static void rg_apply_edge(RgFa *fa, RgEnv *env, uint32_t p, const RgEdge *e) {
  const MirTerm *t = &fa->f->blocks.ptr[p].term;
  if (t->kind == MT_CONDBR && (e->kind == RG_THEN || e->kind == RG_ELSE)) rg_refine_cond(fa, t->value, e->kind == RG_THEN, env);
  else if (t->kind == MT_SWITCH && e->kind == RG_CASE && fa->f->values.ptr[t->value] == MIR_INT) rg_env_narrow(env, t->value, e->key, e->key);
}

RgEnv rg_edge_env(RgFa *fa, MsArena *arena, const RgEdge *e) {
  RgEnv env = rg_env_clone(arena, &fa->envs[e->pred]);
  rg_apply_edge(fa, &env, e->pred, e);
  return env;
}

static void rg_build_env(RgFa *fa, uint32_t bi, RgEnv *out) {
  MsArena *arena = &fa->gen[fa->round & 1];
  if (bi == 0) { *out = (RgEnv){.arena = arena}; return; }
  const RgEnv *parent = &fa->envs[fa->idom[bi]];
  if (parent->nent == 0 && parent->nrel == 0) *out = (RgEnv){.arena = arena};
  else { *out = rg_env_clone(arena, parent); rg_prune(fa, out, bi); }
  const RgEdge *edge = NULL;
  if (fa->in_start[bi + 1] - fa->in_start[bi] == 1) edge = &fa->in[fa->in_start[bi]];
  else {
    for (uint32_t k = fa->in_start[bi]; k < fa->in_start[bi + 1]; k++) {
      if (mir_tree_dominates(&fa->dom, bi, fa->in[k].pred)) continue;
      if (edge != NULL) { edge = NULL; break; }
      edge = &fa->in[k];
    }
  }
  if (edge != NULL) rg_apply_edge(fa, out, edge->pred, edge);
}

static bool rg_refine_param(RgFa *fa, MirValue cond, bool truth, RgEnv *env) {
  if (fa->param_blk[cond] == MIR_NONE) return false;
  const uint32_t bi = fa->param_blk[cond], pi = fa->param_idx[cond];
  if (fa->in_start[bi] == fa->in_start[bi + 1]) return true;
  const RgEdge *viable = NULL;
  uint32_t nviable = 0;
  for (uint32_t k = fa->in_start[bi]; k < fa->in_start[bi + 1]; k++) {
    if (fa->rpo_pos[fa->in[k].pred] >= fa->rpo_pos[bi]) return true;
    bool b = false;
    if (!rg_bconst(fa, fa->in[k].args[pi], &b) || b == truth) { viable = viable != NULL ? viable : &fa->in[k]; nviable++; }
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
  if (rg_const(fa, v, &c)) return mir_cc_holds(cc, c, k) == truth;
  const MirInst *d = rg_def_inst(fa, v);
  return d == NULL || d->op != MOP_Select || depth == 0 ||
         rg_arm_can(fa, d->args[1], cc, k, truth, depth - 1) || rg_arm_can(fa, d->args[2], cc, k, truth, depth - 1);
}

static void rg_refine_select(RgFa *fa, MirValue v, MirCc cc, int64_t k, bool truth, RgEnv *env, uint32_t depth) {
  const MirInst *d = rg_def_inst(fa, v);
  if (d == NULL || d->op != MOP_Select || depth == 0) return;
  const bool cx = rg_arm_can(fa, d->args[1], cc, k, truth, 3), cy = rg_arm_can(fa, d->args[2], cc, k, truth, 3);
  if (cx != cy) {
    rg_refine_cond(fa, d->args[0], cx, env);
    rg_refine_select(fa, cx ? d->args[1] : d->args[2], cc, k, truth, env, depth - 1);
  }
}

static void rg_narrow_back(const RgFa *fa, RgEnv *env, MirValue v, RgWide lo, RgWide hi) {
  rg_env_narrow(env, v, lo, hi);
  for (int step = 0; step < 3; step++) {
    const MirInst *i = rg_def_inst(fa, v);
    int64_t k0 = 0, k1 = 0;
    if (i == NULL || (mir_key(i) != MOP_IAddChk && mir_key(i) != MOP_ISubChk)) break;
    const bool c0 = rg_const(fa, i->args[0], &k0), c1 = rg_const(fa, i->args[1], &k1);
    if (c0 == c1) break;
    const MirValue p = c1 ? i->args[0] : i->args[1];
    RgWide plo = lo + k1, phi = hi + k1;
    if (mir_key(i) == MOP_IAddChk) { plo = lo - (c1 ? k1 : k0); phi = hi - (c1 ? k1 : k0); }
    else if (!c1) { plo = (RgWide)k0 - hi; phi = (RgWide)k0 - lo; }
    rg_env_narrow(env, p, plo, phi);
    v = p; lo = plo; hi = phi;
  }
}

static void rg_refine_ne(const RgFa *fa, RgEnv *env, MirValue a, RgItv ia, RgItv ib) {
  if (!rg_is_point(ib)) return;
  if (ia.lo == ib.lo) rg_narrow_back(fa, env, a, (RgWide)ia.lo + 1, INT64_MAX);
  else if (ia.hi == ib.lo) rg_narrow_back(fa, env, a, INT64_MIN, (RgWide)ia.hi - 1);
}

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
    const MirValue t = a; a = b; b = t;
    const RgItv it = ia; ia = ib; ib = it;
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

static void rg_refine_cond(RgFa *fa, MirValue cond, bool truth, RgEnv *env) {
  if (rg_refine_param(fa, cond, truth, env)) return;
  const MirInst *inst = rg_def_inst(fa, cond);
  if (inst == NULL) return;
  if (inst->op == MOP_ICmp && inst->imm.tag == MI_CC) {
    MirCc cc = (MirCc)inst->imm.a;
    RgItv ia, ib;
    if (rg_get(fa, inst->args[0], env, &ia) && rg_get(fa, inst->args[1], env, &ib)) cc = rg_signed_cc(cc, ia, ib);
    int64_t k = 0;
    if (cc < MCC_ULT && rg_const(fa, inst->args[1], &k)) rg_refine_select(fa, inst->args[0], cc, k, truth, env, 4);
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

/* ---- setup & fixpoint ---- */

static void rg_visit_edge(RgFa *fa, uint32_t bi, uint8_t kind, int64_t key, const MirTarget *t, uint32_t *fill) {
  if (fill == NULL) fa->in_start[t->block + 1]++;
  else fa->in[fill[t->block]++] = (RgEdge){bi, kind, key, t->args, t->nargs};
}

static void rg_for_each_edge(RgFa *fa, uint32_t bi, uint32_t *fill) {
  const MirTerm *t = &fa->f->blocks.ptr[bi].term;
  if (t->kind == MT_BR) rg_visit_edge(fa, bi, RG_PLAIN, 0, &t->a, fill);
  else if (t->kind == MT_CONDBR) { rg_visit_edge(fa, bi, RG_THEN, 0, &t->a, fill); rg_visit_edge(fa, bi, RG_ELSE, 0, &t->b, fill); }
  else if (t->kind == MT_SWITCH) {
    for (uint32_t k = 0; k < t->ncases; k++) rg_visit_edge(fa, bi, RG_CASE, t->cases[k].value, &t->cases[k].target, fill);
    rg_visit_edge(fa, bi, RG_DEFAULT, 0, &t->b, fill);
  }
}

static bool rg_rcl_paired(const RgFa *fa, uint32_t bi, uint32_t li, uint32_t ci) {
  const MirValue l = fa->f->blocks.ptr[bi].params.ptr[li].value, c = fa->f->blocks.ptr[bi].params.ptr[ci].value;
  for (uint32_t e = fa->in_start[bi]; e < fa->in_start[bi + 1]; e++) {
    const MirInst *dl = rg_def_inst(fa, fa->in[e].args[li]), *dc = rg_def_inst(fa, fa->in[e].args[ci]);
    const bool fresh = dl != NULL && (dl->op == MOP_ListNew || (dl->op == MOP_ListLit && dl->nargs == 0)) &&
                       opt_is_ic_eq(fa->def_inst, fa->in[e].args[ci], 0);
    const bool step = dl != NULL && dl->op == MOP_ListPush && dl->args[0] == l && dc != NULL &&
                      (mir_key(dc) == MOP_IAdd || mir_key(dc) == MOP_IAddChk) && dc->args[0] == c &&
                      opt_is_ic_eq(fa->def_inst, dc->args[1], 1);
    if (!fresh && !step) return false;
  }
  return true;
}

static void rg_note_read(RgFa *fa, MirValue v, uint32_t pos) {
  uint32_t *slot = &fa->last_read[rg_class(fa, v)];
  if (*slot < pos) *slot = pos;
}

void rg_fa_init(RgFa *fa, const MirModule *m, const MirFunc *f) {
  *fa = (RgFa){.m = m, .f = f, .nv = (uint32_t)f->values.len, .nb = (uint32_t)f->blocks.len};
  fa->lengths = rg_length_origins(&fa->arena, m, f);
  opt_defs(&fa->arena, f, &fa->def_inst, &fa->def_blk);
  fa->param_blk = opt_new_u32_none(&fa->arena, (size_t)fa->nv + 1);
  fa->param_idx = RG_NEW(&fa->arena, uint32_t, (size_t)fa->nv + 1);
  fa->lenof = opt_new_u32_none(&fa->arena, (size_t)fa->nv + 1);
  fa->sq_head = opt_new_u32_none(&fa->arena, (size_t)fa->nv + 1);
  fa->acc_head = opt_new_u32_none(&fa->arena, (size_t)fa->nv + 1);
  for (uint32_t bi = 0; bi < fa->nb; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *i = &b->insts.ptr[ii];
      if (i->res != MIR_NONE && mir_word_is(i, MWD_LEN)) fa->lenof[i->res] = fa->lengths[i->args[0]];
      if (i->res != MIR_NONE && i->op == MOP_Conv && i->nargs == 1 && rg_tracked(f->values.ptr[i->res]) &&
          rg_tracked(f->values.ptr[i->args[0]])) fa->lenof[i->res] = fa->lenof[i->args[0]];
      if (mir_key(i) == MOP_IMulChk && i->args[0] == i->args[1]) {
        const RgSquare sq = {bi, ii, fa->sq_head[i->args[0]]};
        fa->sq_head[i->args[0]] = fa->nsq;
        OPT_PUSH(&fa->arena, fa->squares, fa->nsq, fa->csq, RgSquare, sq);
      }
      const MirInst *len = i->op == MOP_BoundsChk && i->nargs == 2 ? rg_def_inst(fa, i->args[1]) : NULL;
      if (len != NULL && mir_word_is(len, MWD_LEN) && fa->lengths[len->args[0]] != MIR_NONE) {
        const RgAccess acc = {bi, ii, fa->acc_head[i->args[0]], fa->lengths[len->args[0]]};
        fa->acc_head[i->args[0]] = fa->nacc;
        OPT_PUSH(&fa->arena, fa->accesses, fa->nacc, fa->cacc, RgAccess, acc);
      }
      if ((i->op == MOP_ListGetU || i->op == MOP_ListSetU || i->op == MOP_ListAddrU) && i->nargs >= 2 && fa->lengths[i->args[0]] != MIR_NONE) {
        const RgAccess acc = {bi, ii, fa->acc_head[i->args[1]], fa->lengths[i->args[0]]};
        fa->acc_head[i->args[1]] = fa->nacc;
        OPT_PUSH(&fa->arena, fa->accesses, fa->nacc, fa->cacc, RgAccess, acc);
      }
    }
    for (uint32_t pi = 0; bi != 0 && pi < b->params.len; pi++) {
      fa->param_blk[b->params.ptr[pi].value] = bi;
      fa->param_idx[b->params.ptr[pi].value] = pi;
    }
  }
  const OptDom dom = opt_dom_build(&fa->arena, f);
  fa->rpo = dom.order; fa->nrpo = dom.reachable; fa->idom = dom.idom;
  fa->dom = mir_dom_tree(&fa->arena, f, fa->rpo, fa->nrpo, fa->idom);
  fa->rpo_pos = RG_ZNEW(&fa->arena, uint32_t, (size_t)fa->nb + 1);
  for (uint32_t r = 0; r < fa->nrpo; r++) fa->rpo_pos[fa->rpo[r]] = r;
  fa->in_start = RG_ZNEW(&fa->arena, uint32_t, (size_t)fa->nb + 2);
  for (uint32_t r = 0; r < fa->nrpo; r++) rg_for_each_edge(fa, fa->rpo[r], NULL);
  uint32_t *fill = opt_csr_prefix(&fa->arena, fa->in_start, fa->nb);
  fa->in = RG_NEW(&fa->arena, RgEdge, (size_t)fa->in_start[fa->nb] + 1);
  for (uint32_t r = 0; r < fa->nrpo; r++) rg_for_each_edge(fa, fa->rpo[r], fill);
  for (uint32_t bi = 1; bi < fa->nb; bi++) {
    if (fa->in_start[bi] == fa->in_start[bi + 1]) continue;
    const MirBlockData *blk = &f->blocks.ptr[bi];
    for (uint32_t li = 0; li < blk->params.len; li++) {
      if (mir_ty_data(m, f->values.ptr[blk->params.ptr[li].value])->kind != MK_LIST) continue;
      for (uint32_t ci = 0; ci < blk->params.len; ci++) {
        const MirValue cv = blk->params.ptr[ci].value;
        if (rg_tracked(f->values.ptr[cv]) && f->values.ptr[cv] != MIR_BOOL && rg_rcl_paired(fa, bi, li, ci)) {
          fa->lenof[cv] = fa->lengths[blk->params.ptr[li].value];
        }
      }
    }
  }
  fa->last_read = RG_ZNEW(&fa->arena, uint32_t, (size_t)fa->nv + 1);
  for (uint32_t r = 0; r < fa->nrpo; r++) {
    const MirBlockData *blk = &f->blocks.ptr[fa->rpo[r]];
    for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
      for (uint32_t k = 0; k < blk->insts.ptr[ii].nargs; k++) rg_note_read(fa, blk->insts.ptr[ii].args[k], r);
    }
    if (opt_term_has_val(&blk->term)) rg_note_read(fa, blk->term.value, r);
    for (uint32_t k = 0; k < mir_term_ntargets(&blk->term); k++) {
      const MirTarget *tg = mir_term_target_const(&blk->term, k);
      for (uint32_t j = 0; j < tg->nargs; j++) rg_note_read(fa, tg->args[j], r);
    }
  }
  fa->base = RG_NEW(&fa->arena, RgItv, (size_t)fa->nv + 1);
  fa->has_base = RG_ZNEW(&fa->arena, uint8_t, (size_t)fa->nv + 1);
  for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) {
    const MirValue v = f->blocks.ptr[0].params.ptr[p].value;
    if (!rg_tracked(f->values.ptr[v])) continue;
    fa->has_base[v] = 1;
    fa->base[v] = f->entry != NULL && p < f->nentry && p < f->nparams
                    ? (RgItv){f->entry[2 * p], f->entry[2 * p + 1]} : rg_type_top(f->values.ptr[v]);
  }
  fa->envs = RG_ZNEW(&fa->arena, RgEnv, (size_t)fa->nb + 1);
  fa->widen = RG_ZNEW(&fa->arena, uint32_t, (size_t)fa->nv + 1);
}

void rg_fa_free(RgFa *fa) {
  ms_arena_free(&fa->arena); ms_arena_free(&fa->gen[0]); ms_arena_free(&fa->gen[1]); ms_arena_free(&fa->tmp);
}

static bool rg_step_itv(const RgFa *fa, MirValue a, MirValue p, const RgEnv *env, RgItv *out) {
  const MirInst *i = rg_def_inst(fa, a);
  if (i == NULL) return false;
  MirValue q = MIR_NONE;
  bool neg = false;
  if ((mir_key(i) == MOP_IAdd || mir_key(i) == MOP_IAddChk || mir_key(i) == MOP_UAddChk) && (i->args[0] == p || i->args[1] == p)) {
    q = i->args[0] == p ? i->args[1] : i->args[0];
  } else if ((mir_key(i) == MOP_ISub || mir_key(i) == MOP_ISubChk || mir_key(i) == MOP_USubChk) && i->args[0] == p) {
    q = i->args[1]; neg = true;
  } else if (i->op == MOP_Select) {
    RgItv rx = rg_point(0), ry = rg_point(0);
    if ((i->args[1] != p && !rg_step_itv(fa, i->args[1], p, NULL, &rx)) ||
        (i->args[2] != p && !rg_step_itv(fa, i->args[2], p, NULL, &ry))) return false;
    if (rx.lo == 0 && ry.lo != 0) { *out = rg_point(ry.lo); return true; }
    if ((ry.lo == 0 || rx.lo == ry.lo) && rx.lo != 0) { *out = rg_point(rx.lo); return true; }
    return false;
  } else return false;
  int64_t k = 0;
  if (rg_const(fa, q, &k)) { if (neg && k == INT64_MIN) return false; *out = rg_point(neg ? -k : k); return true; }
  RgItv r;
  if (env == NULL || !rg_get(fa, q, env, &r)) return false;
  if (!neg) { *out = r; return true; }
  if (r.hi == INT64_MIN || r.lo == INT64_MIN) return false;
  *out = (RgItv){-r.hi, -r.lo};
  return true;
}

static bool rg_param_itv(RgFa *fa, uint32_t bi, uint32_t pi, RgItv *out, bool *counter) {
  const MirValue p = fa->f->blocks.ptr[bi].params.ptr[pi].value;
  RgItv acc = RG_TOP, others = RG_TOP;
  bool has_acc = false, ok = true, has_others = false;
  int ups = 0, downs = 0, mixed = 0;
  for (uint32_t k = fa->in_start[bi]; k < fa->in_start[bi + 1]; k++) {
    const MirValue a = fa->in[k].args[pi];
    RgEnv env = rg_edge_env(fa, rg_tmp(fa), &fa->in[k]);
    RgItv itv, s = RG_TOP;
    const bool has_itv = rg_get(fa, a, &env, &itv);
    if (has_itv) { acc = has_acc ? rg_join(acc, itv) : itv; has_acc = true; }
    if (a == p) continue;
    if (!rg_step_itv(fa, a, p, &env, &s)) {
      if (has_itv && itv.lo >= -RG_COUNTER_INIT_MAX && itv.hi <= RG_COUNTER_INIT_MAX) {
        others = has_others ? rg_join(others, itv) : itv; has_others = true;
      } else ok = false;
    } else if ((s.lo != 0 || s.hi != 0) && rg_abs_u64(s.lo) <= RG_COUNTER_STEP_MAX && rg_abs_u64(s.hi) <= RG_COUNTER_STEP_MAX) {
      if (s.lo >= 0) ups++; else if (s.hi <= 0) downs++; else mixed++;
    } else ok = false;
  }
  if (ok && ups + downs + mixed > 0 && has_others && has_acc) {
    RgItv bound = {others.lo, MIR_COUNTER_LIMIT};
    if (mixed > 0 || (ups > 0 && downs > 0)) bound = (RgItv){INT64_MIN / 2, MIR_COUNTER_LIMIT};
    else if (ups == 0) { bound = (RgItv){INT64_MIN / 2, others.hi}; if (fa->f->values.ptr[p] == MIR_UINT64) bound.lo = 0; }
    RgItv met;
    *out = rg_meet(acc, bound, &met) ? met : bound;
    *counter = true;
    return true;
  }
  *out = acc;
  return has_acc;
}

static bool rg_set_base(RgFa *fa, MirValue v, RgItv next) {
  if (fa->has_base[v] && rg_itv_eq(fa->base[v], next)) return false;
  fa->has_base[v] = 1; fa->base[v] = next;
  return true;
}

static bool rg_fa_pass(RgFa *fa, bool narrow) {
  bool changed = false;
  ms_arena_reset(&fa->gen[fa->round & 1]);
  for (uint32_t r = 0; r < fa->nrpo; r++) {
    const uint32_t bi = fa->rpo[r];
    rg_tmp_reset(fa);
    rg_build_env(fa, bi, &fa->envs[bi]);
    const MirBlockData *blk = &fa->f->blocks.ptr[bi];
    for (uint32_t pi = 0; bi != 0 && pi < blk->params.len; pi++) {
      const MirValue v = blk->params.ptr[pi].value;
      RgItv fresh, next, met;
      bool counter = false;
      rg_tmp_reset(fa);
      if (!rg_tracked(fa->f->values.ptr[v]) || !rg_param_itv(fa, bi, pi, &fresh, &counter)) continue;
      if (!fa->has_base[v]) next = fresh;
      else if (narrow) next = rg_meet(fa->base[v], fresh, &met) ? met : fresh;
      else {
        const RgItv old = fa->base[v], joined = rg_join(old, fresh);
        if (rg_itv_eq(joined, old) || ++fa->widen[v] <= RG_WIDEN_AFTER) next = joined;
        else {
          next = old;
          if (joined.lo < old.lo) next.lo = joined.lo >= -RG_WIDEN_LIMIT ? -RG_WIDEN_LIMIT : INT64_MIN;
          if (joined.hi > old.hi) next.hi = joined.hi <= RG_WIDEN_LIMIT ? RG_WIDEN_LIMIT : INT64_MAX;
          if (fa->f->values.ptr[v] == MIR_UINT64 && !counter && next.hi == INT64_MAX) next.lo = INT64_MIN;
        }
      }
      changed = rg_set_base(fa, v, next) || changed;
    }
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

bool rg_fa_solve(RgFa *fa) {
  bool back = false;
  for (uint32_t r = 0; !back && r < fa->nrpo; r++) {
    for (uint32_t k = fa->in_start[fa->rpo[r]]; k < fa->in_start[fa->rpo[r] + 1]; k++) {
      if (fa->rpo_pos[fa->in[k].pred] >= r) { back = true; break; }
    }
  }
  if (!back) { rg_fa_pass(fa, false); return true; }
  bool converged = false;
  for (int i = 0; i < RG_MAX_ROUNDS && !converged; i++) converged = !rg_fa_pass(fa, false);
  if (!converged) return false;
  bool last = false;
  for (int i = 0; i < RG_NARROW_ROUNDS && (last = rg_fa_pass(fa, true)); i++) {}
  if (last) rg_fa_pass(fa, true);
  return true;
}

/* ---- edit collection & application ---- */

typedef enum RgEditKind { RG_EDIT_OP, RG_EDIT_BOOL, RG_EDIT_INT, RG_EDIT_TERM } RgEditKind;
typedef struct RgEdit { RgEditKind kind; uint8_t op; uint32_t block, index; int64_t value; MirTerm term; } RgEdit;
typedef struct RgEdits { RgEdit *v; uint32_t n, cap; } RgEdits;

static void rg_push_edit(RgFa *fa, RgEdits *out, RgEdit e) { OPT_PUSH(&fa->arena, out->v, out->n, out->cap, RgEdit, e); }

static bool rg_unsigned_le(const RgFa *fa, MirValue lo, MirValue hi, const RgEnv *env) {
  for (uint32_t i = 0; i < env->nrel; i++) {
    const RgRel *r = &env->rel[i];
    int64_t k = 0, l = 0;
    const bool a_ok = r->a == lo || (rg_const(fa, r->a, &k) && rg_const(fa, lo, &l) && k == l);
    const bool b_ok = r->b == hi || (rg_const(fa, r->b, &k) && rg_const(fa, hi, &l) && k == l);
    if (r->uns && a_ok && b_ok) return true;
  }
  return false;
}

static void rg_edit_inst(RgFa *fa, RgEdits *out, uint32_t bi, uint32_t ii, const MirInst *inst, const RgEnv *env) {
  RgItv x, y;
  int64_t n = 0;
  const MirOp raw = mir_key(inst);
  switch (raw) {
  case MOP_Leaf:
    if (mir_word_is(inst, MWD_LEN) && rg_list_length(fa, inst->args[0], &n)) {
      rg_push_edit(fa, out, (RgEdit){.kind = RG_EDIT_INT, .block = bi, .index = ii, .value = n});
    }
    break;
  case MOP_IAddChk: case MOP_ISubChk: case MOP_IMulChk:
  case MOP_UAddChk: case MOP_USubChk: case MOP_UMulChk: {
    const bool is_signed = raw == MOP_IAddChk || raw == MOP_ISubChk || raw == MOP_IMulChk;
    if (raw == MOP_USubChk && rg_unsigned_le(fa, inst->args[1], inst->args[0], env)) {
      rg_push_edit(fa, out, (RgEdit){.kind = RG_EDIT_OP, .op = MOP_ISub, .block = bi, .index = ii});
      break;
    }
    if (!rg_get(fa, inst->args[0], env, &x) || !rg_get(fa, inst->args[1], env, &y) || (!is_signed && (x.lo < 0 || y.lo < 0))) break;
    RgWide lo, hi;
    rg_sum_range(raw, x, y, &lo, &hi);
    const bool safe = raw == MOP_USubChk ? x.lo >= y.hi : (rg_fits(lo, hi) || (is_signed && rg_flat_index_fits(fa, inst, bi, ii, env)));
    if (safe) {
      const MirOp op = (raw == MOP_IAddChk || raw == MOP_UAddChk) ? MOP_IAdd : (raw == MOP_ISubChk || raw == MOP_USubChk) ? MOP_ISub : MOP_IMul;
      rg_push_edit(fa, out, (RgEdit){.kind = RG_EDIT_OP, .op = (uint8_t)op, .block = bi, .index = ii});
    }
    break;
  }
  case MOP_SDivChk: case MOP_SRemChk:
    if (rg_get(fa, inst->args[0], env, &x) && rg_get(fa, inst->args[1], env, &y) &&
        (y.lo > 0 || y.hi < 0) && (!(y.lo <= -1 && -1 <= y.hi) || x.lo > INT64_MIN)) {
      rg_push_edit(fa, out, (RgEdit){.kind = RG_EDIT_OP, .op = (uint8_t)(raw == MOP_SDivChk ? MOP_SDiv : MOP_SRem), .block = bi, .index = ii});
    }
    break;
  case MOP_BoundsChk: {
    const MirInst *len = rg_def_inst(fa, inst->args[1]);
    if (len != NULL && mir_word_is(len, MWD_LEN) && rg_get(fa, inst->args[0], env, &x) &&
        rg_index_in_bounds(fa, inst->args[0], len->args[0], bi, ii, env)) {
      rg_push_edit(fa, out, (RgEdit){.kind = RG_EDIT_OP, .op = MOP_Conv, .block = bi, .index = ii});
      const MirBlockData *blk = &fa->f->blocks.ptr[bi];
      for (uint32_t k = ii + 1; k < blk->insts.len; k++) {
        if (blk->insts.ptr[k].op == MOP_FaultSite && blk->insts.ptr[k].args[0] == inst->res) {
          rg_push_edit(fa, out, (RgEdit){.kind = RG_EDIT_BOOL, .op = 0, .block = bi, .index = k});
        }
      }
    }
    break;
  }
  case MOP_ICmp:
    if (inst->res != MIR_NONE && fa->has_base[inst->res] && rg_is_point(fa->base[inst->res])) {
      rg_push_edit(fa, out, (RgEdit){.kind = RG_EDIT_BOOL, .op = fa->base[inst->res].lo != 0, .block = bi, .index = ii});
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
    for (uint32_t k = 0; k < t->ncases; k++) if (t->cases[k].value == v.lo) { hit = &t->cases[k].target; break; }
    *out = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = *hit};
    return true;
  }
  MirCase *kept = RG_ZNEW(&fa->arena, MirCase, t->ncases + 1);
  uint32_t n = 0;
  for (uint32_t k = 0; k < t->ncases; k++) if (v.lo <= t->cases[k].value && t->cases[k].value <= v.hi) kept[n++] = t->cases[k];
  if (n == t->ncases) return false;
  *out = n == 0 ? (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = t->b} : *t;
  if (n != 0) { out->cases = kept; out->ncases = n; }
  return true;
}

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
      if (inst->op == MOP_Conv) inst->nargs = 1;
      if ((e->op == MOP_IAdd || e->op == MOP_ISub || e->op == MOP_IMul) && inst->res != MIR_NONE) {
        exact[inst->res >> 6] |= UINT64_C(1) << (inst->res & 63);
      }
    } else if (e->kind == RG_EDIT_BOOL) {
      *inst = (MirInst){.op = MOP_Const, .imm = {.tag = MI_BOOL, .a = e->op}, .res = inst->res, .loc = inst->loc};
    } else {
      *inst = (MirInst){.op = MOP_Const, .imm = mir_imm_int(e->value), .res = inst->res, .loc = inst->loc};
    }
  }
  f->exact = exact; f->nexact = words;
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
    same = facts[i].value == f->facts[i].value && facts[i].lo == f->facts[i].lo && facts[i].hi == f->facts[i].hi;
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
      case MOP_SDivChk: case MOP_SRemChk: case MOP_BoundsChk: case MOP_ICmp: return true;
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
  if (solved) {
    for (uint32_t r = 0; r < fa.nrpo; r++) {
      const uint32_t bi = fa.rpo[r];
      const MirBlockData *blk = &fa.f->blocks.ptr[bi];
      const RgEnv *env = &fa.envs[bi];
      for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
        rg_tmp_reset(&fa);
        rg_edit_inst(&fa, &edits, bi, ii, &blk->insts.ptr[ii], env);
      }
      rg_tmp_reset(&fa);
      MirTerm folded;
      if (rg_fold_term(&fa, &blk->term, env, &folded)) rg_push_edit(&fa, &edits, (RgEdit){.kind = RG_EDIT_TERM, .block = bi, .term = folded});
    }
    rg_tmp_reset(&fa);
  }
  bool changed = edits.n != 0;
  if (changed) rg_apply_edits(m, f, &edits);
  if (solved && f->entry != NULL) changed = rg_record_facts(&fa, m, f) || changed;
  rg_fa_free(&fa);
  return changed;
}
