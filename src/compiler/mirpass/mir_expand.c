/* compiler/mirpass/mir_expand.c: expands safety checks, list growth, string joins, and ownership shorthands. */
#include "compiler/mirpass/pass_internal.h"

static bool is_join(const MirModule *m, const MirInst *inst) {
  if (!mir_call_ext(inst)) return false;
  const uint8_t r = m->externs.ptr[inst->imm.a].role; return r == MR_STRING_JOIN || r == MR_STRING_JOIN_GROW;
}
static bool expands(const MirModule *m, const MirInst *inst) {
  const MirOp op = mir_key(inst);
  return is_join(m, inst) || op == MOP_ListPush || op == MOP_BoundsChk || op == MOP_NarrowChk || op == MOP_SDivChk || op == MOP_SRemChk;
}
static uint32_t continuations(MirOp op, bool checks) {
  return (op == MOP_ListPush || op == MOP_SDivChk) ? 2 : (op == MOP_NarrowChk || op == MOP_SRemChk || (checks && op == MOP_BoundsChk)) ? 1 : 0;
}

typedef struct Expander {
  MirModule *module; MirFunc *func; bool checks;
  uint32_t join_open, join_extend, join_close, join_format, join_uformat, post_index, post_div_zero, post_div_ovf, post_rem_zero, post_int_range, fault_base, next, site_cap;
  MirBlockList out, faults; MirIdList joined; MsArena scratch;
  const uint32_t *uses; const MirInst **site_by_val;
} Expander;

static MirValue emit(Expander *e, MirBlockData *b, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty, MirLoc loc) { return mir_block_emit(e->module, e->func, b, op, args, nargs, imm, ty, loc); }
static MirValue emit_int_ty(Expander *e, MirBlockData *b, int64_t v, MirTy ty, MirLoc loc) { return emit(e, b, MOP_Const, NULL, 0, mir_imm_int(v), ty, loc); }
static MirValue emit_int(Expander *e, MirBlockData *b, int64_t v, MirLoc loc) { return emit_int_ty(e, b, v, MIR_INT, loc); }
static MirValue emit_cmp(Expander *e, MirBlockData *b, MirOp op, MirCc cc, MirValue x, MirValue y, MirLoc loc) { const MirValue a[2] = {x, y}; return emit(e, b, op, a, 2, mir_imm_cc(cc), MIR_BOOL, loc); }
static MirValue emit_pure2(Expander *e, MirBlockData *b, MirOp op, MirValue x, MirValue y, MirLoc loc) { const MirValue a[2] = {x, y}; return emit(e, b, op, a, 2, mir_imm_none(), MIR_INT, loc); }
static MirValue emit_shift(Expander *e, MirBlockData *b, MirShift k, MirValue x, MirValue y, MirLoc loc) { const MirValue a[2] = {x, y}; return emit(e, b, MOP_Shift, a, 2, mir_imm_kind(k), MIR_INT, loc); }
static MirValue emit_select(Expander *e, MirBlockData *b, MirValue c, MirValue y, MirValue n, MirLoc loc) { const MirValue a[3] = {c, y, n}; return emit(e, b, MOP_Select, a, 3, mir_imm_none(), MIR_INT, loc); }

static void guard(Expander *e, MirBlockData *cur, MirValue ok, MirBlockData fault) {
  const MirBlock to_fault = e->fault_base + (MirBlock)e->faults.len; fault.cold = true; mir_block_list_push(&e->faults, fault);
  cur->term = (MirTerm){.kind = MT_CONDBR, .value = ok, .a = {.block = e->next++}, .b = {.block = to_fault}};
  mir_block_list_push(&e->out, *cur); *cur = mir_block_empty();
}

static void index_block_sites(Expander *e, const MirBlockData *block) {
  if (e->site_by_val == NULL) { e->site_cap = (uint32_t)e->func->values.len + 1; e->site_by_val = MS_ARENA_NEW_ARRAY(&e->scratch, const MirInst *, e->site_cap); }
  for (size_t k = 0; k < block->insts.len; k++) {
    const MirInst *site = &block->insts.ptr[k];
    if (site->op == MOP_FaultSite && site->args[0] < e->site_cap && e->site_by_val[site->args[0]] == NULL) e->site_by_val[site->args[0]] = site;
  }
}
static void clear_block_sites(Expander *e, const MirBlockData *block) {
  for (size_t k = 0; k < block->insts.len; k++) { const MirInst *s = &block->insts.ptr[k]; if (s->op == MOP_FaultSite && s->args[0] < e->site_cap) e->site_by_val[s->args[0]] = NULL; }
}
static const MirInst *site_of(const Expander *e, const MirInst *inst) { return inst->res != MIR_NONE && inst->res < e->site_cap ? e->site_by_val[inst->res] : NULL; }
static uint32_t post_fn(Expander *e, uint32_t *cached, const char *name, const MirTy *params, uint32_t count) { return mir_pass_extern(e->module, cached, name, params, count, MIR_VOID, false, false, MR_POSTS_FAULT); }

static MirBlock push_exit_bad_block(Expander *e, const MirInst *inst, MirBlock join_at, MirBlockData bad) {
  const MirLoc loc = inst->loc; MirMode mode = MM_BORROW; (void)mir_result_mode(e->module, e->func, inst, &mode);
  bad.cold = true; bad.term_loc = loc;
  const MirValue to_join[2] = {emit(e, &bad, MOP_Undef, NULL, 0, mode == MM_BORROW ? mir_imm_int(1) : mir_imm_none(), mir_value_ty(e->func, inst->res), loc),
                               emit(e, &bad, MOP_Const, NULL, 0, (MirImm){.tag = MI_BOOL, .a = 1}, MIR_BOOL, loc)};
  bad.term = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = {.block = join_at, .args = mir_args_copy(e->module, to_join, 2), .nargs = 2}};
  const MirBlock at = e->fault_base + (MirBlock)e->faults.len; mir_block_list_push(&e->faults, bad); return at;
}

static MirBlock push_exit_bad(Expander *e, const MirInst *inst, MirBlock join_at, uint32_t post, const MirValue *post_args, uint32_t post_count) {
  MirBlockData bad = mir_block_empty(); (void)emit(e, &bad, MOP_Call, post_args, post_count, mir_imm_ext(post), MIR_VOID, inst->loc);
  return push_exit_bad_block(e, inst, join_at, bad);
}

