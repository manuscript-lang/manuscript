/* compiler/mir/mir_analysis.c: ownership modes, CFG traversals, dominators, value sets, ranges, frame analysis, and editing helpers. */
#include "compiler/mir/mir_internal.h"
#include "base/fatal.h"
#include "base/strbuild.h"

/* ---- ownership modes ---- */

static bool result_is_borrow(const MirModule *module, const MirFunc *func, const MirInst *inst) {
  switch ((MirOp)inst->op) {
  case MOP_TypeGet: return true;
  case MOP_IfaceNew: return mir_iface_is_view(inst);
  case MOP_Const: return !mir_const_is_undef_owned(inst);
  case MOP_Load: return !mir_load_is_take(inst);
  case MOP_AltGet: return !mir_alt_is_take(inst);
  case MOP_AltNew:
    if (mir_alt_is_view(inst)) {
      const MirTyData *d = mir_ty_data(module, mir_value_ty(func, inst->res));
      return !(d->kind == MK_ALTERNATIVE && module->alts.ptr[d->id].borrowed != 0);
    }
    return inst->nargs == 0;
  case MOP_Conv:
    if (mir_conv_alt_plain(inst)) return true;
    if (mir_conv_alt_borrow(inst)) {
      const MirTyData *d = mir_ty_data(module, mir_value_ty(func, inst->res));
      return !(d->kind == MK_ALTERNATIVE && module->alts.ptr[d->id].borrowed != 0);
    }
    return inst->imm.tag == MI_NONE && mir_ty_is_opt(module, mir_value_ty(func, inst->res));
  case MOP_Call:
    if (mir_call_fn(inst)) return module->funcs.ptr[inst->imm.a].ret_borrowed;
    if (mir_call_ext(inst)) {
      const MirTy a0 = mir_value_ty(func, inst->args[0]);
      return module->externs.ptr[inst->imm.a].views && inst->nargs > 0 && (a0 == mir_value_ty(func, inst->res) || mir_ty_data(module, a0)->kind == MK_TYPE);
    }
    if (mir_call_method(inst))
      return inst->imm.a < module->ifaces.len && inst->imm.b < module->ifaces.ptr[inst->imm.a].nmethods && module->ifaces.ptr[inst->imm.a].methods[inst->imm.b].ret_borrowed;
    return inst->nargs > 0 && mir_ty_data(module, mir_value_ty(func, inst->args[0]))->kind == MK_FN && mir_ty_data(module, mir_value_ty(func, inst->args[0]))->ret_borrowed;
  default: return false;
  }
}

bool mir_result_mode(const MirModule *module, const MirFunc *func, const MirInst *inst, MirMode *mode) {
  if (inst->res == MIR_NONE || !mir_needs_drop(module, mir_value_ty(func, inst->res))) return false;
  *mode = result_is_borrow(module, func, inst) ? MM_BORROW : MM_MOVE; return true;
}

static void fill_modes(MirMode *out, uint32_t count, MirMode mode) { for (uint32_t i = 0; i < count; i++) out[i] = mode; }
static void one_moved(MirMode *out, uint32_t count, uint32_t index) { fill_modes(out, count, MM_BORROW); if (index < count) out[index] = MM_MOVE; }
static void param_modes(const MirParam *params, uint32_t nparams, MirMode *out, uint32_t count) {
  fill_modes(out, count, MM_BORROW); for (uint32_t i = 0; i < count && i < nparams; i++) out[i] = (MirMode)params[i].mode;
}

