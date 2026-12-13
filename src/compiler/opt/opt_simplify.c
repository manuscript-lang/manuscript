/* compiler/opt/opt_simplify.c: constant folding, algebraic identities, known-alt folding, phis, branches, CSE, shields, put-takes, dead-owned, and DCE. */
#include <math.h>
#include "compiler/opt/opt_internal.h"

enum { SD_MAX_ARGS = 64, SFK_NONE = 0, SFK_INT = 1, SFK_FLOAT = 2, SFK_BOOL = 3 };

/* ---- constant folding, algebraic identities, and known-alt folding ---- */

typedef struct SfVal {
  uint8_t kind, op;
  bool has_def, is_alt, alt_plain;
  MirValue a0, a1;
  int64_t bits;
  uint32_t alt_case, alt_nargs;
  const MirValue *alt_args;
} SfVal;

typedef struct SfEnv { MirModule *m; MirFunc *f; MsArena *arena; SfVal *vals; uint32_t cap; } SfEnv;
typedef struct SfFold { SfEnv *env; OptSubst *subst; bool changed; } SfFold;

static void sf_env_fit(SfEnv *e) {
  if (e->f->values.len <= e->cap && e->vals != NULL) return;
  const uint32_t cap = (uint32_t)(e->f->values.len + e->f->values.len / 2 + 8);
  SfVal *vals = MS_ARENA_NEW_ARRAY(e->arena, SfVal, cap);
  if (e->cap > 0 && e->vals != NULL) __builtin_memcpy(vals, e->vals, sizeof *vals * e->cap);
  e->vals = vals; e->cap = cap;
}

static void sf_set_const(SfEnv *e, MirValue v, uint8_t kind, int64_t bits) {
  sf_env_fit(e); e->vals[v].kind = kind; e->vals[v].bits = bits;
}

static void sf_set_def(SfEnv *e, MirValue r, uint8_t op, MirValue a0, MirValue a1) {
  sf_env_fit(e); e->vals[r].has_def = true; e->vals[r].op = op; e->vals[r].a0 = a0; e->vals[r].a1 = a1;
}

static void sf_note_def(SfEnv *e, const MirInst *i) {
  sf_set_def(e, i->res, (uint8_t)mir_key(i), i->nargs > 0 ? i->args[0] : MIR_NONE, i->nargs > 1 ? i->args[1] : MIR_NONE);
  if (i->op == MOP_PtrField) e->vals[i->res].bits = (int64_t)(((uint64_t)i->imm.a << 32) | i->imm.b);
  else if ((i->op == MOP_AltNew || i->op == MOP_AltView) && i->imm.tag == MI_CASE) {
    bool plain = true;
    for (uint32_t k = 0; k < i->nargs && plain && i->op == MOP_AltNew; k++) plain = !mir_needs_drop(e->m, e->f->values.ptr[i->args[k]]);
    SfVal *sv = &e->vals[i->res];
    sv->is_alt = true; sv->alt_plain = plain; sv->alt_case = i->imm.b; sv->alt_nargs = i->nargs; sv->alt_args = i->args;
  }
}

static const SfVal *sf_def(const SfEnv *e, MirValue v) { return v < e->cap && e->vals[v].has_def ? &e->vals[v] : NULL; }
static bool sf_ci(const SfEnv *e, MirValue v, int64_t *out) { if (v >= e->cap || (e->vals[v].kind != SFK_INT && e->vals[v].kind != SFK_BOOL)) return false; *out = e->vals[v].bits; return true; }
static bool sf_ci_is(const SfEnv *e, MirValue v, int64_t want) { int64_t x = 0; return sf_ci(e, v, &x) && x == want; }
static bool sf_cf(const SfEnv *e, MirValue v, double *out) { if (v >= e->cap || e->vals[v].kind != SFK_FLOAT) return false; const uint64_t bits = (uint64_t)e->vals[v].bits; __builtin_memcpy(out, &bits, sizeof *out); return true; }
static bool sf_is_pow2(int64_t x) { return x > 1 && (x & (x - 1)) == 0; }

static MirValue sf_mk_const(SfEnv *e, OptInstVec *out, MirTy ty, int64_t v, MirLoc loc) {
  const MirValue r = mir_new_value(e->f, ty);
  const MirInst inst = opt_inst_make(e->m, MOP_Const, NULL, 0, mir_imm_int(v), r, loc);
  opt_inst_vec_push(e->arena, out, &inst);
  sf_set_const(e, r, SFK_INT, v); sf_set_def(e, r, MOP_Const, MIR_NONE, MIR_NONE);
  return r;
}

static bool sf_in_type(const SfEnv *e, const MirInst *inst, int64_t r) {
  int64_t lo = 0, hi = 0;
  return !mir_sized_result_range(e->m, e->f, inst, &lo, &hi) || (r >= lo && r <= hi);
}

static uint64_t sf_rotl(uint64_t x, uint32_t n) { n &= 63; return n == 0 ? x : (x << n) | (x >> (64 - n)); }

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
  case MOP_SDiv: case MOP_SDivChk: if (y == 0 || (x == INT64_MIN && y == -1)) return false; *out = x / y; return true;
  case MOP_SRemChk: if (y == 0) return false; *out = y == -1 ? 0 : x % y; return true;
  case MOP_SRem: if (y == 0 || (x == INT64_MIN && y == -1)) return false; *out = x % y; return true;
  case MOP_Shift:
    switch ((MirShift)kind) {
    case MSH_SHL: *out = (int64_t)(ux << sh); return true;
    case MSH_SSHR: *out = x < 0 ? (int64_t)~(~ux >> sh) : (int64_t)(ux >> sh); return true;
    case MSH_USHR: *out = (int64_t)(ux >> sh); return true;
    case MSH_ROTL: *out = (int64_t)sf_rotl(ux, sh); return true;
    case MSH_ROTR: *out = (int64_t)sf_rotl(ux, (64 - sh) & 63); return true;
    default: return false;
    }
  default: return false;
  }
}

static bool sf_eval_cc_float(uint32_t cc, double a, double b) {
  switch ((MirCc)cc) {
  case MCC_EQ: return a == b; case MCC_NE: return a != b; case MCC_LT: return a < b;
  case MCC_LE: return a <= b; case MCC_GT: return a > b; case MCC_GE: return a >= b;
  default: return false;
  }
}