static void finish_exit_good(Expander *e, MirBlockData *good, MirValue res, MirBlock join_at, MirLoc loc) {
  good->term_loc = loc;
  const MirValue from_good[2] = {res, emit(e, good, MOP_Const, NULL, 0, (MirImm){.tag = MI_BOOL, .a = 0}, MIR_BOOL, loc)};
  good->term = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = {.block = join_at, .args = mir_args_copy(e->module, from_good, 2), .nargs = 2}};
  mir_block_list_push(&e->out, *good);
}
static void push_exit_good(Expander *e, const MirInst *inst, MirInst unchecked, MirBlock join_at) {
  MirBlockData good = mir_block_empty(); unchecked.res = mir_new_value(e->func, mir_value_ty(e->func, inst->res));
  mir_inst_list_push(&good.insts, unchecked); finish_exit_good(e, &good, unchecked.res, join_at, inst->loc);
}
static MirBlockData make_exit_join(Expander *e, const MirInst *inst, const MirInst *site) {
  MirMode mode = MM_BORROW; (void)mir_result_mode(e->module, e->func, inst, &mode);
  MirBlockData join = mir_block_empty();
  mir_block_param_list_push(&join.params, (MirBlockParam){inst->res, (uint8_t)mode});
  mir_block_param_list_push(&join.params, (MirBlockParam){site->res, (uint8_t)MM_BORROW});
  mir_idlist_push(&e->joined, site->res); return join;
}

static void push_exit_check(Expander *e, const MirInst *inst, const MirInst *site, MirBlockData *cur, MirValue ok,
                            uint32_t post, const MirValue *post_args, uint32_t post_count, MirInst good_inst) {
  const MirBlock good_at = e->next++, join_at = e->next++, to_bad = push_exit_bad(e, inst, join_at, post, post_args, post_count);
  cur->term = (MirTerm){.kind = MT_CONDBR, .value = ok, .a = {.block = good_at}, .b = {.block = to_bad}};
  mir_block_list_push(&e->out, *cur); push_exit_good(e, inst, good_inst, join_at); *cur = make_exit_join(e, inst, site);
}

static MirBlockData fault_block(Expander *e, uint32_t post, const MirValue *args, uint32_t nargs, MirLoc loc) {
  MirBlockData fault = mir_block_empty(); (void)emit(e, &fault, MOP_Call, args, nargs, mir_imm_ext(post), MIR_VOID, loc);
  fault.term = (MirTerm){.kind = MT_FAULT, .value = MIR_NONE, .fault = MF_POSTED}; fault.term_loc = loc; return fault;
}

static void expand_bounds(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc; const MirValue index = inst->args[0], len = inst->args[1];
  const MirInst plain = mir_inst(MOP_Conv, mir_imm_none(), inst->res, loc, mir_args_copy(e->module, &index, 1), 1);
  if (e->checks) {
    const MirValue ok = emit_cmp(e, cur, MOP_ICmp, MCC_ULT, index, len, loc), report[2] = {index, len};
    const MirTy ints[2] = {MIR_INT, MIR_INT}; const uint32_t post = post_fn(e, &e->post_index, "msrt_post_index", ints, 2);
    const MirInst *site = site_of(e, inst);
    if (site != NULL) { push_exit_check(e, inst, site, cur, ok, post, report, 2, plain); return; }
    guard(e, cur, ok, fault_block(e, post, report, 2, loc));
  }
  mir_inst_list_push(&cur->insts, plain);
}

static void expand_narrow(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc; const MirValue x = inst->args[0]; int64_t lo = 0, hi = 0;
  mir_narrow_range(e->module, MIR_INT, mir_value_ty(e->func, inst->res), &lo, &hi);
  const MirValue ok = lo == 0 ? emit_cmp(e, cur, MOP_ICmp, MCC_ULE, x, emit_int(e, cur, hi, loc), loc)
                              : emit_cmp(e, cur, MOP_ICmp, MCC_ULE, emit_pure2(e, cur, MOP_ISub, x, emit_int(e, cur, lo, loc), loc),
                                         emit_int(e, cur, (int64_t)((uint64_t)hi - (uint64_t)lo), loc), loc);
  const MirInst pass = mir_inst(MOP_Conv, mir_imm_none(), inst->res, loc, mir_args_copy(e->module, &x, 1), 1);
  const uint32_t post = post_fn(e, &e->post_int_range, "msrt_post_int_range", NULL, 0);
  const MirInst *site = site_of(e, inst); cur->term_loc = loc;
  if (site != NULL) { push_exit_check(e, inst, site, cur, ok, post, NULL, 0, pass); return; }
  guard(e, cur, ok, fault_block(e, post, NULL, 0, loc)); mir_inst_list_push(&cur->insts, pass);
}

static MirValue emit_srem_body(Expander *e, MirBlockData *blk, MirValue a, MirValue b, MirTy ty, MirValue dst_res, MirLoc loc) {
  const MirValue is_m1 = emit_cmp(e, blk, MOP_ICmp, MCC_EQ, b, emit_int_ty(e, blk, -1, ty, loc), loc);
  const MirValue d_args[3] = {is_m1, emit_int_ty(e, blk, 1, ty, loc), b};
  const MirValue r_args[2] = {a, emit(e, blk, MOP_Select, d_args, 3, mir_imm_none(), ty, loc)};
  const MirValue r = emit(e, blk, MOP_SRem, r_args, 2, mir_imm_none(), ty, loc);
  MirValue *res_args = mir_args_copy(e->module, (MirValue[3]){is_m1, emit_int_ty(e, blk, 0, ty, loc), r}, 3);
  if (dst_res == MIR_NONE) dst_res = mir_new_value(e->func, ty);
  mir_inst_list_push(&blk->insts, mir_inst(MOP_Select, mir_imm_none(), dst_res, loc, res_args, 3)); return dst_res;
}

static void expand_srem(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc; const MirValue a = inst->args[0], b = inst->args[1]; const MirTy ty = mir_value_ty(e->func, inst->res);
  const MirValue nz = emit_cmp(e, cur, MOP_ICmp, MCC_NE, b, emit_int_ty(e, cur, 0, ty, loc), loc);
  const uint32_t post = post_fn(e, &e->post_rem_zero, "msrt_post_rem_zero", NULL, 0);
  const MirInst *site = site_of(e, inst); cur->term_loc = loc;
  if (site != NULL) {
    const MirBlock good_at = e->next++, join_at = e->next++, to_bad = push_exit_bad(e, inst, join_at, post, NULL, 0);
    cur->term = (MirTerm){.kind = MT_CONDBR, .value = nz, .a = {.block = good_at}, .b = {.block = to_bad}};
    mir_block_list_push(&e->out, *cur); MirBlockData good = mir_block_empty();
    finish_exit_good(e, &good, emit_srem_body(e, &good, a, b, ty, MIR_NONE, loc), join_at, loc);
    *cur = make_exit_join(e, inst, site); return;
  }
  guard(e, cur, nz, fault_block(e, post, NULL, 0, loc)); (void)emit_srem_body(e, cur, a, b, ty, inst->res, loc);
}

