/* opt_sortgen.c: generates specialized driftsort or integer sort calls for known comparators. */
#include "compiler/opt/opt_internal.h"

/* ---- recognising a sort ---- */

static bool sg_word_elem(const MirModule *m, uint32_t thunk, uint32_t g, MirTy *elem) {
  const MirFunc *code = &m->funcs.ptr[g], *th = &m->funcs.ptr[thunk];
  bool found = false;
  for (uint32_t b = 0; b < th->blocks.len && !found; b++) {
    for (uint32_t i = 0; i < th->blocks.ptr[b].insts.len && !found; i++) {
      const MirInst *inst = &th->blocks.ptr[b].insts.ptr[i];
      if (inst->op == MOP_Load && inst->imm.tag == MI_TY) {
        *elem = inst->imm.a;
        found = true;
      }
    }
  }
  if (!found) {
    return false;
  }
  const MirTy t = *elem;
  const bool shaped = code->kind == MFK_CLOSURE && code->nparams == 3 && code->params[0].ty == MIR_PTR &&
                      code->params[1].ty == t && code->params[2].ty == t && code->ret == MIR_INT;
  const bool plain = t == MIR_INT || t == MIR_FLOAT || t == MIR_STR || mir_ty_data(m, t)->kind == MK_TYPE;
  return shaped && plain;
}

static bool sg_comparator(const MirModule *m, uint32_t g, const MirFunc **out, MirValue *a, MirValue *b) {
  const MirFunc *closure = &m->funcs.ptr[g];
  if (closure->blocks.len != 1 || closure->blocks.ptr[0].params.len != 3) {
    return false;
  }
  const MirFunc *fn = closure;
  uint32_t skip = 1;
  const MirBlockData *only = &closure->blocks.ptr[0];
  const MirValue p = only->params.ptr[1].value, q = only->params.ptr[2].value;
  if (only->insts.len == 1 && only->term.kind == MT_RET && only->term.value != MIR_NONE) {
    const MirInst *call = &only->insts.ptr[0];
    if (call->op == MOP_Call && call->res == only->term.value && call->nargs == 2 &&
        call->args[0] == p && call->args[1] == q) {
      if (call->imm.tag != MI_FUNC) {
        return false;
      }
      fn = &m->funcs.ptr[call->imm.a];
      skip = 0;
    }
  }
  if (fn->blocks.ptr[0].params.len != skip + 2) {
    return false;
  }
  *out = fn;
  *a = fn->blocks.ptr[0].params.ptr[skip].value;
  *b = fn->blocks.ptr[0].params.ptr[skip + 1].value;
  return true;
}

static bool sg_difference_order(const MirModule *m, uint32_t g, bool *desc) {
  const MirFunc *fn = NULL;
  MirValue a = MIR_NONE, b = MIR_NONE;
  if (!sg_comparator(m, g, &fn, &a, &b) || fn->blocks.len != 1) {
    return false;
  }
  const MirBlockData *only = &fn->blocks.ptr[0];
  const MirInst *sub = NULL;
  for (uint32_t i = 0; i < only->insts.len; i++) {
    if (only->insts.ptr[i].op == MOP_DepthEnter) {
      continue;
    }
    if (sub != NULL) {
      return false;
    }
    sub = &only->insts.ptr[i];
  }
  if (sub == NULL || only->term.kind != MT_RET || only->term.value == MIR_NONE || sub->op != MOP_ISubChk ||
      sub->res != only->term.value || sub->nargs != 2) {
    return false;
  }
  if (sub->args[0] == a && sub->args[1] == b) {
    *desc = false;
    return true;
  }
  if (sub->args[0] == b && sub->args[1] == a) {
    *desc = true;
    return true;
  }
  return false;
}

/* ---- evaluating a comparator on three orderings ---- */

typedef enum SgKind { SGK_NONE, SGK_ARG, SGK_NUM, SGK_BOXED, SGK_PAYLOAD } SgKind;

typedef struct SgVal {
  uint8_t kind;
  int64_t n;
} SgVal;

typedef struct SgEnv {
  SgVal *vals;
  uint32_t nvals;
  MsArena *arena;
} SgEnv;

static bool sg_get(const SgEnv *env, MirValue v, SgVal *out) {
  if (v >= env->nvals || env->vals[v].kind == SGK_NONE) {
    return false;
  }
  *out = env->vals[v];
  return true;
}

static bool sg_set(SgEnv *env, MirValue v, SgVal val) {
  if (v == MIR_NONE || v >= env->nvals) {
    return false;
  }
  env->vals[v] = val;
  return true;
}

static bool sg_step(SgEnv *env, const MirInst *inst) {
  SgVal x = {0}, y = {0}, z = {0};
  switch ((MirOp)inst->op) {
  case MOP_IConst: return sg_set(env, inst->res, (SgVal){SGK_NUM, inst->imm.i});
  case MOP_Clone: return inst->nargs >= 1 && sg_get(env, inst->args[0], &x) && sg_set(env, inst->res, x);
  case MOP_ICmp:
    if (inst->imm.tag != MI_CC || inst->nargs < 2 || !sg_get(env, inst->args[0], &x) ||
        !sg_get(env, inst->args[1], &y) || x.kind != y.kind || (x.kind != SGK_ARG && x.kind != SGK_NUM)) {
      return false;
    }
    return sg_set(env, inst->res, (SgVal){SGK_NUM, mir_cc_holds((MirCc)inst->imm.a, x.n, y.n) ? 1 : 0});
  case MOP_Select:
    if (inst->nargs < 3 || !sg_get(env, inst->args[0], &x) || !sg_get(env, inst->args[1], &y) ||
        !sg_get(env, inst->args[2], &z) || x.kind != SGK_NUM || y.kind != SGK_NUM || z.kind != SGK_NUM) {
      return false;
    }
    return sg_set(env, inst->res, x.n != 0 ? y : z);
  case MOP_B2I:
    return inst->nargs >= 1 && sg_get(env, inst->args[0], &x) && x.kind == SGK_NUM &&
           sg_set(env, inst->res, (SgVal){SGK_NUM, x.n != 0 ? 1 : 0});
  case MOP_IAdd: case MOP_ISub:
    if (inst->nargs < 2 || !sg_get(env, inst->args[0], &x) || !sg_get(env, inst->args[1], &y) ||
        x.kind != SGK_NUM || y.kind != SGK_NUM || x.n < -1 || x.n > 1 || y.n < -1 || y.n > 1) {
      return false;
    }
    return sg_set(env, inst->res, (SgVal){SGK_NUM, inst->op == MOP_IAdd ? x.n + y.n : x.n - y.n});
  case MOP_IfaceNew:
    return inst->nargs >= 1 && sg_get(env, inst->args[0], &x) && x.kind == SGK_ARG &&
           sg_set(env, inst->res, (SgVal){SGK_BOXED, x.n});
  case MOP_IfaceData:
    return inst->nargs >= 1 && sg_get(env, inst->args[0], &x) && x.kind == SGK_BOXED &&
           sg_set(env, inst->res, (SgVal){SGK_PAYLOAD, x.n});
  case MOP_Load:
    return inst->nargs >= 1 && sg_get(env, inst->args[0], &x) && x.kind == SGK_PAYLOAD &&
           sg_set(env, inst->res, (SgVal){SGK_ARG, x.n});
  default: return false;
  }
}

static bool sg_enter(SgEnv *env, const MirFunc *g, const MirTarget *target) {
  const MirBlockData *dest = &g->blocks.ptr[target->block];
  if (dest->params.len != target->nargs) {
    return false;
  }
  SgVal *passed = MS_ARENA_NEW_ARRAY(env->arena, SgVal, (size_t)target->nargs + 1);
  for (uint32_t i = 0; i < target->nargs; i++) {
    if (!sg_get(env, target->args[i], &passed[i])) {
      return false;
    }
  }
  for (uint32_t i = 0; i < target->nargs; i++) {
    if (!sg_set(env, dest->params.ptr[i].value, passed[i])) {
      return false;
    }
  }
  return true;
}