static bool sf_set_const_inst(SfFold *fold, MirInst *inst, uint8_t kind, int64_t bits) {
  const MirImm imm = kind == SFK_FLOAT ? (MirImm){.tag = MI_FLOAT, .i = bits}
                   : kind == SFK_BOOL  ? (MirImm){.tag = MI_BOOL, .a = bits != 0} : mir_imm_int(bits);
  fold->changed |= inst->op != MOP_Const || !opt_imm_eq(&inst->imm, &imm);
  inst->op = MOP_Const; inst->imm = imm; inst->nargs = 0;
  sf_set_const(fold->env, inst->res, kind, bits);
  return true;
}

static bool sf_set_int(SfFold *f, MirInst *i, int64_t x) { return sf_set_const_inst(f, i, SFK_INT, x); }
static bool sf_set_bool(SfFold *f, MirInst *i, bool b) { return sf_set_const_inst(f, i, SFK_BOOL, b); }
static bool sf_set_float(SfFold *f, MirInst *i, double r) {
  const double v = i->res != MIR_NONE && f->env->f->values.ptr[i->res] == MIR_FLOAT32 ? (double)(float)r : r;
  int64_t bits = 0; __builtin_memcpy(&bits, &v, sizeof bits);
  return sf_set_const_inst(f, i, SFK_FLOAT, bits);
}
static bool sf_alias_to(SfFold *f, const MirInst *i, MirValue v) { opt_subst_set(f->subst, i->res, opt_subst_resolve(f->subst, v)); f->changed = true; return false; }
static bool sf_set_op(SfFold *f, MirInst *i, MirOp op, MirValue a0, MirValue a1, uint32_t nargs, MirImm imm) {
  const MirValue args[2] = {a0, a1}; mir_set_op(i, op, imm); i->args = mir_args_copy(f->env->m, args, nargs); i->nargs = nargs; f->changed = true; return true;
}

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

static MirValue sf_value_at(SfEnv *e, OptInstVec *out, MirValue addr, MirLoc loc) {
  const SfVal d = *sf_def(e, addr);
  if (d.op == MOP_PtrOf) return d.a0;
  const uint32_t def = (uint32_t)((uint64_t)d.bits >> 32), field = (uint32_t)d.bits;
  const MirValue base = sf_value_at(e, out, d.a0, loc), r = mir_new_value(e->f, e->m->type_defs.ptr[def].fields[field].ty);
  const MirInst get = opt_inst_make(e->m, MOP_TypeGet, &base, 1, mir_imm_field(def, field), r, loc);
  opt_inst_vec_push(e->arena, out, &get); sf_note_def(e, &get);
  return r;
}