static MirValue emit_div_ovf_cond(Expander *e, MirBlockData *blk, MirValue a, MirValue b, MirTy ty, int64_t min_val, MirLoc loc) {
  const MirValue and_args[2] = {emit_cmp(e, blk, MOP_ICmp, MCC_EQ, b, emit_int_ty(e, blk, -1, ty, loc), loc),
                                emit_cmp(e, blk, MOP_ICmp, MCC_EQ, a, emit_int_ty(e, blk, min_val, ty, loc), loc)};
  return emit(e, blk, MOP_And, and_args, 2, mir_imm_none(), MIR_BOOL, loc);
}

static void emit_div_ovf_call(Expander *e, MirBlockData *blk, uint32_t post_o, bool sized_signed, MirTy ty, MirValue a, MirValue b, MirLoc loc) {
  if (sized_signed) { (void)emit(e, blk, MOP_Call, NULL, 0, mir_imm_ext(post_o), MIR_VOID, loc); return; }
  const MirValue args[2] = {ty == MIR_INT ? a : emit(e, blk, MOP_Conv, &a, 1, mir_imm_none(), MIR_INT, loc),
                            ty == MIR_INT ? b : emit(e, blk, MOP_Conv, &b, 1, mir_imm_none(), MIR_INT, loc)};
  (void)emit(e, blk, MOP_Call, args, 2, mir_imm_ext(post_o), MIR_VOID, loc);
}

static void expand_sdiv(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc; const MirValue a = inst->args[0], b = inst->args[1]; const MirTy ty = mir_value_ty(e->func, inst->res);
  int64_t lo = 0, hi = 0; const bool sized_signed = mir_sized_result_range(e->module, e->func, inst, &lo, &hi) && lo < 0;
  const int64_t min_val = sized_signed ? lo : INT64_MIN; const MirTy ints[2] = {MIR_INT, MIR_INT};
  const uint32_t post_z = post_fn(e, &e->post_div_zero, "msrt_post_div_zero", NULL, 0);
  const uint32_t post_o = sized_signed ? post_fn(e, &e->post_int_range, "msrt_post_int_range", NULL, 0) : post_fn(e, &e->post_div_ovf, "msrt_post_div_overflow", ints, 2);
  const MirValue nz = emit_cmp(e, cur, MOP_ICmp, MCC_NE, b, emit_int_ty(e, cur, 0, ty, loc), loc);
  const MirInst sdiv_inst = mir_inst(MOP_SDiv, mir_imm_none(), inst->res, loc, mir_args_copy(e->module, inst->args, 2), 2);
  const MirInst *site = site_of(e, inst); cur->term_loc = loc;
  if (site != NULL) {
    const MirBlock check_ovf = e->next, good_at = e->next + 1, join_at = e->next + 2; e->next += 3;
    cur->term = (MirTerm){.kind = MT_CONDBR, .value = nz, .a = {.block = check_ovf}, .b = {.block = push_exit_bad(e, inst, join_at, post_z, NULL, 0)}};
    mir_block_list_push(&e->out, *cur); MirBlockData chk = mir_block_empty(); chk.term_loc = loc;
    const MirValue ovf = emit_div_ovf_cond(e, &chk, a, b, ty, min_val, loc);
    MirBlock bad_o;
    if (sized_signed) bad_o = push_exit_bad(e, inst, join_at, post_o, NULL, 0);
    else if (ty == MIR_INT) bad_o = push_exit_bad(e, inst, join_at, post_o, inst->args, 2);
    else { MirBlockData ob = mir_block_empty(); emit_div_ovf_call(e, &ob, post_o, false, ty, a, b, loc); bad_o = push_exit_bad_block(e, inst, join_at, ob); }
    chk.term = (MirTerm){.kind = MT_CONDBR, .value = ovf, .a = {.block = bad_o}, .b = {.block = good_at}};
    mir_block_list_push(&e->out, chk); push_exit_good(e, inst, sdiv_inst, join_at); *cur = make_exit_join(e, inst, site); return;
  }
  guard(e, cur, nz, fault_block(e, post_z, NULL, 0, loc));
  const MirValue ovf = emit_div_ovf_cond(e, cur, a, b, ty, min_val, loc), ok_ovf = emit(e, cur, MOP_Not, &ovf, 1, mir_imm_none(), MIR_BOOL, loc);
  MirBlockData ovf_fault = mir_block_empty(); emit_div_ovf_call(e, &ovf_fault, post_o, sized_signed, ty, a, b, loc);
  ovf_fault.term = (MirTerm){.kind = MT_FAULT, .value = MIR_NONE, .fault = MF_POSTED}; ovf_fault.term_loc = loc; cur->term_loc = loc;
  guard(e, cur, ok_ovf, ovf_fault); mir_inst_list_push(&cur->insts, sdiv_inst);
}

static MirValue emit_full_check(Expander *e, MirBlockData *cur, MirValue list, MirValue *cap_out, MirLoc loc) {
  const MirValue len = emit(e, cur, MOP_Leaf, &list, 1, mir_imm_kind(MWD_LEN), MIR_INT, loc);
  *cap_out = emit(e, cur, MOP_Leaf, &list, 1, mir_imm_kind(MWD_CAP), MIR_INT, loc);
  return emit_cmp(e, cur, MOP_ICmp, MCC_EQ, len, *cap_out, loc);
}
static MirValue emit_grow_list(Expander *e, MirBlockData *blk, MirValue list, MirValue cap, MirTy ty, MirLoc loc) {
  const MirValue empty = emit_cmp(e, blk, MOP_ICmp, MCC_EQ, cap, emit_int(e, blk, 0, loc), loc);
  const MirValue grow_args[2] = {list, emit_select(e, blk, empty, emit_int(e, blk, 4, loc), emit_shift(e, blk, MSH_SHL, cap, emit_int(e, blk, 1, loc), loc), loc)};
  return emit(e, blk, MOP_ListGrow, grow_args, 2, mir_imm_none(), ty, loc);
}