void mir_arg_modes(const MirModule *module, const MirFunc *func, const MirInst *inst, MirMode *out) {
  const uint32_t count = inst->nargs;
  switch ((MirOp)inst->op) {
  case MOP_ClosureNew: fill_modes(out, count, inst->imm.tag == MI_FUNC && module->funcs.ptr[inst->imm.a].scoped ? MM_BORROW : MM_MOVE); return;
  case MOP_TypeNew:
    fill_modes(out, count, MM_MOVE);
    for (uint32_t f = 0; inst->imm.tag == MI_TYPE && f < count && f < module->type_defs.ptr[inst->imm.a].nfields; f++) {
      const MirField *fd = &module->type_defs.ptr[inst->imm.a].fields[f];
      if (fd->borrowed && mir_ty_data(module, fd->ty)->kind != MK_IFACE) out[f] = MM_BORROW;
    }
    return;
  case MOP_AltNew:
    fill_modes(out, count, mir_alt_is_view(inst) ? MM_BORROW : MM_MOVE);
    if (!mir_alt_is_view(inst) && inst->imm.tag == MI_CASE && inst->imm.a < module->alts.len &&
        inst->imm.b < module->alts.ptr[inst->imm.a].ncases) {
      const MirCaseDef *c = &module->alts.ptr[inst->imm.a].cases[inst->imm.b];
      for (uint32_t f = 0; f < count && f < c->nfields; f++)
        if (c->fields[f].borrowed && mir_ty_data(module, c->fields[f].ty)->kind != MK_IFACE) out[f] = MM_BORROW;
    }
    return;
  case MOP_IfaceNew: if (mir_iface_is_borrow(inst) || mir_iface_is_own(inst) || mir_iface_is_is(inst) || mir_iface_is_view(inst)) fill_modes(out, count, MM_BORROW); else one_moved(out, count, 0); return;
  case MOP_Drop: one_moved(out, count, count > 1 ? 1u : 0u); return;
  case MOP_Release: if (mir_release_is_iface_destroy(inst)) fill_modes(out, count, MM_BORROW); else one_moved(out, count, 0); return;
  case MOP_Store: if (mir_store_is_put(inst)) one_moved(out, count, 1); else fill_modes(out, count, MM_BORROW); return;
  case MOP_Call: {
    if (mir_call_fn(inst)) { param_modes(module->funcs.ptr[inst->imm.a].params, module->funcs.ptr[inst->imm.a].nparams, out, count); return; }
    if (mir_call_ext(inst)) { param_modes(module->externs.ptr[inst->imm.a].params, module->externs.ptr[inst->imm.a].nparams, out, count); return; }
    uint64_t owned = 0; bool consumes = false;
    if (mir_call_method(inst) && inst->imm.a < module->ifaces.len && inst->imm.b < module->ifaces.ptr[inst->imm.a].nmethods) {
      owned = module->ifaces.ptr[inst->imm.a].methods[inst->imm.b].owned;
      consumes = module->ifaces.ptr[inst->imm.a].methods[inst->imm.b].consumes;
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
  case MOP_IfaceNew: return mir_iface_is_borrow(inst) || mir_iface_is_view(inst);
  case MOP_Call:
    if (mir_call_fn(inst) && module->funcs.ptr[inst->imm.a].ret_view) return true;
    if (mir_call_ext(inst) && module->externs.ptr[inst->imm.a].role == MR_VIEW_RESULT) return true;
    if (mir_call_method(inst) && inst->imm.a < module->ifaces.len &&
        inst->imm.b < module->ifaces.ptr[inst->imm.a].nmethods &&
        module->ifaces.ptr[inst->imm.a].methods[inst->imm.b].ret_view) {
      return true;
    }
    break;
  case MOP_AltNew: if (!mir_alt_is_view(inst)) return false; break;
  case MOP_Conv: if (!mir_conv_alt_borrow(inst)) return false; break;
  default: return false;
  }
  if (inst->res == MIR_NONE) return false;
  const MirTyData *d = mir_ty_data(module, mir_value_ty(func, inst->res));
  return d->kind == MK_ALTERNATIVE && module->alts.ptr[d->id].borrowed != 0;
}

/* ---- terminators ---- */

static bool term_has_value(const MirTerm *term) { return (term->kind == MT_CONDBR || term->kind == MT_SWITCH || term->kind == MT_RET) && term->value != MIR_NONE; }

void mir_term_each_value(const MirTerm *term, MirValueFn visit, void *context) {
  if (term_has_value(term)) visit(context, term->value);
  for (uint32_t i = 0; i < mir_term_ntargets(term); i++) {
    const MirTarget *target = mir_term_target_const(term, i);
    for (uint32_t a = 0; a < target->nargs; a++) visit(context, target->args[a]);
  }
}

/* ---- control flow & dominators ---- */

MirPreds mir_preds(MsArena *arena, const MirFunc *func) {
  const uint32_t count = (uint32_t)func->blocks.len;
  if (count == 1 && mir_term_ntargets(&func->blocks.ptr[0].term) == 0)
    return (MirPreds){MS_ARENA_NEW_ARRAY(arena, uint32_t, 2), MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, 1)};
  uint32_t *start = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)count + 1);
  MirBlock *last = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, (size_t)count + 1);
  __builtin_memset(last, 0xFF, (size_t)count * sizeof *last);
  for (uint32_t from = 0; from < count; from++) {
    const MirTerm *term = &func->blocks.ptr[from].term;
    for (uint32_t i = 0; i < mir_term_ntargets(term); i++) { const MirBlock to = mir_term_target_const(term, i)->block; if (last[to] != from) { last[to] = from; start[to + 1]++; } }
  }
  for (uint32_t i = 0; i < count; i++) start[i + 1] += start[i];
  uint32_t *fill = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, (size_t)count + 1);
  __builtin_memcpy(fill, start, sizeof(uint32_t) * ((size_t)count + 1));
  MirBlock *list = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, (size_t)start[count] + 1);
  __builtin_memset(last, 0xFF, (size_t)count * sizeof *last);
  for (uint32_t from = 0; from < count; from++) {
    const MirTerm *term = &func->blocks.ptr[from].term;
    for (uint32_t i = 0; i < mir_term_ntargets(term); i++) { const MirBlock to = mir_term_target_const(term, i)->block; if (last[to] != from) { last[to] = from; list[fill[to]++] = from; } }
  }
  return (MirPreds){start, list};
}

uint32_t mir_rpo(MsArena *arena, const MirFunc *func, MirBlock **order) {
  const uint32_t blocks = (uint32_t)func->blocks.len;
  if (blocks == 1) { MirBlock *post = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, 2); post[0] = 0; *order = post; return 1; }
  size_t bound = 1;
  for (uint32_t b = 0; b < blocks; b++) {
    size_t sum = 0;
    if (!ms_size_add(bound, (size_t)mir_term_ntargets(&func->blocks.ptr[b].term) + 1, &sum)) ms_fatal(MS_FATAL_OVERFLOW, "mir_rpo: stack bound overflows");
    bound = sum;
  }
  bool *seen = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)blocks + 1);
  MirBlock *post = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, (size_t)blocks + 1);
  uint32_t *stack = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, bound + 1);
  size_t top = 0, count = 0; stack[top++] = 0;
  while (top > 0) {
    const uint32_t entry = stack[--top]; const MirBlock block = entry & INT32_MAX;
    if ((entry >> 31) != 0) { post[count++] = block; continue; }
    if (seen[block]) continue;
    seen[block] = true; stack[top++] = block | (UINT32_C(1) << 31);
    const MirTerm *term = &func->blocks.ptr[block].term;
    for (uint32_t i = 0; i < mir_term_ntargets(term); i++) { const MirBlock to = mir_term_target_const(term, i)->block; if (!seen[to]) stack[top++] = to; }
  }
  for (size_t i = 0; i < count / 2; i++) { const MirBlock swap = post[i]; post[i] = post[count - 1 - i]; post[count - 1 - i] = swap; }
  *order = post; return (uint32_t)count;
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

MirBlock *mir_dominators(MsArena *arena, const MirFunc *func, const MirBlock *order, uint32_t count, const MirPreds *preds) {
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
  dfn[0] = vertex[0] = next_edge[0] = 0; parent[0] = MIR_NONE; uint32_t reached = 1;
  for (uint32_t top = 0; top != MIR_NONE;) {
    const MirTerm *term = &func->blocks.ptr[vertex[top]].term;
    if (next_edge[top] >= mir_term_ntargets(term)) { top = parent[top]; continue; }
    const MirBlock to = mir_term_target_const(term, next_edge[top]++)->block;
    if (dfn[to] == MIR_NONE) { dfn[to] = reached; vertex[reached] = to; parent[reached] = top; next_edge[reached] = 0; top = reached++; }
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
    for (uint32_t v = bucket[parent[i]]; v != MIR_NONE; v = bucket_next[v]) { const uint32_t u = dom_eval(&w, v); dom[v] = w.semi[u] < w.semi[v] ? u : parent[i]; }
    bucket[parent[i]] = MIR_NONE;
  }
  dom[0] = 0;
  for (uint32_t i = 1; i < reached; i++) { if (dom[i] != w.semi[i]) dom[i] = dom[dom[i]]; idom[vertex[i]] = vertex[dom[i]]; }
  idom[0] = 0;
  return idom;
}