static bool sf_rule(SfFold *fold, OptInstVec *out, MirInst *inst) {
  SfEnv *e = fold->env;
  const MirOp k = mir_key(inst);
  const bool is_bool = inst->res != MIR_NONE && e->f->values.ptr[inst->res] == MIR_BOOL;
  int64_t p = 0, q = 0, r = 0;
  switch (k) {
  case MOP_IAdd: case MOP_ISub: case MOP_IMul: case MOP_IAddChk: case MOP_ISubChk: case MOP_IMulChk: {
    const MirValue x = inst->args[0], y = inst->args[1];
    if (sf_ci(e, x, &p) && sf_ci(e, y, &q)) return sf_int_op(k, inst->imm.a, p, q, &r) && sf_in_type(e, inst, r) ? sf_set_int(fold, inst, r) : true;
    if (k == MOP_IAdd || k == MOP_IAddChk) return sf_ci_is(e, y, 0) ? sf_alias_to(fold, inst, x) : true;
    if (k == MOP_ISub || k == MOP_ISubChk) {
      if (sf_ci_is(e, y, 0)) return sf_alias_to(fold, inst, x);
      const SfVal *d = sf_def(e, y);
      if (k == MOP_ISub && sf_ci_is(e, x, 0) && d != NULL && d->op == MOP_ISub && sf_ci_is(e, d->a0, 0)) return sf_alias_to(fold, inst, d->a1);
      return x == y ? sf_set_int(fold, inst, 0) : true;
    }
    if (sf_ci_is(e, y, 1)) return sf_alias_to(fold, inst, x);
    if (sf_ci_is(e, y, 0)) return sf_set_int(fold, inst, 0);
    if (k == MOP_IMul && sf_ci(e, y, &q) && sf_is_pow2(q)) {
      return sf_set_op(fold, inst, MOP_Shift, x, sf_mk_const(e, out, e->f->values.ptr[x], __builtin_ctzll((uint64_t)q), inst->loc), 2, mir_imm_kind(MSH_SHL));
    }
    return true;
  }
  case MOP_SDiv: case MOP_SRem: case MOP_SDivChk: case MOP_SRemChk: {
    const MirValue x = inst->args[0], y = inst->args[1];
    const bool div = k == MOP_SDiv || k == MOP_SDivChk;
    if (sf_ci(e, x, &p) && sf_ci(e, y, &q)) return sf_int_op(k, inst->imm.a, p, q, &r) && sf_in_type(e, inst, r) ? sf_set_int(fold, inst, r) : true;
    if (!sf_ci(e, y, &q)) return true;
    if (q == -1 && k == MOP_SRemChk) return sf_set_int(fold, inst, 0);
    if (q == 1) return div ? sf_alias_to(fold, inst, x) : sf_set_int(fold, inst, 0);
    return q != 0 && q != -1 && (k == MOP_SDivChk || k == MOP_SRemChk) ? sf_set_op(fold, inst, div ? MOP_SDiv : MOP_SRem, x, y, 2, (MirImm){0}) : true;
  }
  case MOP_And: case MOP_Or: case MOP_Xor: {
    const MirValue x = inst->args[0], y = inst->args[1];
    if (sf_ci(e, x, &p) && sf_ci(e, y, &q)) {
      r = k == MOP_And ? (p & q) : k == MOP_Or ? (p | q) : (p ^ q);
      return is_bool ? sf_set_bool(fold, inst, (r & 1) == 1) : sf_set_int(fold, inst, r);
    }
    if (x == y) return k == MOP_Xor ? sf_set_const_inst(fold, inst, is_bool ? SFK_BOOL : SFK_INT, 0) : sf_alias_to(fold, inst, x);
    const int64_t ones = is_bool ? 1 : -1;
    if (!sf_ci(e, y, &q)) return true;
    if (k == MOP_And && q == 0) return sf_set_const_inst(fold, inst, is_bool ? SFK_BOOL : SFK_INT, 0);
    if ((k == MOP_And && q == ones) || ((k == MOP_Or || k == MOP_Xor) && q == 0)) return sf_alias_to(fold, inst, x);
    if (k == MOP_Xor && q == 1 && is_bool) return sf_set_op(fold, inst, MOP_Not, x, 0, 1, (MirImm){0});
    if (k == MOP_Or && q == ones) return is_bool ? sf_set_bool(fold, inst, true) : sf_set_int(fold, inst, -1);
    return true;
  }
  case MOP_Shift:
    if (sf_ci(e, inst->args[0], &p) && sf_ci(e, inst->args[1], &q)) return sf_int_op(k, inst->imm.a, p, q, &r) ? sf_set_int(fold, inst, r) : true;
    return sf_ci(e, inst->args[1], &q) && (q & 63) == 0 ? sf_alias_to(fold, inst, inst->args[0]) : true;
  case MOP_Not: {
    if (sf_ci(e, inst->args[0], &p)) return sf_set_bool(fold, inst, p == 0);
    const SfVal *d = sf_def(e, inst->args[0]);
    return d != NULL && d->op == MOP_Not ? sf_alias_to(fold, inst, d->a0) : true;
  }
  case MOP_Conv:
    return inst->nargs == 1 && inst->res != MIR_NONE && e->f->values.ptr[inst->args[0]] == e->f->values.ptr[inst->res] ? sf_alias_to(fold, inst, inst->args[0]) : true;
  case MOP_ICmp: {
    if (inst->imm.tag != MI_CC) return true;
    const uint32_t cc = inst->imm.a; const MirValue x = inst->args[0], y = inst->args[1];
    if (sf_ci(e, x, &p) && sf_ci(e, y, &q)) return sf_set_bool(fold, inst, mir_cc_holds((MirCc)cc, p, q));
    if (x == y) return sf_set_bool(fold, inst, cc == MCC_EQ || cc == MCC_LE || cc == MCC_GE || cc == MCC_ULE || cc == MCC_UGE);
    if ((cc == MCC_EQ || cc == MCC_NE) && sf_ci_is(e, y, 0)) {
      const SfVal *d = sf_def(e, x);
      if (d != NULL && (d->op == MOP_SRem || d->op == MOP_SRemChk) && sf_ci(e, d->a1, &q) && sf_is_pow2(q)) {
        const MirTy ty = e->f->values.ptr[d->a0];
        const MirValue mask = sf_mk_const(e, out, ty, q - 1, inst->loc), rv = mir_new_value(e->f, ty);
        const MirInst ai = opt_inst_make(e->m, MOP_And, (const MirValue[]){d->a0, mask}, 2, (MirImm){0}, rv, inst->loc);
        opt_inst_vec_push(e->arena, out, &ai); sf_set_def(e, rv, MOP_And, d->a0, mask);
        return sf_set_op(fold, inst, MOP_ICmp, rv, y, 2, inst->imm);
      }
    }
    return true;
  }
  case MOP_FCmp: {
    double a = 0, b = 0;
    return inst->imm.tag == MI_CC && sf_cf(e, inst->args[0], &a) && sf_cf(e, inst->args[1], &b) ? sf_set_bool(fold, inst, sf_eval_cc_float(inst->imm.a, a, b)) : true;
  }
  case MOP_Select: {
    const MirValue c = inst->args[0], t = inst->args[1], el = inst->args[2];
    if (sf_ci(e, c, &p)) return sf_alias_to(fold, inst, p != 0 ? t : el);
    if (t == el) return sf_alias_to(fold, inst, t);
    if (is_bool && sf_ci_is(e, t, 1) && sf_ci_is(e, el, 0)) return sf_alias_to(fold, inst, c);
    if (is_bool && sf_ci_is(e, t, 0) && sf_ci_is(e, el, 1)) return sf_set_op(fold, inst, MOP_Not, c, 0, 1, (MirImm){0});
    return true;
  }
  case MOP_Cast:
    if ((inst->imm.a != MCA_I2F && inst->imm.a != MCA_B2I) || !sf_ci(e, inst->args[0], &p)) return true;
    return inst->imm.a == MCA_B2I ? sf_set_int(fold, inst, p)
                                  : sf_set_float(fold, inst, inst->res != MIR_NONE && e->f->values.ptr[inst->res] == MIR_FLOAT32 ? (double)(float)p : (double)p);
  case MOP_FBin: case MOP_FUn: {
    double a = 0, b = 0;
    if (inst->op == MOP_FBin) return sf_cf(e, inst->args[0], &a) && sf_cf(e, inst->args[1], &b) ? sf_set_float(fold, inst, mir_fbin_eval((MirFBin)inst->imm.a, a, b)) : true;
    return sf_cf(e, inst->args[0], &a) ? sf_set_float(fold, inst, mir_fun_eval((MirFUn)inst->imm.a, a)) : true;
  }
  case MOP_Load:
    return inst->res != MIR_NONE && sf_type_at(e, inst->args[0]) == e->f->values.ptr[inst->res] ? sf_alias_to(fold, inst, sf_value_at(e, out, inst->args[0], inst->loc)) : true;
  case MOP_FaultSite: {
    const SfVal *d = sf_def(e, inst->args[0]);
    return d != NULL && (mir_key_effects((MirOp)d->op) & MIR_E_FAULTS) == 0 ? sf_set_bool(fold, inst, false) : true;
  }
  case MOP_AltTag: {
    const SfVal *d = inst->nargs > 0 ? sf_def(e, inst->args[0]) : NULL;
    return d != NULL && d->is_alt ? sf_set_int(fold, inst, (int64_t)d->alt_case) : true;
  }
  case MOP_AltGet: {
    const SfVal *d = inst->nargs > 0 ? sf_def(e, inst->args[0]) : NULL;
    return d != NULL && d->is_alt && d->alt_plain && inst->imm.tag == MI_ALTFIELD && inst->imm.b == d->alt_case &&
           inst->res != MIR_NONE && inst->imm.c < d->alt_nargs ? sf_alias_to(fold, inst, d->alt_args[inst->imm.c]) : true;
  }
  default: return true;
  }
}

static bool sf_fold_inst(SfFold *fold, OptInstVec *out, MirInst *inst) {
  const SfEnv *e = fold->env;
  if (inst->nargs == 2 && inst->args[0] < e->cap && e->vals[inst->args[0]].kind != SFK_NONE &&
      !(inst->args[1] < e->cap && e->vals[inst->args[1]].kind != SFK_NONE)) {
    const bool commutes = opt_op_commutative(inst);
    if (commutes || (inst->op == MOP_ICmp && inst->imm.tag == MI_CC)) {
      const MirValue t = inst->args[0]; inst->args[0] = inst->args[1]; inst->args[1] = t;
      if (!commutes) inst->imm.a = (uint32_t)mir_cc_swapped((MirCc)inst->imm.a);
      fold->changed = true;
    }
  }
  if (!sf_rule(fold, out, inst)) return false;
  if (inst->res != MIR_NONE) sf_note_def(fold->env, inst);
  return true;
}