static void expand_push(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc; const MirValue list = inst->args[0]; const MirTy ty = mir_value_ty(e->func, list); MirValue cap = MIR_NONE;
  const MirValue full = emit_full_check(e, cur, list, &cap, loc); const MirBlock grow = e->next, ready = e->next + 1; e->next += 2;
  cur->term = (MirTerm){.kind = MT_CONDBR, .value = full, .a = {.block = grow}, .b = {.block = ready, .args = mir_args_copy(e->module, &list, 1), .nargs = 1}};
  mir_block_list_push(&e->out, *cur);
  MirBlockData block = mir_block_empty(); block.cold = true; block.term_loc = loc;
  const MirValue grown = emit_grow_list(e, &block, list, cap, ty, loc);
  block.term = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = {.block = ready, .args = mir_args_copy(e->module, &grown, 1), .nargs = 1}};
  mir_block_list_push(&e->out, block);
  const MirValue param = mir_new_value(e->func, ty), push_args[2] = {param, inst->args[1]};
  MirBlockData next = mir_block_empty(); mir_block_param_list_push(&next.params, (MirBlockParam){param, MM_MOVE});
  (void)mir_block_emit(e->module, e->func, &next, MOP_ListPushU, push_args, 2, mir_imm_none(), MIR_NONE, loc);
  next.insts.ptr[next.insts.len - 1].res = inst->res; *cur = next;
}

static bool push_put(Expander *e, const MirBlockData *block, size_t index) {
  const MirInst *push = &block->insts.ptr[index];
  if (push->op != MOP_ListPush || index + 1 >= block->insts.len) return false;
  const MirInst *put = &block->insts.ptr[index + 1], *take = index > 0 ? &block->insts.ptr[index - 1] : NULL;
  if (put->op != MOP_Put || put->nargs != 2 || put->args[1] != push->res || take == NULL || take->op != MOP_Take || take->res != push->args[0] || take->args[0] != put->args[0]) return false;
  if (e->uses == NULL) e->uses = mir_use_counts(&e->scratch, e->func);
  return e->uses[push->res] == 1 && e->uses[take->res] == 1;
}

static void expand_push_put(Expander *e, const MirInst *inst, const MirInst *put, MirBlockData *cur) {
  const MirLoc loc = inst->loc; const MirValue list = inst->args[0]; const MirTy ty = mir_value_ty(e->func, list); MirValue cap = MIR_NONE;
  const MirValue full = emit_full_check(e, cur, list, &cap, loc); const MirBlock grow = e->next, room = e->next + 1, after = e->next + 2; e->next += 3;
  cur->term = (MirTerm){.kind = MT_CONDBR, .value = full, .a = {.block = grow}, .b = {.block = room}}; mir_block_list_push(&e->out, *cur);
  for (int is_slow = 1; is_slow >= 0; is_slow--) {
    MirBlockData b = mir_block_empty(); b.cold = is_slow != 0; b.term_loc = loc;
    const MirValue base = is_slow ? emit_grow_list(e, &b, list, cap, ty, loc) : list, push_args[2] = {base, inst->args[1]};
    const MirValue stored[2] = {put->args[0], emit(e, &b, MOP_ListPushU, push_args, 2, mir_imm_none(), ty, loc)};
    (void)emit(e, &b, MOP_Put, stored, 2, is_slow ? put->imm : mir_imm_int(MIR_LIST_LEN_LEAF), MIR_NONE, put->loc);
    b.term = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = {.block = after}}; mir_block_list_push(&e->out, b);
  }
  *cur = mir_block_empty();
}

static uint32_t primitive(Expander *e, uint32_t *c, const char *n, const MirTy *p, uint32_t k, MirTy r) { return mir_pass_extern(e->module, c, n, p, k, r, false, true, MR_NONE); }
static MirValue emit_call(Expander *e, MirBlockData *c, uint32_t ext, const MirValue *a, uint32_t k, MirTy r, MirLoc l) { return emit(e, c, MOP_Call, a, k, mir_imm_ext(ext), r, l); }
static MirValue emit_slot(Expander *e, MirBlockData *c, MirTy ty, MirLoc l) { return emit(e, c, MOP_Slot, NULL, 0, mir_imm_ty(ty), MIR_PTR, l); }

static void expand_join(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc; const bool grow = e->module->externs.ptr[inst->imm.a].role == MR_STRING_JOIN_GROW; const uint32_t first = grow ? 1 : 0;
  const MirTy int_params[2] = {MIR_INT, MIR_PTR}, uint_params[2] = {MIR_UINT64, MIR_PTR};
  const uint32_t format = primitive(e, &e->join_format, "msrt_int_format", int_params, 2, MIR_INT);
  const uint32_t uformat = primitive(e, &e->join_uformat, "msrt_uint_format", uint_params, 2, MIR_INT);
  MirValue *lens = MS_ARENA_NEW_ARRAY(&e->scratch, MirValue, inst->nargs), *data = MS_ARENA_NEW_ARRAY(&e->scratch, MirValue, inst->nargs), frame = MIR_NONE, total = MIR_NONE;
  if (grow) { frame = emit_slot(e, cur, MIR_BYTES, loc); const MirValue st[2] = {frame, inst->args[0]}; (void)emit(e, cur, MOP_Put, st, 2, mir_imm_none(), MIR_NONE, loc); }
  for (uint32_t at = first; at < inst->nargs; at++) {
    const MirValue piece = inst->args[at]; const MirTy pty = mir_value_ty(e->func, piece);
    if (pty == MIR_INT || pty == MIR_UINT64) { data[at] = emit_slot(e, cur, MIR_BYTES, loc); const MirValue wr[2] = {piece, data[at]}; lens[at] = emit_call(e, cur, pty == MIR_INT ? format : uformat, wr, 2, MIR_INT, loc); }
    else { lens[at] = emit(e, cur, MOP_StrBytes, &piece, 1, mir_imm_none(), MIR_INT, loc); data[at] = emit(e, cur, MOP_StrData, &piece, 1, mir_imm_none(), MIR_PTR, loc); }
    total = total == MIR_NONE ? lens[at] : emit_pure2(e, cur, MOP_IAdd, total, lens[at], loc);
  }
  MirValue text = frame, cursor = MIR_NONE;
  if (grow) { const MirTy ps[2] = {MIR_PTR, MIR_INT}; const MirValue as[2] = {frame, total}; cursor = emit_call(e, cur, primitive(e, &e->join_extend, "msrt_string_extend", ps, 2, MIR_PTR), as, 2, MIR_PTR, loc); }
  else { const MirTy ps[2] = {MIR_INT, MIR_PTR}; text = emit_slot(e, cur, MIR_STR, loc); const MirValue as[2] = {total, text}; cursor = emit_call(e, cur, primitive(e, &e->join_open, "msrt_string_open", ps, 2, MIR_PTR), as, 2, MIR_PTR, loc); }
  for (uint32_t at = first; at < inst->nargs; at++) {
    const MirValue cp[3] = {cursor, data[at], lens[at]}; (void)emit(e, cur, MOP_MemCopy, cp, 3, mir_imm_none(), MIR_NONE, loc);
    if (at + 1 < inst->nargs) { const MirValue st[2] = {cursor, lens[at]}; cursor = emit(e, cur, MOP_PtrAdd, st, 2, mir_imm_none(), MIR_PTR, loc); }
  }
  if (grow) { const MirTy p1 = MIR_PTR; (void)emit_call(e, cur, primitive(e, &e->join_close, "msrt_string_close", &p1, 1, MIR_VOID), &frame, 1, MIR_VOID, loc); }
  mir_inst_list_push(&cur->insts, mir_inst(MOP_Take, mir_imm_ty(MIR_STR), inst->res, loc, mir_args_copy(e->module, &text, 1), 1));
}