MirDomTree mir_dom_tree(MsArena *arena, const MirFunc *func, const MirBlock *order, uint32_t reachable, const MirBlock *idom) {
  const size_t n = func->blocks.len;
  uint32_t *pre = MS_ARENA_NEW_ARRAY(arena, uint32_t, n + 1), *size = MS_ARENA_NEW_ARRAY(arena, uint32_t, n + 1), *next = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, n + 1);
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
    for (size_t i = 0; i < data->insts.len; i++) for (uint32_t a = 0; a < data->insts.ptr[i].nargs; a++) uses[data->insts.ptr[i].args[a]]++;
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

MirBits mir_bits_new(MsArena *arena, uint32_t nbits) { return (MirBits){MS_ARENA_NEW_ARRAY(arena, uint64_t, ((size_t)nbits + 63) / 64 + 1), nbits}; }

MirBits mir_owned_values(MsArena *arena, const MirModule *module, const MirFunc *func, bool entry_params) {
  MirBits owned = mir_bits_new(arena, (uint32_t)func->values.len);
  for (size_t b = entry_params ? 0 : 1; b < func->blocks.len; b++)
    for (size_t i = 0; i < func->blocks.ptr[b].params.len; i++)
      if (func->blocks.ptr[b].params.ptr[i].mode == MM_MOVE) mir_bits_set(&owned, func->blocks.ptr[b].params.ptr[i].value);
  for (size_t b = 0; b < func->blocks.len; b++)
    for (size_t i = 0; i < func->blocks.ptr[b].insts.len; i++) {
      MirMode mode = MM_BORROW;
      if (mir_result_mode(module, func, &func->blocks.ptr[b].insts.ptr[i], &mode) && mode == MM_MOVE) mir_bits_set(&owned, func->blocks.ptr[b].insts.ptr[i].res);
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

bool mir_sized_result_range(const MirModule *module, const MirFunc *func, const MirInst *inst, int64_t *lo, int64_t *hi) {
  switch (mir_key(inst)) {
  case MOP_IAddChk: case MOP_ISubChk: case MOP_IMulChk: case MOP_UAddChk:
  case MOP_USubChk: case MOP_UMulChk: case MOP_SDivChk: case MOP_SRemChk: case MOP_UDivChk: case MOP_URemChk: break;
  default: return false;
  }
  if (inst->res == MIR_NONE) return false;
  const MirTy result = func->values.ptr[inst->res];
  switch ((MirTyKind)mir_ty_data(module, result)->kind) {
  case MK_INT8: case MK_INT16: case MK_INT32: case MK_UINT8: case MK_UINT16: case MK_UINT32: mir_narrow_range(module, MIR_INT, result, lo, hi); return true;
  default: return false;
  }
}

static bool borrows_argument(const MirModule *module, const MirInst *inst, uint32_t index) {
  if (mir_call_fn(inst)) { const MirFunc *c = &module->funcs.ptr[inst->imm.a]; return index < c->nparams && c->params[index].mode != MM_MOVE; }
  if (mir_call_ext(inst)) { const MirExtern *e = &module->externs.ptr[inst->imm.a]; return index < e->nparams && e->params[index].mode != MM_MOVE; }
  return mir_call_ind(inst) && index == 0;
}

static bool call_may_return_borrow(const MirModule *m, const MirFunc *f, const MirInst *in) {
  if (in->res == MIR_NONE) return false;
  if (mir_result_views(m, f, in)) return true;
  MirMode mode = MM_MOVE;
  if (mir_result_mode(m, f, in, &mode) && mode == MM_BORROW) return true;
  const MirTy rty = mir_value_ty(f, in->res);
  if (rty == MIR_PTR) return true;
  const MirTyData *d = mir_ty_data(m, rty);
  if (d->kind == MK_REF || (d->is_opt && (d->elem == MIR_PTR || mir_ty_data(m, d->elem)->kind == MK_REF))) return true;
  if (d->kind == MK_TYPE && d->id < m->type_defs.len) {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    for (uint32_t fi = 0; fi < td->nfields; fi++) if (td->fields[fi].borrowed) return true;
  }
  if (d->kind == MK_ALTERNATIVE && d->id < m->alts.len) {
    const MirAltDef *ad = &m->alts.ptr[d->id];
    if (ad->borrowed != 0) return true;
    for (uint32_t ci = 0; ci < ad->ncases; ci++)
      for (uint32_t fi = 0; fi < ad->cases[ci].nfields; fi++)
        if (ad->cases[ci].fields[fi].borrowed) return true;
  }
  if (mir_call_fn(in)) return m->funcs.ptr[in->imm.a].ret_borrowed || m->funcs.ptr[in->imm.a].ret_view;
  if (mir_call_method(in) && in->imm.a < m->ifaces.len && in->imm.b < m->ifaces.ptr[in->imm.a].nmethods) {
    const MirMethodSig *ms = &m->ifaces.ptr[in->imm.a].methods[in->imm.b];
    return ms->ret_borrowed || ms->ret == MIR_PTR;
  }
  return false;
}

static bool *framed_values(MsArena *arena, const MirModule *module, const MirFunc *func, bool closures) {
  bool *framed = MS_ARENA_NEW_ARRAY(arena, bool, func->values.len + 1), any = false;
  for (size_t b = 0; b < func->blocks.len; b++)
    for (size_t i = 0; i < func->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &func->blocks.ptr[b].insts.ptr[i];
      const bool want = closures ? (in->op == MOP_ClosureNew && in->imm.tag == MI_FUNC && module->funcs.ptr[in->imm.a].ncapture_closers == 0) : mir_iface_is_borrow(in);
      if (in->res != MIR_NONE && want) { framed[in->res] = true; any = true; }
    }
  if (!any) return NULL;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (size_t i = 0; i < data->insts.len; i++) {
      const MirInst *in = &data->insts.ptr[i];
      if (in->op == MOP_Drop) continue;
      const bool call = closures ? (mir_call_fn(in) || mir_call_ext(in) || mir_call_ind(in)) : (mir_call_fn(in) || mir_call_method(in));
      const bool plain_call = call && !call_may_return_borrow(module, func, in);
      for (uint32_t a = 0; a < in->nargs; a++) if (!(plain_call && (!closures || borrows_argument(module, in, a)))) framed[in->args[a]] = false;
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

bool *mir_framed_iface_borrows(MsArena *arena, const MirModule *module, const MirFunc *func) { return framed_values(arena, module, func, false); }
bool *mir_framed_closures(MsArena *arena, const MirModule *module, const MirFunc *func) { return framed_values(arena, module, func, true); }

static bool same_signature(const MirExtern *a, const MirExtern *b) {
  if (a->name != b->name || a->ret != b->ret || a->nparams != b->nparams || a->c_abi != b->c_abi || a->variadic != b->variadic) return false;
  for (uint32_t i = 0; i < a->nparams; i++) if (a->params[i].ty != b->params[i].ty) return false;
  return a->role == MR_NONE || b->role == MR_NONE || a->role == b->role;
}

uint32_t mir_extern_intern(MirModule *module, const MirExtern *def) {
  for (size_t i = 0; i < module->externs.len; i++) {
    MirExtern *have = &module->externs.ptr[i];
    if (same_signature(have, def)) { have->role = have->role == MR_NONE ? def->role : have->role; have->leaf = have->leaf || def->leaf; return (uint32_t)i; }
  }
  MirExtern copy = *def; copy.params = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, def->nparams);
  if (def->nparams != 0) __builtin_memcpy(copy.params, def->params, sizeof(MirParam) * def->nparams);
  return mir_add_extern(module, &copy);
}

MsName mir_name_suffixed(MirModule *module, MsName base, MsSpan suffix) {
  MsStrBuild text = ms_strbuild_new(); ms_strbuild_append(&text, ms_names_span(&module->names, base)); ms_strbuild_append(&text, suffix);
  const MsName name = mir_name(module, ms_strbuild_span(&text)); ms_strbuild_free(&text); return name;
}

void mir_block_insert(MirBlockData *block, uint32_t at, const MirInst *inst) {
  mir_inst_list_push(&block->insts, *inst); const size_t last = block->insts.len - 1;
  if (at < last) __builtin_memmove(&block->insts.ptr[at + 1], &block->insts.ptr[at], sizeof(MirInst) * (last - at));
  block->insts.ptr[at] = *inst;
}

void mir_block_remove(MirBlockData *block, const uint32_t *dead, uint32_t ndead) {
  size_t kept = 0; uint32_t next = 0;
  for (size_t i = 0; i < block->insts.len; i++) { if (next < ndead && dead[next] == i) { next++; continue; } block->insts.ptr[kept++] = block->insts.ptr[i]; }
  block->insts.len = kept;
}

uint32_t mir_entry_insert_at(const MirFunc *func) { (void)func; return 0u; }

static void free_block_lists(MirBlockData *block) { mir_block_param_list_free(&block->params); mir_inst_list_free(&block->insts); }

void mir_func_release(MirFunc *func) {
  for (size_t i = 0; i < func->blocks.len; i++) free_block_lists(&func->blocks.ptr[i]);
  mir_block_list_free(&func->blocks); mir_scope_list_free(&func->scopes); mir_named_value_list_free(&func->names); mir_tylist_free(&func->values);
}

#define CLONE_LIST(dst, src, T) do { if ((src).len > 0) __builtin_memcpy(ms_list_extend((MsList *)&(dst), sizeof(T), (src).len), (src).ptr, (src).len * sizeof(T)); } while (0)

void mir_func_clone(const MirFunc *func, MirFunc *out) {
  *out = *func;
  out->scopes = (MirScopeList){0}; out->names = (MirNamedValueList){0}; out->values = (MirTyList){0}; out->blocks = (MirBlockList){0};
  CLONE_LIST(out->scopes, func->scopes, MirScope); CLONE_LIST(out->names, func->names, MirNamedValue); CLONE_LIST(out->values, func->values, MirTy);
  for (size_t i = 0; i < func->blocks.len; i++) {
    MirBlockData copy = func->blocks.ptr[i]; copy.params = (MirBlockParamList){0}; copy.insts = (MirInstList){0};
    CLONE_LIST(copy.params, func->blocks.ptr[i].params, MirBlockParam); CLONE_LIST(copy.insts, func->blocks.ptr[i].insts, MirInst);
    mir_block_list_push(&out->blocks, copy);
  }
}

void mir_func_compact_blocks(MirFunc *func) {
  if (func->blocks.len <= 1) return;
  MsArena arena = ms_arena_new(); MirBlock *order = NULL;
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
    for (uint32_t t = 0; t < mir_term_ntargets(&moved[i].term); t++) { MirTarget *e = mir_term_target(&moved[i].term, t); e->block = map[e->block]; }
  }
  for (size_t i = 0; i < func->blocks.len; i++) if (map[i] == MIR_NONE) free_block_lists(&func->blocks.ptr[i]);
  __builtin_memcpy(func->blocks.ptr, moved, sizeof(MirBlockData) * count);
  func->blocks.len = count;
  ms_arena_free(&arena);
}

/* ---- call graph & depth cycle breakers ---- */

typedef struct DpCallGraph { uint32_t n, nit, *off, *to; const bool *indirect; const uint32_t *itargets; } DpCallGraph;

static uint32_t dp_cg_degree(const DpCallGraph *g, uint32_t v) {
  return v == g->n ? g->nit : (g->off[v + 1] - g->off[v]) + (g->indirect != NULL && g->indirect[v] && g->nit > 0 ? 1u : 0u);
}
static uint32_t dp_cg_edge(const DpCallGraph *g, uint32_t v, uint32_t k) {
  if (v == g->n) return g->itargets[k];
  return k < g->off[v + 1] - g->off[v] ? g->to[g->off[v] + k] : g->n;
}

bool *mir_depth_breakers(MsArena *arena, const MirModule *m) {
  DpCallGraph g = {.n = (uint32_t)m->funcs.len, .off = MS_ARENA_NEW_ARRAY(arena, uint32_t, m->funcs.len + 1)};
  for (int pass = 0; pass < 2; pass++) {
    uint32_t total = 0;
    for (uint32_t fi = 0; fi < g.n; fi++) {
      g.off[fi] = total; const MirFunc *f = &m->funcs.ptr[fi];
      for (uint32_t b = 0; b < f->blocks.len; b++)
        for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++)
          if (mir_call_fn(&f->blocks.ptr[b].insts.ptr[i])) { if (pass == 1) g.to[total] = f->blocks.ptr[b].insts.ptr[i].imm.a; total++; }
    }
    g.off[g.n] = total;
    if (pass == 0) g.to = MS_ARENA_NEW_ARRAY(arena, uint32_t, total ? total : 1);
  }
  uint32_t *itargets = MS_ARENA_NEW_ARRAY(arena, uint32_t, m->funcs.len + 2 * m->desc_glue.len + 1);
  bool *indirect = MS_ARENA_NEW_ARRAY(arena, bool, m->funcs.len + 1);
  for (uint32_t i = 0; i < m->funcs.len; i++) {
    const MirFunc *f = &m->funcs.ptr[i];
    for (uint32_t b = 0; !indirect[i] && b < f->blocks.len; b++)
      for (uint32_t k = 0; k < f->blocks.ptr[b].insts.len; k++) {
        const MirInst *inst = &f->blocks.ptr[b].insts.ptr[k];
        if (mir_call_ind(inst) || mir_call_method(inst) || (mir_call_fn(inst) && inst->imm.a < m->funcs.len && m->funcs.ptr[inst->imm.a].linkage == ML_IMPORT)) { indirect[i] = true; break; }
      }
    if (i != m->entry && (f->kind != MFK_NORMAL || f->linkage == ML_EXPORT)) itargets[g.nit++] = i;
  }
  for (size_t k = 0; k < m->desc_glue.len; k++) { itargets[g.nit++] = m->desc_glue.ptr[k].eq; itargets[g.nit++] = m->desc_glue.ptr[k].hash; }
  g.indirect = indirect; g.itargets = itargets;
  const uint32_t n = g.n + (g.nit > 0 ? 1u : 0u);
  uint8_t *state = MS_ARENA_NEW_ARRAY(arena, uint8_t, n); bool *out = MS_ARENA_NEW_ARRAY(arena, bool, n);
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

/* ---- MIR structural and SSA verifier ---- */

#include <stdarg.h>
#include "base/message.h"

void mir_verify_errors_free(MirVerifyErrors *errors) { mir_verify_error_list_free(&errors->errors); ms_arena_free(&errors->arena); }

void mir_verify_error_text(const MirVerifyError *error, MsStrBuild *out) {
  ms_strbuild_append(out, error->func); ms_strbuild_append_text(out, ": ");
  if (error->block != MIR_NONE) ms_strbuild_printf(out, "b%u: ", error->block);
  ms_strbuild_append(out, error->message);
}

typedef struct MvDef { bool defined; uint32_t block; int64_t index; } MvDef;
typedef struct Mv { MirVerifyErrors *errs; const MirModule *m; const MirFunc *f; const bool *drops; MsArena scratch; bool require_locs; uint32_t first; } Mv;

static MsSpan mv_sym(MirVerifyErrors *errs, const MirModule *m, MsName s) { return ms_arena_copy(&errs->arena, ms_names_span(&m->names, s)); }
static void mv_push(MirVerifyErrors *errs, MsSpan func, MirBlock block, const char *fmt, va_list ap) {
  mir_verify_error_list_push(&errs->errors, (MirVerifyError){func, block, ms_message_vformat(&errs->arena, fmt, ap)});
}
static void mv_err_(Mv *v, MirBlock block, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); mv_push(v->errs, mv_sym(v->errs, v->m, v->f->name), block, fmt, ap); va_end(ap);
}
#define mv_err(v, block, ...) mv_err_((v), (block), MS_FMT_ARGS(__VA_ARGS__))
static void mv_mod_err_(MirVerifyErrors *errs, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); mv_push(errs, ms_span_of_text("<module>"), MIR_NONE, fmt, ap); va_end(ap);
}
#define mv_mod_err(errs, ...) mv_mod_err_((errs), MS_FMT_ARGS(__VA_ARGS__))

