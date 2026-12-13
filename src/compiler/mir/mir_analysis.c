/* compiler/mir/mir_analysis.c: ownership modes, CFG traversals, dominators, value sets, ranges, frame analysis, and editing helpers. */
#include "compiler/mir/mir_internal.h"

#include "base/fatal.h"
#include "base/strbuild.h"

/* ---- ownership modes ---- */

static bool result_is_borrow(const MirModule *module, const MirFunc *func, const MirInst *inst) {
  switch ((MirOp)inst->op) {
  case MOP_TypeGet: case MOP_AltGet: case MOP_ListGetU: case MOP_ArrayGet:
  case MOP_ClosureCap: case MOP_Load: case MOP_Lit:
  case MOP_ConstView: case MOP_AltPlain:
    return true;
  case MOP_AltNew: return inst->nargs == 0; /* a case with no payload owns nothing */
  case MOP_Conv: return mir_ty_is_opt(module, mir_value_ty(func, inst->res));
  case MOP_Undef: return inst->imm.tag == MI_INT && inst->imm.i == 1;
  case MOP_IfaceNew: return inst->imm.tag == MI_VTABLE && inst->imm.b != 0;
  case MOP_AltBorrow: case MOP_AltView: {
    const MirTyData *d = mir_ty_data(module, mir_value_ty(func, inst->res));
    return !(d->kind == MK_ALT && module->alts.ptr[d->id].borrowed != 0);
  }
  case MOP_Call:
    if (mir_call_fn(inst)) return module->funcs.ptr[inst->imm.a].ret_borrowed;
    if (mir_call_ext(inst)) {
      const MirTy a0 = mir_value_ty(func, inst->args[0]);
      return module->externs.ptr[inst->imm.a].views && inst->nargs > 0 &&
             (a0 == mir_value_ty(func, inst->res) || mir_ty_data(module, a0)->kind == MK_TYPE);
    }
    if (mir_call_method(inst)) {
      return inst->imm.a < module->ifaces.len && inst->imm.b < module->ifaces.ptr[inst->imm.a].nmethods &&
             module->ifaces.ptr[inst->imm.a].methods[inst->imm.b].ret_borrowed;
    }
    return inst->nargs > 0 && mir_ty_data(module, mir_value_ty(func, inst->args[0]))->kind == MK_FN &&
           mir_ty_data(module, mir_value_ty(func, inst->args[0]))->ret_borrowed;
  default: return false;
  }
}

bool mir_result_mode(const MirModule *module, const MirFunc *func, const MirInst *inst, MirMode *mode) {
  if (inst->res == MIR_NONE || !mir_needs_drop(module, mir_value_ty(func, inst->res))) return false;
  *mode = result_is_borrow(module, func, inst) ? MM_BORROW : MM_MOVE;
  return true;
}

bool mir_result_borrowed(const MirModule *module, const MirFunc *func, const MirInst *inst) {
  return result_is_borrow(module, func, inst);
}

static void fill_modes(MirMode *out, uint32_t count, MirMode mode) {
  for (uint32_t i = 0; i < count; i++) out[i] = mode;
}
static void one_moved(MirMode *out, uint32_t count, uint32_t index) {
  fill_modes(out, count, MM_BORROW);
  if (index < count) out[index] = MM_MOVE;
}
static void param_modes(const MirParam *params, uint32_t nparams, MirMode *out, uint32_t count) {
  fill_modes(out, count, MM_BORROW);
  for (uint32_t i = 0; i < count && i < nparams; i++) out[i] = (MirMode)params[i].mode;
}

