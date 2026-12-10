/* The folding half of `simplify`: constant folding, algebraic identities and strength reduction.
 * Constants go on the right of commutative operations. */
#include <math.h>

#include "compiler/opt/opt_internal.h"

enum { SFK_NONE, SFK_INT, SFK_FLOAT, SFK_BOOL };

typedef struct SfVal {
  uint8_t kind, op;
  bool has_def;
  MirValue a0, a1;
  int64_t bits;
} SfVal;

typedef struct SfEnv {
  MirModule *m;
  MirFunc *f;
  MsArena *arena;
  SfVal *vals;
  uint32_t cap;
} SfEnv;

typedef struct SfFold {
  SfEnv *env;
  OptSubst *subst;
  bool changed;
} SfFold;

static void sf_env_fit(SfEnv *e) {
  if (e->f->values.len <= e->cap && e->vals != NULL) {
    return;
  }
  const uint32_t cap = (uint32_t)(e->f->values.len + e->f->values.len / 2 + 8);
  SfVal *vals = MS_ARENA_NEW_ARRAY(e->arena, SfVal, cap);
  if (e->cap > 0 && e->vals != NULL) {
    __builtin_memcpy(vals, e->vals, sizeof *vals * e->cap);
  }
  e->vals = vals;
  e->cap = cap;
}

static void sf_set_const(SfEnv *e, MirValue v, uint8_t kind, int64_t bits) {
  sf_env_fit(e);
  e->vals[v].kind = kind;
  e->vals[v].bits = bits;
}

static void sf_set_def(SfEnv *e, MirValue r, uint8_t op, MirValue a0, MirValue a1) {
  sf_env_fit(e);
  e->vals[r].has_def = true;
  e->vals[r].op = op;
  e->vals[r].a0 = a0;
  e->vals[r].a1 = a1;
}

/* Records what defines `i`'s result; the address of a field also keeps which field, where a constant keeps its bits. */
static void sf_note_def(SfEnv *e, const MirInst *i) {
  sf_set_def(e, i->res, (uint8_t)mir_key(i), i->nargs > 0 ? i->args[0] : MIR_NONE, i->nargs > 1 ? i->args[1] : MIR_NONE);
  if (i->op == MOP_PtrField) e->vals[i->res].bits = (int64_t)(((uint64_t)i->imm.a << 32) | i->imm.b);
}

static const SfVal *sf_def(const SfEnv *e, MirValue v) {
  return v < e->cap && e->vals[v].has_def ? &e->vals[v] : NULL;
}

static bool sf_ci(const SfEnv *e, MirValue v, int64_t *out) {
  if (v >= e->cap || (e->vals[v].kind != SFK_INT && e->vals[v].kind != SFK_BOOL)) {
    return false;
  }
  *out = e->vals[v].bits;
  return true;
}

static bool sf_ci_is(const SfEnv *e, MirValue v, int64_t want) {
  int64_t x = 0;
  return sf_ci(e, v, &x) && x == want;
}

static bool sf_cf(const SfEnv *e, MirValue v, double *out) {
  if (v >= e->cap || e->vals[v].kind != SFK_FLOAT) {
    return false;
  }
  const uint64_t bits = (uint64_t)e->vals[v].bits;
  __builtin_memcpy(out, &bits, sizeof *out);
  return true;
}

static bool sf_is_pow2(int64_t x) { return x > 1 && (x & (x - 1)) == 0; }

static MirValue sf_mk_const(SfEnv *e, OptInstVec *out, MirTy ty, int64_t v, MirLoc loc) {
  const MirValue r = mir_new_value(e->f, ty);
  const MirInst inst = opt_inst_make(e->m, MOP_Const, NULL, 0, mir_imm_int(v), r, loc);
  opt_inst_vec_push(e->arena, out, &inst);
  sf_set_const(e, r, SFK_INT, v);
  sf_set_def(e, r, MOP_Const, MIR_NONE, MIR_NONE);
  return r;
}

/* ---- evaluation ---- */

static bool sf_in_type(const SfEnv *e, const MirInst *inst, int64_t r) {
  int64_t lo = 0, hi = 0;
  return !mir_sized_result_range(e->m, e->f, inst, &lo, &hi) || (r >= lo && r <= hi);
}

static uint64_t sf_rotl(uint64_t x, uint32_t n) {
  n &= 63;
  return n == 0 ? x : (x << n) | (x >> (64 - n));
}

