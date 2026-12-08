/* compiler/mir/mir_expand.c: safety checks, list growth, and ownership shorthands as explicit MIR, so the back ends only lower.
 *
 * Run once after `unwind`, on the module a back end is about to compile. A checked list access becomes a
 * compare of the index against the length (one unsigned comparison: a negative index is out of range), a branch to
 * a block that reports the fault, and the unchecked access (`list.get.u`, `list.set.u`, and
 * `list.addr.u`). `list.push` becomes a test for a full list, growth to the next capacity (4 when empty, else double) with `list.grow`, and `list.push.u`. `narrow.chk`, `sdiv.chk`, and `srem.chk` expand unconditionally. With
 * `checks` off the list/bounds branches are left out, and 64-bit add, subtract, multiply and negate wrap. Ownership shorthands (`AltUnbox`, `AltRelease`, `TypeRelease`, `OptUnbox`) expand in `mir_expand_owned`.
 *
 * Fault blocks and the block that grows a list are marked cold: a back end lays them out of line and treats the
 * branch to them as unlikely. */
#include "compiler/mir/mir_expand.h"

#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"

static bool is_join(const MirModule *module, const MirInst *inst) {
  if (inst->op != MOP_CallRt || inst->imm.tag != MI_EXT) {
    return false;
  }
  const uint8_t role = module->externs.ptr[inst->imm.a].role;
  return role == MR_STRING_JOIN || role == MR_STRING_JOIN_GROW;
}

static bool expands(const MirModule *module, const MirInst *inst) {
  const MirOp op = (MirOp)inst->op;
  return is_join(module, inst) || op == MOP_ListGet || op == MOP_ListAddr || op == MOP_ListPush ||
         op == MOP_BoundsChk || op == MOP_NarrowChk || op == MOP_SDivChk || op == MOP_SRemChk;
}

static uint32_t continuations(MirOp op, bool checks) {
  if (op == MOP_ListPush || op == MOP_SDivChk) {
    return 2;
  }
  if (op == MOP_NarrowChk || op == MOP_SRemChk) {
    return 1;
  }
  return (op == MOP_CallRt || !checks) ? 0
         : (op == MOP_ListGet || op == MOP_ListAddr || op == MOP_BoundsChk) ? 1 : 0;
}

typedef struct Expander {
  MirModule *module;
  MirFunc *func;
  bool checks;
  uint32_t join_open, join_extend, join_close, join_format, post_index, post_div_zero, post_div_ovf, post_rem_zero,
      post_int_range, fault_base, next, site_cap;
  MirBlockList out, faults;
  MirIdList joined;
  MsArena scratch;
  const uint32_t *uses;
  const MirInst **site_by_val;
} Expander;

static MirValue emit(Expander *e, MirBlockData *block, MirOp op, const MirValue *args, uint32_t nargs,
                     MirImm imm, MirTy ty, MirLoc loc) {
  return mir_block_emit(e->module, e->func, block, op, args, nargs, imm, ty, loc);
}

static MirValue emit_int_ty(Expander *e, MirBlockData *block, int64_t value, MirTy ty, MirLoc loc) {
  return emit(e, block, MOP_IConst, NULL, 0, mir_imm_int(value), ty, loc);
}

static MirValue emit_int(Expander *e, MirBlockData *block, int64_t value, MirLoc loc) {
  return emit_int_ty(e, block, value, MIR_INT, loc);
}

static MirValue emit_cmp(Expander *e, MirBlockData *block, MirOp op, MirCc cc, MirValue x, MirValue y, MirLoc loc) {
  const MirValue args[2] = {x, y};
  return emit(e, block, op, args, 2, mir_imm_cc(cc), MIR_BOOL, loc);
}

static MirValue emit_pure2(Expander *e, MirBlockData *block, MirOp op, MirValue x, MirValue y, MirLoc loc) {
  const MirValue args[2] = {x, y};
  return emit(e, block, op, args, 2, mir_imm_none(), MIR_INT, loc);
}

static MirValue emit_select(Expander *e, MirBlockData *block, MirValue cond, MirValue yes, MirValue no, MirLoc loc) {
  const MirValue args[3] = {cond, yes, no};
  return emit(e, block, MOP_Select, args, 3, mir_imm_none(), MIR_INT, loc);
}

static void guard(Expander *e, MirBlockData *cur, MirValue ok, MirBlockData fault) {
  const MirBlock to_fault = e->fault_base + (MirBlock)e->faults.len;
  fault.cold = true;
  mir_block_list_push(&e->faults, fault);
  cur->term = (MirTerm){.kind = MT_CONDBR, .value = ok, .a = {.block = e->next++}, .b = {.block = to_fault}};
  mir_block_list_push(&e->out, *cur);
  *cur = mir_block_empty();
}

static void index_block_sites(Expander *e, const MirBlockData *block) {
  if (e->site_by_val == NULL) {
    e->site_cap = (uint32_t)e->func->values.len + 1;
    e->site_by_val = MS_ARENA_NEW_ARRAY(&e->scratch, const MirInst *, e->site_cap);
  }
  for (size_t k = 0; k < block->insts.len; k++) {
    const MirInst *site = &block->insts.ptr[k];
    if (site->op == MOP_FaultSite && site->args[0] < e->site_cap && e->site_by_val[site->args[0]] == NULL) {
      e->site_by_val[site->args[0]] = site;
    }
  }
}

static void clear_block_sites(Expander *e, const MirBlockData *block) {
  for (size_t k = 0; k < block->insts.len; k++) {
    const MirInst *site = &block->insts.ptr[k];
    if (site->op == MOP_FaultSite && site->args[0] < e->site_cap) {
      e->site_by_val[site->args[0]] = NULL;
    }
  }
}

static const MirInst *site_of(const Expander *e, const MirInst *inst) {
  return inst->res != MIR_NONE && inst->res < e->site_cap ? e->site_by_val[inst->res] : NULL;
}

