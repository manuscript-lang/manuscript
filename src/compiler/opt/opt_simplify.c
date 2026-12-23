/* compiler/opt/opt_simplify.c: MIR structural folding, phis, branch threading, shields, put-takes, dead-owned, and DCE. */
#include "compiler/opt/opt_internal.h"

enum { SD_MAX_ARGS = 64 };

/* ---- structural MIR folding (feeds branch threading, copyelim, lastuse, strfuse) ---- */

typedef struct SfVal {
  uint8_t op;
  bool has_const, has_def, is_alt, alt_plain;
  MirValue a0;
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

static void sf_note_def(SfEnv *e, const MirInst *i) {
  sf_env_fit(e);
  SfVal *sv = &e->vals[i->res];
  sv->has_def = true; sv->op = (uint8_t)mir_key(i); sv->a0 = i->nargs > 0 ? i->args[0] : MIR_NONE;
  if (mir_const_int(i)) { sv->has_const = true; sv->bits = i->imm.i; }
  else if (mir_const_bool(i)) { sv->has_const = true; sv->bits = i->imm.a != 0; }
  else if (i->op == MOP_PtrField) sv->bits = i->imm.tag == MI_FIELD ? (int64_t)(((uint64_t)i->imm.a << 32) | i->imm.b) : -1;
  else if (mir_lit_view(i)) sv->bits = (int64_t)mir_const_view_count(&e->m->list_consts.ptr[i->imm.i]);
  else if (i->op == MOP_Const) sv->bits = -1;
  else if (i->op == MOP_Unary) sv->bits = (int64_t)i->imm.a;
  else if (i->op == MOP_TypeNew) { sv->alt_args = i->args; sv->alt_nargs = i->nargs; }
  else if (i->op == MOP_TypeGet) sv->bits = i->imm.tag == MI_FIELD ? (int64_t)i->imm.b : -1;
  else if (i->op == MOP_AltNew && i->imm.tag == MI_CASE) {
    bool plain = true;
    for (uint32_t k = 0; k < i->nargs && plain && !mir_alt_is_view(i); k++) plain = !mir_needs_drop(e->m, e->f->values.ptr[i->args[k]]);
    sv->is_alt = true; sv->alt_plain = plain; sv->alt_case = i->imm.b; sv->alt_nargs = i->nargs; sv->alt_args = i->args;
  }
}

static const SfVal *sf_def(const SfEnv *e, MirValue v) { return v < e->cap && e->vals[v].has_def ? &e->vals[v] : NULL; }
static bool sf_ci(const SfEnv *e, MirValue v, int64_t *out) { if (v >= e->cap || !e->vals[v].has_const) return false; *out = e->vals[v].bits; return true; }

static bool sf_set_const(SfFold *fold, MirInst *inst, bool is_bool, int64_t bits) {
  const MirImm imm = is_bool ? (MirImm){.tag = MI_BOOL, .a = bits != 0} : mir_imm_int(bits);
  fold->changed |= inst->op != MOP_Const || inst->imm.tag != imm.tag || inst->imm.a != imm.a || inst->imm.i != imm.i;
  inst->op = MOP_Const; inst->imm = imm; inst->nargs = 0;
  sf_env_fit(fold->env); fold->env->vals[inst->res].has_const = true; fold->env->vals[inst->res].bits = bits;
  return true;
}

static bool sf_alias_to(SfFold *fold, const MirInst *inst, MirValue target) {
  if (inst->res != MIR_NONE) opt_subst_set(fold->subst, inst->res, target);
  fold->changed = true;
  return false;
}

static MirTy sf_type_at(const SfEnv *e, MirValue addr) {
  const SfVal *d = sf_def(e, addr);
  if (d == NULL) return MIR_NONE;
  if (d->op == MOP_PtrOf) return e->f->values.ptr[d->a0];
  if (d->op != MOP_PtrField || d->bits == -1) return MIR_NONE;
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
  SfEnv *e = fold->env; int64_t p = 0, q = 0;
  switch (mir_key(inst)) {
  case MOP_Unary:
    if (inst->imm.a == MU_NOT) {
      if (sf_ci(e, inst->args[0], &p)) return sf_set_const(fold, inst, true, p == 0);
      const SfVal *d = sf_def(e, inst->args[0]);
      return d != NULL && d->op == MOP_Unary && d->bits == MU_NOT ? sf_alias_to(fold, inst, d->a0) : true;
    }
    return true;
  case MOP_And: case MOP_Or: case MOP_Xor: {
    if (mir_ty_data(e->m, mir_value_ty(e->f, inst->res))->kind == MK_VEC) return true;
    const MirValue x = inst->args[0], y = inst->args[1];
    const bool is_bool = inst->res != MIR_NONE && e->f->values.ptr[inst->res] == MIR_BOOL;
    const MirOp k = mir_key(inst);
    if (sf_ci(e, x, &p) && sf_ci(e, y, &q)) {
      const int64_t r = k == MOP_And ? (p & q) : k == MOP_Or ? (p | q) : (p ^ q);
      return sf_set_const(fold, inst, is_bool, is_bool ? ((r & 1) == 1) : r);
    }
    if (x == y) return k == MOP_Xor ? sf_set_const(fold, inst, is_bool, 0) : sf_alias_to(fold, inst, x);
    const int64_t ones = is_bool ? 1 : -1;
    if (sf_ci(e, y, &q)) {
      if (k == MOP_And && q == 0) return sf_set_const(fold, inst, is_bool, 0);
      if ((k == MOP_And && q == ones) || ((k == MOP_Or || k == MOP_Xor) && q == 0)) return sf_alias_to(fold, inst, x);
      if (k == MOP_Or && q == ones) return sf_set_const(fold, inst, is_bool, is_bool ? 1 : -1);
    }
    return true;
  }
  case MOP_Conv:
    return inst->imm.tag == MI_NONE && inst->nargs == 1 && inst->res != MIR_NONE && e->f->values.ptr[inst->args[0]] == e->f->values.ptr[inst->res] ? sf_alias_to(fold, inst, inst->args[0]) : true;
  case MOP_Cmp:
    /* A mask is not a scalar constant, and NaN need not equal itself. */
    if (inst->imm.tag != MI_CC || mir_value_ty(e->f, inst->res) != MIR_BOOL || mir_operand_is_float(e->m, e->f, inst)) return true;
    if (sf_ci(e, inst->args[0], &p) && sf_ci(e, inst->args[1], &q)) return sf_set_const(fold, inst, true, mir_cc_holds((MirCc)inst->imm.a, p, q));
    if (inst->args[0] == inst->args[1]) {
      const uint32_t cc = inst->imm.a;
      return sf_set_const(fold, inst, true, cc == MCC_EQ || cc == MCC_LE || cc == MCC_GE || cc == MCC_ULE || cc == MCC_UGE);
    }
    return true;
  case MOP_Select:
    /* Keep scalar folds, including identical arms, out of lane-wise selects. */
    if (mir_value_ty(e->f, inst->args[0]) != MIR_BOOL) return true;
    if (sf_ci(e, inst->args[0], &p)) return sf_alias_to(fold, inst, p != 0 ? inst->args[1] : inst->args[2]);
    return inst->args[1] == inst->args[2] ? sf_alias_to(fold, inst, inst->args[1]) : true;
  case MOP_Load:
    return !mir_load_is_take(inst) && inst->res != MIR_NONE && sf_type_at(e, inst->args[0]) == e->f->values.ptr[inst->res] ? sf_alias_to(fold, inst, sf_value_at(e, out, inst->args[0], inst->loc)) : true;
  case MOP_IAddChk: case MOP_UAddChk:
    if ((sf_ci(e, inst->args[1], &q) && q == 0) || (sf_ci(e, inst->args[0], &p) && p == 0)) {
      inst->op = MOP_Bin; inst->imm = (MirImm){.tag = MI_KIND, .a = MB_ADD}; fold->changed = true;
    }
    return true;
  case MOP_ISubChk: case MOP_USubChk:
    if (sf_ci(e, inst->args[1], &q) && q == 0) {
      inst->op = MOP_Bin; inst->imm = (MirImm){.tag = MI_KIND, .a = MB_SUB}; fold->changed = true;
    }
    return true;
  case MOP_IMulChk: case MOP_UMulChk:
    if ((sf_ci(e, inst->args[1], &q) && (q == 0 || q == 1)) || (sf_ci(e, inst->args[0], &p) && (p == 0 || p == 1))) {
      inst->op = MOP_Bin; inst->imm = (MirImm){.tag = MI_KIND, .a = MB_MUL}; fold->changed = true;
    }
    return true;
  case MOP_SDivChk: case MOP_SRemChk: {
    const MirOp k = mir_key(inst);
    if (sf_ci(e, inst->args[1], &q) && q != 0 && q != -1) {
      if (sf_ci(e, inst->args[0], &p)) return sf_set_const(fold, inst, false, k == MOP_SDivChk ? p / q : p % q);
      inst->op = MOP_Bin;
      inst->imm = (MirImm){.tag = MI_KIND, .a = k == MOP_SDivChk ? MB_SDIV : MB_SREM};
      fold->changed = true;
    }
    return true;
  }
  case MOP_UDivChk: case MOP_URemChk: {
    const MirOp k = mir_key(inst);
    if (sf_ci(e, inst->args[1], &q) && q != 0) {
      const uint64_t uq = (uint64_t)q;
      if (sf_ci(e, inst->args[0], &p)) {
        const uint64_t up = (uint64_t)p;
        return sf_set_const(fold, inst, false, (int64_t)(k == MOP_UDivChk ? up / uq : up % uq));
      }
      if ((uq & (uq - 1)) == 0 && inst->res != MIR_NONE) {
        const MirTy rty = e->f->values.ptr[inst->res];
        const int64_t cv = k == MOP_UDivChk ? (int64_t)__builtin_ctzll(uq) : (int64_t)(uq - 1);
        const MirValue cval = mir_new_value(e->f, rty);
        const MirInst cinst = opt_inst_make(e->m, MOP_Const, NULL, 0, mir_imm_int(cv), cval, inst->loc);
        opt_inst_vec_push(e->arena, out, &cinst); sf_note_def(e, &cinst);
        const MirValue args[2] = {inst->args[0], cval};
        inst->args = mir_args_copy(e->m, args, 2);
        if (k == MOP_UDivChk) { inst->op = MOP_Bin; inst->imm = (MirImm){.tag = MI_KIND, .a = MB_LSHR}; }
        else { inst->op = MOP_Bin; inst->imm = (MirImm){.tag = MI_KIND, .a = MB_AND}; }
        fold->changed = true;
      }
    }
    return true;
  }
  case MOP_FaultSite: {
    const SfVal *d = sf_def(e, inst->args[0]);
    if (d == NULL) return true;
    const uint32_t eff = d->op >= MOP_IAddChk ? MIR_E_FAULTS : d->op >= MOP_IAdd ? 0u : (uint32_t)mir_op_info[d->op].effects;
    return (eff & MIR_E_FAULTS) == 0 ? sf_set_const(fold, inst, true, 0) : true;
  }
  case MOP_AltGet: {
    const SfVal *d = inst->nargs > 0 ? sf_def(e, inst->args[0]) : NULL;
    if (mir_alt_is_tag(inst)) return d != NULL && d->is_alt ? sf_set_const(fold, inst, false, (int64_t)d->alt_case) : true;
    return !mir_alt_is_take(inst) && d != NULL && d->is_alt && d->alt_plain && inst->imm.tag == MI_ALTFIELD && inst->imm.b == d->alt_case &&
           inst->res != MIR_NONE && inst->imm.c < d->alt_nargs ? sf_alias_to(fold, inst, d->alt_args[inst->imm.c]) : true;
  }
  case MOP_Leaf:
    if (mir_word_is(inst, MWD_LEN) && inst->nargs > 0 && mir_value_ty(e->f, inst->args[0]) != MIR_STR) {
      MirValue v = inst->args[0];
      for (int hop = 0; hop < 8; hop++) {
        const SfVal *d = sf_def(e, v);
        if (d == NULL) break;
        if (d->op == MOP_Const && !d->has_const && d->bits >= 0) return sf_set_const(fold, inst, false, d->bits);
        if (d->op == MOP_MoveOut || d->op == MOP_Clone) { v = d->a0; continue; }
        if (d->op == MOP_TypeGet && d->bits >= 0) {
          const SfVal *t = sf_def(e, d->a0);
          if (t != NULL && t->op == MOP_TypeNew && (uint64_t)d->bits < t->alt_nargs) { v = t->alt_args[d->bits]; continue; }
        }
        break;
      }
    }
    return true;
  default: return true;
  }
}

static bool sf_fold_term(const SfFold *fold, MirBlockData *b) {
  MirTerm *t = &b->term; int64_t c = 0;
  if (t->kind == MT_CONDBR) {
    MirTarget chosen = t->a;
    if (sf_ci(fold->env, t->value, &c)) chosen = c != 0 ? t->a : t->b;
    else if (!(t->a.block == t->b.block && t->a.nargs == t->b.nargs &&
               (t->a.nargs == 0 || __builtin_memcmp(t->a.args, t->b.args, sizeof(MirValue) * t->a.nargs) == 0))) return false;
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
  for (uint32_t bi = 0; bi < f->blocks.len; bi++)
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++)
      if (f->blocks.ptr[bi].insts.ptr[ii].res != MIR_NONE) sf_note_def(&env, &f->blocks.ptr[bi].insts.ptr[ii]);
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  SfFold fold = {&env, &subst, false};
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *blk = &f->blocks.ptr[bi];
    OptInstVec out = {0}; bool copied = false;
    MirValue pfs[32]; uint32_t npfs = 0;
    for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
      MirInst inst = blk->insts.ptr[ii];
      if (subst.count > 0) for (uint32_t k = 0; k < inst.nargs; k++) inst.args[k] = opt_subst_resolve(&subst, inst.args[k]);
      MirValue pf_hit = MIR_NONE;
      if (inst.op == MOP_PtrField && inst.res != MIR_NONE && inst.nargs == 1 && inst.imm.tag == MI_FIELD) {
        const int64_t bits = (int64_t)(((uint64_t)inst.imm.a << 32) | inst.imm.b);
        for (uint32_t p = 0; p < npfs; p++) {
          const SfVal *d = sf_def(&env, pfs[p]);
          if (d != NULL && d->a0 == inst.args[0] && d->bits == bits) { pf_hit = pfs[p]; break; }
        }
        if (pf_hit == MIR_NONE && npfs < 32) pfs[npfs++] = inst.res;
      }
      if (!copied) {
        OptInstVec extra = {0};
        const bool keep = pf_hit != MIR_NONE ? sf_alias_to(&fold, &inst, pf_hit) : sf_rule(&fold, &extra, &inst);
        if (keep && extra.n == 0) { blk->insts.ptr[ii] = inst; if (inst.res != MIR_NONE) sf_note_def(&env, &inst); }
        else {
          copied = true;
          for (uint32_t j = 0; j < ii; j++) opt_inst_vec_push(&arena, &out, &blk->insts.ptr[j]);
          for (uint32_t j = 0; j < extra.n; j++) opt_inst_vec_push(&arena, &out, &extra.v[j]);
          if (keep) { if (inst.res != MIR_NONE) sf_note_def(&env, &inst); opt_inst_vec_push(&arena, &out, &inst); }
        }
      } else if (pf_hit != MIR_NONE ? sf_alias_to(&fold, &inst, pf_hit) : sf_rule(&fold, &out, &inst)) {
        if (inst.res != MIR_NONE) sf_note_def(&env, &inst);
        opt_inst_vec_push(&arena, &out, &inst);
      }
    }
    if (copied) opt_block_set_insts(blk, out.v, out.n);
    if (subst.count > 0) opt_subst_term(&blk->term, &subst);
    fold.changed |= sf_fold_term(&fold, blk);
  }
  opt_subst_apply(f, &subst);
  ms_arena_free(&arena);
  return fold.changed;
}