static bool sf_int_op(MirOp op, uint32_t kind, int64_t x, int64_t y, int64_t *out) {
  const uint64_t ux = (uint64_t)x, uy = (uint64_t)y;
  const uint32_t sh = (uint32_t)y & 63;
  switch (op) {
  case MOP_IAdd: *out = (int64_t)(ux + uy); return true;
  case MOP_ISub: *out = (int64_t)(ux - uy); return true;
  case MOP_IMul: *out = (int64_t)(ux * uy); return true;
  case MOP_IAddChk: return !__builtin_add_overflow(x, y, out);
  case MOP_ISubChk: return !__builtin_sub_overflow(x, y, out);
  case MOP_IMulChk: return !__builtin_mul_overflow(x, y, out);
  case MOP_SDiv: case MOP_SDivChk:
    if (y == 0 || (x == INT64_MIN && y == -1)) { return false; }
    *out = x / y;
    return true;
  case MOP_SRemChk:
    if (y == 0) { return false; }
    *out = y == -1 ? 0 : x % y;
    return true;
  case MOP_SRem:
    if (y == 0 || (x == INT64_MIN && y == -1)) { return false; }
    *out = x % y;
    return true;
  case MOP_Shift:
    switch ((MirShift)kind) {
    case MSH_SHL: *out = (int64_t)(ux << sh); return true;
    case MSH_SSHR: *out = x < 0 ? (int64_t)~(~ux >> sh) : (int64_t)(ux >> sh); return true;
    case MSH_USHR: *out = (int64_t)(ux >> sh); return true;
    case MSH_ROTL: *out = (int64_t)sf_rotl(ux, (uint32_t)(y & 63)); return true;
    case MSH_ROTR: *out = (int64_t)sf_rotl(ux, (64 - (uint32_t)(y & 63)) & 63); return true;
    default: return false;
    }
  default: return false;
  }
}

static bool sf_eval_cc_float(uint32_t cc, double a, double b) {
  switch ((MirCc)cc) {
  case MCC_EQ: return a == b;
  case MCC_NE: return a != b;
  case MCC_LT: return a < b;
  case MCC_LE: return a <= b;
  case MCC_GT: return a > b;
  case MCC_GE: return a >= b;
  default: return false;
  }
}

/* ---- rules ---- */

static bool sf_set_const_inst(SfFold *fold, MirInst *inst, uint8_t kind, int64_t bits) {
  const MirImm imm = kind == SFK_FLOAT ? (MirImm){.tag = MI_FLOAT, .i = bits}
                   : kind == SFK_BOOL  ? (MirImm){.tag = MI_BOOL, .a = bits != 0}
                                       : mir_imm_int(bits);
  fold->changed |= inst->op != MOP_Const || !opt_imm_eq(&inst->imm, &imm);
  inst->op = MOP_Const;
  inst->imm = imm;
  inst->nargs = 0;
  sf_set_const(fold->env, inst->res, kind, bits);
  return true;
}

static bool sf_set_int(SfFold *fold, MirInst *inst, int64_t x) { return sf_set_const_inst(fold, inst, SFK_INT, x); }
static bool sf_set_bool(SfFold *fold, MirInst *inst, bool b) { return sf_set_const_inst(fold, inst, SFK_BOOL, b); }

static bool sf_set_float(SfFold *fold, MirInst *inst, double r) {
  const bool narrow = inst->res != MIR_NONE && fold->env->f->values.ptr[inst->res] == MIR_FLOAT32;
  const double v = narrow ? (double)(float)r : r;
  int64_t bits = 0;
  __builtin_memcpy(&bits, &v, sizeof bits);
  return sf_set_const_inst(fold, inst, SFK_FLOAT, bits);
}

static bool sf_alias_to(SfFold *fold, const MirInst *inst, MirValue v) {
  opt_subst_set(fold->subst, inst->res, opt_subst_resolve(fold->subst, v));
  fold->changed = true;
  return false;
}

static bool sf_set_op(SfFold *fold, MirInst *inst, MirOp op, MirValue a0, MirValue a1, uint32_t nargs, MirImm imm) {
  const MirValue args[2] = {a0, a1};
  mir_set_op(inst, op, imm);
  inst->args = mir_args_copy(fold->env->m, args, nargs);
  inst->nargs = nargs;
  fold->changed = true;
  return true;
}