static bool sg_negative(MsArena *arena, const MirFunc *g, MirValue a, MirValue b, int64_t x, int64_t y,
                        bool *negative) {
  SgEnv env = {MS_ARENA_NEW_ARRAY(arena, SgVal, g->values.len + 1), (uint32_t)g->values.len, arena};
  (void)sg_set(&env, a, (SgVal){SGK_ARG, x});
  (void)sg_set(&env, b, (SgVal){SGK_ARG, y});
  uint32_t block = 0;
  for (uint32_t step = 0; step < 64; step++) {
    const MirBlockData *bd = &g->blocks.ptr[block];
    for (uint32_t i = 0; i < bd->insts.len; i++) {
      const MirInst *inst = &bd->insts.ptr[i];
      if (inst->op == MOP_DepthEnter || inst->op == MOP_Drop) {
        continue;
      }
      if (!sg_step(&env, inst)) {
        return false;
      }
    }
    const MirTarget *target = NULL;
    SgVal c = {0};
    switch ((MirTermKind)bd->term.kind) {
    case MT_RET:
      if (bd->term.value == MIR_NONE || !sg_get(&env, bd->term.value, &c) || c.kind != SGK_NUM) {
        return false;
      }
      *negative = c.n < 0;
      return true;
    case MT_BR:
      target = &bd->term.a;
      break;
    case MT_CONDBR:
      if (!sg_get(&env, bd->term.value, &c) || c.kind != SGK_NUM) {
        return false;
      }
      target = c.n != 0 ? &bd->term.a : &bd->term.b;
      break;
    case MT_SWITCH: case MT_FAULT: case MT_UNREACHABLE:
      return false;
    }
    if (!sg_enter(&env, g, target)) {
      return false;
    }
    block = target->block;
  }
  return false;
}

static bool sg_plain_int_order(MsArena *arena, const MirModule *m, uint32_t g, bool *desc) {
  const MirFunc *fn = NULL;
  MirValue a = MIR_NONE, b = MIR_NONE;
  if (!sg_comparator(m, g, &fn, &a, &b)) {
    return false;
  }
  bool lt = false, eq = false, gt = false;
  if (!sg_negative(arena, fn, a, b, 0, 1, &lt) || !sg_negative(arena, fn, a, b, 1, 1, &eq) ||
      !sg_negative(arena, fn, a, b, 1, 0, &gt) || eq || lt == gt) {
    return false;
  }
  *desc = gt;
  return true;
}

/* ---- rewriting a call ---- */

static void sg_splice(MirBlockData *block, uint32_t at, const MirInst *insts, uint32_t n) {
  block->insts.ptr[at] = insts[0];
  for (uint32_t k = 1; k < n; k++) {
    mir_block_insert(block, at + k, &insts[k]);
  }
}

static void sg_shadow_externs(MirModule *m, uint32_t sort_ext, MirTy list, uint32_t *shadow, uint32_t *free) {
  MirExtern def = m->externs.ptr[sort_ext];
  def.name = mir_name(m, ms_span_of_text("msrt_list_shadow"));
  def.role = MR_RAW_SLOTS;
  def.nparams = 2;
  def.leaf = true;
  def.fresh = false;
  MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, 2);
  params[0] = (MirParam){list, MM_BORROW};
  params[1] = def.params[1];
  def.params = params;
  def.ret = list;
  MirParam moved = {list, MM_MOVE};
  MirExtern release = {.name = mir_name(m, ms_span_of_text("msrt_list_free_raw")),
                       .params = &moved,
                       .nparams = 1,
                       .ret = MIR_VOID,
                       .role = MR_RAW_FREE,
                       .leaf = true};
  *shadow = mir_extern_intern(m, &def);
  *free = mir_extern_intern(m, &release);
  m->externs.ptr[*shadow].role = MR_RAW_SLOTS;
  m->externs.ptr[*free].role = MR_RAW_FREE;
}

typedef struct SgEmit {
  MirModule *m;
  MirFunc *f;
  MirInst *insts;
  uint32_t n, cap;
  MirLoc loc;
} SgEmit;

static MirValue sg_push_to(SgEmit *s, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirValue res) {
  const MirInst inst = opt_inst_make(s->m, op, args, nargs, imm, res, s->loc);
  OPT_PUSH(&s->m->arena, s->insts, s->n, s->cap, MirInst, inst);
  return res;
}

static MirValue sg_push(SgEmit *s, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty) {
  return sg_push_to(s, op, args, nargs, imm, ty == MIR_NONE ? MIR_NONE : mir_new_value(s->f, ty));
}

static MirValue sg_comparator_env(SgEmit *s, MirValue closure, MirTy elem, bool captures) {
  if (!captures) {
    return sg_push(s, MOP_Slot, NULL, 0, mir_imm_ty(elem), MIR_PTR);
  }
  const MirValue slot = sg_push(s, MOP_Slot, NULL, 0, mir_imm_ty(mir_value_ty(s->f, closure)), MIR_PTR);
  const MirValue store_args[2] = {slot, closure};
  (void)sg_push(s, MOP_Store, store_args, 2, mir_imm_none(), MIR_NONE);
  return sg_push(s, MOP_Load, &slot, 1, mir_imm_ty(MIR_PTR), MIR_PTR);
}

typedef struct SgSite {
  uint32_t block, index, g;
  MirTy elem;
  bool captures, in_place;
} SgSite;