static void mv_define(Mv *v, MvDef *defs, MirValue x, uint32_t block, int64_t index) {
  if (x >= v->f->values.len) mv_err(v, block, "value %%%u out of range", x);
  else if (defs[x].defined) mv_err(v, block, "%%%u defined twice", x);
  else defs[x] = (MvDef){true, block, index};
}

static bool mv_use_ok(Mv *v, const MvDef *defs, const MirDomTree *dom, MirValue x, MirBlock block, int64_t index, const char *what) {
  if (x >= v->f->values.len || !defs[x].defined) { mv_err(v, block, "%s: use of undefined value %%%u", what, x); return false; }
  const MvDef *d = &defs[x];
  if (d->block == block ? d->index < index : mir_tree_dominates(dom, d->block, block)) return true;
  mv_err(v, block, "%s: %%%u does not dominate its use", what, x); return false;
}

static void mv_check_block(Mv *v, const MvDef *defs, const MirDomTree *dom, MirBlock bi) {
  const MirFunc *f = v->f; const MirBlockData *blk = &f->blocks.ptr[bi];
  for (uint32_t ii = 0; ii < blk->insts.len; ii++) {
    const MirInst *in = &blk->insts.ptr[ii]; const char *name = mir_op_info[in->op].name;
    if (v->require_locs && mir_loc_none(in->loc)) mv_err(v, bi, "%s: missing source location", name);
    for (uint32_t k = 0; k < in->nargs; k++) (void)mv_use_ok(v, defs, dom, in->args[k], bi, (int64_t)ii, name);
    if ((mir_op_info[in->op].has_result != 0) != (in->res != MIR_NONE)) mv_err(v, bi, "%s: result presence mismatch", name);
  }
  const MirTerm *term = &blk->term; const int64_t at = (int64_t)blk->insts.len; bool ok = true;
  if ((term->kind == MT_CONDBR || term->kind == MT_SWITCH || term->kind == MT_RET) && term->value != MIR_NONE)
    ok &= mv_use_ok(v, defs, dom, term->value, bi, at, "terminator");
  for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
    const MirTarget *t = mir_term_target_const(term, k);
    for (uint32_t a = 0; a < t->nargs; a++) ok &= mv_use_ok(v, defs, dom, t->args[a], bi, at, "terminator");
  }
  if (!ok) return;
  for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
    const MirTarget *t = mir_term_target_const(term, k);
    if (t->block >= f->blocks.len) { mv_err(v, bi, "branch to nonexistent block"); continue; }
    const MirBlockData *dest = &f->blocks.ptr[t->block];
    if (t->nargs != dest->params.len) { mv_err(v, bi, "branch to b%u passes %u args for %u params", t->block, t->nargs, (uint32_t)dest->params.len); continue; }
    for (uint32_t a = 0; a < t->nargs; a++)
      if (f->values.ptr[t->args[a]] != f->values.ptr[dest->params.ptr[a].value])
        mv_err(v, bi, "branch to b%u: arg %%%u type mismatch (got %u want %u)", t->block, t->args[a],
               f->values.ptr[t->args[a]], f->values.ptr[dest->params.ptr[a].value]);
  }
  if (term->kind == MT_CONDBR && f->values.ptr[term->value] != MIR_BOOL) mv_err(v, bi, "condition must be bool");
  else if (term->kind == MT_SWITCH && f->values.ptr[term->value] != MIR_INT) mv_err(v, bi, "switch value must be int");
  else if (term->kind == MT_RET && (term->value == MIR_NONE ? (MirTy)MIR_VOID : f->values.ptr[term->value]) != f->ret) mv_err(v, bi, "return type mismatch");
}