static bool sf_arith_rule(SfFold *fold, OptInstVec *out, MirInst *inst) {
  SfEnv *e = fold->env;
  const MirValue x = inst->args[0], y = inst->args[1];
  int64_t p = 0, q = 0;
  if (sf_ci(e, x, &p) && sf_ci(e, y, &q)) {
    int64_t r = 0;
    return sf_int_op(mir_key(inst), inst->imm.a, p, q, &r) && sf_in_type(e, inst, r) ? sf_set_int(fold, inst, r) : true;
  }
  if (mir_key(inst) == MOP_IAdd || mir_key(inst) == MOP_IAddChk) {
    return sf_ci_is(e, y, 0) ? sf_alias_to(fold, inst, x) : true;
  }
  if (mir_key(inst) == MOP_ISub || mir_key(inst) == MOP_ISubChk) {
    if (sf_ci_is(e, y, 0)) { return sf_alias_to(fold, inst, x); }
    const SfVal *d = sf_def(e, y);
    if (mir_key(inst) == MOP_ISub && sf_ci_is(e, x, 0) && d != NULL && d->op == MOP_ISub && sf_ci_is(e, d->a0, 0)) {
      return sf_alias_to(fold, inst, d->a1); /* 0 - (0 - v) */
    }
    return x == y ? sf_set_int(fold, inst, 0) : true;
  }
  if (sf_ci_is(e, y, 1)) { return sf_alias_to(fold, inst, x); }
  if (sf_ci_is(e, y, 0)) { return sf_set_int(fold, inst, 0); }
  int64_t c = 0;
  if (mir_key(inst) == MOP_IMul && sf_ci(e, y, &c) && sf_is_pow2(c)) {
    const MirValue k = sf_mk_const(e, out, e->f->values.ptr[x], __builtin_ctzll((uint64_t)c), inst->loc);
    return sf_set_op(fold, inst, MOP_Shift, x, k, 2, mir_imm_kind(MSH_SHL));
  }
  return true;
}

static bool sf_div_rule(SfFold *fold, MirInst *inst) {
  SfEnv *e = fold->env;
  const MirValue x = inst->args[0], y = inst->args[1];
  const bool div = mir_key(inst) == MOP_SDiv || mir_key(inst) == MOP_SDivChk;
  int64_t p = 0, q = 0;
  if (sf_ci(e, x, &p) && sf_ci(e, y, &q)) {
    int64_t r = 0;
    return sf_int_op(mir_key(inst), inst->imm.a, p, q, &r) && sf_in_type(e, inst, r) ? sf_set_int(fold, inst, r) : true;
  }
  if (!sf_ci(e, y, &q)) { return true; }
  if (q == -1 && mir_key(inst) == MOP_SRemChk) { return sf_set_int(fold, inst, 0); }
  if (q == 1) { return div ? sf_alias_to(fold, inst, x) : sf_set_int(fold, inst, 0); }
  return q != 0 && q != -1 && (mir_key(inst) == MOP_SDivChk || mir_key(inst) == MOP_SRemChk)
             ? sf_set_op(fold, inst, div ? MOP_SDiv : MOP_SRem, x, y, 2, (MirImm){0})
             : true;
}

static bool sf_bit_rule(SfFold *fold, MirInst *inst, bool is_bool) {
  SfEnv *e = fold->env;
  const MirValue x = inst->args[0], y = inst->args[1];
  int64_t p = 0, q = 0;
  if (sf_ci(e, x, &p) && sf_ci(e, y, &q)) {
    const int64_t r = mir_key(inst) == MOP_And ? (p & q) : mir_key(inst) == MOP_Or ? (p | q) : (p ^ q);
    return is_bool ? sf_set_bool(fold, inst, (r & 1) == 1) : sf_set_int(fold, inst, r);
  }
  if (x == y) {
    return mir_key(inst) == MOP_Xor ? sf_set_const_inst(fold, inst, is_bool ? SFK_BOOL : SFK_INT, 0)
                               : sf_alias_to(fold, inst, x);
  }
  const int64_t ones = is_bool ? 1 : -1;
  if (!sf_ci(e, y, &q)) { return true; }
  if (mir_key(inst) == MOP_And && q == 0) { return sf_set_const_inst(fold, inst, is_bool ? SFK_BOOL : SFK_INT, 0); }
  if ((mir_key(inst) == MOP_And && q == ones) || ((mir_key(inst) == MOP_Or || mir_key(inst) == MOP_Xor) && q == 0)) {
    return sf_alias_to(fold, inst, x);
  }
  if (mir_key(inst) == MOP_Xor && q == 1 && is_bool) { return sf_set_op(fold, inst, MOP_Not, x, 0, 1, (MirImm){0}); }
  if (mir_key(inst) == MOP_Or && q == ones) { return is_bool ? sf_set_bool(fold, inst, true) : sf_set_int(fold, inst, -1); }
  return true;
}