static void expand_func(Expander *e) {
  MirBlockList old = e->func->blocks; uint32_t *start = MS_ARENA_NEW_ARRAY(&e->scratch, uint32_t, old.len), total = 0;
  for (size_t i = 0; i < old.len; i++) {
    start[i] = total; index_block_sites(e, &old.ptr[i]); uint32_t count = 0;
    for (size_t k = 0; k < old.ptr[i].insts.len; k++) {
      const MirInst *inst = &old.ptr[i].insts.ptr[k];
      const uint32_t more = continuations(mir_key(inst), e->checks) + (push_put(e, &old.ptr[i], k) ? 1 : 0);
      count += ((mir_key(inst) == MOP_SDivChk || more == 1) && site_of(e, inst) != NULL) ? (more + 1u) : more;
    }
    clear_block_sites(e, &old.ptr[i]); total += 1 + count;
  }
  e->fault_base = total; mir_block_list_reserve(&e->out, total);
  for (size_t i = 0; i < old.len; i++) {
    e->next = start[i] + 1; MirBlockData cur = mir_block_empty(); cur.params = old.ptr[i].params; index_block_sites(e, &old.ptr[i]);
    for (size_t ii = 0; ii < old.ptr[i].insts.len; ii++) {
      const MirInst *inst = &old.ptr[i].insts.ptr[ii];
      if (inst->op == MOP_FaultSite) {
        bool joined = false; for (size_t k = 0; k < e->joined.len && !joined; k++) joined = e->joined.ptr[k] == inst->res;
        if (joined) continue;
      }
      if (push_put(e, &old.ptr[i], ii)) { expand_push_put(e, inst, &old.ptr[i].insts.ptr[ii + 1], &cur); ii++; }
      else if (is_join(e->module, inst)) expand_join(e, inst, &cur);
      else if (inst->op == MOP_ListPush) expand_push(e, inst, &cur);
      else if (inst->op == MOP_BoundsChk) expand_bounds(e, inst, &cur);
      else if (inst->op == MOP_NarrowChk) expand_narrow(e, inst, &cur);
      else if (mir_key(inst) == MOP_SDivChk) expand_sdiv(e, inst, &cur);
      else if (mir_key(inst) == MOP_SRemChk) expand_srem(e, inst, &cur);
      else mir_inst_list_push(&cur.insts, *inst);
    }
    clear_block_sites(e, &old.ptr[i]); cur.term_loc = old.ptr[i].term_loc; cur.cold = old.ptr[i].cold; cur.term = old.ptr[i].term;
    if (cur.term.kind == MT_SWITCH) {
      MirCase *cases = MS_ARENA_NEW_ARRAY(&e->module->arena, MirCase, cur.term.ncases);
      if (cur.term.ncases > 0) __builtin_memcpy(cases, cur.term.cases, sizeof *cases * cur.term.ncases);
      cur.term.cases = cases;
    }
    for (uint32_t t = 0; t < mir_term_ntargets(&cur.term); t++) mir_term_target(&cur.term, t)->block = start[mir_term_target(&cur.term, t)->block];
    mir_block_list_push(&e->out, cur); mir_inst_list_free(&old.ptr[i].insts);
  }
  for (size_t i = 0; i < e->faults.len; i++) mir_block_list_push(&e->out, e->faults.ptr[i]);
  mir_block_list_free(&old); mir_block_list_free(&e->faults); e->func->blocks = e->out;
}

static void wrap_sized_result(MirModule *module, MirFunc *func, MirBlockData *block, uint32_t at, int64_t lo, int64_t hi) {
  MirInst *inst = &block->insts.ptr[at]; const MirValue res = inst->res; const MirTy ty = func->values.ptr[res]; const MirLoc loc = inst->loc;
  const MirValue wide = mir_new_value(func, ty), operand = mir_new_value(func, ty); inst->res = wide;
  MirInst steps[3]; uint32_t n = 0;
  if (lo == 0) {
    steps[n++] = mir_inst(MOP_Const, mir_imm_int(hi), operand, loc, mir_args_copy(module, NULL, 0), 0);
    steps[n++] = mir_inst(MOP_And, mir_imm_none(), res, loc, mir_args_copy(module, (MirValue[2]){wide, operand}, 2), 2);
  } else {
    const int64_t bits = hi == INT8_MAX ? 8 : hi == INT16_MAX ? 16 : 32; const MirValue up = mir_new_value(func, ty);
    steps[n++] = mir_inst(MOP_Const, mir_imm_int(64 - bits), operand, loc, mir_args_copy(module, NULL, 0), 0);
    steps[n++] = mir_inst(MOP_Shift, mir_imm_kind(MSH_SHL), up, loc, mir_args_copy(module, (MirValue[2]){wide, operand}, 2), 2);
    steps[n++] = mir_inst(MOP_Shift, mir_imm_kind(MSH_SSHR), res, loc, mir_args_copy(module, (MirValue[2]){up, operand}, 2), 2);
  }
  for (uint32_t k = 0; k < n; k++) mir_block_insert(block, at + 1 + k, &steps[k]);
}