static bool sf_fold_term(const SfFold *fold, MirBlockData *b) {
  MirTerm *t = &b->term; int64_t c = 0;
  if (t->kind == MT_CONDBR) {
    MirTarget chosen = t->a;
    if (sf_ci(fold->env, t->value, &c)) chosen = c != 0 ? t->a : t->b;
    else if (!opt_target_eq(&t->a, &t->b)) return false;
    opt_term_set_br(t, opt_target_clone(fold->env->m, &chosen));
    return true;
  }
  if (t->kind != MT_SWITCH || !sf_ci(fold->env, t->value, &c)) return false;
  MirTarget chosen = t->b;
  for (uint32_t k = 0; k < t->ncases; k++) if (t->cases[k].value == c) { chosen = t->cases[k].target; break; }
  opt_term_set_br(t, opt_target_clone(fold->env->m, &chosen));
  return true;
}

static bool sm_fold(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  SfEnv env = {.m = m, .f = f, .arena = &arena};
  sf_env_fit(&env);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (i->res == MIR_NONE) continue;
      if (mir_const_int(i)) sf_set_const(&env, i->res, SFK_INT, i->imm.i);
      else if (mir_const_float(i)) sf_set_const(&env, i->res, SFK_FLOAT, i->imm.i);
      else if (mir_const_bool(i)) sf_set_const(&env, i->res, SFK_BOOL, i->imm.a != 0);
      sf_note_def(&env, i);
    }
  }
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  SfFold fold = {&env, &subst, false};
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *blk = &f->blocks.ptr[bi];
    OptInstVec out = {0}; bool copied = false;
    for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
      MirInst inst = blk->insts.ptr[ii];
      if (subst.count > 0) for (uint32_t k = 0; k < inst.nargs; k++) inst.args[k] = opt_subst_resolve(&subst, inst.args[k]);
      if (!copied) {
        OptInstVec extra = {0};
        const bool keep = sf_fold_inst(&fold, &extra, &inst);
        if (keep && extra.n == 0) blk->insts.ptr[ii] = inst;
        else {
          copied = true;
          for (uint32_t j = 0; j < ii; j++) opt_inst_vec_push(&arena, &out, &blk->insts.ptr[j]);
          for (uint32_t j = 0; j < extra.n; j++) opt_inst_vec_push(&arena, &out, &extra.v[j]);
          if (keep) opt_inst_vec_push(&arena, &out, &inst);
        }
      } else if (sf_fold_inst(&fold, &out, &inst)) opt_inst_vec_push(&arena, &out, &inst);
    }
    if (copied) opt_block_set_insts(blk, out.v, out.n);
    if (subst.count > 0) opt_subst_term(&blk->term, &subst);
    fold.changed |= sf_fold_term(&fold, blk);
  }
  opt_subst_apply(f, &subst);
  ms_arena_free(&arena);
  return fold.changed;
}

/* ---- block parameters, block merging, and jump threading ---- */

static bool sm_phis(MirModule *m, MirFunc *f) {
  mir_func_compact_blocks(f);
  size_t np = 0;
  for (uint32_t bi = 1; bi < f->blocks.len; bi++) np += f->blocks.ptr[bi].params.len;
  if (np == 0) return false;
  MsArena arena = ms_arena_new();
  const OptIncoming in = opt_incoming_args(&arena, f);
  MirBlock *defb = opt_def_blocks(&arena, f);
  uint32_t *uses = mir_use_counts(&arena, f);
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  bool *drop = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)in.base[f->blocks.len] + 1), any = false;
  for (uint32_t bi = 1; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t pi = 0; pi < b->params.len; pi++) {
      const MirBlockParam *p = &b->params.ptr[pi]; const uint32_t slot = in.base[bi] + pi;
      if (uses[p->value] == 0 && (p->mode != MM_MOVE || !mir_needs_drop(m, f->values.ptr[p->value]))) { drop[slot] = any = true; continue; }
      MirValue v = MIR_NONE;
      if (opt_param_single_val(&in, slot, p->value, NULL, &v) && defb[v] != bi) { opt_subst_set(&subst, p->value, v); drop[slot] = any = true; }
    }
  }
  if (any) { opt_drop_block_params(m, f, in.base, drop); opt_subst_apply(f, &subst); }
  ms_arena_free(&arena);
  return any;
}

static OptIdList *sb_pred_blocks(MsArena *arena, const MirFunc *f) {
  OptIdList *preds = MS_ARENA_NEW_ARRAY(arena, OptIdList, (size_t)f->blocks.len + 1);
  for (uint32_t pb = 0; pb < f->blocks.len; pb++) {
    const MirTerm *t = &f->blocks.ptr[pb].term;
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      OptIdList *l = &preds[mir_term_target_const(t, s)->block];
      if (l->n == 0 || l->v[l->n - 1] != pb) opt_id_push(arena, l, pb);
    }
  }
  return preds;
}

static bool sb_merge_blocks(MirFunc *f) {
  MsArena arena = ms_arena_new();
  uint32_t *edges = MS_ARENA_NEW_ARRAY(&arena, uint32_t, f->blocks.len);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++)
    for (uint32_t s = 0; s < mir_term_ntargets(&f->blocks.ptr[bi].term); s++) edges[mir_term_target_const(&f->blocks.ptr[bi].term, s)->block]++;
  OptSubst subst = {0}; bool merged = false;
  for (uint32_t p = 0; p < f->blocks.len; p++) {
    while (f->blocks.ptr[p].term.kind == MT_BR) {
      const MirTarget t = f->blocks.ptr[p].term.a; const uint32_t b = t.block;
      if (b == 0 || b == p || edges[b] != 1) break;
      if (!merged) { subst = opt_subst_new(&arena, (uint32_t)f->values.len); merged = true; }
      MirBlockData bd = f->blocks.ptr[b]; f->blocks.ptr[b] = mir_block_empty();
      for (uint32_t i = 0; i < bd.insts.len; i++) mir_inst_list_push(&f->blocks.ptr[p].insts, bd.insts.ptr[i]);
      mir_inst_list_free(&bd.insts);
      f->blocks.ptr[p].term = bd.term; f->blocks.ptr[p].term_loc = bd.term_loc;
      for (uint32_t k = 0; k < bd.params.len && k < t.nargs; k++) opt_subst_set(&subst, bd.params.ptr[k].value, t.args[k]);
      mir_block_param_list_free(&bd.params);
    }
  }
  if (merged) { opt_subst_apply(f, &subst); mir_func_compact_blocks(f); }
  ms_arena_free(&arena);
  return merged;
}