static void sg_rewrite_call(MirModule *m, MirFunc *f, const SgSite *site, uint32_t sort, uint32_t int_ext,
                            bool desc, bool owned, uint32_t shadow, uint32_t free_ext, uint32_t commit_ext) {
  const MirInst call = f->blocks.ptr[site->block].insts.ptr[site->index];
  const MirValue out = call.res, first = call.args[0];
  const MirTy list_ty = site->in_place ? mir_ty_list(m, site->elem) : mir_value_ty(f, out);
  SgEmit s = {m, f, NULL, 0, 0, call.loc};
  if (int_ext != MIR_NONE) {
    const MirValue list = site->in_place ? sg_push(&s, MOP_Load, &first, 1, mir_imm_ty(list_ty), list_ty)
                                         : sg_push_to(&s, MOP_Clone, &first, 1, mir_imm_none(), out);
    const MirValue flag = sg_push(&s, MOP_IConst, NULL, 0, mir_imm_int(desc ? 1 : 0), MIR_INT);
    const MirValue run_args[2] = {list, flag};
    const MirValue void_res = site->in_place ? out : mir_new_value(f, MIR_VOID);
    (void)sg_push_to(&s, MOP_CallRt, run_args, 2, mir_imm_ext(int_ext), void_res);
    sg_splice(&f->blocks.ptr[site->block], site->index, s.insts, s.n);
    return;
  }
  const MirValue closure = call.args[3];
  MirValue list = site->in_place ? sg_push(&s, MOP_Load, &first, 1, mir_imm_ty(list_ty), list_ty) : first;
  if (owned) {
    MirValue env = site->in_place ? MIR_NONE : sg_comparator_env(&s, closure, site->elem, site->captures);
    const MirValue shadow_args[2] = {list, call.args[1]};
    const MirValue items = sg_push(&s, MOP_CallRt, shadow_args, 2, mir_imm_ext(shadow), list_ty);
    const MirValue buf = sg_push(&s, MOP_CallRt, shadow_args, 2, mir_imm_ext(shadow), list_ty);
    const MirValue len = sg_push(&s, MOP_ListLen, &items, 1, mir_imm_none(), MIR_INT);
    const MirValue zero = sg_push(&s, MOP_IConst, NULL, 0, mir_imm_int(0), MIR_INT);
    if (site->in_place) {
      env = sg_comparator_env(&s, closure, site->elem, site->captures);
    }
    const MirValue sort_args[5] = {buf, items, zero, len, env};
    (void)sg_push(&s, MOP_Call, sort_args, 5, mir_imm_func(sort), MIR_VOID);
    (void)sg_push(&s, MOP_CallRt, &buf, 1, mir_imm_ext(free_ext), MIR_VOID);
    if (site->in_place) {
      const MirValue commit_args[3] = {first, items, call.args[1]};
      (void)sg_push_to(&s, MOP_CallRt, commit_args, 3, mir_imm_ext(commit_ext), out);
    } else {
      (void)sg_push_to(&s, MOP_Clone, &items, 1, mir_imm_none(), out);
      (void)sg_push(&s, MOP_CallRt, &items, 1, mir_imm_ext(free_ext), MIR_VOID);
    }
  } else {
    const MirValue work = site->in_place ? list : sg_push_to(&s, MOP_Clone, &first, 1, mir_imm_none(), out);
    const MirValue buf = sg_push(&s, MOP_Clone, &work, 1, mir_imm_none(), list_ty);
    const MirValue len = sg_push(&s, MOP_ListLen, &work, 1, mir_imm_none(), MIR_INT);
    const MirValue zero = sg_push(&s, MOP_IConst, NULL, 0, mir_imm_int(0), MIR_INT);
    const MirValue env = sg_comparator_env(&s, closure, site->elem, site->captures);
    const MirValue run_args[5] = {buf, work, zero, len, env};
    (void)sg_push_to(&s, MOP_Call, run_args, 5, mir_imm_func(sort),
                     site->in_place ? out : mir_new_value(f, MIR_VOID));
    (void)sg_push(&s, MOP_Drop, &buf, 1, mir_imm_none(), MIR_NONE);
  }
  sg_splice(&f->blocks.ptr[site->block], site->index, s.insts, s.n);
}

/* ---- driftsort MIR builder ---- */

enum { SD_SMALL = 20 };

typedef struct SdEm {
  MirBuilder *b;
  MirTy elem;
  uint32_t g;
} SdEm;

typedef struct SdParts {
  uint32_t ins, merge, part, pivot, quick, msort, mergesort;
} SdParts;

typedef struct SdScan {
  MirValue items, ends, env, n, min_run, zero, one;
} SdScan;

static inline MirValue sd_b2i(SdEm *e, MirValue f) { return mir_b_emit1(e->b, MOP_B2I, f, mir_imm_none(), MIR_INT); }
static inline MirValue sd_at(SdEm *e, MirValue l, MirValue i) {
  return mir_b_emit2(e->b, MOP_ListAddrU, l, i, mir_imm_none(), MIR_PTR);
}
static inline MirValue sd_ld(SdEm *e, MirValue l, MirValue i) { return mir_b_load(e->b, sd_at(e, l, i), e->elem); }
static inline void sd_st(SdEm *e, MirValue l, MirValue i, MirValue v) { mir_b_store(e->b, sd_at(e, l, i), v); }
static inline MirValue sd_ldi(SdEm *e, MirValue l, MirValue i) { return mir_b_load(e->b, sd_at(e, l, i), MIR_INT); }
static inline void sd_unit_ret(SdEm *e) { mir_b_ret(e->b, mir_b_unit(e->b)); }
static inline MirValue sd_add(SdEm *e, MirValue a, MirValue b) { return mir_b_binop(e->b, MOP_IAdd, a, b); }
static inline MirValue sd_sub(SdEm *e, MirValue a, MirValue b) { return mir_b_binop(e->b, MOP_ISub, a, b); }
static inline MirValue sd_addk(SdEm *e, MirValue a, int64_t k) { return ob_int(e->b, MOP_IAdd, a, k); }
static inline MirValue sd_cmp(SdEm *e, MirCc cc, MirValue a, MirValue b) { return mir_b_icmp(e->b, cc, a, b); }
static inline MirValue sd_var(SdEm *e, MirVar v) { return mir_b_use_var(e->b, v); }
static inline void sd_set(SdEm *e, MirVar v, MirValue val) { mir_b_def_var(e->b, v, val); }

static MirValue sd_less(SdEm *e, MirValue env, MirValue x, MirValue y) {
  const MirValue args[3] = {env, x, y};
  return mir_b_icmp(e->b, MCC_LT, mir_b_call(e->b, e->g, args, 3), mir_b_iconst(e->b, 0));
}

static MirValue sd_not_less(SdEm *e, MirValue env, MirValue x, MirValue y) {
  return ob_icmp_k(e->b, MCC_EQ, sd_b2i(e, sd_less(e, env, x, y)), 0);
}

static MirBlock sd_ret_if_small(SdEm *e, uint32_t ins, MirValue items, MirValue lo, MirValue hi, MirValue n,
                                MirValue env) {
  const MirBlock rest = ob_if_ret(e->b, ob_icmp_k(e->b, MCC_LE, n, SD_SMALL));
  const MirValue args[4] = {items, lo, hi, env};
  (void)mir_b_call(e->b, ins, args, 4);
  sd_unit_ret(e);
  mir_b_switch_to(e->b, rest);
  return rest;
}

static void sd_build_ins(SdEm *e) {
  MirValue a[4];
  mir_b_params(e->b, a, 4);
  const MirValue items = a[0], lo = a[1], hi = a[2], env = a[3];
  const MirVar iv = ob_ivar(e->b, sd_addk(e, lo, 1));
  const ObLoop outer = ob_loop(e->b);
  MirValue i = sd_var(e, iv);
  ob_brk_if(e->b, sd_cmp(e, MCC_GE, i, hi), outer.exit);
  const MirValue x = sd_ld(e, items, i);
  const MirVar jv = ob_ivar(e->b, i);
  const ObLoop inner = ob_loop(e->b);
  MirValue j = sd_var(e, jv);
  ob_brk_if(e->b, sd_cmp(e, MCC_LE, j, lo), inner.exit);
  const MirValue jm = sd_addk(e, j, -1), y = sd_ld(e, items, jm);
  ob_brk_if(e->b, sd_not_less(e, env, x, y), inner.exit);
  sd_st(e, items, j, y);
  sd_set(e, jv, jm);
  ob_loop_end(e->b, &inner);
  sd_st(e, items, sd_var(e, jv), x);
  sd_set(e, iv, sd_addk(e, sd_var(e, iv), 1));
  ob_loop_end(e->b, &outer);
  sd_unit_ret(e);
}