bool mir_expand(MirModule *module, bool checks) {
  bool changed = false;
  if (!checks) {
    static const MirOp chk_to_wrap[][2] = {{MOP_IAddChk, MOP_IAdd}, {MOP_UAddChk, MOP_IAdd}, {MOP_ISubChk, MOP_ISub}, {MOP_USubChk, MOP_ISub}, {MOP_IMulChk, MOP_IMul}, {MOP_UMulChk, MOP_IMul}};
    for (size_t fi = 0; fi < module->funcs.len; fi++)
      for (size_t bi = 0; bi < module->funcs.ptr[fi].blocks.len; bi++) {
        MirBlockData *block = &module->funcs.ptr[fi].blocks.ptr[bi];
        for (size_t ii = 0; ii < block->insts.len; ii++)
          for (size_t k = 0; k < MS_COUNT_OF(chk_to_wrap); k++) {
            MirInst *inst = &block->insts.ptr[ii]; if (mir_key(inst) != chk_to_wrap[k][0]) continue;
            int64_t lo = 0, hi = 0; const bool sized = mir_sized_result_range(module, &module->funcs.ptr[fi], inst, &lo, &hi);
            mir_set_op(inst, chk_to_wrap[k][1], inst->imm);
            if (sized) wrap_sized_result(module, &module->funcs.ptr[fi], block, (uint32_t)ii, lo, hi);
            break;
          }
      }
  }
  for (size_t i = 0; i < module->funcs.len; i++) {
    const MirFunc *func = &module->funcs.ptr[i]; bool needs = false;
    for (size_t bi = 0; bi < func->blocks.len && !needs; bi++)
      for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len && !needs; ii++) needs = expands(module, &func->blocks.ptr[bi].insts.ptr[ii]);
    if (!needs) continue;
    Expander e = {.module = module, .func = &module->funcs.ptr[i], .checks = checks, .join_open = MIR_NONE, .join_extend = MIR_NONE, .join_close = MIR_NONE,
                  .join_format = MIR_NONE, .join_uformat = MIR_NONE, .post_index = MIR_NONE, .post_div_zero = MIR_NONE, .post_div_ovf = MIR_NONE,
                  .post_rem_zero = MIR_NONE, .post_int_range = MIR_NONE, .scratch = ms_arena_new()};
    expand_func(&e); mir_idlist_free(&e.joined); ms_arena_free(&e.scratch); changed = true;
  }
  return changed;
}

/* ---- ownership shorthands ---- */

static bool owned_expands(MirOp op) { return op == MOP_AltUnbox || op == MOP_Release; }

static void release_alt_fields(MirModule *module, MirLayouts *layouts, MirFunc *func, MirBlockData *out, MirLoc loc, MirValue value, uint32_t alt, uint32_t case_index, uint32_t skip) {
  const MirCaseDef *def = &module->alts.ptr[alt].cases[case_index];
  for (uint32_t f = 0; f < def->nfields; f++) {
    const MirTy ty = def->fields[f].ty; if ((f < 32 && ((skip >> f) & 1) != 0) || !mir_needs_drop(module, ty)) continue;
    const MirValue got = mir_block_emit(module, func, out, MOP_AltGet, &value, 1, (MirImm){.tag = MI_ALTFIELD, .a = alt, .b = case_index, .c = f}, ty, loc);
    (void)mir_block_emit(module, func, out, MOP_Drop, &got, 1, mir_imm_none(), MIR_NONE, loc);
  }
  if (mir_layouts_alt_boxed(layouts, alt) && def->nfields > 0) (void)mir_block_emit(module, func, out, MOP_Free, &value, 1, mir_imm_none(), MIR_NONE, loc);
}

bool mir_expand_owned(MirModule *module) {
  MirLayouts layouts; bool initialized = false;
  for (size_t fi = 0; fi < module->funcs.len; fi++) {
    MirFunc *func = &module->funcs.ptr[fi]; bool has = false;
    for (size_t bi = 0; bi < func->blocks.len && !has; bi++)
      for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len && !has; ii++) has = owned_expands((MirOp)func->blocks.ptr[bi].insts.ptr[ii].op);
    if (!has) continue;
    if (!initialized) { mir_layouts_init(&layouts, module); initialized = true; }
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      MirBlockData *block = &func->blocks.ptr[bi], rebuilt = {0};
      for (size_t ii = 0; ii < block->insts.len; ii++) {
        const MirInst *inst = &block->insts.ptr[ii];
        if (!owned_expands((MirOp)inst->op)) { mir_inst_list_push(&rebuilt.insts, *inst); continue; }
        const MirLoc loc = inst->loc; const MirValue value = inst->args[0];
        if (inst->op == MOP_AltUnbox) {
          (void)mir_block_emit(module, func, &rebuilt, MOP_AltGet, &value, 1, inst->imm, MIR_NONE, loc);
          rebuilt.insts.ptr[rebuilt.insts.len - 1].res = inst->res;
          release_alt_fields(module, &layouts, func, &rebuilt, loc, value, inst->imm.a, inst->imm.b, inst->imm.c < 32 ? 1u << inst->imm.c : 0);
        } else if (mir_release_alt(inst)) release_alt_fields(module, &layouts, func, &rebuilt, loc, value, inst->imm.a, inst->imm.b, inst->imm.c);
        else {
          const uint32_t type = inst->imm.a; const MirTypeDef *def = &module->type_defs.ptr[type];
          for (uint32_t f = 0; f < def->nfields; f++) {
            const MirTy ty = def->fields[f].ty; const MirImm imm = {.tag = MI_FIELD, .a = type, .b = f};
            const bool drop_f = !mir_type_mask_has(module, &inst->imm, f) && !def->fields[f].borrowed;
            if (drop_f && mir_needs_drop(module, ty)) {
              const MirValue got = mir_block_emit(module, func, &rebuilt, MOP_TypeGet, &value, 1, imm, ty, loc);
              (void)mir_block_emit(module, func, &rebuilt, MOP_Drop, &got, 1, mir_imm_none(), MIR_NONE, loc);
            }
            if (drop_f && mir_ty_data(module, ty)->kind == MK_ARRAY) {
              const MirValue held = mir_block_emit(module, func, &rebuilt, MOP_TypeGet, &value, 1, imm, ty, loc);
              (void)mir_block_emit(module, func, &rebuilt, MOP_Free, &held, 1, mir_imm_none(), MIR_NONE, loc);
            }
            if (def->indirect && mir_type_field_boxed(&layouts, ty)) (void)mir_block_emit(module, func, &rebuilt, MOP_Free, &value, 1, imm, MIR_NONE, loc);
          }
          if (def->indirect) (void)mir_block_emit(module, func, &rebuilt, MOP_Free, &value, 1, mir_imm_none(), MIR_NONE, loc);
        }
      }
      mir_block_set_insts(block, &rebuilt.insts);
    }
  }
  if (initialized) mir_layouts_free(&layouts);
  return initialized;
}