void mir_arg_modes(const MirModule *module, const MirFunc *func, const MirInst *inst, MirMode *out) {
  const uint32_t count = inst->nargs;
  switch ((MirOp)inst->op) {
  case MOP_ClosureNew:
    fill_modes(out, count, inst->imm.tag == MI_FUNC && module->funcs.ptr[inst->imm.a].scoped ? MM_BORROW : MM_MOVE);
    return;
  case MOP_TypeNew:
    fill_modes(out, count, MM_MOVE);
    for (uint32_t f = 0; inst->imm.tag == MI_TYPE && f < count && f < module->type_defs.ptr[inst->imm.a].nfields; f++) {
      if (module->type_defs.ptr[inst->imm.a].fields[f].borrowed) out[f] = MM_BORROW;
    }
    return;
  case MOP_AltNew: case MOP_ListLit: case MOP_TypeSet: case MOP_ListPush: case MOP_ListDropLast:
  case MOP_ListSetU: case MOP_ListPushU:
    fill_modes(out, count, MM_MOVE);
    return;
  case MOP_IfaceNew:
    if (inst->imm.tag == MI_VTABLE && inst->imm.b != 0) fill_modes(out, count, MM_BORROW);
    else one_moved(out, count, 0);
    return;
  case MOP_Drop: case MOP_Forget: case MOP_ListRelease: case MOP_AltUnbox:
  case MOP_Release: case MOP_ListGrow:
    one_moved(out, count, 0);
    return;
  case MOP_Put: case MOP_DropIf:
    one_moved(out, count, 1);
    return;
  case MOP_ArraySet:
    one_moved(out, count, 2);
    return;
  case MOP_Call: {
    if (mir_call_fn(inst)) { param_modes(module->funcs.ptr[inst->imm.a].params, module->funcs.ptr[inst->imm.a].nparams, out, count); return; }
    if (mir_call_ext(inst)) { param_modes(module->externs.ptr[inst->imm.a].params, module->externs.ptr[inst->imm.a].nparams, out, count); return; }
    uint64_t owned = 0;
    bool consumes = false;
    if (mir_call_method(inst) && inst->imm.a < module->ifaces.len) {
      const MirIfaceDef *iface = &module->ifaces.ptr[inst->imm.a];
      if (inst->imm.b < iface->nmethods) {
        owned = iface->methods[inst->imm.b].owned;
        consumes = iface->methods[inst->imm.b].consumes;
      }
    } else if (mir_call_ind(inst) && count > 0) {
      const MirTyData *d = mir_ty_data(module, mir_value_ty(func, inst->args[0]));
      owned = d->kind == MK_FN ? d->owned : 0;
    }
    fill_modes(out, count, MM_BORROW);
    if (count > 0 && consumes) out[0] = MM_MOVE;
    for (uint32_t i = 1; i < count; i++) out[i] = mir_owns(owned, i - 1) ? MM_MOVE : MM_BORROW;
    return;
  }
  default: fill_modes(out, count, MM_BORROW); return;
  }
}

bool mir_result_views(const MirModule *module, const MirFunc *func, const MirInst *inst) {
  switch ((MirOp)inst->op) {
  case MOP_IfaceBorrow: return true;
  case MOP_Call:
    if (mir_call_fn(inst) && module->funcs.ptr[inst->imm.a].ret_view) return true;
    if (mir_call_ext(inst) && module->externs.ptr[inst->imm.a].role == MR_VIEW_RESULT) return true;
    break;
  case MOP_AltView: case MOP_AltBorrow: break;
  default: return false;
  }
  if (inst->res == MIR_NONE) return false;
  const MirTyData *d = mir_ty_data(module, mir_value_ty(func, inst->res));
  return d->kind == MK_ALT && module->alts.ptr[d->id].borrowed != 0;
}

/* ---- terminators ---- */

static bool term_has_value(const MirTerm *term) {
  return (term->kind == MT_CONDBR || term->kind == MT_SWITCH || term->kind == MT_RET) && term->value != MIR_NONE;
}

void mir_term_each_value(const MirTerm *term, MirValueFn visit, void *context) {
  if (term_has_value(term)) visit(context, term->value);
  const uint32_t ntargets = mir_term_ntargets(term);
  for (uint32_t i = 0; i < ntargets; i++) {
    const MirTarget *target = mir_term_target_const(term, i);
    for (uint32_t a = 0; a < target->nargs; a++) visit(context, target->args[a]);
  }
}

/* ---- control flow & dominators ---- */