static void mv_function(MirVerifyErrors *errs, const MirModule *m, const MirFunc *f, const bool *drops, bool require_locs) {
  Mv v = {.errs = errs, .m = m, .f = f, .drops = drops, .require_locs = require_locs, .first = (uint32_t)errs->errors.len};
  if (f->blocks.len == 0) { if (f->linkage != ML_IMPORT) mv_err(&v, MIR_NONE, "function has no blocks"); return; }
  const MirBlockData *entry = &f->blocks.ptr[0];
  if (entry->params.len != f->nparams) { mv_err(&v, 0, "entry block params mismatch signature"); return; }
  for (uint32_t i = 0; i < f->nparams; i++) {
    const MirBlockParam *bp = &entry->params.ptr[i]; const MirParam *p = &f->params[i];
    if (bp->value >= f->values.len || f->values.ptr[bp->value] != p->ty || (drops[p->ty] && bp->mode != p->mode)) {
      mv_err(&v, 0, "entry block param differs from signature"); return;
    }
  }
  MvDef *defs = MS_ARENA_NEW_ARRAY(&v.scratch, MvDef, f->values.len + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->params.len; i++) mv_define(&v, defs, blk->params.ptr[i].value, b, -1);
    for (uint32_t i = 0; i < blk->insts.len; i++) if (blk->insts.ptr[i].res != MIR_NONE) mv_define(&v, defs, blk->insts.ptr[i].res, b, (int64_t)i);
  }
  if (v.errs->errors.len == v.first) {
    MirBlock *rpo = NULL; const uint32_t count = mir_rpo(&v.scratch, f, &rpo);
    const MirPreds preds = mir_preds(&v.scratch, f);
    if (mir_preds_count(&preds, 0) > 0) mv_err(&v, 0, "entry block must not have predecessors");
    const MirDomTree dom = mir_dom_tree(&v.scratch, f, rpo, count, mir_dominators(&v.scratch, f, rpo, count, &preds));
    for (uint32_t i = 0; i < count; i++) mv_check_block(&v, defs, &dom, rpo[i]);
  }
  ms_arena_free(&v.scratch);
}