static bool sf_icmp_rule(SfFold *fold, OptInstVec *out, MirInst *inst) {
  SfEnv *e = fold->env;
  if (inst->imm.tag != MI_CC) { return true; }
  const uint32_t cc = inst->imm.a;
  const MirValue x = inst->args[0], y = inst->args[1];
  int64_t p = 0, q = 0;
  if (sf_ci(e, x, &p) && sf_ci(e, y, &q)) { return sf_set_bool(fold, inst, mir_cc_holds((MirCc)cc, p, q)); }
  if (x == y) {
    return sf_set_bool(fold, inst, cc == MCC_EQ || cc == MCC_LE || cc == MCC_GE || cc == MCC_ULE || cc == MCC_UGE);
  }
  if ((cc == MCC_EQ || cc == MCC_NE) && sf_ci_is(e, y, 0)) {
    const SfVal *d = sf_def(e, x);
    int64_t c = 0;
    if (d != NULL && (d->op == MOP_SRem || d->op == MOP_SRemChk) && sf_ci(e, d->a1, &c) && sf_is_pow2(c)) {
      const MirTy ty = e->f->values.ptr[d->a0];
      const MirValue mask = sf_mk_const(e, out, ty, c - 1, inst->loc), r = mir_new_value(e->f, ty);
      const MirValue and_args[2] = {d->a0, mask};
      const MirInst and_inst = opt_inst_make(e->m, MOP_And, and_args, 2, (MirImm){0}, r, inst->loc);
      opt_inst_vec_push(e->arena, out, &and_inst);
      sf_set_def(e, r, MOP_And, d->a0, mask);
      return sf_set_op(fold, inst, MOP_ICmp, r, y, 2, inst->imm);
    }
  }
  return true;
}

static bool sf_float_rule(SfFold *fold, MirInst *inst) {
  const SfEnv *e = fold->env;
  double p = 0, q = 0;
  if (inst->op == MOP_FBin) {
    if (!sf_cf(e, inst->args[0], &p) || !sf_cf(e, inst->args[1], &q)) { return true; }
    return sf_set_float(fold, inst, mir_fbin_eval((MirFBin)inst->imm.a, p, q));
  }
  if (!sf_cf(e, inst->args[0], &p)) { return true; }
  return sf_set_float(fold, inst, mir_fun_eval((MirFUn)inst->imm.a, p));
}

/* The type of the value kept at `addr` when `addr` is the address of a value (`ptr.of`) or of a field of one. */
static MirTy sf_type_at(const SfEnv *e, MirValue addr) {
  const SfVal *d = sf_def(e, addr);
  if (d == NULL) return MIR_NONE;
  if (d->op == MOP_PtrOf) return e->f->values.ptr[d->a0];
  if (d->op != MOP_PtrField) return MIR_NONE;
  const uint32_t def = (uint32_t)((uint64_t)d->bits >> 32), field = (uint32_t)d->bits;
  const MirTy base = sf_type_at(e, d->a0);
  if (base == MIR_NONE) return MIR_NONE;
  const MirTyData *bd = mir_ty_data(e->m, base);
  return bd->kind == MK_TYPE && bd->id == def && field < e->m->type_defs.ptr[def].nfields ? e->m->type_defs.ptr[def].fields[field].ty : MIR_NONE;
}

/* The value kept at `addr`, which `sf_type_at` answered for: the value itself, or a field read out of it. */
static MirValue sf_value_at(SfEnv *e, OptInstVec *out, MirValue addr, MirLoc loc) {
  const SfVal d = *sf_def(e, addr);
  if (d.op == MOP_PtrOf) return d.a0;
  const uint32_t def = (uint32_t)((uint64_t)d.bits >> 32), field = (uint32_t)d.bits;
  const MirValue base = sf_value_at(e, out, d.a0, loc);
  const MirValue r = mir_new_value(e->f, e->m->type_defs.ptr[def].fields[field].ty);
  const MirInst get = opt_inst_make(e->m, MOP_TypeGet, &base, 1, mir_imm_field(def, field), r, loc);
  opt_inst_vec_push(e->arena, out, &get);
  sf_note_def(e, &get);
  return r;
}