static bool sb_thread_edges(MirModule *m, MirFunc *f) {
  bool any = false;
  for (uint32_t b = 1; b < f->blocks.len && !any; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    any = blk->insts.len == 0 && blk->term.kind == MT_BR && blk->term.a.block != b;
  }
  if (!any) return false;
  MsArena arena = ms_arena_new();
  uint32_t *uses = mir_use_counts(&arena, f), *forward = opt_new_u32_none(&arena, (size_t)f->blocks.len + 1);
  OptIdList *preds = sb_pred_blocks(&arena, f);
  bool changed = false;
  for (uint32_t b = (uint32_t)f->blocks.len; b-- > 1;) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    if (blk->insts.len != 0 || blk->term.kind != MT_BR) continue;
    MirTarget t = blk->term.a;
    if (t.block == b) continue;
    if (blk->params.len == 0 && t.nargs == 0) {
      uint32_t fin = t.block; while (forward[fin] != MIR_NONE) fin = forward[fin];
      if (fin == b) continue;
      forward[b] = t.block = fin;
    }
    bool ok = true;
    for (uint32_t k = 0; k < blk->params.len && ok; k++) {
      uint32_t in_args = 0;
      for (uint32_t a = 0; a < t.nargs; a++) in_args += t.args[a] == blk->params.ptr[k].value;
      ok = uses[blk->params.ptr[k].value] == in_args;
    }
    if (!ok) continue;
    const OptIdList taken = preds[b]; preds[b] = (OptIdList){0};
    for (uint32_t k = 0; k < taken.n; k++) {
      const uint32_t pb = taken.v[k];
      if (pb == b) { opt_id_push(&arena, &preds[b], pb); continue; }
      MirTerm *term = &f->blocks.ptr[pb].term;
      for (uint32_t s = 0; s < mir_term_ntargets(term); s++) {
        MirTarget *e = mir_term_target(term, s);
        if (e->block != b) continue;
        MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, t.nargs + 1);
        for (uint32_t a = 0; a < t.nargs; a++) {
          uint32_t pos = 0;
          while (pos < blk->params.len && blk->params.ptr[pos].value != t.args[a]) pos++;
          args[a] = pos < blk->params.len ? e->args[pos] : t.args[a];
        }
        *e = (MirTarget){t.block, args, t.nargs}; changed = true;
      }
      opt_id_push(&arena, &preds[t.block], pb);
    }
  }
  ms_arena_free(&arena);
  return changed;
}

static bool sb_thread_flag_branches(MirModule *m, MirFunc *f) {
  bool any_join = false;
  for (uint32_t j = 1; j < f->blocks.len && !any_join; j++) {
    const MirBlockData *blk = &f->blocks.ptr[j];
    any_join = blk->insts.len == 0 && blk->params.len == 1 && blk->term.kind == MT_CONDBR &&
               blk->term.value == blk->params.ptr[0].value && blk->params.ptr[0].mode == MM_BORROW;
  }
  if (!any_join) return false;
  MsArena arena = ms_arena_new();
  uint8_t *flag = MS_ARENA_NEW_ARRAY(&arena, uint8_t, f->values.len);
  bool any = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++)
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (mir_const_bool(i) && i->res != MIR_NONE) { flag[i->res] = i->imm.a != 0 ? 2 : 1; any = true; }
    }
  if (!any) { ms_arena_free(&arena); return false; }
  uint32_t *uses = mir_use_counts(&arena, f); OptIdList *preds = sb_pred_blocks(&arena, f);
  bool changed = false;
  for (uint32_t j = 1; j < f->blocks.len; j++) {
    const MirBlockData *blk = &f->blocks.ptr[j];
    if (blk->params.len != 1 || blk->term.kind != MT_CONDBR || blk->insts.len != 0) continue;
    const MirBlockParam param = blk->params.ptr[0];
    const MirTarget then = blk->term.a, els = blk->term.b;
    bool self_use = false;
    for (uint32_t k = 0; k < then.nargs; k++) self_use |= then.args[k] == param.value;
    for (uint32_t k = 0; k < els.nargs; k++) self_use |= els.args[k] == param.value;
    if (blk->term.value != param.value || param.mode != MM_BORROW || uses[param.value] != 1 || then.block == j || els.block == j || self_use) continue;
    const uint32_t entering = preds[j].n;
    for (uint32_t k = 0; k < entering; k++) {
      const uint32_t pb = preds[j].v[k];
      MirTerm *term = &f->blocks.ptr[pb].term;
      for (uint32_t s = 0; pb != j && s < mir_term_ntargets(term); s++) {
        MirTarget *e = mir_term_target(term, s);
        if (e->block != j || e->nargs == 0 || flag[e->args[0]] == 0) continue;
        const MirTarget *to = flag[e->args[0]] == 2 ? &then : &els;
        *e = opt_target_clone(m, to); opt_id_push(&arena, &preds[to->block], pb); changed = true;
      }
    }
  }
  ms_arena_free(&arena);
  return changed;
}

static bool sm_branches(MirModule *m, MirFunc *f) {
  if (f->blocks.len <= 1) return false;
  const uint32_t before = (uint32_t)f->blocks.len;
  mir_func_compact_blocks(f);
  bool changed = f->blocks.len != before;
  while (sb_merge_blocks(f)) changed = true;
  bool threaded = sb_thread_edges(m, f);
  threaded |= sb_thread_flag_branches(m, f);
  if (threaded) { mir_func_compact_blocks(f); changed = true; }
  return changed;
}

/* ---- dominator-scoped value numbering (CSE) ---- */

typedef struct SbEntry { uint64_t hash; uint8_t op; MirImm imm; MirTy ty; uint32_t arg_start, nargs, next; MirValue value; } SbEntry;
typedef struct SbCse { MirModule *m; MirFunc *f; uint32_t *heads, mask, nentries, noperands; SbEntry *entries; MirValue *operands, *scratch; OptSubst subst; bool **dead, any; } SbCse;

static uint64_t sb_mix(uint64_t h, uint64_t x) { return (h ^ (x + UINT64_C(0x9E3779B97F4A7C15) + (h << 6) + (h >> 2))) * UINT64_C(0xFF51AFD7ED558CCD); }