bool mir_verify_module(const MirModule *m, bool require_locs, MirVerifyErrors *out) {
  for (uint32_t i = 0; i < m->vtables.len; i++) {
    const MirVtable *vt = &m->vtables.ptr[i]; const MirIfaceDef *iface = &m->ifaces.ptr[vt->iface];
    if (vt->nmethods != iface->nmethods) { mv_mod_err(out, "vtable %S method count mismatch", mv_sym(out, m, vt->name)); continue; }
    for (uint32_t k = 0; k < vt->nmethods; k++) {
      const MirFunc *f = &m->funcs.ptr[vt->methods[k]]; const MirMethodSig *sig = &iface->methods[k];
      bool ok = f->kind == MFK_METHOD && f->nparams == sig->nparams + 1 && f->ret == sig->ret;
      for (uint32_t p = 0; ok && p < sig->nparams; p++)
        ok = f->params[p + 1].ty == sig->params[p] && (f->params[p + 1].mode == MM_MOVE) == mir_owns(sig->owned, p);
      if (!ok) mv_mod_err(out, "vtable %S: %S does not implement %S", mv_sym(out, m, vt->name), mv_sym(out, m, f->name), mv_sym(out, m, sig->name));
    }
  }
  if (m->entry != MIR_NONE && (m->funcs.ptr[m->entry].nparams != 0 || m->funcs.ptr[m->entry].ret != MIR_INT))
    mv_mod_err(out, "entry %S must be fn() -> int", mv_sym(out, m, m->funcs.ptr[m->entry].name));
  MsArena scratch = ms_arena_new();
  bool *drops = MS_ARENA_NEW_ARRAY(&scratch, bool, m->types.kinds.len + 1);
  for (uint32_t t = 0; t < m->types.kinds.len; t++) drops[t] = mir_needs_drop(m, t);
  for (uint32_t i = 0; i < m->funcs.len; i++) mv_function(out, m, &m->funcs.ptr[i], drops, require_locs);
  ms_arena_free(&scratch);
  return out->errors.len == 0;
}

/* ---- MIR text printer ---- */

#include "base/fmt.h"
#include "base/strbuild.h"

static void put(MsStrBuild *out, const char *s) { ms_strbuild_append_text(out, s); }
static void put_sep(MsStrBuild *out, size_t i) { if (i > 0) put(out, ", "); }
static void put_name(const MirModule *m, MsStrBuild *out, MsName n) { ms_strbuild_append(out, ms_names_span(&m->names, n)); }
static void put_fn(const MirModule *m, MsStrBuild *out, uint32_t f) { put(out, "@"); put_name(m, out, m->funcs.ptr[f].name); }

static const char *const scalar_names[MK_PTR + 1] = {
    [MK_VOID] = "void", [MK_BOOL] = "bool", [MK_INT] = "int", [MK_FLOAT] = "float", [MK_INT8] = "int8",
    [MK_INT16] = "int16", [MK_INT32] = "int32", [MK_FLOAT32] = "float32", [MK_UINT8] = "uint8", [MK_UINT16] = "uint16",
    [MK_UINT32] = "uint32", [MK_UINT64] = "uint64", [MK_STR] = "str", [MK_PTR] = "ptr"};

static void print_unscoped(const MirModule *m, MirTy type, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, type);
  if (d->kind <= MK_PTR && scalar_names[d->kind] != NULL) { put(out, scalar_names[d->kind]); return; }
  switch ((MirTyKind)d->kind) {
  case MK_TYPE: put_name(m, out, m->type_defs.ptr[d->id].name); break;
  case MK_ALTERNATIVE: put_name(m, out, m->alts.ptr[d->id].name); break;
  case MK_REF: put(out, "ref<"); mir_print_ty(m, d->elem, out); ms_strbuild_append_byte(out, '>'); break;
  case MK_VEC: put(out, "simd<"); mir_print_ty(m, d->elem, out); ms_strbuild_printf(out, ", %u>", d->id); break;
  case MK_ARRAY: put(out, "array<"); mir_print_ty(m, d->elem, out); ms_strbuild_printf(out, ", %u>", d->id); break;
  case MK_OBJ:
    if (d->nargs == 0) { put(out, "obj "); put_name(m, out, d->name); break; }
    put_name(m, out, d->name); ms_strbuild_append_byte(out, '<');
    for (uint32_t i = 0; i < d->nargs; i++) { put_sep(out, i); mir_print_ty(m, d->args[i], out); }
    ms_strbuild_append_byte(out, '>'); break;
  case MK_FN:
    put(out, "fn(");
    for (uint32_t i = 0; i < d->nargs; i++) { put_sep(out, i); if (mir_owns(d->owned, i)) put(out, "move "); mir_print_ty(m, d->args[i], out); }
    put(out, d->ret_borrowed ? ") -> &" : ") -> "); mir_print_ty(m, d->elem, out); break;
  default: put(out, "dyn "); put_name(m, out, m->ifaces.ptr[d->id].name); break;
  }
}