static bool sf_rule(SfFold *fold, OptInstVec *out, MirInst *inst) {
  SfEnv *e = fold->env;
  const bool is_bool = inst->res != MIR_NONE && e->f->values.ptr[inst->res] == MIR_BOOL;
  int64_t p = 0, q = 0;
  switch (mir_key(inst)) {
  case MOP_IAdd: case MOP_ISub: case MOP_IMul: case MOP_IAddChk: case MOP_ISubChk: case MOP_IMulChk:
    return sf_arith_rule(fold, out, inst);
  case MOP_SDiv: case MOP_SRem: case MOP_SDivChk: case MOP_SRemChk:
    return sf_div_rule(fold, inst);
  case MOP_And: case MOP_Or: case MOP_Xor:
    return sf_bit_rule(fold, inst, is_bool);
  case MOP_Shift: {
    int64_t r = 0;
    if (sf_ci(e, inst->args[0], &p) && sf_ci(e, inst->args[1], &q)) {
      return sf_int_op(mir_key(inst), inst->imm.a, p, q, &r) ? sf_set_int(fold, inst, r) : true;
    }
    return sf_ci(e, inst->args[1], &q) && (q & 63) == 0 ? sf_alias_to(fold, inst, inst->args[0]) : true;
  }
  case MOP_Not: {
    if (sf_ci(e, inst->args[0], &p)) { return sf_set_bool(fold, inst, p == 0); }
    const SfVal *d = sf_def(e, inst->args[0]);
    return d != NULL && d->op == MOP_Not ? sf_alias_to(fold, inst, d->a0) : true;
  }
  case MOP_Conv: /* a conversion to its own type: what a proven `bounds.chk` leaves */
    return inst->nargs == 1 && inst->res != MIR_NONE && e->f->values.ptr[inst->args[0]] == e->f->values.ptr[inst->res]
               ? sf_alias_to(fold, inst, inst->args[0]) : true;
  case MOP_ICmp:
    return sf_icmp_rule(fold, out, inst);
  case MOP_FCmp: {
    double a = 0, b = 0;
    if (inst->imm.tag == MI_CC && sf_cf(e, inst->args[0], &a) && sf_cf(e, inst->args[1], &b)) {
      return sf_set_bool(fold, inst, sf_eval_cc_float(inst->imm.a, a, b));
    }
    return true;
  }
  case MOP_Select: {
    const MirValue c = inst->args[0], t = inst->args[1], el = inst->args[2];
    if (sf_ci(e, c, &p)) { return sf_alias_to(fold, inst, p != 0 ? t : el); }
    if (t == el) { return sf_alias_to(fold, inst, t); }
    if (is_bool && sf_ci_is(e, t, 1) && sf_ci_is(e, el, 0)) { return sf_alias_to(fold, inst, c); }
    if (is_bool && sf_ci_is(e, t, 0) && sf_ci_is(e, el, 1)) {
      return sf_set_op(fold, inst, MOP_Not, c, 0, 1, (MirImm){0});
    }
    return true;
  }
  case MOP_Cast: {
    if (inst->imm.a != MCA_I2F && inst->imm.a != MCA_B2I) { return true; }
    if (!sf_ci(e, inst->args[0], &p)) { return true; }
    if (inst->imm.a == MCA_B2I) { return sf_set_int(fold, inst, p); }
    const bool narrow = inst->res != MIR_NONE && e->f->values.ptr[inst->res] == MIR_FLOAT32;
    return sf_set_float(fold, inst, narrow ? (double)(float)p : (double)p);
  }
  case MOP_FBin: case MOP_FUn:
    return sf_float_rule(fold, inst);
  case MOP_Load:
    /* A read through the address of a value reads the value: what is left of a reader (`ptr.of`, call, `load`)
     * once the function it reads through is copied into it. */
    if (inst->res == MIR_NONE || sf_type_at(e, inst->args[0]) != e->f->values.ptr[inst->res]) return true;
    return sf_alias_to(fold, inst, sf_value_at(e, out, inst->args[0], inst->loc));
  case MOP_FaultSite: {
    const SfVal *d = sf_def(e, inst->args[0]);
    return d != NULL && (mir_key_effects((MirOp)d->op) & MIR_E_FAULTS) == 0 ? sf_set_bool(fold, inst, false) : true;
  }
  default:
    return true;
  }
}