/* ---- block parameters, block merging, and branch threading ---- */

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
  for (uint32_t b = 1; b < f->blocks.len && !any; b++)
    any = f->blocks.ptr[b].insts.len == 0 && f->blocks.ptr[b].term.kind == MT_BR && f->blocks.ptr[b].term.a.block != b;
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
      const bool quiet = mir_call_ext(in) ? (d == NULL || d->leaf || d->noreturn)
                                          : (!mir_call_ind(in) && !mir_call_method(in) && !mir_call_fn(in) &&
                                             in->op != MOP_Drop && in->op != MOP_Release);
      if (role == MR_SHIELD_ENTER) { is_open = true; at = i; }
      else if (role == MR_SHIELD_EXIT && is_open) { list[count++] = at; list[count++] = i; is_open = false; changed = true; }
      else if (is_open && !quiet) is_open = false;
    }
    if (count > 0) mir_block_remove(b, list, count);
  }
  ms_arena_free(&arena);
  return changed;
}

static void sm_slot_info(MsArena *arena, const MirFunc *f, bool **is_slot_out, bool **non_private_out, bool **multi_block_out) {
  const size_t nv = f->values.len + 1;
  bool *is_slot = MS_ARENA_NEW_ARRAY(arena, bool, nv);
  bool *np = MS_ARENA_NEW_ARRAY(arena, bool, nv);
  bool *multi = MS_ARENA_NEW_ARRAY(arena, bool, nv);
  uint32_t *home = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, nv);
  for (size_t v = 0; v < nv; v++) home[v] = MIR_NONE;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t k = 0; k < b->insts.len; k++) {
      const MirInst *i = &b->insts.ptr[k];
      if (i->op == MOP_Slot && i->res != MIR_NONE) is_slot[i->res] = true;
      for (uint32_t a = 0; a < i->nargs; a++) {
        const MirValue v = i->args[a];
        if (!((mir_store_is_put(i) || mir_load_is_take(i)) && a == 0)) np[v] = true;
        if (home[v] == MIR_NONE) home[v] = bi;
        else if (home[v] != bi) multi[v] = true;
      }
    }
    opt_mark_term_values(&b->term, np);
    opt_mark_term_values(&b->term, multi);
  }
  *is_slot_out = is_slot; *non_private_out = np; *multi_block_out = multi;
}

