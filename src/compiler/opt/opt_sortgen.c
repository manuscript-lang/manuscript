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

static void sg_rewrite_owned_body(MirModule *m, MirFunc *f, uint32_t bi, uint32_t ii, uint32_t sort, MirTy elem,
                                  bool captures, bool in_place, uint32_t shadow, uint32_t free_ext, uint32_t commit_ext) {
  const MirInst call = f->blocks.ptr[bi].insts.ptr[ii];
  const MirValue out = call.res, first = call.args[0], desc = call.args[1], closure = call.args[3];
  const MirTy list_ty = in_place ? mir_ty_list(m, elem) : mir_value_ty(f, out);
  SgEmit s = {m, f, NULL, 0, 0, call.loc};
  const MirValue list = in_place ? sg_push(&s, MOP_Load, &first, 1, mir_imm_ty(list_ty), list_ty) : first;
  MirValue env = in_place ? MIR_NONE : sg_comparator_env(&s, closure, elem, captures);
  const MirValue shadow_args[2] = {list, desc};
  const MirValue items = sg_push(&s, MOP_CallRt, shadow_args, 2, mir_imm_ext(shadow), list_ty);
  const MirValue buf = sg_push(&s, MOP_CallRt, shadow_args, 2, mir_imm_ext(shadow), list_ty);
  const MirValue len = sg_push(&s, MOP_ListLen, &items, 1, mir_imm_none(), MIR_INT);
  const MirValue zero = sg_push(&s, MOP_IConst, NULL, 0, mir_imm_int(0), MIR_INT);
  if (in_place) {
    env = sg_comparator_env(&s, closure, elem, captures);
  }
  const MirValue sort_args[5] = {buf, items, zero, len, env};
  (void)sg_push(&s, MOP_Call, sort_args, 5, mir_imm_func(sort), MIR_VOID);
  (void)sg_push(&s, MOP_CallRt, &buf, 1, mir_imm_ext(free_ext), MIR_VOID);
  if (in_place) {
    const MirValue commit_args[3] = {first, items, desc};
    (void)sg_push_to(&s, MOP_CallRt, commit_args, 3, mir_imm_ext(commit_ext), out);
  } else {
    (void)sg_push_to(&s, MOP_Clone, &items, 1, mir_imm_none(), out);
    (void)sg_push(&s, MOP_CallRt, &items, 1, mir_imm_ext(free_ext), MIR_VOID);
  }
  sg_splice(&f->blocks.ptr[bi], ii, s.insts, s.n);
}

static void sg_rewrite(MirModule *m, MirFunc *f, uint32_t bi, uint32_t ii, uint32_t sort, MirTy elem, bool captures) {
  const MirInst call = f->blocks.ptr[bi].insts.ptr[ii];
  const MirValue out = call.res;
  const MirTy list_ty = mir_value_ty(f, out);
  SgEmit s = {m, f, NULL, 0, 0, call.loc};
  (void)sg_push_to(&s, MOP_Clone, &call.args[0], 1, mir_imm_none(), out);
  const MirValue buf = sg_push(&s, MOP_Clone, &out, 1, mir_imm_none(), list_ty);
  const MirValue len = sg_push(&s, MOP_ListLen, &out, 1, mir_imm_none(), MIR_INT);
  const MirValue zero = sg_push(&s, MOP_IConst, NULL, 0, mir_imm_int(0), MIR_INT);
  const MirValue env = sg_comparator_env(&s, call.args[3], elem, captures);
  const MirValue run_args[5] = {buf, out, zero, len, env};
  (void)sg_push(&s, MOP_Call, run_args, 5, mir_imm_func(sort), MIR_VOID);
  (void)sg_push(&s, MOP_Drop, &buf, 1, mir_imm_none(), MIR_NONE);
  sg_splice(&f->blocks.ptr[bi], ii, s.insts, s.n);
}

static void sg_rewrite_in_place(MirModule *m, MirFunc *f, uint32_t bi, uint32_t ii, uint32_t sort, uint32_t int_ext,
                                bool desc, MirTy elem, bool captures) {
  const MirInst call = f->blocks.ptr[bi].insts.ptr[ii];
  const MirTy list_ty = mir_ty_list(m, elem);
  SgEmit s = {m, f, NULL, 0, 0, call.loc};
  const MirValue list = sg_push(&s, MOP_Load, &call.args[0], 1, mir_imm_ty(list_ty), list_ty);
  if (int_ext != MIR_NONE) {
    const MirValue flag = sg_push(&s, MOP_IConst, NULL, 0, mir_imm_int(desc ? 1 : 0), MIR_INT);
    const MirValue run_args[2] = {list, flag};
    (void)sg_push_to(&s, MOP_CallRt, run_args, 2, mir_imm_ext(int_ext), call.res);
  } else {
    const MirValue buf = sg_push(&s, MOP_Clone, &list, 1, mir_imm_none(), list_ty);
    const MirValue len = sg_push(&s, MOP_ListLen, &list, 1, mir_imm_none(), MIR_INT);
    const MirValue zero = sg_push(&s, MOP_IConst, NULL, 0, mir_imm_int(0), MIR_INT);
    const MirValue env = sg_comparator_env(&s, call.args[3], elem, captures);
    const MirValue run_args[5] = {buf, list, zero, len, env};
    (void)sg_push_to(&s, MOP_Call, run_args, 5, mir_imm_func(sort), call.res);
    (void)sg_push(&s, MOP_Drop, &buf, 1, mir_imm_none(), MIR_NONE);
  }
  sg_splice(&f->blocks.ptr[bi], ii, s.insts, s.n);
}

/* ---- the pass ---- */