static void sd_run_merge_side(SdEm *e, MirValue items, MirValue buf, MirValue lo, MirValue mid, MirValue hi,
                              MirValue env, MirValue mm1, bool fwd) {
  const MirVar kv = ob_ivar(e->b, fwd ? lo : mid);
  const ObLoop cp = ob_loop(e->b);
  const MirValue k = sd_var(e, kv);
  ob_brk_if(e->b, sd_cmp(e, MCC_GE, k, fwd ? mid : hi), cp.exit);
  sd_st(e, buf, k, sd_ld(e, items, k));
  sd_set(e, kv, sd_addk(e, k, 1));
  ob_loop_end(e->b, &cp);
  const MirVar lv = ob_ivar(e->b, fwd ? lo : mm1), rv = ob_ivar(e->b, fwd ? mid : hi), ov = ob_ivar(e->b, fwd ? lo : hi);
  const ObLoop main = ob_loop(e->b);
  const MirValue l = sd_var(e, lv), r = sd_var(e, rv);
  ob_brk_if(e->b, sd_cmp(e, fwd ? MCC_GE : MCC_LT, l, fwd ? mid : lo), main.exit);
  ob_brk_if(e->b, sd_cmp(e, fwd ? MCC_GE : MCC_LE, r, fwd ? hi : mid), main.exit);
  const MirValue pr = sd_at(e, fwd ? items : buf, fwd ? r : sd_addk(e, r, -1));
  const MirValue pl = sd_at(e, fwd ? buf : items, l);
  const MirValue take = sd_less(e, env, mir_b_load(e->b, pr, e->elem), mir_b_load(e->b, pl, e->elem));
  const MirValue o = sd_var(e, ov), o_back = fwd ? MIR_NONE : sd_addk(e, o, -1);
  sd_st(e, items, fwd ? o : o_back, mir_b_load(e->b, mir_b_select(e->b, take, fwd ? pr : pl, fwd ? pl : pr), e->elem));
  const MirValue tk = sd_b2i(e, take), keep = sd_sub(e, mir_b_iconst(e->b, 1), tk);
  sd_set(e, fwd ? rv : lv, fwd ? sd_add(e, r, tk) : sd_sub(e, l, tk));
  sd_set(e, fwd ? lv : rv, fwd ? sd_add(e, l, keep) : sd_sub(e, r, keep));
  sd_set(e, ov, fwd ? sd_addk(e, o, 1) : o_back);
  ob_loop_end(e->b, &main);
  const ObLoop rest = ob_loop(e->b);
  const MirVar cur_v = fwd ? lv : rv;
  const MirValue cur = sd_var(e, cur_v);
  ob_brk_if(e->b, sd_cmp(e, fwd ? MCC_GE : MCC_LE, cur, mid), rest.exit);
  const MirValue o2 = sd_var(e, ov), next = sd_addk(e, cur, fwd ? 1 : -1), o3 = sd_addk(e, o2, fwd ? 1 : -1);
  sd_st(e, items, fwd ? o2 : o3, sd_ld(e, buf, fwd ? cur : next));
  sd_set(e, cur_v, next);
  sd_set(e, ov, o3);
  ob_loop_end(e->b, &rest);
  sd_unit_ret(e);
}

static void sd_build_run_merge(SdEm *e) {
  MirValue a[6];
  mir_b_params(e->b, a, 6);
  const MirValue items = a[0], buf = a[1], lo = a[2], mid = a[3], hi = a[4], env = a[5];
  const MirValue mm1 = sd_addk(e, mid, -1);
  const MirBlock rest = ob_if_ret(e->b, sd_not_less(e, env, sd_ld(e, items, mid), sd_ld(e, items, mm1)));
  sd_unit_ret(e);
  mir_b_switch_to(e->b, rest);
  const MirBlock fwd = mir_b_new_block(e->b), back = mir_b_new_block(e->b);
  mir_b_cond_enter(e->b, sd_cmp(e, MCC_LE, sd_sub(e, mid, lo), sd_sub(e, hi, mid)), fwd, back);
  sd_run_merge_side(e, items, buf, lo, mid, hi, env, mm1, true);
  mir_b_switch_to(e->b, back);
  sd_run_merge_side(e, items, buf, lo, mid, hi, env, mm1, false);
}

static void sd_build_part(SdEm *e) {
  MirValue a[7];
  mir_b_params(e->b, a, 7);
  const MirValue items = a[0], buf = a[1], lo = a[2], hi = a[3], pivot = a[4], le = a[5], env = a[6];
  const MirValue zero = mir_b_iconst(e->b, 0), one = mir_b_iconst(e->b, 1), non_strict = sd_cmp(e, MCC_NE, le, zero);
  const MirVar iv = ob_ivar(e->b, lo), ltv = ob_ivar(e->b, zero), gev = ob_ivar(e->b, zero);
  const ObLoop loop = ob_loop(e->b);
  const MirValue i = sd_var(e, iv);
  ob_brk_if(e->b, sd_cmp(e, MCC_GE, i, hi), loop.exit);
  const MirValue x = sd_ld(e, items, i);
  const ObPick p = ob_pick(e->b, MIR_BOOL, non_strict);
  ob_pick_else(e->b, &p, sd_not_less(e, env, pivot, x));
  const MirValue before = ob_pick_end(e->b, &p, sd_less(e, env, x, pivot));
  const MirValue lt = sd_var(e, ltv), ge = sd_var(e, gev);
  mir_b_store(e->b, mir_b_select(e->b, before, sd_at(e, items, sd_add(e, lo, lt)), sd_at(e, buf, sd_add(e, lo, ge))), x);
  const MirValue c = sd_b2i(e, before);
  sd_set(e, ltv, sd_add(e, lt, c));
  sd_set(e, gev, sd_add(e, ge, sd_sub(e, one, c)));
  sd_set(e, iv, sd_addk(e, i, 1));
  ob_loop_end(e->b, &loop);
  const MirValue lt2 = sd_var(e, ltv), ge2 = sd_var(e, gev), dst = sd_add(e, lo, lt2);
  const MirVar kv = ob_ivar(e->b, zero);
  const ObLoop copy = ob_loop(e->b);
  const MirValue k = sd_var(e, kv);
  ob_brk_if(e->b, sd_cmp(e, MCC_GE, k, ge2), copy.exit);
  sd_st(e, items, sd_add(e, dst, k), sd_ld(e, buf, sd_add(e, lo, k)));
  sd_set(e, kv, sd_addk(e, k, 1));
  ob_loop_end(e->b, &copy);
  mir_b_ret(e->b, lt2);
}

static MirValue sd_call_pivot(SdEm *e, uint32_t pivot_fn, MirValue items, MirValue at, MirValue n8, MirValue depth,
                              MirValue env) {
  const MirValue s4 = mir_b_binop(e->b, MOP_IMul, n8, mir_b_iconst(e->b, 4));
  const MirValue s7 = mir_b_binop(e->b, MOP_IMul, n8, mir_b_iconst(e->b, 7));
  const MirValue args[6] = {items, at, sd_add(e, at, s4), sd_add(e, at, s7), depth, env};
  return mir_b_call(e->b, pivot_fn, args, 6);
}

static void sd_build_pivot(SdEm *e, const SdParts *parts) {
  MirValue a[6];
  mir_b_params(e->b, a, 6);
  const MirValue items = a[0], n = a[4], env = a[5], deep = ob_icmp_k(e->b, MCC_GE, n, 8);
  const MirValue n8 = ob_int(e->b, MOP_Sshr, n, 3);
  MirValue refined[3];
  for (uint32_t k = 0; k < 3; k++) {
    const ObPick p = ob_pick(e->b, MIR_INT, deep);
    ob_pick_else(e->b, &p, sd_call_pivot(e, parts->pivot, items, a[1 + k], n8, n8, env));
    refined[k] = ob_pick_end(e->b, &p, a[1 + k]);
  }
  const MirValue vx = sd_ld(e, items, refined[0]), vy = sd_ld(e, items, refined[1]), vz = sd_ld(e, items, refined[2]);
  const MirValue xy = sd_b2i(e, sd_less(e, env, vx, vy)), xz = sd_b2i(e, sd_less(e, env, vx, vz));
  const MirValue yz = sd_b2i(e, sd_less(e, env, vy, vz));
  const MirValue other = mir_b_select(e->b, ob_icmp_k(e->b, MCC_NE, mir_b_binop(e->b, MOP_Xor, yz, xy), 0), refined[2],
                                      refined[1]);
  mir_b_ret(e->b, mir_b_select(e->b, sd_cmp(e, MCC_EQ, xy, xz), other, refined[0]));
}