static bool sm_put_takes(MirFunc *f) {
  MsArena arena = ms_arena_new();
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  bool **dead = opt_dead_flags(&arena, f), any = false;
  bool *is_slot = NULL, *non_private = NULL, *multi_block = NULL;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t pi = 0; pi < b->insts.len; pi++) {
      const MirInst *put = &b->insts.ptr[pi];
      if (!mir_store_is_put(put)) continue;
      if (is_slot == NULL) sm_slot_info(&arena, f, &is_slot, &non_private, &multi_block);
      const MirValue slot = put->args[0], v = put->args[1];
      if (!is_slot[slot]) continue;
      for (uint32_t ti = pi + 1; ti < b->insts.len; ti++) {
        const MirInst *take = &b->insts.ptr[ti];
        if (mir_load_is_take(take) && take->args[0] == slot) {
          if (take->res != MIR_NONE && f->values.ptr[take->res] == f->values.ptr[v]) { opt_subst_set(&subst, take->res, v); dead[bi][pi] = dead[bi][ti] = any = true; }
          break;
        }
        if (opt_inst_uses(take, slot)) break;
        const uint32_t eff = mir_inst_effects(take);
        if (eff != 0 && (non_private[slot] || ((eff & MIR_E_FAULTS) != 0 && multi_block[slot]))) break;
      }
    }
  }
  if (any) { opt_sweep_dead(f, (bool *const *)dead); opt_subst_apply(f, &subst); }
  ms_arena_free(&arena);
  return any;
}