static uint32_t post_fn(Expander *e, uint32_t *cached, const char *name, const MirTy *params, uint32_t count) {
  if (*cached == MIR_NONE) {
    *cached = mir_extern_get(e->module, ms_span_of_text(name), params, count, MIR_VOID, false, MR_POSTS_FAULT);
  }
  return *cached;
}

static MirOp unchecked_op(MirOp op) {
  return op == MOP_ListGet ? MOP_ListGetU : MOP_ListAddrU;
}

static MirBlock push_exit_bad(Expander *e, const MirInst *inst, MirBlock join_at, uint32_t post,
                              const MirValue *post_args, uint32_t post_count) {
  const MirLoc loc = inst->loc;
  const MirTy ty = mir_value_ty(e->func, inst->res);
  MirMode mode = MM_BORROW;
  (void)mir_result_mode(e->module, e->func, inst, &mode);
  MirBlockData bad = mir_block_empty();
  bad.cold = true;
  bad.term_loc = loc;
  (void)emit(e, &bad, MOP_CallRt, post_args, post_count, mir_imm_ext(post), MIR_VOID, loc);
  MirValue to_join[2];
  to_join[0] = emit(e, &bad, MOP_Undef, NULL, 0, mode == MM_BORROW ? mir_imm_int(1) : mir_imm_none(), ty, loc);
  to_join[1] = emit(e, &bad, MOP_BConst, NULL, 0, (MirImm){.tag = MI_BOOL, .a = 1}, MIR_BOOL, loc);
  bad.term = (MirTerm){.kind = MT_BR, .value = MIR_NONE,
                       .a = {.block = join_at, .args = mir_args_copy(e->module, to_join, 2), .nargs = 2}};
  const MirBlock at = e->fault_base + (MirBlock)e->faults.len;
  mir_block_list_push(&e->faults, bad);
  return at;
}

static void push_exit_good(Expander *e, const MirInst *inst, MirInst unchecked, MirBlock join_at) {
  const MirLoc loc = inst->loc;
  MirBlockData good = mir_block_empty();
  good.term_loc = loc;
  unchecked.res = mir_new_value(e->func, mir_value_ty(e->func, inst->res));
  mir_inst_list_push(&good.insts, unchecked);
  MirValue from_good[2] = {unchecked.res,
                           emit(e, &good, MOP_BConst, NULL, 0, (MirImm){.tag = MI_BOOL, .a = 0}, MIR_BOOL, loc)};
  good.term = (MirTerm){.kind = MT_BR, .value = MIR_NONE,
                        .a = {.block = join_at, .args = mir_args_copy(e->module, from_good, 2), .nargs = 2}};
  mir_block_list_push(&e->out, good);
}

static MirBlockData make_exit_join(Expander *e, const MirInst *inst, const MirInst *site) {
  MirMode mode = MM_BORROW;
  (void)mir_result_mode(e->module, e->func, inst, &mode);
  MirBlockData join = mir_block_empty();
  mir_block_param_list_push(&join.params, (MirBlockParam){inst->res, (uint8_t)mode});
  mir_block_param_list_push(&join.params, (MirBlockParam){site->res, (uint8_t)MM_BORROW});
  mir_idlist_push(&e->joined, site->res);
  return join;
}

static MirBlockData index_fault_block(Expander *e, MirValue index, MirValue len, MirLoc loc) {
  MirBlockData fault = mir_block_empty();
  const MirValue args[2] = {index, len};
  const MirTy ints[2] = {MIR_INT, MIR_INT};
  (void)emit(e, &fault, MOP_CallRt, args, 2, mir_imm_ext(post_fn(e, &e->post_index, "msrt_post_index", ints, 2)),
             MIR_VOID, loc);
  fault.term = (MirTerm){.kind = MT_FAULT, .value = MIR_NONE, .fault = MF_POSTED};
  fault.term_loc = loc;
  return fault;
}

static MirInst unchecked_inst(Expander *e, const MirInst *inst, MirValue idx) {
  MirValue *args = mir_args_copy(e->module, inst->args, inst->nargs);
  args[1] = idx;
  return mir_inst(unchecked_op((MirOp)inst->op), inst->imm, inst->res, inst->loc, args, inst->nargs);
}

/* `bounds.chk index, length`: the compare of the index against the length as an unsigned number (a negative index is
 * a large one), a fault when it fails, and the index passed on. With the checks off only the pass-on is left. */
static void expand_bounds(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc;
  const MirValue index = inst->args[0], length = inst->args[1];
  MirValue *pass_args = mir_args_copy(e->module, &index, 1);
  const MirInst pass = mir_inst(MOP_Conv, mir_imm_none(), inst->res, loc, pass_args, 1);
  if (e->checks) {
    const MirValue ok = emit_cmp(e, cur, MOP_ICmp, MCC_ULT, index, length, loc);
    const MirInst *site = site_of(e, inst);
    if (site != NULL) {
      const MirTy ints[2] = {MIR_INT, MIR_INT};
      const MirValue report[2] = {index, length};
      const MirBlock good_at = e->next++, join_at = e->next++;
      const MirBlock to_bad =
          push_exit_bad(e, inst, join_at, post_fn(e, &e->post_index, "msrt_post_index", ints, 2), report, 2);
      cur->term = (MirTerm){.kind = MT_CONDBR, .value = ok, .a = {.block = good_at}, .b = {.block = to_bad}};
      mir_block_list_push(&e->out, *cur);
      push_exit_good(e, inst, pass, join_at);
      *cur = make_exit_join(e, inst, site);
      return;
    }
    guard(e, cur, ok, index_fault_block(e, index, length, loc));
  }
  mir_inst_list_push(&cur->insts, pass);
}