static void sd_quick_equal_tail(SdEm *e, const SdParts *parts, const MirValue *a, MirValue pv, MirValue zero,
                                MirValue one, MirValue next) {
  const MirValue items = a[0], buf = a[1], lo = a[2], hi = a[3], env = a[7];
  const MirValue part_args[7] = {items, buf, lo, hi, pv, one, env};
  const MirValue from = sd_add(e, lo, mir_b_call(e->b, parts->part, part_args, 7));
  const MirValue quick_args[8] = {items, buf, from, hi, zero, pv, next, env};
  (void)mir_b_call(e->b, parts->quick, quick_args, 8);
  sd_unit_ret(e);
}

static void sd_build_quick(SdEm *e, const SdParts *parts) {
  MirValue a[8];
  mir_b_params(e->b, a, 8);
  const MirValue items = a[0], buf = a[1], lo = a[2], hi = a[3], anc_set = a[4], anc = a[5], limit = a[6], env = a[7];
  const MirValue n = sd_sub(e, hi, lo), zero = mir_b_iconst(e->b, 0), one = mir_b_iconst(e->b, 1);
  sd_ret_if_small(e, parts->ins, items, lo, hi, n, env);
  MirBlock rest = ob_if_ret(e->b, sd_cmp(e, MCC_LE, limit, zero));
  const MirValue m_args[5] = {items, buf, lo, hi, env};
  (void)mir_b_call(e->b, parts->mergesort, m_args, 5);
  sd_unit_ret(e);
  mir_b_switch_to(e->b, rest);
  const MirValue n8 = ob_int(e->b, MOP_Sshr, n, 3);
  const MirValue pv = sd_ld(e, items, sd_call_pivot(e, parts->pivot, items, lo, n8,
                                                     mir_b_select(e->b, ob_icmp_k(e->b, MCC_GE, n, 64), n8, zero), env));
  const MirValue next = sd_addk(e, limit, -1);
  const ObPick pick = ob_pick(e->b, MIR_BOOL, sd_cmp(e, MCC_NE, anc_set, zero));
  ob_pick_else(e->b, &pick, sd_not_less(e, env, anc, pv));
  rest = ob_if_ret(e->b, ob_pick_end(e->b, &pick, mir_b_bconst(e->b, false)));
  sd_quick_equal_tail(e, parts, a, pv, zero, one, next);
  mir_b_switch_to(e->b, rest);
  const MirValue part_args[7] = {items, buf, lo, hi, pv, zero, env};
  const MirValue c = mir_b_call(e->b, parts->part, part_args, 7);
  rest = ob_if_ret(e->b, sd_cmp(e, MCC_EQ, c, zero));
  sd_quick_equal_tail(e, parts, a, pv, zero, one, next);
  mir_b_switch_to(e->b, rest);
  const MirValue mid = sd_add(e, lo, c);
  const MirValue lq[8] = {items, buf, lo, mid, anc_set, anc, next, env}, rq[8] = {items, buf, mid, hi, one, pv, next, env};
  (void)mir_b_call(e->b, parts->quick, lq, 8);
  (void)mir_b_call(e->b, parts->quick, rq, 8);
  sd_unit_ret(e);
}

static MirValue sd_end_of(SdEm *e, MirValue ends, MirValue k, MirValue one) {
  return mir_b_binop(e->b, MOP_Sshr, sd_ldi(e, ends, k), one);
}

static void sd_build_runs(SdEm *e, const SdParts *parts) {
  MirValue a[7];
  mir_b_params(e->b, a, 7);
  const MirValue items = a[0], buf = a[1], ends = a[2], i = a[3], j = a[4], limit = a[5], env = a[6];
  const MirValue zero = mir_b_iconst(e->b, 0), one = mir_b_iconst(e->b, 1);
  MirBlock rest = ob_if_ret(e->b, sd_cmp(e, MCC_EQ, sd_sub(e, j, i), one));
  mir_b_ret(e->b, sd_sub(e, one, mir_b_binop(e->b, MOP_And, sd_ldi(e, ends, i), one)));
  mir_b_switch_to(e->b, rest);
  const ObPick pick = ob_pick(e->b, MIR_INT, sd_cmp(e, MCC_GT, i, zero));
  ob_pick_else(e->b, &pick, sd_end_of(e, ends, sd_addk(e, i, -1), one));
  const MirValue start = ob_pick_end(e->b, &pick, zero), last = sd_addk(e, j, -1);
  const MirValue finish = sd_end_of(e, ends, last, one);
  const MirValue target = sd_add(e, start, mir_b_binop(e->b, MOP_Sshr, sd_sub(e, finish, start), one));
  const MirVar kv = ob_ivar(e->b, sd_addk(e, i, 1));
  const ObLoop sloop = ob_loop(e->b);
  const MirValue kv_cur = sd_var(e, kv);
  ob_brk_if(e->b, sd_cmp(e, MCC_GE, kv_cur, last), sloop.exit);
  ob_brk_if(e->b, sd_cmp(e, MCC_GE, sd_end_of(e, ends, sd_addk(e, kv_cur, -1), one), target), sloop.exit);
  sd_set(e, kv, sd_addk(e, kv_cur, 1));
  ob_loop_end(e->b, &sloop);
  const MirValue k = sd_var(e, kv), mid = sd_end_of(e, ends, sd_addk(e, k, -1), one);
  const MirValue la[7] = {items, buf, ends, i, k, limit, env}, ra[7] = {items, buf, ends, k, j, limit, env};
  const MirValue left = mir_b_call(e->b, parts->msort, la, 7), right = mir_b_call(e->b, parts->msort, ra, 7);
  rest = ob_if_ret(e->b, sd_cmp(e, MCC_NE, mir_b_binop(e->b, MOP_And, left, right), zero));
  mir_b_ret(e->b, one);
  mir_b_switch_to(e->b, rest);
  const MirValue dummy = sd_ld(e, items, start);
  MirBlock join = ob_if(e->b, sd_cmp(e, MCC_NE, left, zero));
  const MirValue lq[8] = {items, buf, start, mid, zero, dummy, limit, env};
  (void)mir_b_call(e->b, parts->quick, lq, 8);
  mir_b_jmp_enter(e->b, join);
  join = ob_if(e->b, sd_cmp(e, MCC_NE, right, zero));
  const MirValue rq[8] = {items, buf, mid, finish, zero, dummy, limit, env};
  (void)mir_b_call(e->b, parts->quick, rq, 8);
  mir_b_jmp_enter(e->b, join);
  const MirValue merge_args[6] = {items, buf, start, mid, finish, env};
  (void)mir_b_call(e->b, parts->merge, merge_args, 6);
  mir_b_ret(e->b, zero);
}