typedef struct SdState { bool *cand; uint32_t rem; bool changed; } SdState;
static void sd_clear_cb(void *ctx, MirValue v) { SdState *s = ctx; if (s->cand[v]) { s->cand[v] = false; s->rem--; s->changed = true; } }

static bool sm_clone_is_pure(const MirModule *m, MirTy ty, uint32_t depth) {
  if (ty == MIR_NONE) return true;
  if (depth > 16) return false;
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  switch ((MirTyKind)d->kind) {
  case MK_IFACE: case MK_FN: return false;
  case MK_ARRAY: return sm_clone_is_pure(m, d->elem, depth + 1);
  case MK_TYPE: {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    if (td->clone_fn1 != 0 && !td->bytes && td->seq_elem1 == 0 && td->map_key1 == 0 && td->drop_fn1 == 0) return false;
    for (uint32_t i = 0; i < td->nfields; i++)
      if (!td->fields[i].borrowed && !sm_clone_is_pure(m, td->fields[i].ty, depth + 1)) return false;
    return true;
  }
  case MK_ALTERNATIVE: {
    const MirAltDef *alt = &m->alts.ptr[d->id];
    for (uint32_t c = 0; c < alt->ncases; c++)
      for (uint32_t f = 0; f < alt->cases[c].nfields; f++)
        if (!alt->cases[c].fields[f].borrowed && !sm_clone_is_pure(m, alt->cases[c].fields[f].ty, depth + 1)) return false;
    return true;
  }
  default: return true;
  }
}