static void expand_access(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc;
  const MirValue list = inst->args[0], index = inst->args[1];
  MirValue len = MIR_NONE;
  if (e->checks) {
    len = emit(e, cur, MOP_ListLen, &list, 1, mir_imm_none(), MIR_INT, loc);
    const MirValue ok = emit_cmp(e, cur, MOP_ICmp, MCC_ULT, index, len, loc);
    const MirInst *site = site_of(e, inst);
    if (site != NULL) {
      const MirTy ints[2] = {MIR_INT, MIR_INT};
      const MirValue report[2] = {index, len};
      const MirBlock good_at = e->next++, join_at = e->next++;
      const MirBlock to_bad =
          push_exit_bad(e, inst, join_at, post_fn(e, &e->post_index, "msrt_post_index", ints, 2), report, 2);
      cur->term = (MirTerm){.kind = MT_CONDBR, .value = ok, .a = {.block = good_at}, .b = {.block = to_bad}};
      mir_block_list_push(&e->out, *cur);
      push_exit_good(e, inst, unchecked_inst(e, inst, index), join_at);
      *cur = make_exit_join(e, inst, site);
      return;
    }
    guard(e, cur, ok, index_fault_block(e, index, len, loc));
  }
  mir_inst_list_push(&cur->insts, unchecked_inst(e, inst, index));
}

static MirBlockData fault_block0(Expander *e, uint32_t post, MirLoc loc) {
  MirBlockData fault = mir_block_empty();
  (void)emit(e, &fault, MOP_CallRt, NULL, 0, mir_imm_ext(post), MIR_VOID, loc);
  fault.term = (MirTerm){.kind = MT_FAULT, .value = MIR_NONE, .fault = MF_POSTED};
  fault.term_loc = loc;
  return fault;
}

static void expand_narrow(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc;
  const MirValue x = inst->args[0];
  const MirTy res_ty = mir_value_ty(e->func, inst->res);
  int64_t lo = 0, hi = 0;
  mir_narrow_range(e->module, MIR_INT, res_ty, &lo, &hi);
  MirValue ok;
  if (lo == 0) {
    ok = emit_cmp(e, cur, MOP_ICmp, MCC_ULE, x, emit_int(e, cur, hi, loc), loc);
  } else {
    const MirValue shifted = emit_pure2(e, cur, MOP_ISub, x, emit_int(e, cur, lo, loc), loc);
    const int64_t span = (int64_t)((uint64_t)hi - (uint64_t)lo);
    ok = emit_cmp(e, cur, MOP_ICmp, MCC_ULE, shifted, emit_int(e, cur, span, loc), loc);
  }
  const MirInst pass = mir_inst(MOP_Conv, mir_imm_none(), inst->res, loc, mir_args_copy(e->module, &x, 1), 1);
  const uint32_t post = post_fn(e, &e->post_int_range, "msrt_post_int_range", NULL, 0);
  const MirInst *site = site_of(e, inst);
  if (site != NULL) {
    const MirBlock good_at = e->next++, join_at = e->next++;
    const MirBlock to_bad = push_exit_bad(e, inst, join_at, post, NULL, 0);
    cur->term_loc = loc;
    cur->term = (MirTerm){.kind = MT_CONDBR, .value = ok, .a = {.block = good_at}, .b = {.block = to_bad}};
    mir_block_list_push(&e->out, *cur);
    push_exit_good(e, inst, pass, join_at);
    *cur = make_exit_join(e, inst, site);
    return;
  }
  cur->term_loc = loc;
  guard(e, cur, ok, fault_block0(e, post, loc));
  mir_inst_list_push(&cur->insts, pass);
}

static MirValue emit_srem_body(Expander *e, MirBlockData *blk, MirValue a, MirValue b, MirTy ty, MirLoc loc) {
  const MirValue m1 = emit_int_ty(e, blk, -1, ty, loc);
  const MirValue is_m1 = emit_cmp(e, blk, MOP_ICmp, MCC_EQ, b, m1, loc);
  const MirValue one = emit_int_ty(e, blk, 1, ty, loc);
  const MirValue d_args[3] = {is_m1, one, b};
  const MirValue d = emit(e, blk, MOP_Select, d_args, 3, mir_imm_none(), ty, loc);
  const MirValue r_args[2] = {a, d};
  const MirValue r = emit(e, blk, MOP_SRem, r_args, 2, mir_imm_none(), ty, loc);
  const MirValue z = emit_int_ty(e, blk, 0, ty, loc);
  const MirValue res_args[3] = {is_m1, z, r};
  return emit(e, blk, MOP_Select, res_args, 3, mir_imm_none(), ty, loc);
}

static void expand_srem(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc;
  const MirValue a = inst->args[0], b = inst->args[1];
  const MirTy ty = mir_value_ty(e->func, inst->res);
  const MirValue nz = emit_cmp(e, cur, MOP_ICmp, MCC_NE, b, emit_int_ty(e, cur, 0, ty, loc), loc);
  const uint32_t post = post_fn(e, &e->post_rem_zero, "msrt_post_rem_zero", NULL, 0);
  const MirInst *site = site_of(e, inst);
  if (site != NULL) {
    const MirBlock good_at = e->next++, join_at = e->next++;
    const MirBlock to_bad = push_exit_bad(e, inst, join_at, post, NULL, 0);
    cur->term_loc = loc;
    cur->term = (MirTerm){.kind = MT_CONDBR, .value = nz, .a = {.block = good_at}, .b = {.block = to_bad}};
    mir_block_list_push(&e->out, *cur);
    MirBlockData good = mir_block_empty();
    good.term_loc = loc;
    const MirValue good_res = emit_srem_body(e, &good, a, b, ty, loc);
    MirValue from_good[2] = {good_res,
                             emit(e, &good, MOP_BConst, NULL, 0, (MirImm){.tag = MI_BOOL, .a = 0}, MIR_BOOL, loc)};
    good.term = (MirTerm){.kind = MT_BR, .value = MIR_NONE,
                          .a = {.block = join_at, .args = mir_args_copy(e->module, from_good, 2), .nargs = 2}};
    mir_block_list_push(&e->out, good);
    *cur = make_exit_join(e, inst, site);
    return;
  }
  cur->term_loc = loc;
  guard(e, cur, nz, fault_block0(e, post, loc));
  const MirValue m1 = emit_int_ty(e, cur, -1, ty, loc);
  const MirValue is_m1 = emit_cmp(e, cur, MOP_ICmp, MCC_EQ, b, m1, loc);
  const MirValue one = emit_int_ty(e, cur, 1, ty, loc);
  const MirValue d_args[3] = {is_m1, one, b};
  const MirValue d = emit(e, cur, MOP_Select, d_args, 3, mir_imm_none(), ty, loc);
  const MirValue r_args[2] = {a, d};
  const MirValue r = emit(e, cur, MOP_SRem, r_args, 2, mir_imm_none(), ty, loc);
  const MirValue z = emit_int_ty(e, cur, 0, ty, loc);
  MirValue *res_args = mir_args_copy(e->module, (MirValue[3]){is_m1, z, r}, 3);
  mir_inst_list_push(&cur->insts, mir_inst(MOP_Select, mir_imm_none(), inst->res, loc, res_args, 3));
}