static MirValue sd_cut_runs(SdEm *e, const SdScan *s, MirValue min_run) {
  const MirVar pv = ob_ivar(e->b, s->zero), rv = ob_ivar(e->b, s->zero);
  const ObLoop loop = ob_loop(e->b);
  const MirValue pos = sd_var(e, pv);
  ob_brk_if(e->b, sd_cmp(e, MCC_GE, pos, s->n), loop.exit);
  const MirValue left = sd_sub(e, s->n, pos), two = mir_b_iconst(e->b, 2);
  const MirVar lenv = ob_ivar(e->b, s->one), descv = ob_ivar(e->b, s->zero);
  const MirBlock join = ob_if(e->b, sd_cmp(e, MCC_GE, left, two));
  sd_set(e, descv, sd_b2i(e, sd_less(e, s->env, sd_ld(e, s->items, sd_addk(e, pos, 1)), sd_ld(e, s->items, pos))));
  sd_set(e, lenv, two);
  const ObLoop stop = ob_loop(e->b);
  const MirValue len = sd_var(e, lenv), at = sd_add(e, pos, len);
  ob_brk_if(e->b, sd_cmp(e, MCC_GE, at, s->n), stop.exit);
  ob_brk_if(e->b, sd_cmp(e, MCC_NE, sd_b2i(e, sd_less(e, s->env, sd_ld(e, s->items, at),
                                                       sd_ld(e, s->items, sd_addk(e, at, -1)))), sd_var(e, descv)),
            stop.exit);
  sd_set(e, lenv, sd_addk(e, len, 1));
  ob_loop_end(e->b, &stop);
  mir_b_jmp_enter(e->b, join);
  const MirValue nlen = sd_var(e, lenv), end = sd_add(e, pos, nlen);
  const ObPick pick = ob_pick(e->b, MIR_INT, sd_cmp(e, MCC_GE, nlen, min_run));
  const MirBlock fjoin = ob_if(e->b, sd_cmp(e, MCC_NE, sd_var(e, descv), s->zero));
  const MirVar fv = ob_ivar(e->b, pos), bv = ob_ivar(e->b, end);
  const ObLoop rloop = ob_loop(e->b);
  const MirValue f = sd_var(e, fv), b1 = sd_addk(e, sd_var(e, bv), -1);
  ob_brk_if(e->b, sd_cmp(e, MCC_GE, f, b1), rloop.exit);
  const MirValue x = sd_ld(e, s->items, f), y = sd_ld(e, s->items, b1);
  sd_st(e, s->items, f, y);
  sd_st(e, s->items, b1, x);
  sd_set(e, fv, sd_addk(e, f, 1));
  sd_set(e, bv, b1);
  ob_loop_end(e->b, &rloop);
  mir_b_jmp_enter(e->b, fjoin);
  ob_pick_else(e->b, &pick, mir_b_binop(e->b, MOP_Or, mir_b_binop(e->b, MOP_Shl, end, s->one), s->one));
  const MirValue chunk = mir_b_select(e->b, sd_cmp(e, MCC_LT, left, min_run), left, min_run);
  const MirValue entry = ob_pick_end(e->b, &pick, mir_b_binop(e->b, MOP_Shl, sd_add(e, pos, chunk), s->one));
  const MirValue r = sd_var(e, rv);
  sd_st(e, s->ends, r, entry);
  sd_set(e, rv, sd_addk(e, r, 1));
  sd_set(e, pv, mir_b_binop(e->b, MOP_Sshr, entry, s->one));
  ob_loop_end(e->b, &loop);
  return sd_var(e, rv);
}

static void sd_build_top(SdEm *e, const SdParts *parts) {
  MirValue a[5];
  mir_b_params(e->b, a, 5);
  const MirValue buf = a[0], items = a[1], n = a[3], env = a[4], zero = mir_b_iconst(e->b, 0), one = mir_b_iconst(e->b, 1);
  sd_ret_if_small(e, parts->ins, items, zero, n, n, env);
  const MirValue sixty_four = mir_b_iconst(e->b, 64), is_long = ob_icmp_k(e->b, MCC_GT, n, 4096);
  const MirValue upper = sd_sub(e, n, mir_b_binop(e->b, MOP_Sshr, n, one));
  const MirValue short_min = mir_b_select(e->b, sd_cmp(e, MCC_LT, upper, sixty_four), upper, sixty_four);
  const MirVar sv = ob_ivar(e->b, sixty_four);
  const MirBlock min_join = ob_if(e->b, is_long);
  const ObLoop mloop = ob_loop(e->b);
  const MirValue s = sd_var(e, sv);
  ob_brk_if(e->b, sd_cmp(e, MCC_GE, mir_b_binop(e->b, MOP_IMul, s, s), n), mloop.exit);
  sd_set(e, sv, ob_int(e->b, MOP_IMul, s, 2));
  ob_loop_end(e->b, &mloop);
  mir_b_jmp_enter(e->b, min_join);
  const MirValue min_run = mir_b_select(e->b, is_long, sd_var(e, sv), short_min);
  const MirVar tv = ob_ivar(e->b, n), lv = ob_ivar(e->b, zero);
  const ObLoop dloop = ob_loop(e->b);
  const MirValue t = sd_var(e, tv);
  ob_brk_if(e->b, sd_cmp(e, MCC_LE, t, one), dloop.exit);
  sd_set(e, tv, mir_b_binop(e->b, MOP_Sshr, t, one));
  sd_set(e, lv, sd_addk(e, sd_var(e, lv), 1));
  ob_loop_end(e->b, &dloop);
  const MirValue l = sd_var(e, lv), limit = sd_add(e, l, l);
  const MirValue ends = mir_b_list_new(e->b, MIR_INT, sd_addk(e, mir_b_binop(e->b, MOP_SDiv, n, min_run), 2));
  const SdScan scan = {items, ends, env, n, min_run, zero, one};
  const MirValue runs = sd_cut_runs(e, &scan, min_run);
  const MirValue msort_args[7] = {items, buf, ends, zero, runs, limit, env};
  const MirValue open = mir_b_call(e->b, parts->msort, msort_args, 7), dummy = sd_ld(e, items, zero);
  const MirBlock join = ob_if(e->b, sd_cmp(e, MCC_NE, open, zero));
  const MirValue quick_args[8] = {items, buf, zero, n, zero, dummy, limit, env};
  (void)mir_b_call(e->b, parts->quick, quick_args, 8);
  mir_b_jmp_enter(e->b, join);
  mir_b_drop(e->b, ends);
  sd_unit_ret(e);
}

static void sd_build_mergesort(SdEm *e, const SdParts *parts) {
  MirValue a[5];
  mir_b_params(e->b, a, 5);
  const MirValue items = a[0], buf = a[1], lo = a[2], hi = a[3], env = a[4], n = sd_sub(e, hi, lo);
  sd_ret_if_small(e, parts->ins, items, lo, hi, n, env);
  const MirValue mid = sd_add(e, lo, ob_int(e->b, MOP_Sshr, n, 1));
  const MirValue l[5] = {items, buf, lo, mid, env}, r[5] = {items, buf, mid, hi, env}, m[6] = {items, buf, lo, mid, hi, env};
  (void)mir_b_call(e->b, parts->mergesort, l, 5);
  (void)mir_b_call(e->b, parts->mergesort, r, 5);
  (void)mir_b_call(e->b, parts->merge, m, 6);
  sd_unit_ret(e);
}

static uint32_t sd_declare(MirModule *m, const char *prefix, uint32_t g, const MirTy *types, uint32_t n, MirTy ret) {
  const MsSpan tag = ms_names_span(&m->names, m->funcs.ptr[g].name);
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, prefix);
  ms_strbuild_append(&text, tag);
  const MsName name = mir_name(m, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  MirParam params[8];
  for (uint32_t i = 0; i < n; i++) {
    params[i] = (MirParam){types[i], MM_BORROW};
  }
  MirFunc f;
  mir_func_init(m, &f, name, params, n, ret);
  return mir_add_func(m, &f);
}

static void sd_build_part_fn(MirBuilder *b, MirModule *m, uint32_t id, MirTy ret) {
  MirFunc f = {0};
  (void)mir_b_into_func(b, &f);
  mir_func_release(&m->funcs.ptr[id]);
  m->funcs.ptr[id] = f;
  (void)ret;
}

static void sd_start(MirBuilder *b, MirModule *m, uint32_t id, MirTy ret) {
  const MirFunc *d = &m->funcs.ptr[id];
  mir_b_init(b, m, d->name, d->params, d->nparams, ret);
  mir_b_func(b)->raw_scratch = true;
}