MirPreds mir_preds(MsArena *arena, const MirFunc *func) {
  const uint32_t count = (uint32_t)func->blocks.len;
  if (count == 1 && mir_term_ntargets(&func->blocks.ptr[0].term) == 0) {
    return (MirPreds){MS_ARENA_NEW_ARRAY(arena, uint32_t, 2), MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, 1)};
  }
  uint32_t *start = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)count + 1);
  MirBlock *last = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, (size_t)count + 1);
  __builtin_memset(last, 0xFF, (size_t)count * sizeof *last);
  for (uint32_t from = 0; from < count; from++) {
    const MirTerm *term = &func->blocks.ptr[from].term;
    for (uint32_t i = 0; i < mir_term_ntargets(term); i++) {
      const MirBlock to = mir_term_target_const(term, i)->block;
      if (last[to] != from) { last[to] = from; start[to + 1]++; }
    }
  }
  for (uint32_t i = 0; i < count; i++) start[i + 1] += start[i];
  uint32_t *fill = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)count + 1);
  __builtin_memcpy(fill, start, sizeof(uint32_t) * ((size_t)count + 1));
  MirBlock *list = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, (size_t)start[count] + 1);
  __builtin_memset(last, 0xFF, (size_t)count * sizeof *last);
  for (uint32_t from = 0; from < count; from++) {
    const MirTerm *term = &func->blocks.ptr[from].term;
    for (uint32_t i = 0; i < mir_term_ntargets(term); i++) {
      const MirBlock to = mir_term_target_const(term, i)->block;
      if (last[to] != from) { last[to] = from; list[fill[to]++] = from; }
    }
  }
  return (MirPreds){start, list};
}

uint32_t mir_rpo(MsArena *arena, const MirFunc *func, MirBlock **order) {
  const uint32_t blocks = (uint32_t)func->blocks.len;
  if (blocks == 1) {
    MirBlock *post = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, 2);
    post[0] = 0; *order = post; return 1;
  }
  size_t bound = 1;
  for (uint32_t b = 0; b < blocks; b++) {
    size_t sum = 0;
    if (!ms_size_add(bound, (size_t)mir_term_ntargets(&func->blocks.ptr[b].term) + 1, &sum)) {
      ms_fatal(MS_FATAL_OVERFLOW, "mir_rpo: stack bound overflows");
    }
    bound = sum;
  }
  bool *seen = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)blocks + 1);
  MirBlock *post = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, (size_t)blocks + 1);
  uint32_t *stack = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, bound + 1);
  size_t top = 0, count = 0;
  stack[top++] = 0;
  while (top > 0) {
    const uint32_t entry = stack[--top];
    const MirBlock block = entry & INT32_MAX;
    if ((entry >> 31) != 0) { post[count++] = block; continue; }
    if (seen[block]) continue;
    seen[block] = true;
    stack[top++] = block | (UINT32_C(1) << 31);
    const MirTerm *term = &func->blocks.ptr[block].term;
    for (uint32_t i = 0; i < mir_term_ntargets(term); i++) {
      const MirBlock to = mir_term_target_const(term, i)->block;
      if (!seen[to]) stack[top++] = to;
    }
  }
  for (size_t i = 0; i < count / 2; i++) {
    const MirBlock swap = post[i]; post[i] = post[count - 1 - i]; post[count - 1 - i] = swap;
  }
  *order = post;
  return (uint32_t)count;
}

typedef struct DomWork { uint32_t *semi, *label, *ancestor, *stack; } DomWork;

static uint32_t dom_eval(DomWork *w, uint32_t v) {
  if (w->ancestor[v] == MIR_NONE) return v;
  size_t top = 0;
  for (uint32_t x = v; w->ancestor[w->ancestor[x]] != MIR_NONE; x = w->ancestor[x]) w->stack[top++] = x;
  while (top > 0) {
    const uint32_t x = w->stack[--top], a = w->ancestor[x];
    if (w->semi[w->label[a]] < w->semi[w->label[x]]) w->label[x] = w->label[a];
    w->ancestor[x] = w->ancestor[a];
  }
  return w->label[v];
}

bool mir_dominates(const MirBlock *idom, MirBlock a, MirBlock b) {
  while (b != a && idom[b] != b && idom[b] != MIR_NONE) b = idom[b];
  return b == a;
}