static uint64_t sb_hash(uint8_t op, const MirImm *imm, MirTy ty, const MirValue *args, uint32_t nargs) {
  uint64_t h = sb_mix(sb_mix(sb_mix(sb_mix(sb_mix(op, ty), imm->tag), ((uint64_t)imm->a << 32) | imm->b), ((uint64_t)imm->c << 32) | imm->tag), (uint64_t)imm->i);
  for (uint32_t k = 0; k < nargs; k++) h = sb_mix(h, args[k]);
  return h ^ (h >> 29);
}

static void sb_number_block(SbCse *c, uint32_t b) {
  const MirBlockData *blk = &c->f->blocks.ptr[b];
  for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
    const MirInst *inst = &blk->insts.ptr[ii];
    if (inst->res == MIR_NONE) continue;
    const MirTy ty = c->f->values.ptr[inst->res];
    const MirOp op = (MirOp)inst->op, key = mir_key(inst);
    const bool checked = key == MOP_IAddChk || key == MOP_ISubChk || key == MOP_IMulChk || key == MOP_SDivChk || key == MOP_SRemChk;
    const bool view = op == MOP_TypeGet;
    const MirOpInfo *info = &mir_op_info[op];
    if (!((info->effects == 0 && info->has_result && op != MOP_Slot && op != MOP_Clone) || op == MOP_AltTag || checked || view) ||
        (mir_needs_drop(c->m, ty) && !view)) continue;
    const MirValue *args = inst->args;
    const bool sort_comm = inst->nargs == 2 && opt_op_commutative(inst);
    if (c->subst.count > 0 || sort_comm) {
      for (uint32_t k = 0; k < inst->nargs; k++) c->scratch[k] = c->subst.count > 0 ? opt_subst_resolve(&c->subst, inst->args[k]) : inst->args[k];
      if (sort_comm && c->scratch[0] > c->scratch[1]) { const MirValue t = c->scratch[0]; c->scratch[0] = c->scratch[1]; c->scratch[1] = t; }
      args = c->scratch;
    }
    const uint64_t hash = sb_hash(inst->op, &inst->imm, ty, args, inst->nargs);
    MirValue prev = MIR_NONE;
    for (uint32_t at = c->heads[hash & c->mask]; at != 0;) {
      const SbEntry *e = &c->entries[at - 1];
      if (e->hash == hash && e->op == inst->op && e->ty == ty && opt_imm_eq(&e->imm, &inst->imm) && e->nargs == inst->nargs &&
          (e->nargs == 0 || __builtin_memcmp(&c->operands[e->arg_start], args, sizeof(MirValue) * e->nargs) == 0)) { prev = e->value; break; }
      at = e->next;
    }
    if (prev != MIR_NONE) { opt_subst_set(&c->subst, inst->res, prev); c->dead[b][ii] = c->any = true; }
    else {
      const uint32_t bucket = (uint32_t)(hash & c->mask);
      c->entries[c->nentries++] = (SbEntry){hash, inst->op, inst->imm, ty, c->noperands, inst->nargs, c->heads[bucket], inst->res};
      if (inst->nargs > 0) __builtin_memcpy(&c->operands[c->noperands], args, sizeof(MirValue) * inst->nargs);
      c->noperands += inst->nargs; c->heads[bucket] = c->nentries;
    }
  }
}

static bool sm_cse(MirModule *m, MirFunc *f) {
  uint32_t insts = 0, operands = 0, widest = 1;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    insts += (uint32_t)f->blocks.ptr[b].insts.len;
    for (uint32_t ii = 0; ii < f->blocks.ptr[b].insts.len; ii++) {
      const uint32_t na = f->blocks.ptr[b].insts.ptr[ii].nargs; operands += na; if (na > widest) widest = na;
    }
  }
  if (insts <= 1) return false;
  MsArena arena = ms_arena_new();
  uint32_t size = 16; while (size < insts * 2) size *= 2;
  SbCse c = {
    .m = m, .f = f, .heads = MS_ARENA_NEW_ARRAY(&arena, uint32_t, size), .mask = size - 1,
    .entries = MS_ARENA_NEW_ARRAY_UNINIT(&arena, SbEntry, (size_t)insts + 1),
    .operands = MS_ARENA_NEW_ARRAY_UNINIT(&arena, MirValue, (size_t)operands + 1),
    .scratch = MS_ARENA_NEW_ARRAY_UNINIT(&arena, MirValue, widest),
    .subst = opt_subst_new(&arena, (uint32_t)f->values.len), .dead = opt_dead_flags(&arena, f),
  };
  if (f->blocks.len == 1) sb_number_block(&c, 0);
  else {
    const OptDom dom = opt_dom_build(&arena, f);
    const uint32_t nb = (uint32_t)f->blocks.len;
    uint32_t *cstart = MS_ARENA_NEW_ARRAY(&arena, uint32_t, nb + 2);
    for (uint32_t b = 1; b < nb; b++) if (dom.idom[b] != MIR_NONE) cstart[dom.idom[b] + 1]++;
    uint32_t *cfill = opt_csr_prefix(&arena, cstart, nb);
    uint32_t *children = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint32_t, cstart[nb] + 1);
    for (uint32_t b = 1; b < nb; b++) if (dom.idom[b] != MIR_NONE) children[cfill[dom.idom[b]]++] = b;
    const uint64_t exit_bit = UINT64_C(1) << 63;
    uint64_t *stack = MS_ARENA_NEW_ARRAY_UNINIT(&arena, uint64_t, 2 * (size_t)nb + 2);
    uint32_t nstack = 0; stack[nstack++] = 0;
    while (nstack > 0) {
      const uint64_t s = stack[--nstack];
      if ((s & exit_bit) != 0) {
        while (c.nentries > (uint32_t)s) { const SbEntry *e = &c.entries[--c.nentries]; c.heads[e->hash & c.mask] = e->next; c.noperands = e->arg_start; }
        continue;
      }
      const uint32_t b = (uint32_t)s;
      stack[nstack++] = exit_bit | c.nentries;
      sb_number_block(&c, b);
      for (uint32_t k = cstart[b + 1]; k-- > cstart[b];) stack[nstack++] = children[k];
    }
  }
  if (c.any) { opt_sweep_dead(f, (bool *const *)c.dead); opt_subst_apply(f, &c.subst); }
  ms_arena_free(&arena);
  return c.any;
}

/* ---- shields, put-takes, dead-owned constructors, and DCE ---- */