static bool sm_dead_owned(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  SdState s = {.cand = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)f->values.len + 1)};
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      MirMode mode;
      if (i->res == MIR_NONE || !mir_result_mode(m, f, i, &mode) || mode != MM_MOVE || i->nargs > SD_MAX_ARGS) continue;
      const MirExtern *e = opt_extern_of(m, i);
      const bool dead_type = i->op == MOP_TypeNew && m->type_defs.ptr[i->imm.a].drop_fn1 == 0;
      const bool dead_clone = i->op == MOP_Clone && sm_clone_is_pure(m, mir_value_ty(f, i->res), 0);
      if (((i->op == MOP_AltNew && !mir_alt_is_view(i)) || dead_type || dead_clone || (e != NULL && e->pure && e->fresh)) && !s.cand[i->res]) {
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
              if (!((mir_drop_plain(i) || mir_release_alt(i)) && s.cand[v]) && modes[k] == MM_MOVE && !s.cand[v] && mir_bits_test(&owned, v)) {
                sd_clear_cb(&s, i->res); break;
              }
            }
          } else if (!mir_drop_plain(i) && !mir_release_alt(i)) {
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
        if (!((mir_drop_plain(i) || mir_release_alt(i)) && s.cand[i->args[0]]) && !(i->res != MIR_NONE && s.cand[i->res])) b->insts.ptr[kept++] = *i;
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
      if ((mir_inst_effects(inst) & (MIR_E_WRITES | MIR_E_FAULTS | MIR_E_IO | MIR_E_OWNERSHIP)) == 0 &&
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

static bool sm_known_case_edge(const MirFunc *f, const MirInst *const *defs, MirBlock pred, MirBlock succ,
                               MirValue v, uint32_t ncases, uint32_t *out_case) {
  const MirTerm *t = &f->blocks.ptr[pred].term;
  if (t->kind == MT_CONDBR && t->value < f->values.len && defs[t->value] != NULL) {
    const MirInst *cmp = defs[t->value];
    if (cmp->op != MOP_Cmp || cmp->imm.tag != MI_CC || cmp->nargs != 2) return false;
    const uint32_t cc = cmp->imm.a;
    if (cc != MCC_EQ && cc != MCC_NE) return false;
    const MirInst *lhs = cmp->args[0] < f->values.len ? defs[cmp->args[0]] : NULL;
    const MirInst *rhs = cmp->args[1] < f->values.len ? defs[cmp->args[1]] : NULL;
    int64_t k = -1;
    if (lhs != NULL && mir_alt_is_tag(lhs) && lhs->nargs > 0 && lhs->args[0] == v && rhs != NULL && mir_const_int(rhs)) k = rhs->imm.i;
    else if (rhs != NULL && mir_alt_is_tag(rhs) && rhs->nargs > 0 && rhs->args[0] == v && lhs != NULL && mir_const_int(lhs)) k = lhs->imm.i;
    else return false;
    if (k < 0 || (uint64_t)k >= ncases) return false;
    const bool is_eq = (cc == MCC_EQ && succ == t->a.block) || (cc == MCC_NE && succ == t->b.block);
    if (is_eq) { *out_case = (uint32_t)k; return true; }
    if (ncases == 2) { *out_case = 1u - (uint32_t)k; return true; }
    return false;
  }
  if (t->kind == MT_SWITCH && t->value < f->values.len && defs[t->value] != NULL) {
    const MirInst *tag = defs[t->value];
    if (!mir_alt_is_tag(tag) || tag->nargs == 0 || tag->args[0] != v) return false;
    for (uint32_t j = 0; j < t->ncases; j++) {
      if (t->cases[j].target.block == succ) {
        if (t->cases[j].value >= 0 && (uint64_t)t->cases[j].value < ncases) { *out_case = (uint32_t)t->cases[j].value; return true; }
        return false;
      }
    }
  }
  return false;
}

bool opt_known_alt_drops_func(MirModule *m, MirFunc *f) {
  bool has = false;
  for (uint32_t bi = 0; bi < f->blocks.len && !has; bi++)
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len && !has; ii++) {
      const MirInst *in = &f->blocks.ptr[bi].insts.ptr[ii];
      has = mir_drop_plain(in) && mir_ty_data(m, f->values.ptr[in->args[0]])->kind == MK_ALTERNATIVE;
    }
  if (!has) return false;
  MsArena arena = ms_arena_new();
  const MirInst **defs = NULL;
  opt_defs(&arena, f, &defs, NULL);
  uint32_t *edges = MS_ARENA_NEW_ARRAY(&arena, uint32_t, (size_t)f->blocks.len + 1);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirTerm *t = &f->blocks.ptr[bi].term;
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) edges[mir_term_target_const(t, s)->block]++;
  }
  const MirPreds preds = mir_preds(&arena, f);
  MirBlock *order = NULL;
  const uint32_t reachable = mir_rpo(&arena, f, &order);
  const MirBlock *idom = mir_dominators(&arena, f, order, reachable, &preds);
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    if (idom[bi] == MIR_NONE) continue;
    MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      MirInst *in = &b->insts.ptr[ii];
      if (!mir_drop_plain(in)) continue;
      const MirValue v = in->args[0];
      const MirTyData *td = mir_ty_data(m, f->values.ptr[v]);
      if (td->kind != MK_ALTERNATIVE) continue;
      const uint32_t alt_id = td->id, ncases = m->alts.ptr[alt_id].ncases;
      if (ncases == 0) continue;
      uint32_t k = MIR_NONE;
      if (defs[v] != NULL && defs[v]->op == MOP_AltNew && !mir_alt_is_view(defs[v]) && defs[v]->imm.tag == MI_CASE && defs[v]->imm.b < ncases) {
        k = defs[v]->imm.b;
      } else {
        for (MirBlock cur = bi; cur != 0 && cur != MIR_NONE; cur = idom[cur]) {
          const MirBlock pred = idom[cur];
          if (pred == cur || pred == MIR_NONE) break;
          if (edges[cur] == 1 && sm_known_case_edge(f, defs, pred, cur, v, ncases, &k)) break;
        }
      }
      if (k != MIR_NONE) {
        in->op = MOP_Release;
        in->imm = mir_imm_altmask(alt_id, k, 0);
        changed = true;
      }
    }
  }
  ms_arena_free(&arena);
  return changed;
}