static MirBlock push_div_ovf_bad(Expander *e, const MirInst *inst, MirBlock join_at, uint32_t post_o, bool sized_signed,
                                 MirTy ty, MirValue a, MirValue b) {
  if (sized_signed) {
    return push_exit_bad(e, inst, join_at, post_o, NULL, 0);
  }
  if (ty == MIR_INT) {
    return push_exit_bad(e, inst, join_at, post_o, inst->args, 2);
  }
  const MirLoc loc = inst->loc;
  MirBlockData bad = mir_block_empty();
  bad.cold = true;
  bad.term_loc = loc;
  const MirValue ai = emit(e, &bad, MOP_Conv, &a, 1, mir_imm_none(), MIR_INT, loc);
  const MirValue bi = emit(e, &bad, MOP_Conv, &b, 1, mir_imm_none(), MIR_INT, loc);
  const MirValue args[2] = {ai, bi};
  (void)emit(e, &bad, MOP_CallRt, args, 2, mir_imm_ext(post_o), MIR_VOID, loc);
  MirValue to_join[2];
  to_join[0] = emit(e, &bad, MOP_Undef, NULL, 0, mir_imm_int(1), ty, loc);
  to_join[1] = emit(e, &bad, MOP_BConst, NULL, 0, (MirImm){.tag = MI_BOOL, .a = 1}, MIR_BOOL, loc);
  bad.term = (MirTerm){.kind = MT_BR, .value = MIR_NONE,
                       .a = {.block = join_at, .args = mir_args_copy(e->module, to_join, 2), .nargs = 2}};
  const MirBlock at = e->fault_base + (MirBlock)e->faults.len;
  mir_block_list_push(&e->faults, bad);
  return at;
}

static void expand_sdiv(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc;
  const MirValue a = inst->args[0], b = inst->args[1];
  const MirTy ty = mir_value_ty(e->func, inst->res);
  int64_t lo = 0, hi = 0;
  const bool sized_signed = mir_sized_result_range(e->module, e->func, inst, &lo, &hi) && lo < 0;
  const int64_t min_val = sized_signed ? lo : INT64_MIN;
  const uint32_t post_z = post_fn(e, &e->post_div_zero, "msrt_post_div_zero", NULL, 0);
  const MirTy ints[2] = {MIR_INT, MIR_INT};
  const uint32_t post_o = sized_signed ? post_fn(e, &e->post_int_range, "msrt_post_int_range", NULL, 0)
                                       : post_fn(e, &e->post_div_ovf, "msrt_post_div_overflow", ints, 2);
  const MirValue nz = emit_cmp(e, cur, MOP_ICmp, MCC_NE, b, emit_int_ty(e, cur, 0, ty, loc), loc);
  const MirInst sdiv_inst =
      mir_inst(MOP_SDiv, mir_imm_none(), inst->res, loc, mir_args_copy(e->module, inst->args, 2), 2);
  const MirInst *site = site_of(e, inst);
  if (site != NULL) {
    const MirBlock check_ovf = e->next, good_at = e->next + 1, join_at = e->next + 2;
    e->next += 3;
    const MirBlock bad_z = push_exit_bad(e, inst, join_at, post_z, NULL, 0);
    cur->term_loc = loc;
    cur->term = (MirTerm){.kind = MT_CONDBR, .value = nz, .a = {.block = check_ovf}, .b = {.block = bad_z}};
    mir_block_list_push(&e->out, *cur);
    MirBlockData chk = mir_block_empty();
    chk.term_loc = loc;
    const MirValue is_m1 = emit_cmp(e, &chk, MOP_ICmp, MCC_EQ, b, emit_int_ty(e, &chk, -1, ty, loc), loc);
    const MirValue is_min = emit_cmp(e, &chk, MOP_ICmp, MCC_EQ, a, emit_int_ty(e, &chk, min_val, ty, loc), loc);
    const MirValue and_args[2] = {is_m1, is_min};
    const MirValue ovf = emit(e, &chk, MOP_And, and_args, 2, mir_imm_none(), MIR_BOOL, loc);
    const MirBlock bad_o = push_div_ovf_bad(e, inst, join_at, post_o, sized_signed, ty, a, b);
    chk.term = (MirTerm){.kind = MT_CONDBR, .value = ovf, .a = {.block = bad_o}, .b = {.block = good_at}};
    mir_block_list_push(&e->out, chk);
    push_exit_good(e, inst, sdiv_inst, join_at);
    *cur = make_exit_join(e, inst, site);
    return;
  }
  cur->term_loc = loc;
  guard(e, cur, nz, fault_block0(e, post_z, loc));
  const MirValue is_m1 = emit_cmp(e, cur, MOP_ICmp, MCC_EQ, b, emit_int_ty(e, cur, -1, ty, loc), loc);
  const MirValue is_min = emit_cmp(e, cur, MOP_ICmp, MCC_EQ, a, emit_int_ty(e, cur, min_val, ty, loc), loc);
  const MirValue and_args[2] = {is_m1, is_min};
  const MirValue ovf = emit(e, cur, MOP_And, and_args, 2, mir_imm_none(), MIR_BOOL, loc);
  const MirValue ok_ovf = emit(e, cur, MOP_Not, &ovf, 1, mir_imm_none(), MIR_BOOL, loc);
  MirBlockData ovf_fault;
  if (sized_signed) {
    ovf_fault = fault_block0(e, post_o, loc);
  } else {
    ovf_fault = mir_block_empty();
    const MirValue ai = ty == MIR_INT ? a : emit(e, &ovf_fault, MOP_Conv, &a, 1, mir_imm_none(), MIR_INT, loc);
    const MirValue bi = ty == MIR_INT ? b : emit(e, &ovf_fault, MOP_Conv, &b, 1, mir_imm_none(), MIR_INT, loc);
    const MirValue args[2] = {ai, bi};
    (void)emit(e, &ovf_fault, MOP_CallRt, args, 2, mir_imm_ext(post_o), MIR_VOID, loc);
    ovf_fault.term = (MirTerm){.kind = MT_FAULT, .value = MIR_NONE, .fault = MF_POSTED};
    ovf_fault.term_loc = loc;
  }
  cur->term_loc = loc;
  guard(e, cur, ok_ovf, ovf_fault);
  mir_inst_list_push(&cur->insts, sdiv_inst);
}