/* ---- stack-depth guards and slot liveness ---- */

typedef struct DpRuntime { uint32_t alloc, free, grow; } DpRuntime;
typedef struct DpCells { int64_t *params, result, size; } DpCells;

static DpCells dp_cells(MirModule *m, MirLayouts *lay, const MirFunc *f) {
  DpCells c = {.params = MS_ARENA_NEW_ARRAY(&m->arena, int64_t, f->nparams ? f->nparams : 1)};
  int64_t off = 0;
  for (uint32_t i = 0; i <= f->nparams; i++) {
    const MirMemLayout mem = mir_type_mem(lay, i < f->nparams ? f->params[i].ty : f->ret);
    off = (off + mem.align - 1) / mem.align * mem.align;
    if (i < f->nparams) c.params[i] = off; else c.result = off;
    off += mem.size;
  }
  c.size = (off + 7) / 8 * 8; return c;
}

static uint32_t dp_shim(MirModule *m, uint32_t fi, const DpCells *cells) {
  const MirFunc *f = &m->funcs.ptr[fi]; const MirParam ptr = {MIR_PTR, MM_BORROW};
  MirFunc shim; mir_func_init(m, &shim, mir_name_suffixed(m, f->name, ms_span_of_text(".grow")), &ptr, 1, MIR_VOID); shim.loc = f->loc;
  MirEmit e = {m, &shim, &shim.blocks.ptr[0].insts, MIR_LOC_NONE};
  const MirValue block = shim.blocks.ptr[0].params.ptr[0].value;
  MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, f->nparams ? f->nparams : 1);
  for (uint32_t i = 0; i < f->nparams; i++)
    args[i] = me_op1(&e, f->params[i].mode == MM_BORROW ? MOP_Load : MOP_Take, me_ptr_add(&e, block, cells->params[i]), mir_imm_ty(f->params[i].ty), f->params[i].ty);
  const MirValue result = me_op(&e, MOP_Call, args, f->nparams, mir_imm_func(fi), f->ret);
  if (f->ret != MIR_VOID) (void)me_op2(&e, f->ret_borrowed ? MOP_Store : MOP_Put, me_ptr_add(&e, block, cells->result), result, mir_imm_none(), MIR_NONE);
  shim.blocks.ptr[0].term = (MirTerm){.kind = MT_RET, .value = me_op(&e, MOP_Const, NULL, 0, mir_imm_none(), MIR_VOID)};
  shim.blocks.ptr[0].term_loc = MIR_LOC_NONE; return mir_add_func(m, &shim);
}

static void dp_grow_path(MirModule *m, MirFunc *f, const DpRuntime *rt, uint32_t shim_id, const DpCells *cells,
                         const MirBlockParam *entry_params, MirBlock grow) {
  const bool ret_borrowed = f->ret_borrowed; const MirTy ret = f->ret; const uint32_t nparams = f->nparams;
  MirEmit e = {m, f, &f->blocks.ptr[grow].insts, MIR_LOC_NONE};
  const MirValue size = me_int(&e, cells->size > 8 ? cells->size : 8), blk = me_call_ext(&e, rt->alloc, &size, 1, MIR_PTR);
  for (uint32_t i = 0; i < nparams; i++)
    (void)me_op2(&e, f->params[i].mode == MM_BORROW ? MOP_Store : MOP_Put, me_ptr_add(&e, blk, cells->params[i]), entry_params[i].value, mir_imm_none(), MIR_NONE);
  const MirValue call[2] = {me_op(&e, MOP_FuncAddr, NULL, 0, mir_imm_func(shim_id), MIR_PTR), blk};
  (void)me_call_ext(&e, rt->grow, call, 2, MIR_VOID);
  const MirValue out = ret == MIR_VOID ? me_op(&e, MOP_Const, NULL, 0, mir_imm_none(), MIR_VOID)
                                       : me_op1(&e, ret_borrowed ? MOP_Load : MOP_Take, me_ptr_add(&e, blk, cells->result), mir_imm_ty(ret), ret);
  (void)me_call_ext(&e, rt->free, &blk, 1, MIR_VOID);
  f->blocks.ptr[grow].term = (MirTerm){.kind = MT_RET, .value = out}; f->blocks.ptr[grow].term_loc = MIR_LOC_NONE;
}

static bool dp_insert_enter(MirFunc *func) {
  MirBlockData *entry = &func->blocks.ptr[0];
  if (entry->insts.len > 0 && entry->insts.ptr[0].op == MOP_DepthEnter) return false;
  const MirInst enter = mir_inst(MOP_DepthEnter, mir_imm_none(), MIR_NONE, MIR_LOC_NONE, NULL, 0);
  mir_block_insert(entry, 0, &enter); return true;
}

#define DP_LARGE_FRAME 8192
#define DP_STUB_FRAME 16384

static int64_t dp_by_address(MirLayouts *lay, MirTy ty) { const uint32_t sz = mir_type_mem(lay, ty).size; return sz > 16 ? (int64_t)sz : 0; }

static int64_t dp_frame_bound(MirLayouts *lay, const MirFunc *f) {
  int64_t bytes = 8 * (int64_t)f->values.len;
  for (size_t b = 0; b < f->blocks.len; b++)
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      if (inst->op == MOP_Slot) bytes += inst->imm.tag == MI_INT ? inst->imm.i : (int64_t)mir_type_mem(lay, inst->imm.a).size;
      else if (mir_op_is_call((MirOp)inst->op)) {
        for (uint32_t a = 0; a < inst->nargs; a++) bytes += dp_by_address(lay, mir_value_ty(f, inst->args[a]));
        bytes += inst->res != MIR_NONE ? dp_by_address(lay, mir_value_ty(f, inst->res)) : 0;
      }
    }
  return bytes;
}