static bool sm_shields(const MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    uint32_t *list = MS_ARENA_NEW_ARRAY(&arena, uint32_t, b->insts.len + 1), at = 0, count = 0;
    bool is_open = false;
    for (uint32_t i = 0; i < b->insts.len; i++) {
      const MirInst *in = &b->insts.ptr[i];
      const MirExtern *d = opt_extern_of(m, in);
      const uint8_t role = d != NULL ? d->role : (uint8_t)MR_NONE;
      const bool quiet = mir_call_ext(in) ? (d == NULL || d->leaf || d->noreturn) : (!mir_call_ind(in) && !mir_call_method(in) && !mir_call_fn(in));
      if (role == MR_SHIELD_ENTER) { is_open = true; at = i; }
      else if (role == MR_SHIELD_EXIT && is_open) { list[count++] = at; list[count++] = i; is_open = false; changed = true; }
      else if (is_open && !quiet) is_open = false;
    }
    if (count > 0) mir_block_remove(b, list, count);
  }
  ms_arena_free(&arena);
  return changed;
}

static bool *sm_non_private_slots(MsArena *arena, const MirFunc *f) {
  bool *np = MS_ARENA_NEW_ARRAY(arena, bool, f->values.len + 1);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t k = 0; k < b->insts.len; k++) {
      const MirInst *i = &b->insts.ptr[k];
      for (uint32_t a = 0; a < i->nargs; a++) if (!((i->op == MOP_Put || i->op == MOP_Take) && a == 0)) np[i->args[a]] = true;
    }
    opt_mark_term_values(&b->term, np);
  }
  return np;
}

static bool sm_put_takes(MirFunc *f) {
  MsArena arena = ms_arena_new();
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  bool **dead = opt_dead_flags(&arena, f), any = false;
  const bool *non_private = NULL;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t pi = 0; pi < b->insts.len; pi++) {
      const MirInst *put = &b->insts.ptr[pi];
      if (put->op != MOP_Put) continue;
      const MirValue slot = put->args[0], v = put->args[1];
      for (uint32_t ti = pi + 1; ti < b->insts.len; ti++) {
        const MirInst *take = &b->insts.ptr[ti];
        if (take->op == MOP_Take && take->args[0] == slot) {
          if (take->res != MIR_NONE && f->values.ptr[take->res] == f->values.ptr[v]) { opt_subst_set(&subst, take->res, v); dead[bi][pi] = dead[bi][ti] = any = true; }
          break;
        }
        if (opt_inst_uses(take, slot)) break;
        if (mir_op_info[take->op].effects != 0) {
          if (non_private == NULL) non_private = sm_non_private_slots(&arena, f);
          if (non_private[slot]) break;
        }
      }
    }
  }
  if (any) { opt_sweep_dead(f, (bool *const *)dead); opt_subst_apply(f, &subst); }
  ms_arena_free(&arena);
  return any;
}

typedef struct SdState { bool *cand; uint32_t rem; bool changed; } SdState;
static void sd_clear_cb(void *ctx, MirValue v) { SdState *s = ctx; if (s->cand[v]) { s->cand[v] = false; s->rem--; s->changed = true; } }

static bool sm_dead_owned(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  SdState s = {.cand = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)f->values.len + 1)};
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      MirMode mode;
      if (i->res == MIR_NONE || !mir_result_mode(m, f, i, &mode) || mode != MM_MOVE || i->nargs > SD_MAX_ARGS) continue;
      const MirExtern *e = opt_extern_of(m, i);
      if ((i->op == MOP_AltNew || i->op == MOP_TypeNew || i->op == MOP_Clone || i->op == MOP_ListNew || i->op == MOP_ListLit || (e != NULL && e->pure && e->fresh)) && !s.cand[i->res]) {
        s.cand[i->res] = true; s.rem++;
      }
    }
  }
  if (s.rem == 0) { ms_arena_free(&arena); return false; }
  MirBits owned = {0};
  for (int pass = 0; pass < 2 && s.rem > 0; pass++) {
    if (pass == 1) owned = mir_owned_values(&arena, m, f, true);
    for (s.changed = true; s.changed && s.rem > 0;) {
      s.changed = false;
      for (uint32_t bi = 0; bi < f->blocks.len && s.rem > 0; bi++) {
        const MirBlockData *b = &f->blocks.ptr[bi];
        for (uint32_t ii = 0; ii < b->insts.len; ii++) {
          const MirInst *i = &b->insts.ptr[ii];
          if (i->nargs == 0) continue;
          if (i->nargs > SD_MAX_ARGS) { for (uint32_t k = 0; k < i->nargs; k++) sd_clear_cb(&s, i->args[k]); }
          else if (i->res != MIR_NONE && s.cand[i->res]) {
            if (pass == 0) continue;
            MirMode modes[SD_MAX_ARGS]; mir_arg_modes(m, f, i, modes);
            for (uint32_t k = 0; k < i->nargs; k++) {
              const MirValue v = i->args[k];
              if (!((i->op == MOP_Drop || mir_release_alt(i)) && s.cand[v]) && modes[k] == MM_MOVE && !s.cand[v] && mir_bits_test(&owned, v)) {
                sd_clear_cb(&s, i->res); break;
              }
            }
          } else if (i->op != MOP_Drop && !mir_release_alt(i)) {
            for (uint32_t k = 0; k < i->nargs; k++) sd_clear_cb(&s, i->args[k]);
          }
        }
        mir_term_each_value(&b->term, sd_clear_cb, &s);
      }
    }
  }
  const bool any = s.rem > 0;
  if (any) {
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      MirBlockData *b = &f->blocks.ptr[bi]; uint32_t kept = 0;
      for (uint32_t ii = 0; ii < b->insts.len; ii++) {
        const MirInst *i = &b->insts.ptr[ii];
        if (!((i->op == MOP_Drop || mir_release_alt(i)) && s.cand[i->args[0]]) && !(i->res != MIR_NONE && s.cand[i->res])) b->insts.ptr[kept++] = *i;
      }
      b->insts.len = kept;
    }
  }
  ms_arena_free(&arena);
  return any;
}