MirBlock *mir_dominators(MsArena *arena, const MirFunc *func, const MirBlock *order, uint32_t count,
                         const MirPreds *preds) {
  (void)order; (void)count;
  const uint32_t blocks = (uint32_t)func->blocks.len;
  if (blocks == 0) return MS_ARENA_NEW_ARRAY(arena, MirBlock, 1);
  if (blocks == 1) { MirBlock *idom = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, 2); idom[0] = 0; return idom; }
  const size_t n = (size_t)blocks + 1;
  MirBlock *idom = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, n), *vertex = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, n);
  uint32_t *dfn = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n), *parent = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n);
  uint32_t *next_edge = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n), *bucket = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n);
  uint32_t *bucket_next = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n), *dom = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n);
  DomWork w = {MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n), MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n),
               MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n), MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n)};
  __builtin_memset(idom, 0xFF, (size_t)blocks * sizeof *idom);
  __builtin_memset(dfn, 0xFF, (size_t)blocks * sizeof *dfn);
  __builtin_memset(bucket, 0xFF, (size_t)blocks * sizeof *bucket);
  dfn[0] = vertex[0] = next_edge[0] = 0; parent[0] = MIR_NONE;
  uint32_t reached = 1;
  for (uint32_t top = 0; top != MIR_NONE;) {
    const MirTerm *term = &func->blocks.ptr[vertex[top]].term;
    if (next_edge[top] >= mir_term_ntargets(term)) { top = parent[top]; continue; }
    const MirBlock to = mir_term_target_const(term, next_edge[top]++)->block;
    if (dfn[to] == MIR_NONE) {
      dfn[to] = reached; vertex[reached] = to; parent[reached] = top; next_edge[reached] = 0; top = reached++;
    }
  }
  for (uint32_t i = 0; i < reached; i++) { w.semi[i] = i; w.label[i] = i; w.ancestor[i] = MIR_NONE; }
  for (uint32_t i = reached; i-- > 1;) {
    const MirBlock block = vertex[i];
    for (uint32_t k = 0; k < mir_preds_count(preds, block); k++) {
      const uint32_t from = dfn[mir_pred(preds, block, k)];
      if (from == MIR_NONE) continue;
      const uint32_t u = dom_eval(&w, from);
      if (w.semi[u] < w.semi[i]) w.semi[i] = w.semi[u];
    }
    bucket_next[i] = bucket[w.semi[i]]; bucket[w.semi[i]] = i; w.ancestor[i] = parent[i];
    for (uint32_t v = bucket[parent[i]]; v != MIR_NONE; v = bucket_next[v]) {
      const uint32_t u = dom_eval(&w, v);
      dom[v] = w.semi[u] < w.semi[v] ? u : parent[i];
    }
    bucket[parent[i]] = MIR_NONE;
  }
  dom[0] = 0;
  for (uint32_t i = 1; i < reached; i++) {
    if (dom[i] != w.semi[i]) dom[i] = dom[dom[i]];
    idom[vertex[i]] = vertex[dom[i]];
  }
  idom[0] = 0;
  return idom;
}

MirDomTree mir_dom_tree(MsArena *arena, const MirFunc *func, const MirBlock *order, uint32_t reachable,
                        const MirBlock *idom) {
  const size_t n = func->blocks.len;
  uint32_t *pre = MS_ARENA_NEW_ARRAY(arena, uint32_t, n + 1), *size = MS_ARENA_NEW_ARRAY(arena, uint32_t, n + 1);
  uint32_t *next = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n + 1);
  for (uint32_t i = 0; i < reachable; i++) size[order[i]] = 1;
  for (uint32_t i = reachable; i > 1; i--) size[idom[order[i - 1]]] += size[order[i - 1]];
  for (uint32_t i = 0; i < reachable; i++) {
    const MirBlock b = order[i];
    pre[b] = i == 0 ? 0 : next[idom[b]];
    if (i != 0) next[idom[b]] += size[b];
    next[b] = pre[b] + 1;
  }
  return (MirDomTree){.idom = idom, .pre = pre, .size = size};
}

uint32_t mir_inst_count(const MirFunc *func) {
  uint32_t count = 0;
  for (size_t b = 0; b < func->blocks.len; b++) if (!func->blocks.ptr[b].cold) count += (uint32_t)func->blocks.ptr[b].insts.len;
  return count;
}