typedef struct SgSite {
  uint32_t block, index, g;
  MirTy elem;
  bool captures, in_place;
} SgSite;

typedef struct SgKnown {
  uint32_t *closure, *thunk;
  bool *captures;
  uint32_t nclosures, nthunks;
} SgKnown;

static SgKnown sg_scan(MsArena *arena, const MirModule *m, const MirFunc *f) {
  const uint32_t n = (uint32_t)(f->values.len + 1);
  SgKnown k = {MS_ARENA_NEW_ARRAY(arena, uint32_t, n), MS_ARENA_NEW_ARRAY(arena, uint32_t, n),
               MS_ARENA_NEW_ARRAY(arena, bool, n), 0, 0};
  for (uint32_t v = 0; v < n; v++) {
    k.closure[v] = k.thunk[v] = MIR_NONE;
  }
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
      const MirRole role =
          inst->op == MOP_CallRt && inst->imm.tag == MI_EXT ? m->externs.ptr[inst->imm.a].role : MR_NONE;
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

static void sg_use_int_sort(MirModule *m, MirFunc *f, const SgSite *s, bool desc) {
  const MirInst call = f->blocks.ptr[s->block].insts.ptr[s->index];
  SgEmit em = {m, f, NULL, 0, 0, call.loc};
  (void)sg_push_to(&em, MOP_Clone, &call.args[0], 1, mir_imm_none(), call.res);
  const MirValue flag = sg_push(&em, MOP_IConst, NULL, 0, mir_imm_int(desc ? 1 : 0), MIR_INT);
  const MirValue run_args[2] = {call.res, flag};
  (void)sg_push(&em, MOP_CallRt, run_args, 2, mir_imm_ext(sg_int_sort_ext(m)), MIR_VOID);
  sg_splice(&f->blocks.ptr[s->block], s->index, em.insts, em.n);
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

typedef struct SgMade {
  uint32_t *g, *sort;
  uint32_t n, cap;
} SgMade;

static uint32_t sg_drift_for(MsArena *arena, SgMade *made, MirModule *m, uint32_t g, MirTy elem) {
  for (uint32_t i = 0; i < made->n; i++) {
    if (made->g[i] == g) {
      return made->sort[i];
    }
  }
  const uint32_t sort = opt_sortgen_drift(m, g, elem);
  if (made->n == made->cap) {
    uint32_t cap2 = made->cap;
    made->g = opt_grow(arena, made->g, made->n, &cap2, sizeof(uint32_t));
    made->sort = opt_grow(arena, made->sort, made->n, &made->cap, sizeof(uint32_t));
  }
  made->g[made->n] = g;
  made->sort[made->n++] = sort;
  return sort;
}

static void sg_rewrite_site(MsArena *arena, SgMade *made, MirModule *m, uint32_t fi, const SgSite *s) {
  bool desc = false;
  if (s->in_place && mir_needs_drop(m, s->elem)) {
    const uint32_t sort = sg_drift_for(arena, made, m, s->g, s->elem);
    const MirTy list_ty = mir_ty_list(m, s->elem);
    const uint32_t call_ext = m->funcs.ptr[fi].blocks.ptr[s->block].insts.ptr[s->index].imm.a;
    uint32_t shadow = 0, free_ext = 0;
    sg_shadow_externs(m, call_ext, list_ty, &shadow, &free_ext);
    MirParam commit_params[3] = {{MIR_PTR, MM_BORROW}, {list_ty, MM_MOVE}, {MIR_PTR, MM_BORROW}};
    MirExtern commit = {.name = mir_name(m, ms_span_of_text("msrt_list_sort_commit")),
                        .params = commit_params,
                        .nparams = 3,
                        .ret = MIR_VOID,
                        .leaf = true};
    const uint32_t commit_ext = mir_extern_intern(m, &commit);
    sg_rewrite_owned_body(m, &m->funcs.ptr[fi], s->block, s->index, sort, s->elem, s->captures, true, shadow, free_ext,
                          commit_ext);
    return;
  }
  if (s->in_place) {
    const bool ints = s->elem == MIR_INT && sg_plain_int_order(arena, m, s->g, &desc);
    const uint32_t sort = ints ? MIR_NONE : sg_drift_for(arena, made, m, s->g, s->elem);
    sg_rewrite_in_place(m, &m->funcs.ptr[fi], s->block, s->index, sort, ints ? sg_int_sort_ext(m) : MIR_NONE, desc,
                        s->elem, s->captures);
    return;
  }
  if (s->elem == MIR_INT && sg_plain_int_order(arena, m, s->g, &desc)) {
    sg_use_int_sort(m, &m->funcs.ptr[fi], s, desc);
    return;
  }
  if (s->elem == MIR_INT && sg_difference_order(m, s->g, &desc)) {
    sg_use_difference_sort(m, fi, s, desc);
    return;
  }
  const uint32_t sort = sg_drift_for(arena, made, m, s->g, s->elem);
  if (mir_needs_drop(m, s->elem)) {
    uint32_t shadow = 0, free_ext = 0;
    const MirInst *call = &m->funcs.ptr[fi].blocks.ptr[s->block].insts.ptr[s->index];
    sg_shadow_externs(m, call->imm.a, mir_value_ty(&m->funcs.ptr[fi], call->res), &shadow, &free_ext);
    sg_rewrite_owned_body(m, &m->funcs.ptr[fi], s->block, s->index, sort, s->elem, s->captures, false, shadow, free_ext,
                          MIR_NONE);
    return;
  }
  sg_rewrite(m, &m->funcs.ptr[fi], s->block, s->index, sort, s->elem, s->captures);
}

bool opt_sortgen(MirModule *m) {
  bool changed = false;
  MsArena arena = ms_arena_new();
  SgMade made = {0};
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