void mir_print_ty(const MirModule *module, MirTy type, MsStrBuild *out) {
  print_unscoped(module, mir_ty_unscoped(type), out);
  if (mir_ty_scope(type) != 0) ms_strbuild_printf(out, "@%u", mir_ty_scope(type));
}

static void put_quoted(MsStrBuild *out, MsSpan text) {
  ms_strbuild_append_byte(out, '"');
  for (size_t i = 0; i < text.len; i++) {
    const uint8_t b = text.ptr[i];
    if (b == '"' || b == '\\') { ms_strbuild_append_byte(out, '\\'); ms_strbuild_append_byte(out, b); }
    else if (b == '\n') put(out, "\\n"); else if (b == '\t') put(out, "\\t"); else if (b == '\r') put(out, "\\r");
    else if (b < 0x20 || b == 0x7f) ms_strbuild_printf(out, "\\x%02x", b); else ms_strbuild_append_byte(out, b);
  }
  ms_strbuild_append_byte(out, '"');
}

typedef struct PrintCx { const MirModule *m; const MirFunc *f; MirIdList num; MsStrBuild *out; } PrintCx;
static void put_v(PrintCx *c, MirValue v) { ms_strbuild_printf(c->out, "%%%u", c->num.ptr[v]); }
static void put_vs(PrintCx *c, const MirValue *vs, uint32_t n) { for (uint32_t i = 0; i < n; i++) { put_sep(c->out, i); put_v(c, vs[i]); } }
static void put_target(PrintCx *c, const MirTarget *t) { ms_strbuild_printf(c->out, "b%u(", t->block); put_vs(c, t->args, t->nargs); put(c->out, ")"); }
static void put_loc(PrintCx *c, MirLoc l) { if (!mir_loc_none(l)) ms_strbuild_printf(c->out, " !%u:%u:%u", l.file, l.line, l.col); }

static void put_imm(PrintCx *c, const MirImm *im) {
  const MirModule *m = c->m;
  switch ((MirImmTag)im->tag) {
  case MI_INT: ms_strbuild_append_i64(c->out, im->i); break;
  case MI_FLOAT: { uint64_t b = (uint64_t)im->i; double v = 0; uint8_t buf[64]; size_t len = 0; __builtin_memcpy(&v, &b, sizeof v);
    if (__builtin_isfinite(v) && ms_fmt_float(v, buf, sizeof buf, &len)) ms_strbuild_append(c->out, ms_span_of(buf, len));
    else ms_strbuild_printf(c->out, "0x%016llx", (unsigned long long)b); break; }
  case MI_BOOL: put(c->out, im->a ? "true" : "false"); break;
  case MI_STR: put_quoted(c->out, ms_names_span(&m->strings, im->a)); break;
  case MI_TY: mir_print_ty(m, im->a, c->out); break;
  case MI_IDX: case MI_KIND: ms_strbuild_append_u64(c->out, im->a); break;
  case MI_FUNC: put_fn(m, c->out, im->a); break;
  case MI_EXT: put(c->out, "@"); put_name(m, c->out, m->externs.ptr[im->a].name); break;
  case MI_TYPE: case MI_TYPEMASK: put_name(m, c->out, m->type_defs.ptr[im->a].name); break;
  case MI_FIELD: put_name(m, c->out, m->type_defs.ptr[im->a].name); put(c->out, "."); put_name(m, c->out, m->type_defs.ptr[im->a].fields[im->b].name); break;
  case MI_CASE: case MI_ALTMASK: put_name(m, c->out, m->alts.ptr[im->a].name); put(c->out, "."); put_name(m, c->out, m->alts.ptr[im->a].cases[im->b].name); break;
  case MI_ALTFIELD: put_name(m, c->out, m->alts.ptr[im->a].name); put(c->out, "."); put_name(m, c->out, m->alts.ptr[im->a].cases[im->b].name); put(c->out, "."); put_name(m, c->out, m->alts.ptr[im->a].cases[im->b].fields[im->c].name); break;
  case MI_VTABLE: put(c->out, "@"); put_name(m, c->out, m->vtables.ptr[im->a].name); break;
  case MI_METHOD: put_name(m, c->out, m->ifaces.ptr[im->a].name); put(c->out, "."); put_name(m, c->out, m->ifaces.ptr[im->a].methods[im->b].name); break;
  default: break;
  }
}