uint32_t *mir_use_counts(MsArena *arena, const MirFunc *func) {
  uint32_t *uses = MS_ARENA_NEW_ARRAY(arena, uint32_t, func->values.len + 1);
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (size_t i = 0; i < data->insts.len; i++) {
      for (uint32_t a = 0; a < data->insts.ptr[i].nargs; a++) uses[data->insts.ptr[i].args[a]]++;
    }
    const MirTerm *term = &data->term;
    if (term_has_value(term)) uses[term->value]++;
    for (uint32_t i = 0; i < mir_term_ntargets(term); i++) {
      const MirTarget *t = mir_term_target_const(term, i);
      for (uint32_t a = 0; a < t->nargs; a++) uses[t->args[a]]++;
    }
  }
  return uses;
}

bool mir_is_scalar(const MirModule *module, MirTy ty) {
  switch ((MirTyKind)mir_ty_data(module, ty)->kind) {
  case MK_BOOL: case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32: case MK_UINT8: case MK_UINT16:
  case MK_UINT32: case MK_UINT64: case MK_FLOAT: case MK_FLOAT32: return true;
  default: return false;
  }
}

/* ---- value sets, ranges, framed values, editing helpers ---- */

MirBits mir_bits_new(MsArena *arena, uint32_t nbits) {
  return (MirBits){MS_ARENA_NEW_ARRAY(arena, uint64_t, ((size_t)nbits + 63) / 64 + 1), nbits};
}

MirBits mir_owned_values(MsArena *arena, const MirModule *module, const MirFunc *func, bool entry_params) {
  MirBits owned = mir_bits_new(arena, (uint32_t)func->values.len);
  for (size_t b = entry_params ? 0 : 1; b < func->blocks.len; b++) {
    const MirBlockParamList *p = &func->blocks.ptr[b].params;
    for (size_t i = 0; i < p->len; i++) if (p->ptr[i].mode == MM_MOVE) mir_bits_set(&owned, p->ptr[i].value);
  }
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      MirMode mode = MM_BORROW;
      if (mir_result_mode(module, func, &insts->ptr[i], &mode) && mode == MM_MOVE) mir_bits_set(&owned, insts->ptr[i].res);
    }
  }
  return owned;
}

void mir_narrow_range(const MirModule *module, MirTy from, MirTy to, int64_t *lo, int64_t *hi) {
  *lo = INT64_MIN; *hi = INT64_MAX;
  switch ((MirTyKind)mir_ty_data(module, to)->kind) {
  case MK_INT8: *lo = INT8_MIN; *hi = INT8_MAX; break;   case MK_INT16: *lo = INT16_MIN; *hi = INT16_MAX; break;
  case MK_INT32: *lo = INT32_MIN; *hi = INT32_MAX; break; case MK_UINT8: *lo = 0; *hi = UINT8_MAX; break;
  case MK_UINT16: *lo = 0; *hi = UINT16_MAX; break;       case MK_UINT32: *lo = 0; *hi = UINT32_MAX; break;
  case MK_UINT64: *lo = 0; break;                         default: break;
  }
  if (mir_ty_data(module, from)->kind == MK_UINT64 && *lo < 0) *lo = 0;
}

bool mir_sized_result_range(const MirModule *module, const MirFunc *func, const MirInst *inst, int64_t *lo,
                            int64_t *hi) {
  switch (mir_key(inst)) {
  case MOP_IAddChk: case MOP_ISubChk: case MOP_IMulChk: case MOP_UAddChk:
  case MOP_USubChk: case MOP_UMulChk: case MOP_SDivChk: case MOP_SRemChk: case MOP_UDivChk: case MOP_URemChk: break;
  default: return false;
  }
  if (inst->res == MIR_NONE) return false;
  const MirTy result = func->values.ptr[inst->res];
  switch ((MirTyKind)mir_ty_data(module, result)->kind) {
  case MK_INT8: case MK_INT16: case MK_INT32: case MK_UINT8: case MK_UINT16: case MK_UINT32:
    mir_narrow_range(module, MIR_INT, result, lo, hi); return true;
  default: return false;
  }
}