static MirValue emit_new_cap(Expander *e, MirBlockData *block, MirValue cap, MirLoc loc) {
  const MirValue zero = emit_int(e, block, 0, loc);
  const MirValue empty = emit_cmp(e, block, MOP_ICmp, MCC_EQ, cap, zero, loc);
  const MirValue one = emit_int(e, block, 1, loc);
  const MirValue doubled = emit_pure2(e, block, MOP_Shl, cap, one, loc);
  const MirValue four = emit_int(e, block, 4, loc);
  return emit_select(e, block, empty, four, doubled, loc);
}

static void expand_push(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc;
  const MirValue list = inst->args[0];
  const MirTy ty = mir_value_ty(e->func, list);
  const MirValue len = emit(e, cur, MOP_ListLen, &list, 1, mir_imm_none(), MIR_INT, loc);
  const MirValue cap = emit(e, cur, MOP_ListCap, &list, 1, mir_imm_none(), MIR_INT, loc);
  const MirValue full = emit_cmp(e, cur, MOP_ICmp, MCC_EQ, len, cap, loc);
  const MirBlock grow = e->next, ready = e->next + 1;
  e->next += 2;
  cur->term = (MirTerm){.kind = MT_CONDBR, .value = full, .a = {.block = grow},
                        .b = {.block = ready, .args = mir_args_copy(e->module, &list, 1), .nargs = 1}};
  mir_block_list_push(&e->out, *cur);
  MirBlockData block = mir_block_empty();
  block.cold = true;
  block.term_loc = loc;
  const MirValue new_cap = emit_new_cap(e, &block, cap, loc);
  const MirValue grow_args[2] = {list, new_cap};
  const MirValue grown = emit(e, &block, MOP_ListGrow, grow_args, 2, mir_imm_none(), ty, loc);
  block.term = (MirTerm){.kind = MT_BR, .value = MIR_NONE,
                         .a = {.block = ready, .args = mir_args_copy(e->module, &grown, 1), .nargs = 1}};
  mir_block_list_push(&e->out, block);
  const MirValue param = mir_new_value(e->func, ty);
  MirBlockData next = mir_block_empty();
  mir_block_param_list_push(&next.params, (MirBlockParam){param, MM_MOVE});
  const MirValue push_args[2] = {param, inst->args[1]};
  (void)mir_block_emit(e->module, e->func, &next, MOP_ListPushU, push_args, 2, mir_imm_none(), MIR_NONE, loc);
  next.insts.ptr[next.insts.len - 1].res = inst->res;
  *cur = next;
}

static bool push_put(Expander *e, const MirBlockData *block, size_t index) {
  const MirInst *push = &block->insts.ptr[index];
  if (push->op != MOP_ListPush || index + 1 >= block->insts.len) {
    return false;
  }
  const MirInst *put = &block->insts.ptr[index + 1], *take = index > 0 ? &block->insts.ptr[index - 1] : NULL;
  if (put->op != MOP_Put || put->nargs != 2 || put->args[1] != push->res || take == NULL || take->op != MOP_Take ||
      take->res != push->args[0] || take->args[0] != put->args[0]) {
    return false;
  }
  if (e->uses == NULL) {
    e->uses = mir_use_counts(&e->scratch, e->func);
  }
  return e->uses[push->res] == 1 && e->uses[take->res] == 1;
}