static void dp_attach_check(MirModule *m, MirFunc *f, int64_t bound, MirLoc loc, MirBlock grow, MirBlock cont,
                            const DpRuntime *rt, uint32_t shim_id, const DpCells *cells, const MirBlockParam *params) {
  MirEmit e = {m, f, &f->blocks.ptr[0].insts, loc};
  const MirValue low = me_op(&e, MOP_StackNear, NULL, 0, mir_imm_int(bound), MIR_BOOL);
  f->blocks.ptr[0].term = (MirTerm){.kind = MT_CONDBR, .value = low, .a = {.block = grow}, .b = {.block = cont}};
  f->blocks.ptr[0].term_loc = MIR_LOC_NONE; f->blocks.ptr[grow].cold = true;
  dp_grow_path(m, f, rt, shim_id, cells, params, grow);
}

static void dp_expand(MirModule *m, uint32_t fi, int64_t bound, const DpRuntime *rt, uint32_t shim_id, const DpCells *cells) {
  MirFunc *f = &m->funcs.ptr[fi]; MirBlockData entry = f->blocks.ptr[0]; f->blocks.ptr[0] = mir_block_empty();
  const MirBlock grow = mir_new_block(f), cont = mir_new_block(f); MirBlockData *cb = &f->blocks.ptr[cont];
  MirLoc entry_loc = MIR_LOC_NONE;
  for (uint32_t i = 1; i < entry.insts.len; i++) {
    if (mir_loc_none(entry_loc) && !mir_loc_none(entry.insts.ptr[i].loc) && entry.insts.ptr[i].loc.line != 0) entry_loc = entry.insts.ptr[i].loc;
    mir_inst_list_push(&cb->insts, entry.insts.ptr[i]);
  }
  cb->term = entry.term; cb->term_loc = entry.term_loc; mir_inst_list_free(&entry.insts);
  f->blocks.ptr[0].params = entry.params;
  dp_attach_check(m, f, bound, entry_loc, grow, cont, rt, shim_id, cells, entry.params.ptr);
}

static void dp_split(MirModule *m, uint32_t fi, int64_t bound, const DpRuntime *rt, uint32_t shim_id, const DpCells *cells) {
  MirFunc body = m->funcs.ptr[fi]; MirInstList *insts = &body.blocks.ptr[0].insts;
  for (uint32_t i = 1; i < insts->len; i++) insts->ptr[i - 1] = insts->ptr[i];
  insts->len--;
  body.name = mir_name_suffixed(m, body.name, ms_span_of_text(".body")); body.linkage = ML_INTERNAL; body.inline_hint = MINL_NEVER;
  const uint32_t body_id = mir_add_func(m, &body);
  MirFunc *f = &m->funcs.ptr[fi]; MirFunc fresh; mir_func_init(m, &fresh, f->name, f->params, f->nparams, f->ret);
  f->blocks = fresh.blocks; f->values = fresh.values; f->names = fresh.names; f->scopes = fresh.scopes;
  f->has_slot_result = f->has_close_exit = f->has_slot_close = f->raw_scratch = false;
  const MirBlock grow = mir_new_block(f), run = mir_new_block(f); const MirBlockParam *params = f->blocks.ptr[0].params.ptr;
  dp_attach_check(m, f, bound, MIR_LOC_NONE, grow, run, rt, shim_id, cells, params);
  MirEmit e = {m, f, &f->blocks.ptr[run].insts, MIR_LOC_NONE};
  MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, f->nparams ? f->nparams : 1);
  for (uint32_t i = 0; i < f->nparams; i++) args[i] = params[i].value;
  MirValue result = me_op(&e, MOP_Call, args, f->nparams, mir_imm_func(body_id), f->ret);
  if (f->ret == MIR_VOID) result = me_op(&e, MOP_Const, NULL, 0, mir_imm_none(), MIR_VOID);
  f->blocks.ptr[run].term = (MirTerm){.kind = MT_RET, .value = result}; f->blocks.ptr[run].term_loc = MIR_LOC_NONE;
}

bool mir_depth_lower(MirModule *m) {
  MirLayouts lay; mir_layouts_init(&lay, m); MsArena scratch = ms_arena_new();
  uint32_t ntodo = 0, *todo = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, m->funcs.len ? m->funcs.len : 1);
  int64_t *bounds = MS_ARENA_NEW_ARRAY(&scratch, int64_t, m->funcs.len ? m->funcs.len : 1);
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    const int64_t bound = f->blocks.len > 0 ? dp_frame_bound(&lay, f) : 0;
    if (f->blocks.len > 0 && bound > DP_LARGE_FRAME) (void)dp_insert_enter(f);
    if (f->blocks.len > 0 && f->blocks.ptr[0].insts.len > 0 && f->blocks.ptr[0].insts.ptr[0].op == MOP_DepthEnter) { todo[ntodo] = fi; bounds[ntodo++] = bound; }
  }
  if (ntodo == 0) { ms_arena_free(&scratch); mir_layouts_free(&lay); return false; }
  const MirTy int_param = MIR_INT, ptr_param = MIR_PTR, two_ptrs[2] = {MIR_PTR, MIR_PTR};
  const DpRuntime rt = {
      .alloc = mir_pass_extern(m, NULL, "msrt_alloc", &int_param, 1, MIR_PTR, true, false, MR_NONE),
      .free = mir_pass_extern(m, NULL, "msrt_free", &ptr_param, 1, MIR_VOID, false, false, MR_NONE),
      .grow = mir_pass_extern(m, NULL, "msrt_task_grow", two_ptrs, 2, MIR_VOID, false, false, MR_NONE),
  };
  for (uint32_t k = 0; k < ntodo; k++) {
    const DpCells cells = dp_cells(m, &lay, &m->funcs.ptr[todo[k]]); const uint32_t shim_id = dp_shim(m, todo[k], &cells);
    if (m->funcs.ptr[todo[k]].kind == MFK_NORMAL && bounds[k] > DP_STUB_FRAME) dp_split(m, todo[k], bounds[k], &rt, shim_id, &cells);
    else dp_expand(m, todo[k], bounds[k], &rt, shim_id, &cells);
  }
  ms_arena_free(&scratch); mir_layouts_free(&lay); return true;
}

bool mir_depth_mark(MirModule *m) {
  if (m->funcs.len == 0) return false;
  MsArena scratch = ms_arena_new(); bool *checked = mir_depth_breakers(&scratch, m), changed = false;
  for (size_t k = 0; k < m->desc_glue.len; k++) { checked[m->desc_glue.ptr[k].eq] = true; checked[m->desc_glue.ptr[k].hash] = true; }
  for (uint32_t f = 0; f < m->funcs.len; f++) if (m->funcs.ptr[f].blocks.len > 0 && checked[f]) changed = dp_insert_enter(&m->funcs.ptr[f]) || changed;
  ms_arena_free(&scratch); return changed;
}