static bool borrows_argument(const MirModule *module, const MirInst *inst, uint32_t index) {
  if (mir_call_fn(inst)) {
    const MirFunc *c = &module->funcs.ptr[inst->imm.a];
    return index < c->nparams && c->params[index].mode == MM_BORROW;
  }
  if (mir_call_ext(inst)) {
    const MirExtern *e = &module->externs.ptr[inst->imm.a];
    return index < e->nparams && e->params[index].mode == MM_BORROW;
  }
  return mir_call_ind(inst) && index == 0;
}

static bool *framed_values(MsArena *arena, const MirModule *module, const MirFunc *func, bool closures) {
  bool *framed = MS_ARENA_NEW_ARRAY(arena, bool, func->values.len + 1), any = false;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *in = &insts->ptr[i];
      const bool want = closures ? (in->op == MOP_ClosureNew && in->imm.tag == MI_FUNC &&
                                    module->funcs.ptr[in->imm.a].ncapture_closers == 0)
                                 : in->op == MOP_IfaceBorrow;
      if (in->res != MIR_NONE && want) { framed[in->res] = true; any = true; }
    }
  }
  if (!any) return NULL;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (size_t i = 0; i < data->insts.len; i++) {
      const MirInst *in = &data->insts.ptr[i];
      if (in->op == MOP_Drop) continue;
      const bool call = closures ? (mir_call_fn(in) || mir_call_ext(in) || mir_call_ind(in))
                                 : (mir_call_fn(in) || mir_call_method(in));
      const bool plain_call = call && !mir_result_views(module, func, in);
      for (uint32_t a = 0; a < in->nargs; a++) {
        if (!(plain_call && (!closures || borrows_argument(module, in, a)))) framed[in->args[a]] = false;
      }
    }
    const MirTerm *term = &data->term;
    if (term_has_value(term)) framed[term->value] = false;
    for (uint32_t i = 0; i < mir_term_ntargets(term); i++) {
      const MirTarget *t = mir_term_target_const(term, i);
      for (uint32_t a = 0; a < t->nargs; a++) framed[t->args[a]] = false;
    }
  }
  return framed;
}

bool *mir_framed_iface_borrows(MsArena *arena, const MirModule *module, const MirFunc *func) {
  return framed_values(arena, module, func, false);
}
bool *mir_framed_closures(MsArena *arena, const MirModule *module, const MirFunc *func) {
  return framed_values(arena, module, func, true);
}

static bool same_signature(const MirExtern *a, const MirExtern *b) {
  if (a->name != b->name || a->ret != b->ret || a->nparams != b->nparams || a->c_abi != b->c_abi ||
      a->variadic != b->variadic) return false;
  for (uint32_t i = 0; i < a->nparams; i++) if (a->params[i].ty != b->params[i].ty) return false;
  return a->role == MR_NONE || b->role == MR_NONE || a->role == b->role;
}

uint32_t mir_extern_intern(MirModule *module, const MirExtern *def) {
  for (size_t i = 0; i < module->externs.len; i++) {
    MirExtern *have = &module->externs.ptr[i];
    if (same_signature(have, def)) {
      have->role = have->role == MR_NONE ? def->role : have->role;
      have->leaf = have->leaf || def->leaf;
      return (uint32_t)i;
    }
  }
  MirExtern copy = *def;
  copy.params = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, def->nparams);
  if (def->nparams != 0) __builtin_memcpy(copy.params, def->params, sizeof(MirParam) * def->nparams);
  return mir_add_extern(module, &copy);
}