static void expand_push_put(Expander *e, const MirInst *inst, const MirInst *put, MirBlockData *cur) {
  const MirLoc loc = inst->loc;
  const MirValue list = inst->args[0];
  const MirTy ty = mir_value_ty(e->func, list);
  const MirValue len = emit(e, cur, MOP_ListLen, &list, 1, mir_imm_none(), MIR_INT, loc);
  const MirValue cap = emit(e, cur, MOP_ListCap, &list, 1, mir_imm_none(), MIR_INT, loc);
  const MirValue full = emit_cmp(e, cur, MOP_ICmp, MCC_EQ, len, cap, loc);
  const MirBlock grow = e->next, room = e->next + 1, after = e->next + 2;
  e->next += 3;
  cur->term = (MirTerm){.kind = MT_CONDBR, .value = full, .a = {.block = grow}, .b = {.block = room}};
  mir_block_list_push(&e->out, *cur);
  MirBlockData slow = mir_block_empty();
  slow.cold = true;
  slow.term_loc = loc;
  const MirValue new_cap = emit_new_cap(e, &slow, cap, loc);
  const MirValue grow_args[2] = {list, new_cap};
  const MirValue grown = emit(e, &slow, MOP_ListGrow, grow_args, 2, mir_imm_none(), ty, loc);
  const MirValue slow_push[2] = {grown, inst->args[1]};
  const MirValue slow_pushed = emit(e, &slow, MOP_ListPushU, slow_push, 2, mir_imm_none(), ty, loc);
  const MirValue slow_stored[2] = {put->args[0], slow_pushed};
  (void)emit(e, &slow, MOP_Put, slow_stored, 2, put->imm, MIR_NONE, put->loc);
  slow.term = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = {.block = after}};
  mir_block_list_push(&e->out, slow);
  MirBlockData fast = mir_block_empty();
  fast.term_loc = loc;
  const MirValue fast_push[2] = {list, inst->args[1]};
  const MirValue fast_pushed = emit(e, &fast, MOP_ListPushU, fast_push, 2, mir_imm_none(), ty, loc);
  const MirValue fast_stored[2] = {put->args[0], fast_pushed};
  (void)emit(e, &fast, MOP_Put, fast_stored, 2, mir_imm_int(MIR_LIST_LEN_LEAF), MIR_NONE, put->loc);
  fast.term = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = {.block = after}};
  mir_block_list_push(&e->out, fast);
  *cur = mir_block_empty();
}

static uint32_t primitive(Expander *e, uint32_t *cached, const char *name, const MirTy *params, uint32_t count,
                          MirTy ret) {
  if (*cached == MIR_NONE) {
    *cached = mir_extern_get(e->module, ms_span_of_text(name), params, count, ret, true, MR_NONE);
  }
  return *cached;
}

static MirValue emit_call(Expander *e, MirBlockData *cur, uint32_t external, const MirValue *args, uint32_t count,
                          MirTy ret, MirLoc loc) {
  return emit(e, cur, MOP_CallRt, args, count, mir_imm_ext(external), ret, loc);
}

static MirValue emit_slot(Expander *e, MirBlockData *cur, MirTy ty, MirLoc loc) {
  return emit(e, cur, MOP_Slot, NULL, 0, (MirImm){.tag = MI_TY, .a = ty}, MIR_PTR, loc);
}

static void expand_join(Expander *e, const MirInst *inst, MirBlockData *cur) {
  const MirLoc loc = inst->loc;
  const bool grow = e->module->externs.ptr[inst->imm.a].role == MR_STRING_JOIN_GROW;
  const uint32_t first = grow ? 1 : 0;
  const MirTy int_params[2] = {MIR_INT, MIR_PTR};
  const uint32_t format = primitive(e, &e->join_format, "msrt_int_format", int_params, 2, MIR_INT);
  MirValue *lens = MS_ARENA_NEW_ARRAY(&e->scratch, MirValue, inst->nargs);
  MirValue *data = MS_ARENA_NEW_ARRAY(&e->scratch, MirValue, inst->nargs);
  MirValue frame = MIR_NONE;
  if (grow) {
    frame = emit_slot(e, cur, MIR_BYTES, loc);
    const MirValue stored[2] = {frame, inst->args[0]};
    (void)emit(e, cur, MOP_Put, stored, 2, mir_imm_none(), MIR_NONE, loc);
  }
  MirValue total = MIR_NONE;
  for (uint32_t at = first; at < inst->nargs; at++) {
    const MirValue piece = inst->args[at];
    if (mir_value_ty(e->func, piece) == MIR_INT) {
      data[at] = emit_slot(e, cur, MIR_BYTES, loc);
      const MirValue written[2] = {piece, data[at]};
      lens[at] = emit_call(e, cur, format, written, 2, MIR_INT, loc);
    } else {
      lens[at] = emit(e, cur, MOP_StrBytes, &piece, 1, mir_imm_none(), MIR_INT, loc);
      data[at] = emit(e, cur, MOP_StrData, &piece, 1, mir_imm_none(), MIR_PTR, loc);
    }
    total = total == MIR_NONE ? lens[at] : emit_pure2(e, cur, MOP_IAdd, total, lens[at], loc);
  }
  MirValue text = frame, cursor = MIR_NONE;
  if (grow) {
    const MirTy params[2] = {MIR_PTR, MIR_INT};
    const MirValue args[2] = {frame, total};
    cursor = emit_call(e, cur, primitive(e, &e->join_extend, "msrt_string_extend", params, 2, MIR_PTR), args, 2,
                       MIR_PTR, loc);
  } else {
    const MirTy params[2] = {MIR_INT, MIR_PTR};
    text = emit_slot(e, cur, MIR_STR, loc);
    const MirValue args[2] = {total, text};
    cursor = emit_call(e, cur, primitive(e, &e->join_open, "msrt_string_open", params, 2, MIR_PTR), args, 2, MIR_PTR,
                       loc);
  }
  for (uint32_t at = first; at < inst->nargs; at++) {
    const MirValue copy[3] = {cursor, data[at], lens[at]};
    (void)emit(e, cur, MOP_MemCopy, copy, 3, mir_imm_none(), MIR_NONE, loc);
    if (at + 1 < inst->nargs) {
      const MirValue step[2] = {cursor, lens[at]};
      cursor = emit(e, cur, MOP_PtrAdd, step, 2, mir_imm_none(), MIR_PTR, loc);
    }
  }
  if (grow) {
    const MirTy params[1] = {MIR_PTR};
    (void)emit_call(e, cur, primitive(e, &e->join_close, "msrt_string_close", params, 1, MIR_VOID), &frame, 1,
                    MIR_VOID, loc);
  }
  MirValue *taken = mir_args_copy(e->module, &text, 1);
  mir_inst_list_push(&cur->insts, mir_inst(MOP_Take, (MirImm){.tag = MI_TY, .a = MIR_STR}, inst->res, loc, taken, 1));
}