/* ---- driver ---- */

enum { SM_SHIELDS = 1, SM_PUT_TAKES = 2, SM_DEAD_OWNED = 4 };

static uint32_t sm_present(const MirModule *m, const MirFunc *f) {
  uint32_t mask = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (mir_store_is_put(i)) mask |= SM_PUT_TAKES;
      else if (i->op == MOP_AltNew || i->op == MOP_TypeNew || i->op == MOP_Clone) mask |= SM_DEAD_OWNED;
      else {
        const MirExtern *e = opt_extern_of(m, i);
        if (e != NULL) {
          if (e->role == MR_SHIELD_ENTER) mask |= SM_SHIELDS;
          if (e->pure && e->fresh) mask |= SM_DEAD_OWNED;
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
      c |= sm_dce(m, f);
      if (!c) break;
      any = true;
    }
    uint32_t mask = sm_present(m, f);
    bool pat = false;
    if ((mask & SM_SHIELDS) && sm_shields(m, f)) { pat = true; mask = sm_present(m, f); }
    if ((mask & SM_PUT_TAKES) && sm_put_takes(f)) { pat = true; mask = sm_present(m, f); }
    if ((mask & SM_DEAD_OWNED) && sm_dead_owned(m, f)) pat = true;
    if (!pat) break;
    any = true;
  }
  return any;
}