static uint32_t sg_build_drift(MirModule *m, uint32_t g, MirTy elem) {
  const MirTy l = mir_ty_list(m, elem), i = MIR_INT, p = MIR_PTR, il = mir_ty_list(m, MIR_INT);
  const struct {
    const char *prefix;
    uint32_t n;
    MirTy ret, t[8];
  } specs[8] = {
    {"sort.ins.", 4, MIR_VOID, {l, i, i, p}},
    {"sort.run_merge.", 6, MIR_VOID, {l, l, i, i, i, p}},
    {"sort.mergesort.", 5, MIR_VOID, {l, l, i, i, p}},
    {"sort.part.", 7, i, {l, l, i, i, elem, i, p}},
    {"sort.pivot.", 6, i, {l, i, i, i, i, p}},
    {"sort.quick.", 8, MIR_VOID, {l, l, i, i, i, elem, i, p}},
    {"sort.runs.", 7, i, {l, l, il, i, i, i, p}},
    {"sort.drift.", 5, MIR_VOID, {l, l, i, i, p}},
  };
  uint32_t ids[8];
  for (uint32_t k = 0; k < 8; k++) {
    ids[k] = sd_declare(m, specs[k].prefix, g, specs[k].t, specs[k].n, specs[k].ret);
  }
  const SdParts parts = {ids[0], ids[1], ids[3], ids[4], ids[5], ids[6], ids[2]};
  MirBuilder b;
  SdEm e = {&b, elem, g};
  sd_start(&b, m, parts.ins, MIR_VOID); sd_build_ins(&e); sd_build_part_fn(&b, m, parts.ins, MIR_VOID);
  sd_start(&b, m, parts.merge, MIR_VOID); sd_build_run_merge(&e); sd_build_part_fn(&b, m, parts.merge, MIR_VOID);
  sd_start(&b, m, parts.mergesort, MIR_VOID); sd_build_mergesort(&e, &parts); sd_build_part_fn(&b, m, parts.mergesort, MIR_VOID);
  sd_start(&b, m, parts.part, i); sd_build_part(&e); sd_build_part_fn(&b, m, parts.part, i);
  sd_start(&b, m, parts.pivot, i); sd_build_pivot(&e, &parts); sd_build_part_fn(&b, m, parts.pivot, i);
  sd_start(&b, m, parts.quick, MIR_VOID); sd_build_quick(&e, &parts); sd_build_part_fn(&b, m, parts.quick, MIR_VOID);
  sd_start(&b, m, parts.msort, i); sd_build_runs(&e, &parts); sd_build_part_fn(&b, m, parts.msort, i);
  sd_start(&b, m, ids[7], MIR_VOID); sd_build_top(&e, &parts); sd_build_part_fn(&b, m, ids[7], MIR_VOID);
  return ids[7];
}

/* ---- the pass ---- */

typedef struct SgKnown {
  uint32_t *closure, *thunk;
  bool *captures;
  uint32_t nclosures, nthunks;
} SgKnown;

static SgKnown sg_scan(MsArena *arena, const MirModule *m, const MirFunc *f) {
  const uint32_t n = (uint32_t)(f->values.len + 1);
  SgKnown k = {opt_new_u32_none(arena, n), opt_new_u32_none(arena, n), MS_ARENA_NEW_ARRAY(arena, bool, n), 0, 0};
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      if (inst->res == MIR_NONE || inst->imm.tag != MI_FUNC) {
        continue;
      }
      if (inst->op == MOP_ClosureNew) {
        k.nclosures += k.closure[inst->res] == MIR_NONE ? 1u : 0u;
        k.closure[inst->res] = inst->imm.a;
        k.captures[inst->res] = inst->nargs > 0;
      } else if (inst->op == MOP_FuncAddr && m->funcs.ptr[inst->imm.a].sort == MSORT_SPECIALIZED) {
        k.nthunks += k.thunk[inst->res] == MIR_NONE ? 1u : 0u;
        k.thunk[inst->res] = inst->imm.a;
      }
    }
  }
  return k;
}

static uint32_t sg_find_sites(MsArena *arena, const MirModule *m, const MirFunc *f, const SgKnown *known,
                              SgSite **out) {
  SgSite *sites = NULL;
  uint32_t n = 0, cap = 0;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      const MirRole role = opt_ext_role(m, inst);
      if (inst->nargs != 4 || (role != MR_LIST_SORTED && role != MR_LIST_SORT_IN_PLACE)) {
        continue;
      }
      const uint32_t t = known->thunk[inst->args[2]], g = known->closure[inst->args[3]];
      MirTy elem = MIR_VOID;
      if (t == MIR_NONE || g == MIR_NONE || !sg_word_elem(m, t, g, &elem)) {
        continue;
      }
      OPT_PUSH(arena, sites, n, cap, SgSite,
               ((SgSite){b, i, g, elem, known->captures[inst->args[3]], role == MR_LIST_SORT_IN_PLACE}));
    }
  }
  *out = sites;
  return n;
}

static uint32_t sg_int_sort_ext(MirModule *m) {
  const MirTy params[2] = {mir_ty_list(m, MIR_INT), MIR_INT};
  return mir_extern_get(m, ms_span_of_text("msrt_list_sort_ints"), params, 2, MIR_VOID, true, MR_LIST_SORT_INTS);
}

static void sg_use_difference_sort(MirModule *m, uint32_t fi, const SgSite *s, bool desc) {
  MirFunc *f = &m->funcs.ptr[fi];
  MirInst *call = &f->blocks.ptr[s->block].insts.ptr[s->index];
  MirExtern def = m->externs.ptr[call->imm.a];
  def.name = mir_name(m, ms_span_of_text("msrt_list_sorted_by_difference"));
  def.role = MR_LIST_SORTED_BY_DIFFERENCE;
  MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, (size_t)def.nparams + 1);
  __builtin_memcpy(params, def.params, sizeof(MirParam) * def.nparams);
  params[def.nparams++] = (MirParam){MIR_INT, MM_BORROW};
  def.params = params;
  const uint32_t ext = mir_extern_intern(m, &def);
  const MirValue flag = mir_new_value(f, MIR_INT);
  const MirLoc loc = call->loc;
  call->imm = mir_imm_ext(ext);
  MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)call->nargs + 1);
  __builtin_memcpy(args, call->args, sizeof(MirValue) * call->nargs);
  args[call->nargs++] = flag;
  call->args = args;
  const MirInst konst = opt_inst_make(m, MOP_IConst, NULL, 0, mir_imm_int(desc ? 1 : 0), flag, loc);
  mir_block_insert(&f->blocks.ptr[s->block], s->index, &konst);
}

static uint32_t sg_drift_for(MsArena *arena, OptCache *made, MirModule *m, uint32_t g, MirTy elem) {
  const uint64_t key = g;
  const uint32_t have = opt_cache_get(made, &key, 1);
  if (have != MIR_NONE) {
    return have;
  }
  const uint32_t sort = sg_build_drift(m, g, elem);
  opt_cache_put(arena, made, &key, 1, sort);
  return sort;
}