static void renumber(MirModule *module, MirTerm *term, const uint32_t *start) {
  if (term->kind == MT_BR) {
    term->a.block = start[term->a.block];
  } else if (term->kind == MT_CONDBR) {
    term->a.block = start[term->a.block];
    term->b.block = start[term->b.block];
  } else if (term->kind == MT_SWITCH) {
    MirCase *cases = MS_ARENA_NEW_ARRAY(&module->arena, MirCase, term->ncases);
    for (uint32_t index = 0; index < term->ncases; index++) {
      cases[index] = term->cases[index];
      cases[index].target.block = start[cases[index].target.block];
    }
    term->cases = cases;
    term->b.block = start[term->b.block];
  }
}

static uint32_t block_continuations(Expander *e, const MirBlockData *block, bool checks) {
  index_block_sites(e, block);
  uint32_t count = 0;
  for (size_t index = 0; index < block->insts.len; index++) {
    const MirInst *inst = &block->insts.ptr[index];
    const MirOp op = (MirOp)inst->op;
    const uint32_t more = continuations(op, checks) + (push_put(e, block, index) ? 1 : 0);
    const bool exits = (op == MOP_SDivChk || more == 1) && site_of(e, inst) != NULL;
    count += exits ? (more + 1u) : more;
  }
  clear_block_sites(e, block);
  return count;
}

static void expand_func(Expander *e) {
  MirBlockList old = e->func->blocks;
  uint32_t *start = MS_ARENA_NEW_ARRAY(&e->scratch, uint32_t, old.len);
  uint32_t total = 0;
  for (size_t index = 0; index < old.len; index++) {
    start[index] = total;
    total += 1 + block_continuations(e, &old.ptr[index], e->checks);
  }
  e->fault_base = total;
  mir_block_list_reserve(&e->out, total);
  for (size_t index = 0; index < old.len; index++) {
    e->next = start[index] + 1;
    MirBlockData cur = mir_block_empty();
    cur.params = old.ptr[index].params;
    index_block_sites(e, &old.ptr[index]);
    for (size_t ii = 0; ii < old.ptr[index].insts.len; ii++) {
      const MirInst *inst = &old.ptr[index].insts.ptr[ii];
      if (inst->op == MOP_FaultSite) {
        bool joined = false;
        for (size_t k = 0; k < e->joined.len && !joined; k++) {
          joined = e->joined.ptr[k] == inst->res;
        }
        if (joined) continue;
      }
      if (push_put(e, &old.ptr[index], ii)) {
        expand_push_put(e, inst, &old.ptr[index].insts.ptr[ii + 1], &cur);
        ii++;
      } else if (is_join(e->module, inst)) {
        expand_join(e, inst, &cur);
      } else if (inst->op == MOP_ListPush) {
        expand_push(e, inst, &cur);
      } else if (inst->op == MOP_BoundsChk) {
        expand_bounds(e, inst, &cur);
      } else if (inst->op == MOP_NarrowChk) {
        expand_narrow(e, inst, &cur);
      } else if (inst->op == MOP_SDivChk) {
        expand_sdiv(e, inst, &cur);
      } else if (inst->op == MOP_SRemChk) {
        expand_srem(e, inst, &cur);
      } else if (expands(e->module, inst)) {
        expand_access(e, inst, &cur);
      } else {
        mir_inst_list_push(&cur.insts, *inst);
      }
    }
    clear_block_sites(e, &old.ptr[index]);
    cur.term_loc = old.ptr[index].term_loc;
    cur.cold = old.ptr[index].cold;
    cur.term = old.ptr[index].term;
    renumber(e->module, &cur.term, start);
    mir_block_list_push(&e->out, cur);
    mir_inst_list_free(&old.ptr[index].insts);
  }
  for (size_t index = 0; index < e->faults.len; index++) {
    mir_block_list_push(&e->out, e->faults.ptr[index]);
  }
  mir_block_list_free(&old);
  mir_block_list_free(&e->faults);
  e->func->blocks = e->out;
}

/* The wrapping form of a checked 64-bit add, subtract, multiply or negate; MOP_Nop-like `op` itself when there is none. */
static MirOp wrapping_op(MirOp op) {
  switch (op) {
  case MOP_IAddChk:
  case MOP_UAddChk: return MOP_IAdd;
  case MOP_ISubChk:
  case MOP_USubChk: return MOP_ISub;
  case MOP_IMulChk:
  case MOP_UMulChk: return MOP_IMul;
  case MOP_INegChk: return MOP_INeg;
  default: return op;
  }
}

/* Without checks, `Int` and `UInt64` arithmetic wraps instead of faulting. The `fault.site` test after each stays:
 * the emitters write it as false. A sized integer (`Int8` to `UInt32`) keeps its check: its range is the type, and
 * there is no op that wraps to a width. Division keeps its check: dividing by zero has no wrapped value. */
static void drop_overflow_checks(MirModule *module, MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList *insts = &func->blocks.ptr[bi].insts;
    for (size_t ii = 0; ii < insts->len; ii++) {
      MirInst *inst = &insts->ptr[ii];
      const MirOp wrapped = wrapping_op((MirOp)inst->op);
      int64_t lo = 0;
      int64_t hi = 0;
      if (wrapped != (MirOp)inst->op && !mir_sized_result_range(module, func, inst, &lo, &hi)) {
        inst->op = (uint8_t)wrapped;
      }
    }
  }
}