static bool sm_dce(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  uint32_t *uses = mir_use_counts(&arena, f), nwork = 0;
  uint64_t *removable = MS_ARENA_NEW_ARRAY(&arena, uint64_t, f->values.len);
  bool **dead = opt_dead_flags(&arena, f);
  MirValue *work = MS_ARENA_NEW_ARRAY(&arena, MirValue, (size_t)f->values.len + 1);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
      if (inst->res == MIR_NONE) continue;
      MirMode mode = MM_BORROW;
      if ((mir_op_info[inst->op].effects & (MIR_E_WRITES | MIR_E_FAULTS | MIR_E_IO | MIR_E_OWNERSHIP)) == 0 &&
          !(mir_result_mode(m, f, inst, &mode) && mode == MM_MOVE)) {
        removable[inst->res] = (((uint64_t)bi << 32) | ii) + 1;
        if (uses[inst->res] == 0) work[nwork++] = inst->res;
      }
    }
  }
  bool changed = false;
  while (nwork > 0) {
    const MirValue r = work[--nwork];
    const uint64_t enc = removable[r];
    if (enc == 0) continue;
    removable[r] = 0;
    const uint32_t bi = (uint32_t)((enc - 1) >> 32), ii = (uint32_t)(enc - 1);
    dead[bi][ii] = changed = true;
    const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
    for (uint32_t k = 0; k < inst->nargs; k++) {
      const MirValue a = inst->args[k];
      if (a != MIR_NONE && --uses[a] == 0 && removable[a] != 0) work[nwork++] = a;
    }
  }
  if (changed) opt_sweep_dead(f, (bool *const *)dead);
  ms_arena_free(&arena);
  return changed;
}

static bool sm_map_probes(const MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  const MirPreds preds = mir_preds(&arena, f);
  OptCache **ends = MS_ARENA_NEW_ARRAY(&arena, OptCache *, f->blocks.len);
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  bool **removed = opt_dead_flags(&arena, f);
  OptIdList slots_dropped = {0};
  uint32_t *stamp = MS_ARENA_NEW_ARRAY(&arena, uint32_t, f->values.len), gen = 0;
  MirValue *key = MS_ARENA_NEW_ARRAY(&arena, MirValue, f->values.len);
  MirBlock *order = NULL;
  const uint32_t count = mir_rpo(&arena, f, &order);
  for (uint32_t k = 0; k < count; k++) {
    const uint32_t bi = order[k];
    const OptCache *src = mir_preds_count(&preds, bi) == 1 && mir_pred(&preds, bi, 0) != bi ? ends[mir_pred(&preds, bi, 0)] : NULL;
    OptCache *table = MS_ARENA_NEW(&arena, OptCache);
    if (src != NULL && src->n > 0) {
      table->v = MS_ARENA_NEW_ARRAY_UNINIT(&arena, OptCacheEntry, src->n);
      __builtin_memcpy(table->v, src->v, sizeof *table->v * src->n);
      table->n = table->cap = src->n;
    }
    gen++;
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
      const MirExtern *e = opt_extern_of(m, inst);
      if (e != NULL && mir_name_is(m, e->name, "msrt_map_get_ptr") && inst->nargs == 4) {
        MirValue a[4];
        for (uint32_t j = 0; j < 4; j++) a[j] = opt_subst_resolve(&subst, inst->args[j]);
        if (stamp[a[3]] == gen && inst->res != MIR_NONE) {
          const uint64_t pk[5] = {inst->imm.a, a[0], a[1], a[2], key[a[3]]};
          const uint32_t prev = opt_cache_get(table, pk, 5);
          if (prev != MIR_NONE) { opt_subst_set(&subst, inst->res, prev); removed[bi][ii] = true; opt_id_push(&arena, &slots_dropped, a[3]); }
          else opt_cache_put(&arena, table, pk, 5, inst->res);
        }
      } else if (inst->op == MOP_Store || inst->op == MOP_Put || inst->op == MOP_Take) {
        stamp[inst->args[0]] = inst->op == MOP_Store ? gen : 0;
        if (inst->op == MOP_Store) key[inst->args[0]] = opt_subst_resolve(&subst, inst->args[1]);
      } else if ((mir_op_info[inst->op].effects & (MIR_E_IO | MIR_E_OWNERSHIP | MIR_E_ALLOC)) != 0 && inst->op != MOP_TypeSet) {
        table->n = 0; gen++;
      }
    }
    ends[bi] = table;
  }
  const bool removed_any = slots_dropped.n > 0 || subst.count > 0;
  if (removed_any) {
    uint32_t *uses = mir_use_counts(&arena, f);
    bool *dead_slot = MS_ARENA_NEW_ARRAY(&arena, bool, f->values.len);
    for (uint32_t k = 0; k < slots_dropped.n; k++) dead_slot[slots_dropped.v[k]] = uses[slots_dropped.v[k]] == 2;
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
        removed[bi][ii] |= (i->op == MOP_Store && dead_slot[i->args[0]]) || (i->op == MOP_Slot && i->res != MIR_NONE && dead_slot[i->res]);
      }
    }
    opt_sweep_dead(f, (bool *const *)removed);
    opt_subst_apply(f, &subst);
  }
  ms_arena_free(&arena);
  return removed_any;
}

/* ---- driver ---- */

enum { SM_SHIELDS = 1, SM_PUT_TAKES = 2, SM_PROBES = 4, SM_DEAD_OWNED = 8 };

static uint32_t sm_present(const MirModule *m, const MirFunc *f) {
  uint32_t mask = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (i->op == MOP_Put) mask |= SM_PUT_TAKES;
      else if (i->op == MOP_AltNew || i->op == MOP_TypeNew || i->op == MOP_Clone || i->op == MOP_ListNew || i->op == MOP_ListLit) mask |= SM_DEAD_OWNED;
      else {
        const MirExtern *e = opt_extern_of(m, i);
        if (e != NULL) {
          if (e->role == MR_SHIELD_ENTER) mask |= SM_SHIELDS;
          if (e->pure && e->fresh) mask |= SM_DEAD_OWNED;
          if (mir_name_is(m, e->name, "msrt_map_get_ptr")) mask |= SM_PROBES;
        }
      }
    }
  }
  return mask;
}

bool opt_simplify_func(MirModule *m, MirFunc *f) {
  bool any = false;
  for (uint32_t round = 0; round < 24; round++) {
    for (uint32_t inner = 0; inner < 24; inner++) {
      bool c = sm_fold(m, f);
      c |= sm_phis(m, f);
      c |= sm_branches(m, f);
      c |= sm_cse(m, f);
      c |= sm_dce(m, f);
      if (!c) break;
      any = true;
    }
    uint32_t mask = sm_present(m, f);
    bool pat = false;
    if ((mask & SM_SHIELDS) && sm_shields(m, f)) { pat = true; mask = sm_present(m, f); }
    if ((mask & SM_PUT_TAKES) && sm_put_takes(f)) { pat = true; mask = sm_present(m, f); }
    if ((mask & SM_PROBES) && sm_map_probes(m, f)) { pat = true; mask = sm_present(m, f); }
    if ((mask & SM_DEAD_OWNED) && sm_dead_owned(m, f)) pat = true;
    if (!pat) break;
    any = true;
  }
  return any;
}
