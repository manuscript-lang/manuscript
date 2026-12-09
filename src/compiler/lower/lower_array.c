/* compiler/lower/lower_array.c: whole-array equality and hashing for arrays of Strings and records, as one loop over the elements. */
#include "compiler/lower/lower_internal.h"

/* `left == right`: the first unequal pair ends the loop with false. */
MirValue fn_array_equal(LowerFn *fn, MirValue left, MirValue right, MirTy array) {
  MirBuilder *b = &fn->b;
  const MirTyData *data = fn_ty_data(fn, array);
  const MirBlock head = mir_b_new_block(b), body = mir_b_new_block(b), step = mir_b_new_block(b),
                 yes = mir_b_new_block(b), no = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue index = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const MirValue result = mir_b_add_block_param(b, done, MIR_BOOL, MM_BORROW);
  const MirValue first = mir_b_iconst(b, 0);
  mir_b_br(b, head, &first, 1);
  mir_b_switch_to(b, head);
  mir_b_cond(b, mir_b_icmp(b, MCC_LT, index, mir_b_iconst(b, data->id)), body, yes);
  mir_b_seal_block(b, yes);
  mir_b_enter(b, body);
  const MirValue l = mir_b_emit2(b, MOP_ArrayGet, left, index, mir_imm_none(), data->elem);
  const MirValue r = mir_b_emit2(b, MOP_ArrayGet, right, index, mir_imm_none(), data->elem);
  mir_b_cond_seal(b, fn_compare_values(fn, MS_B_EQ, l, r), step, no);
  mir_b_switch_to(b, step);
  const MirValue next = mir_b_binop(b, MOP_IAdd, index, mir_b_iconst(b, 1));
  mir_b_br(b, head, &next, 1);
  mir_b_seal_block(b, head);
  mir_b_switch_to(b, yes);
  const MirValue t = mir_b_bconst(b, true);
  mir_b_br(b, done, &t, 1);
  mir_b_switch_to(b, no);
  const MirValue f = mir_b_bconst(b, false);
  mir_b_br(b, done, &f, 1);
  mir_b_enter(b, done);
  return result;
}

/* The hash folds each element's hash into a running value in index order. */
MirValue fn_array_hash(LowerFn *fn, MirValue value, MirTy array, MirValue (*element)(LowerFn *, MirValue),
                       MirValue (*combine)(LowerFn *, MirValue, MirValue)) {
  MirBuilder *b = &fn->b;
  const MirTyData *data = fn_ty_data(fn, array);
  const MirBlock head = mir_b_new_block(b), body = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue index = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const MirValue acc = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const MirValue start[2] = {mir_b_iconst(b, 0), mir_b_iconst(b, 1)};
  mir_b_br(b, head, start, 2);
  mir_b_switch_to(b, head);
  mir_b_cond(b, mir_b_icmp(b, MCC_LT, index, mir_b_iconst(b, data->id)), body, done);
  mir_b_seal_block(b, done);
  mir_b_enter(b, body);
  const MirValue item = mir_b_emit2(b, MOP_ArrayGet, value, index, mir_imm_none(), data->elem);
  const MirValue next[2] = {mir_b_binop(b, MOP_IAdd, index, mir_b_iconst(b, 1)), combine(fn, acc, element(fn, item))};
  mir_b_br(b, head, next, 2);
  mir_b_seal_block(b, head);
  mir_b_switch_to(b, done);
  return acc;
}