MsName mir_name_suffixed(MirModule *module, MsName base, MsSpan suffix) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, ms_names_span(&module->names, base));
  ms_strbuild_append(&text, suffix);
  const MsName name = mir_name(module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

void mir_block_insert(MirBlockData *block, uint32_t at, const MirInst *inst) {
  mir_inst_list_push(&block->insts, *inst);
  const size_t last = block->insts.len - 1;
  if (at < last) __builtin_memmove(&block->insts.ptr[at + 1], &block->insts.ptr[at], sizeof(MirInst) * (last - at));
  block->insts.ptr[at] = *inst;
}

void mir_block_remove(MirBlockData *block, const uint32_t *dead, uint32_t ndead) {
  size_t kept = 0;
  uint32_t next = 0;
  for (size_t i = 0; i < block->insts.len; i++) {
    if (next < ndead && dead[next] == i) { next++; continue; }
    block->insts.ptr[kept++] = block->insts.ptr[i];
  }
  block->insts.len = kept;
}

uint32_t mir_entry_insert_at(const MirFunc *func) {
  const MirInstList *entry = &func->blocks.ptr[0].insts;
  return entry->len > 0 && entry->ptr[0].op == MOP_DepthEnter ? 1u : 0u;
}

bool mir_func_is_raw(const MirFunc *func, bool *closes) {
  bool raw = false;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirOp op = (MirOp)insts->ptr[i].op;
      if (op == MOP_Scope || op == MOP_ScopeMark) {
        raw = true;
        if (closes == NULL) return true;
        if (mir_is_scope_op(&insts->ptr[i], MSO_OWN) && insts->ptr[i].imm.b >= 2) *closes = true;
        if (*closes) return true;
      }
    }
  }
  return raw;
}

static void free_block_lists(MirBlockData *block) { mir_block_param_list_free(&block->params); mir_inst_list_free(&block->insts); }

void mir_func_release(MirFunc *func) {
  for (size_t i = 0; i < func->blocks.len; i++) free_block_lists(&func->blocks.ptr[i]);
  mir_block_list_free(&func->blocks); mir_scope_list_free(&func->scopes);
  mir_named_value_list_free(&func->names); mir_tylist_free(&func->values);
}

#define CLONE_LIST(dst, src, T)                                                                            \
  do { if ((src).len > 0) __builtin_memcpy(ms_list_extend((MsList *)&(dst), sizeof(T), (src).len), (src).ptr, (src).len * sizeof(T)); } while (0)

void mir_func_clone(const MirFunc *func, MirFunc *out) {
  *out = *func;
  out->scopes = (MirScopeList){0}; out->names = (MirNamedValueList){0};
  out->values = (MirTyList){0}; out->blocks = (MirBlockList){0};
  CLONE_LIST(out->scopes, func->scopes, MirScope);
  CLONE_LIST(out->names, func->names, MirNamedValue);
  CLONE_LIST(out->values, func->values, MirTy);
  for (size_t i = 0; i < func->blocks.len; i++) {
    MirBlockData copy = func->blocks.ptr[i];
    copy.params = (MirBlockParamList){0}; copy.insts = (MirInstList){0};
    CLONE_LIST(copy.params, func->blocks.ptr[i].params, MirBlockParam);
    CLONE_LIST(copy.insts, func->blocks.ptr[i].insts, MirInst);
    mir_block_list_push(&out->blocks, copy);
  }
}

void mir_func_compact_blocks(MirFunc *func) {
  if (func->blocks.len <= 1) return;
  MsArena arena = ms_arena_new();
  MirBlock *order = NULL;
  const uint32_t count = mir_rpo(&arena, func, &order);
  bool same = count == func->blocks.len;
  for (uint32_t i = 0; same && i < count; i++) same = order[i] == i;
  if (same) { ms_arena_free(&arena); return; }
  MirBlock *map = MS_ARENA_NEW_ARRAY_UNINIT(&arena, MirBlock, func->blocks.len + 1);
  __builtin_memset(map, 0xFF, func->blocks.len * sizeof *map);
  for (uint32_t i = 0; i < count; i++) map[order[i]] = i;
  MirBlockData *moved = MS_ARENA_NEW_ARRAY_UNINIT(&arena, MirBlockData, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) {
    moved[i] = func->blocks.ptr[order[i]];
    for (uint32_t t = 0; t < mir_term_ntargets(&moved[i].term); t++) {
      MirTarget *edge = mir_term_target(&moved[i].term, t);
      edge->block = map[edge->block];
    }
  }
  for (size_t i = 0; i < func->blocks.len; i++) if (map[i] == MIR_NONE) free_block_lists(&func->blocks.ptr[i]);
  __builtin_memcpy(func->blocks.ptr, moved, sizeof(MirBlockData) * count);
  func->blocks.len = count;
  ms_arena_free(&arena);
}

/* ---- call graph & depth cycle breakers (formerly mir_callgraph.c) ---- */

typedef struct DpCallGraph {
  uint32_t n, nit;
  uint32_t *off, *to;
  const bool *indirect;
  const uint32_t *itargets;
} DpCallGraph;