static void sg_rewrite_site(MsArena *arena, OptCache *made, MirModule *m, uint32_t fi, const SgSite *s) {
  bool desc = false;
  if (!s->in_place && s->elem == MIR_INT && sg_difference_order(m, s->g, &desc)) {
    sg_use_difference_sort(m, fi, s, desc);
    return;
  }
  if (s->elem == MIR_INT && !mir_needs_drop(m, s->elem) && sg_plain_int_order(arena, m, s->g, &desc)) {
    sg_rewrite_call(m, &m->funcs.ptr[fi], s, MIR_NONE, sg_int_sort_ext(m), desc, false, 0, 0, 0);
    return;
  }
  const uint32_t sort = sg_drift_for(arena, made, m, s->g, s->elem);
  if (mir_needs_drop(m, s->elem)) {
    MirFunc *f = &m->funcs.ptr[fi];
    const MirInst *call = &f->blocks.ptr[s->block].insts.ptr[s->index];
    const MirTy list_ty = s->in_place ? mir_ty_list(m, s->elem) : mir_value_ty(f, call->res);
    uint32_t shadow = 0, free_ext = 0, commit_ext = MIR_NONE;
    sg_shadow_externs(m, call->imm.a, list_ty, &shadow, &free_ext);
    if (s->in_place) {
      MirParam commit_params[3] = {{MIR_PTR, MM_BORROW}, {list_ty, MM_MOVE}, {MIR_PTR, MM_BORROW}};
      MirExtern commit = {.name = mir_name(m, ms_span_of_text("msrt_list_sort_commit")),
                          .params = commit_params,
                          .nparams = 3,
                          .ret = MIR_VOID,
                          .leaf = true};
      commit_ext = mir_extern_intern(m, &commit);
    }
    sg_rewrite_call(m, f, s, sort, MIR_NONE, false, true, shadow, free_ext, commit_ext);
    return;
  }
  sg_rewrite_call(m, &m->funcs.ptr[fi], s, sort, MIR_NONE, false, false, 0, 0, 0);
}

/* ---- sort-thunk specialization (direct comparator call, LLVM inlines) ---- */

typedef struct SgSortEdit {
  uint32_t block, inst, arg;
  uint32_t thunk, code;
} SgSortEdit;

static bool sg_specialized_thunk(MirModule *m, uint32_t thunk, uint32_t g, MirFunc *t) {
  const MirFunc *code = &m->funcs.ptr[g];
  if (code->kind != MFK_CLOSURE || code->inline_hint == MINL_NEVER) {
    return false;
  }
  opt_func_deep_clone(m, &m->funcs.ptr[thunk], t);
  t->linkage = ML_INTERNAL;
  const MsSpan name = ms_names_span(&m->names, code->name);
  MsStrBuild full = ms_strbuild_new();
  ms_strbuild_append_text(&full, "sort.cmp.");
  ms_strbuild_append(&full, name);
  t->name = mir_name(m, ms_strbuild_span(&full));
  ms_strbuild_free(&full);
  t->sort = MSORT_SPECIALIZED;
  MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, (size_t)t->nparams + 1);
  __builtin_memcpy(params, t->params, sizeof(MirParam) * t->nparams);
  params[0].ty = MIR_PTR;
  t->params = params;
  const MirValue env = t->blocks.ptr[0].params.ptr[0].value;
  t->values.ptr[env] = MIR_PTR;
  for (uint32_t bi = 0; bi < t->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < t->blocks.ptr[bi].insts.len; ii++) {
      MirInst *call = &t->blocks.ptr[bi].insts.ptr[ii];
      if (call->op != MOP_CallInd || call->args[0] != env) {
        continue;
      }
      call->op = MOP_Call;
      call->imm = (MirImm){.tag = MI_FUNC, .a = g};
      return true;
    }
  }
  mir_func_release(t);
  return false;
}

static bool sg_sort_scan(MsArena *arena, const MirModule *m, const MirFunc *f, uint32_t **thunks,
                         uint32_t **codes) {
  *thunks = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->values.len);
  *codes = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->values.len);
  __builtin_memset(*thunks, 0xff, sizeof(uint32_t) * f->values.len);
  __builtin_memset(*codes, 0xff, sizeof(uint32_t) * f->values.len);
  bool any_thunk = false, any_code = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (in->res == MIR_NONE || in->imm.tag != MI_FUNC) {
        continue;
      }
      if (in->op == MOP_ClosureNew) {
        (*codes)[in->res] = in->imm.a;
        any_code = true;
      } else if (in->op == MOP_FuncAddr && m->funcs.ptr[in->imm.a].sort == MSORT_GENERIC) {
        (*thunks)[in->res] = in->imm.a;
        any_thunk = true;
      }
    }
  }
  return any_thunk && any_code;
}

static uint32_t sg_sort_edits(MsArena *arena, const MirFunc *f, const uint32_t *thunks,
                              const uint32_t *codes, SgSortEdit **out) {
  uint32_t n = 0, bound = 0;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      bound += f->blocks.ptr[b].insts.ptr[i].nargs;
    }
  }
  *out = MS_ARENA_NEW_ARRAY(arena, SgSortEdit, (size_t)bound + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      for (uint32_t w = 0; in->op == MOP_CallRt && w + 1 < in->nargs; w++) {
        if (thunks[in->args[w]] != MIR_NONE && codes[in->args[w + 1]] != MIR_NONE) {
          (*out)[n++] = (SgSortEdit){b, i, w, thunks[in->args[w]], codes[in->args[w + 1]]};
        }
      }
    }
  }
  return n;
}

static void sg_sort_retarget(MirFunc *f, const SgSortEdit *e, uint32_t spec) {
  MirBlockData *blk = &f->blocks.ptr[e->block];
  const MirLoc loc = blk->insts.ptr[e->inst].loc;
  const MirValue fresh = (MirValue)f->values.len;
  mir_tylist_push(&f->values, MIR_PTR);
  blk->insts.ptr[e->inst].args[e->arg] = fresh;
  MirInst addr = {.op = MOP_FuncAddr, .res = fresh, .imm = {.tag = MI_FUNC, .a = spec}, .loc = loc};
  mir_inst_list_push(&blk->insts, (MirInst){0});
  for (size_t k = blk->insts.len - 1; k > e->inst; k--) {
    blk->insts.ptr[k] = blk->insts.ptr[k - 1];
  }
  blk->insts.ptr[e->inst] = addr;
}

static bool sg_specialize_thunks(MirModule *m) {
  MsArena arena = ms_arena_new();
  OptCache made = {0};
  bool changed = false;
  const uint32_t nfuncs = (uint32_t)m->funcs.len;
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    uint32_t *thunks = NULL, *codes = NULL;
    if (!sg_sort_scan(&arena, m, &m->funcs.ptr[fi], &thunks, &codes)) {
      continue;
    }
    SgSortEdit *edits = NULL;
    const uint32_t n = sg_sort_edits(&arena, &m->funcs.ptr[fi], thunks, codes, &edits);
    /* Apply in reverse order so inserting a MOP_FuncAddr before an edit does not shift earlier indices. */
    for (uint32_t e = n; e-- > 0;) {
      const uint64_t key[2] = {edits[e].thunk, edits[e].code};
      uint32_t spec = opt_cache_get(&made, key, 2);
      MirFunc thunk;
      if (spec == MIR_NONE && !sg_specialized_thunk(m, edits[e].thunk, edits[e].code, &thunk)) {
        continue;
      }
      if (spec == MIR_NONE) {
        spec = mir_add_func(m, &thunk);
        opt_cache_put(&arena, &made, key, 2, spec);
      }
      sg_sort_retarget(&m->funcs.ptr[fi], &edits[e], spec);
      changed = true;
    }
  }
  ms_arena_free(&arena);
  return changed;
}

bool opt_sortgen(MirModule *m) {
  bool changed = sg_specialize_thunks(m);
  MsArena arena = ms_arena_new();
  OptCache made = {0};
  const uint32_t nfuncs = (uint32_t)m->funcs.len;
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const SgKnown known = sg_scan(&arena, m, &m->funcs.ptr[fi]);
    if (known.nclosures == 0 || known.nthunks == 0) {
      continue;
    }
    SgSite *sites = NULL;
    const uint32_t n = sg_find_sites(&arena, m, &m->funcs.ptr[fi], &known, &sites);
    for (uint32_t k = n; k > 0; k--) {
      sg_rewrite_site(&arena, &made, m, fi, &sites[k - 1]);
      changed = true;
    }
  }
  ms_arena_free(&arena);
  return changed;
}