/* ---- folding ---- */

static bool sf_canonical_order(const SfEnv *e, MirInst *inst) {
  if (inst->nargs != 2 || inst->args[0] >= e->cap || e->vals[inst->args[0]].kind == SFK_NONE ||
      (inst->args[1] < e->cap && e->vals[inst->args[1]].kind != SFK_NONE)) {
    return false;
  }
  const bool commutes = opt_op_commutative(inst);
  if (!commutes && !(inst->op == MOP_ICmp && inst->imm.tag == MI_CC)) {
    return false;
  }
  const MirValue t = inst->args[0];
  inst->args[0] = inst->args[1];
  inst->args[1] = t;
  if (!commutes) {
    inst->imm.a = (uint32_t)mir_cc_swapped((MirCc)inst->imm.a);
  }
  return true;
}

static bool sf_fold_inst(SfFold *fold, OptInstVec *out, MirInst *inst) {
  fold->changed |= sf_canonical_order(fold->env, inst);
  if (!sf_rule(fold, out, inst)) {
    return false;
  }
  if (inst->res != MIR_NONE) {
    sf_note_def(fold->env, inst);
  }
  return true;
}

static bool sf_fold_term(const SfFold *fold, MirBlockData *b) {
  MirModule *m = fold->env->m;
  MirTerm *t = &b->term;
  int64_t c = 0;
  if (t->kind == MT_CONDBR) {
    MirTarget chosen = t->a;
    if (sf_ci(fold->env, t->value, &c)) {
      chosen = c != 0 ? t->a : t->b;
    } else if (!opt_target_eq(&t->a, &t->b)) {
      return false;
    }
    opt_term_set_br(t, opt_target_clone(m, &chosen));
    return true;
  }
  if (t->kind != MT_SWITCH || !sf_ci(fold->env, t->value, &c)) {
    return false;
  }
  MirTarget chosen = t->b;
  for (uint32_t k = 0; k < t->ncases; k++) {
    if (t->cases[k].value == c) {
      chosen = t->cases[k].target;
      break;
    }
  }
  opt_term_set_br(t, opt_target_clone(m, &chosen));
  return true;
}

bool opt_simplify_fold(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  SfEnv env = {.m = m, .f = f, .arena = &arena};
  sf_env_fit(&env);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (i->res == MIR_NONE) { continue; }
      if (mir_const_int(i)) { sf_set_const(&env, i->res, SFK_INT, i->imm.i); }
      else if (mir_const_float(i)) { sf_set_const(&env, i->res, SFK_FLOAT, i->imm.i); }
      else if (mir_const_bool(i)) { sf_set_const(&env, i->res, SFK_BOOL, i->imm.a != 0); }
      sf_note_def(&env, i);
    }
  }
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  SfFold fold = {&env, &subst, false};
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *blk = &f->blocks.ptr[bi];
    OptInstVec out = {0};
    bool copied = false;
    for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
      MirInst inst = blk->insts.ptr[ii];
      if (subst.count > 0) {
        for (uint32_t k = 0; k < inst.nargs; k++) {
          inst.args[k] = opt_subst_resolve(&subst, inst.args[k]);
        }
      }
      if (!copied) {
        OptInstVec extra = {0};
        const bool keep = sf_fold_inst(&fold, &extra, &inst);
        if (keep && extra.n == 0) {
          blk->insts.ptr[ii] = inst;
        } else {
          copied = true;
          for (uint32_t j = 0; j < ii; j++) { opt_inst_vec_push(&arena, &out, &blk->insts.ptr[j]); }
          for (uint32_t j = 0; j < extra.n; j++) { opt_inst_vec_push(&arena, &out, &extra.v[j]); }
          if (keep) { opt_inst_vec_push(&arena, &out, &inst); }
        }
      } else if (sf_fold_inst(&fold, &out, &inst)) {
        opt_inst_vec_push(&arena, &out, &inst);
      }
    }
    if (copied) {
      opt_block_set_insts(blk, out.v, out.n);
    }
    if (subst.count > 0) {
      opt_subst_term(&blk->term, &subst);
    }
    fold.changed |= sf_fold_term(&fold, blk);
  }
  opt_subst_apply(f, &subst);
  ms_arena_free(&arena);
  return fold.changed;
}