bool mir_expand(MirModule *module, bool checks) {
  bool changed = false;
  if (!checks) {
    for (size_t index = 0; index < module->funcs.len; index++) {
      drop_overflow_checks(module, &module->funcs.ptr[index]);
    }
  }
  for (size_t index = 0; index < module->funcs.len; index++) {
    const MirFunc *func = &module->funcs.ptr[index];
    bool needs = false;
    for (size_t bi = 0; bi < func->blocks.len && !needs; bi++) {
      for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len && !needs; ii++) {
        needs = expands(module, &func->blocks.ptr[bi].insts.ptr[ii]);
      }
    }
    if (!needs) {
      continue;
    }
    Expander e = {.module = module, .func = &module->funcs.ptr[index], .checks = checks,
                  .join_open = MIR_NONE, .join_extend = MIR_NONE, .join_close = MIR_NONE, .join_format = MIR_NONE,
                  .post_index = MIR_NONE, .post_div_zero = MIR_NONE, .post_div_ovf = MIR_NONE,
                  .post_rem_zero = MIR_NONE, .post_int_range = MIR_NONE, .scratch = ms_arena_new()};
    expand_func(&e);
    mir_idlist_free(&e.joined);
    ms_arena_free(&e.scratch);
    changed = true;
  }
  return changed;
}

/* ---- ownership shorthands ---- */

static bool owned_expands(MirOp op) {
  return op == MOP_AltUnbox || op == MOP_AltRelease || op == MOP_TypeRelease || op == MOP_OptUnbox;
}

static bool func_has_shorthand(const MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      if (owned_expands((MirOp)func->blocks.ptr[bi].insts.ptr[ii].op)) {
        return true;
      }
    }
  }
  return false;
}

static void release_alt_fields(MirModule *module, MirLayouts *layouts, MirFunc *func, MirBlockData *out, MirLoc loc,
                               MirValue value, uint32_t alt, uint32_t case_index, uint32_t skip) {
  const MirCaseDef *def = &module->alts.ptr[alt].cases[case_index];
  for (uint32_t field = 0; field < def->nfields; field++) {
    const MirTy ty = def->fields[field].ty;
    if ((field < 32 && ((skip >> field) & 1) != 0) || !mir_needs_drop(module, ty)) {
      continue;
    }
    const MirImm imm = {.tag = MI_ALTFIELD, .a = alt, .b = case_index, .c = field};
    const MirValue got = mir_block_emit(module, func, out, MOP_AltGet, &value, 1, imm, ty, loc);
    (void)mir_block_emit(module, func, out, MOP_Drop, &got, 1, mir_imm_none(), MIR_NONE, loc);
  }
  if (mir_layouts_alt_boxed(layouts, alt) && def->nfields > 0) {
    (void)mir_block_emit(module, func, out, MOP_Free, &value, 1, mir_imm_none(), MIR_NONE, loc);
  }
}

static void expand_owned_func(MirModule *module, MirLayouts *layouts, MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirBlockData *block = &func->blocks.ptr[bi];
    MirBlockData rebuilt = {0};
    for (size_t ii = 0; ii < block->insts.len; ii++) {
      const MirInst *inst = &block->insts.ptr[ii];
      if (!owned_expands((MirOp)inst->op)) {
        mir_inst_list_push(&rebuilt.insts, *inst);
        continue;
      }
      const MirLoc loc = inst->loc;
      const MirValue value = inst->args[0];
      if (inst->op == MOP_OptUnbox) {
        (void)mir_block_emit(module, func, &rebuilt, MOP_OptGet, &value, 1, mir_imm_none(), MIR_NONE, loc);
        rebuilt.insts.ptr[rebuilt.insts.len - 1].res = inst->res;
        const MirTy inner = mir_ty_data(module, mir_value_ty(func, value))->elem;
        if (mir_layouts_opt_boxed(layouts, inner)) {
          (void)mir_block_emit(module, func, &rebuilt, MOP_Free, &value, 1, mir_imm_none(), MIR_NONE, loc);
        }
      } else if (inst->op == MOP_AltUnbox) {
        (void)mir_block_emit(module, func, &rebuilt, MOP_AltGet, &value, 1, inst->imm, MIR_NONE, loc);
        rebuilt.insts.ptr[rebuilt.insts.len - 1].res = inst->res;
        release_alt_fields(module, layouts, func, &rebuilt, loc, value, inst->imm.a, inst->imm.b,
                           inst->imm.c < 32 ? 1u << inst->imm.c : 0);
      } else if (inst->op == MOP_AltRelease) {
        release_alt_fields(module, layouts, func, &rebuilt, loc, value, inst->imm.a, inst->imm.b, inst->imm.c);
      } else {
        const uint32_t type = inst->imm.a;
        const MirTypeDef *def = &module->type_defs.ptr[type];
        for (uint32_t field = 0; field < def->nfields; field++) {
          const MirTy ty = def->fields[field].ty;
          const MirImm imm = {.tag = MI_FIELD, .a = type, .b = field};
          if (!mir_type_mask_has(module, &inst->imm, field) && !def->fields[field].borrowed &&
              mir_needs_drop(module, ty)) {
            const MirValue got = mir_block_emit(module, func, &rebuilt, MOP_TypeGet, &value, 1, imm, ty, loc);
            (void)mir_block_emit(module, func, &rebuilt, MOP_Drop, &got, 1, mir_imm_none(), MIR_NONE, loc);
          }
          if (def->indirect && mir_type_field_boxed(layouts, ty)) {
            (void)mir_block_emit(module, func, &rebuilt, MOP_Free, &value, 1, imm, MIR_NONE, loc);
          }
        }
        if (def->indirect) {
          (void)mir_block_emit(module, func, &rebuilt, MOP_Free, &value, 1, mir_imm_none(), MIR_NONE, loc);
        }
      }
    }
    mir_block_set_insts(block, &rebuilt.insts);
  }
}

bool mir_expand_owned(MirModule *module) {
  bool needed = false;
  for (size_t index = 0; index < module->funcs.len && !needed; index++) {
    needed = func_has_shorthand(&module->funcs.ptr[index]);
  }
  if (!needed) {
    return false;
  }
  MirLayouts layouts;
  mir_layouts_init(&layouts, module);
  for (size_t index = 0; index < module->funcs.len; index++) {
    if (func_has_shorthand(&module->funcs.ptr[index])) {
      expand_owned_func(module, &layouts, &module->funcs.ptr[index]);
    }
  }
  mir_layouts_free(&layouts);
  return true;
}