static uint32_t dp_cg_degree(const DpCallGraph *g, uint32_t v) {
  if (v == g->n) return g->nit;
  return (g->off[v + 1] - g->off[v]) + (g->indirect != NULL && g->indirect[v] && g->nit > 0 ? 1u : 0u);
}

static uint32_t dp_cg_edge(const DpCallGraph *g, uint32_t v, uint32_t k) {
  if (v == g->n) return g->itargets[k];
  const uint32_t direct = g->off[v + 1] - g->off[v];
  return k < direct ? g->to[g->off[v] + k] : g->n;
}

bool *mir_depth_breakers(MsArena *arena, const MirModule *m) {
  DpCallGraph g = {.n = (uint32_t)m->funcs.len, .off = MS_ARENA_NEW_ARRAY(arena, uint32_t, m->funcs.len + 1)};
  for (int pass = 0; pass < 2; pass++) {
    uint32_t total = 0;
    for (uint32_t fi = 0; fi < g.n; fi++) {
      g.off[fi] = total;
      const MirFunc *f = &m->funcs.ptr[fi];
      for (uint32_t b = 0; b < f->blocks.len; b++) {
        for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
          const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
          if (!mir_call_fn(inst)) continue;
          if (pass == 1) g.to[total] = inst->imm.a;
          total++;
        }
      }
    }
    g.off[g.n] = total;
    if (pass == 0) g.to = MS_ARENA_NEW_ARRAY(arena, uint32_t, total ? total : 1);
  }
  uint32_t *itargets = MS_ARENA_NEW_ARRAY(arena, uint32_t, m->funcs.len + 2 * m->desc_glue.len + 1);
  bool *indirect = MS_ARENA_NEW_ARRAY(arena, bool, m->funcs.len + 1);
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    const MirFunc *f = &m->funcs.ptr[i];
    for (uint32_t b = 0; !indirect[i] && b < f->blocks.len; b++) {
      for (uint32_t k = 0; k < f->blocks.ptr[b].insts.len; k++) {
        const MirInst *inst = &f->blocks.ptr[b].insts.ptr[k];
        if (mir_call_ind(inst) || mir_call_method(inst) ||
            (mir_call_fn(inst) && inst->imm.a < m->funcs.len && m->funcs.ptr[inst->imm.a].linkage == ML_IMPORT)) {
          indirect[i] = true; break;
        }
      }
    }
    if (i != m->entry && (f->kind != MFK_NORMAL || f->linkage == ML_EXPORT)) itargets[g.nit++] = i;
  }
  for (size_t k = 0; k < m->desc_glue.len; k++) { itargets[g.nit++] = m->desc_glue.ptr[k].eq; itargets[g.nit++] = m->desc_glue.ptr[k].hash; }
  g.indirect = indirect; g.itargets = itargets;
  const uint32_t n = g.n + (g.nit > 0 ? 1u : 0u);
  uint8_t *state = MS_ARENA_NEW_ARRAY(arena, uint8_t, n);
  bool *out = MS_ARENA_NEW_ARRAY(arena, bool, n);
  uint32_t *sv = MS_ARENA_NEW_ARRAY(arena, uint32_t, n), *sk = MS_ARENA_NEW_ARRAY(arena, uint32_t, n);
  const uint32_t first = m->entry == MIR_NONE ? 0u : 1u;
  for (uint32_t r = 0; r < g.n + first; r++) {
    const uint32_t root = first == 1 ? (r == 0 ? m->entry : r - 1) : r;
    if (state[root] != 0) continue;
    state[root] = 1; sv[0] = root; sk[0] = 0;
    for (uint32_t depth = 1; depth > 0;) {
      const uint32_t v = sv[depth - 1];
      if (sk[depth - 1] >= dp_cg_degree(&g, v)) { state[v] = 2; depth--; continue; }
      const uint32_t w = dp_cg_edge(&g, v, sk[depth - 1]++);
      if (state[w] == 0) { state[w] = 1; sv[depth] = w; sk[depth++] = 0; }
      else if (state[w] == 1) out[w == g.n ? v : w] = true;
    }
  }
  return out;
}