static void put_block(PrintCx *c, size_t bi) {
  static const char *const cc_names[] = {"eq", "ne", "lt", "le", "gt", "ge", "ult", "ule", "ugt", "uge"};
  const MirBlockData *blk = &c->f->blocks.ptr[bi];
  ms_strbuild_printf(c->out, "b%zu", bi);
  if (bi > 0) {
    put(c->out, "(");
    for (size_t i = 0; i < blk->params.len; i++) {
      const MirBlockParam *p = &blk->params.ptr[i]; put_sep(c->out, i); put_v(c, p->value); put(c->out, ": ");
      if (p->mode == MM_MOVE) put(c->out, "move ");
      mir_print_ty(c->m, mir_value_ty(c->f, p->value), c->out);
    }
    put(c->out, ")");
  }
  put(c->out, ":\n");
  for (size_t i = 0; i < blk->insts.len; i++) {
    const MirInst *in = &blk->insts.ptr[i]; put(c->out, "  ");
    if (in->res != MIR_NONE) { put_v(c, in->res); put(c->out, ": "); mir_print_ty(c->m, mir_value_ty(c->f, in->res), c->out); put(c->out, " = "); }
    const bool shift = mir_scalar_shift(c->m, c->f, in);
    if (in->op == MOP_Cmp || (in->op == MOP_Bin && !shift))
      put(c->out, mir_ty_data(c->m, mir_value_ty(c->f, in->args[0]))->kind == MK_VEC ? "vec." : mir_operand_is_float(c->m, c->f, in) ? "f" : "i");
    if (in->op == MOP_Select && mir_value_ty(c->f, in->args[0]) != MIR_BOOL) put(c->out, "vec.");
    if ((in->op == MOP_Load || in->op == MOP_Store) && in->imm.b == 1 &&
        mir_ty_data(c->m, mir_value_ty(c->f, in->op == MOP_Load ? in->res : in->args[1]))->kind == MK_VEC) put(c->out, "vec.");
    const bool text = in->op == MOP_Leaf && mir_value_ty(c->f, in->args[0]) == MIR_STR;
    if (in->op == MOP_Unary && in->imm.a == MU_NOT) put(c->out, "not");
    else if (in->op == MOP_Unary) put(c->out, mir_operand_is_float(c->m, c->f, in) ? "fun" : "bitcount");
    else if (in->op == MOP_PtrField && in->imm.tag == MI_IDX) put(c->out, "closure.cap_addr");
    else if (in->op == MOP_PtrField && in->imm.tag == MI_ALTFIELD) put(c->out, "ptr.alt");
    else if (in->op == MOP_StaticAddr) put(c->out, in->imm.tag == MI_FUNC ? "func.addr" : in->imm.b != 0 ? "shape" : "typedesc");
    else if (mir_lit_view(in)) put(c->out, "const.view");
    else if (mir_const_is_undef(in)) put(c->out, "undef");
    else if (mir_alt_is_view(in)) put(c->out, "alt.view");
    else if (mir_alt_is_tag(in)) put(c->out, "alt.tag");
    else if (mir_alt_is_take(in)) put(c->out, "alt.take");
    else if (mir_iface_is_borrow(in)) put(c->out, "iface.borrow");
    else if (mir_iface_is_view(in)) put(c->out, "iface.view");
    else if (mir_iface_is_is(in)) put(c->out, "iface.is");
    else if (mir_iface_is_own(in)) put(c->out, "iface.own");
    else if (mir_release_is_forget(in)) put(c->out, "forget");
    else if (mir_release_is_iface_destroy(in)) put(c->out, "iface.destroy");
    else if (mir_load_is_take(in)) put(c->out, "take");
    else if (mir_store_is_put(in)) put(c->out, "put");
    else if (mir_drop_cond(in)) put(c->out, "drop.if");
    else put(c->out, text ? "str" : shift ? "shift" : mir_op_info[in->op].name);
    if (text) put(c->out, in->imm.a == MWD_LEN ? ".bytes" : ".data");
    else if (shift && (in->imm.a == MB_LSHR || in->imm.a == MB_ASHR)) put(c->out, in->imm.a == MB_LSHR ? ".ushr" : ".sshr");
    else if (in->imm.tag == MI_KIND && !(in->op == MOP_Unary && in->imm.a == MU_NOT)) { put(c->out, "."); put(c->out, mir_kind_name((MirOp)in->op, in->imm.a)); }
    else if (in->imm.tag == MI_CC) { put(c->out, "."); put(c->out, cc_names[in->imm.a]); }
    else if (in->imm.tag != MI_NONE) { put(c->out, " "); put_imm(c, &in->imm); }
    if (mir_op_is_call((MirOp)in->op)) { put(c->out, " ("); put_vs(c, in->args, in->nargs); put(c->out, ")"); }
    else if (in->nargs > 0) { put(c->out, " "); put_vs(c, in->args, in->nargs); }
    put_loc(c, in->loc); put(c->out, "\n");
  }
  put(c->out, "  "); const MirTerm *t = &blk->term;
  switch ((MirTermKind)t->kind) {
  case MT_BR: put(c->out, "br "); put_target(c, &t->a); break;
  case MT_CONDBR: put(c->out, "br_if "); put_v(c, t->value); put(c->out, ", "); put_target(c, &t->a); put(c->out, ", "); put_target(c, &t->b); break;
  case MT_SWITCH:
    put(c->out, "switch "); put_v(c, t->value); put(c->out, " [");
    for (uint32_t i = 0; i < t->ncases; i++) { put_sep(c->out, i); ms_strbuild_append_i64(c->out, t->cases[i].value); put(c->out, ": "); put_target(c, &t->cases[i].target); }
    put(c->out, "] default "); put_target(c, &t->b); break;
  case MT_RET: put(c->out, "ret"); if (t->value != MIR_NONE) { put(c->out, " "); put_v(c, t->value); } break;
  case MT_FAULT: put(c->out, t->fault == MF_POSTED ? "fault posted" : "fault unreachable_code"); break;
  case MT_UNREACHABLE: put(c->out, "unreachable"); break;
  }
  put_loc(c, blk->term_loc); put(c->out, "\n");
}

void mir_print_func(const MirModule *m, const MirFunc *f, MsStrBuild *out) {
  PrintCx c = {m, f, {0}, out};
  if (f->values.len > 0) __builtin_memset(mir_idlist_extend(&c.num, f->values.len), 0xFF, f->values.len * sizeof(uint32_t));
  uint32_t next = 0;
  for (size_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (size_t i = 0; i < blk->params.len; i++) if (c.num.ptr[blk->params.ptr[i].value] == MIR_NONE) c.num.ptr[blk->params.ptr[i].value] = next++;
    for (size_t i = 0; i < blk->insts.len; i++) if (blk->insts.ptr[i].res != MIR_NONE && c.num.ptr[blk->insts.ptr[i].res] == MIR_NONE) c.num.ptr[blk->insts.ptr[i].res] = next++;
  }
  put(out, "fn @"); put_name(m, out, f->name); put(out, "(");
  for (uint32_t i = 0; i < f->nparams; i++) {
    put_sep(out, i); put_v(&c, f->blocks.ptr[0].params.ptr[i].value); put(out, ": ");
    if (f->params[i].mode == MM_MOVE) put(out, "move ");
    mir_print_ty(m, f->params[i].ty, out);
  }
  put(out, ") -> "); mir_print_ty(m, f->ret, out); put_loc(&c, f->loc); put(out, " {\n");
  for (size_t i = 0; i < f->blocks.len; i++) put_block(&c, i);
  put(out, "}\n"); mir_idlist_free(&c.num);
}

void mir_print_module(const MirModule *m, MsStrBuild *out) {
  put(out, "module "); put_quoted(out, ms_names_span(&m->names, m->name)); put(out, "\n");
  for (size_t i = 0; i < m->files.len; i++) { ms_strbuild_printf(out, "file %zu ", i); put_quoted(out, m->files.ptr[i]); put(out, "\n"); }
  if (m->entry != MIR_NONE) { put(out, "entry "); put_fn(m, out, m->entry); put(out, "\n"); }
  for (size_t i = 0; i < m->funcs.len; i++) { put(out, "\n"); mir_print_func(m, &m->funcs.ptr[i], out); }
}
