/* opt_strfast.c: inline string fast paths (`opt_strfast`: parse_int, contains, starts_with, ends_with,
 * equal, compare, scalar_text, to_bytes, scalar_at), inline slice/view fast paths (`opt_viewfast`),
 * and inline string append (`opt_appendfast`). */
#include "compiler/opt/opt_internal.h"

/* ---- parse_int ---- */

static void sf_parse_int(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirValue text = ps[0], out = ps[1];
  const MirBlock fail = mir_b_new_block(b), slow = mir_b_new_block(b), scan = mir_b_new_block(b);
  const MirBlock header = mir_b_new_block(b), body = mir_b_new_block(b), step = mir_b_new_block(b);
  const MirBlock done = mir_b_new_block(b), first = mir_b_new_block(b), long_check = mir_b_new_block(b);
  const ObStrBytes t = ob_str_bytes(b, ob_mem_slot(b, text, MIR_STR));
  const MirValue zero = mir_b_iconst(b, 0), one = mir_b_iconst(b, 1);
  mir_b_cond(b, mir_b_icmp(b, MCC_EQ, t.len, zero), fail, first);
  mir_b_enter(b, first);
  const MirValue c0 = ob_byte_at(b, t.data, zero);
  const MirValue minus = ob_icmp_k(b, MCC_EQ, c0, '-'), plus = ob_icmp_k(b, MCC_EQ, c0, '+');
  const MirValue start = mir_b_select(b, ob_or(b, minus, plus), one, zero);
  const MirValue n = mir_b_binop(b, MOP_ISub, t.len, start);
  mir_b_cond(b, mir_b_icmp(b, MCC_LE, n, zero), fail, long_check);
  mir_b_enter(b, long_check);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_GT, n, 18), slow, scan);
  mir_b_switch_to(b, scan);
  const MirVar acc = ob_ivar(b, zero), at = ob_ivar(b, start);
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  const MirValue i = mir_b_use_var(b, at);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_LT, i, t.len), body, done);
  const MirValue digit = ob_int(b, MOP_ISub, ob_byte_at(b, t.data, i), '0');
  const MirValue bad = ob_or(b, mir_b_icmp(b, MCC_LT, digit, zero), ob_icmp_k(b, MCC_GT, digit, 9));
  mir_b_cond(b, bad, fail, step);
  mir_b_enter(b, step);
  mir_b_def_var(b, acc, mir_b_binop(b, MOP_IAdd, ob_int(b, MOP_IMul, mir_b_use_var(b, acc), 10), digit));
  mir_b_def_var(b, at, ob_int(b, MOP_IAdd, i, 1));
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  mir_b_enter(b, fail);
  mir_b_ret(b, ob_flag(b, b->func.ret, 0));
  mir_b_switch_to(b, slow);
  mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 2));
  mir_b_switch_to(b, done);
  const MirValue magnitude = mir_b_use_var(b, acc);
  const MirValue negated = mir_b_emit1(b, MOP_INeg, magnitude, mir_imm_none(), MIR_INT);
  mir_b_store(b, out, mir_b_select(b, minus, negated, magnitude));
  mir_b_ret(b, ob_flag(b, b->func.ret, 1));
}

/* ---- contains ---- */

static void sf_contains(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirValue hay = ps[0], needle = ps[1];
  const MirBlock slow = mir_b_new_block(b), header = mir_b_new_block(b), body = mir_b_new_block(b);
  const MirBlock step = mir_b_new_block(b), hit = mir_b_new_block(b), miss = mir_b_new_block(b);
  const MirBlock one_byte = mir_b_new_block(b);
  const ObStrBytes h = ob_str_bytes(b, ob_mem_slot(b, hay, MIR_STR));
  const ObStrBytes n = ob_str_bytes(b, ob_mem_slot(b, needle, MIR_STR));
  const MirValue fits = ob_and(b, ob_icmp_k(b, MCC_LT, h.len, 32), ob_icmp_k(b, MCC_EQ, n.len, 1));
  mir_b_cond_enter(b, fits, one_byte, slow);
  const MirValue zero = mir_b_iconst(b, 0), c = ob_byte_at(b, n.data, zero);
  const MirVar at = ob_ivar(b, zero);
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  const MirValue i = mir_b_use_var(b, at);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_LT, i, h.len), body, miss);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_EQ, ob_byte_at(b, h.data, i), c), hit, step);
  mir_b_switch_to(b, step);
  mir_b_def_var(b, at, ob_int(b, MOP_IAdd, i, 1));
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  mir_b_switch_to(b, hit);
  mir_b_ret(b, ob_flag(b, b->func.ret, 1));
  mir_b_switch_to(b, miss);
  mir_b_ret(b, ob_flag(b, b->func.ret, 0));
  mir_b_switch_to(b, slow);
  mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 2));
}

/* ---- scalar_at and scalar_text ---- */

static MirValue sf_cont(MirBuilder *b, MirValue text, MirValue offset, int64_t k) {
  return ob_int(b, MOP_And, mir_b_str_byte(b, text, ob_int(b, MOP_IAdd, offset, k)), 0x3F);
}

static void sf_scalar_at(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[4];
  mir_b_params(b, ps, 4);
  const MirValue text = ps[0], offset = ps[1];
  const MirBlock slow = mir_b_new_block(b), ascii = mir_b_new_block(b), multi = mir_b_new_block(b);
  const MirBlock read = mir_b_new_block(b), lead_ok = mir_b_new_block(b), two = mir_b_new_block(b);
  const MirBlock wide = mir_b_new_block(b), three = mir_b_new_block(b), four = mir_b_new_block(b);
  const MirValue len = mir_b_emit1(b, MOP_StrBytes, text, mir_imm_none(), MIR_INT);
  mir_b_cond_enter(b, ob_and(b, ob_icmp_k(b, MCC_GE, offset, 0), mir_b_icmp(b, MCC_LT, offset, len)), read, slow);
  const MirValue b0 = mir_b_str_byte(b, text, offset);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_LT, b0, 128), ascii, multi);
  mir_b_ret(b, b0);
  mir_b_switch_to(b, multi);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, b0, 0xC0), lead_ok, slow);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_LT, b0, 0xE0), two, wide);
  mir_b_ret(b, ob_or(b, ob_shift(b, MSH_SHL, ob_int(b, MOP_And, b0, 0x1F), 6), sf_cont(b, text, offset, 1)));
  mir_b_switch_to(b, wide);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_LT, b0, 0xF0), three, four);
  const MirValue x3 = ob_shift(b, MSH_SHL, ob_int(b, MOP_And, b0, 0x0F), 12);
  const MirValue y3 = ob_shift(b, MSH_SHL, sf_cont(b, text, offset, 1), 6);
  mir_b_ret(b, ob_or(b, ob_or(b, x3, y3), sf_cont(b, text, offset, 2)));
  mir_b_switch_to(b, four);
  const MirValue w4 = ob_shift(b, MSH_SHL, ob_int(b, MOP_And, b0, 0x07), 18);
  const MirValue x4 = ob_shift(b, MSH_SHL, sf_cont(b, text, offset, 1), 12);
  const MirValue y4 = ob_shift(b, MSH_SHL, sf_cont(b, text, offset, 2), 6);
  mir_b_ret(b, ob_or(b, ob_or(b, ob_or(b, w4, x4), y4), sf_cont(b, text, offset, 3)));
  mir_b_enter(b, slow);
  mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 4));
}

static void sf_scalar_text(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirBlock slow = mir_b_new_block(b), ascii = mir_b_new_block(b), join = mir_b_new_block(b);
  const MirValue bytes = mir_b_add_block_param(b, join, MIR_INT, MM_BORROW);
  const MirValue length = mir_b_add_block_param(b, join, MIR_INT, MM_BORROW);
  const MirValue b0 = mir_b_str_byte(b, ps[0], ps[1]);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_LT, b0, 128), ascii, slow);
  const MirValue ascii_words[2] = {b0, mir_b_iconst(b, 1)};
  mir_b_br(b, join, ascii_words, 2);
  mir_b_enter(b, slow);
  const MirValue scalar = mir_b_call_rt(b, slow_ext, ps, 2);
  const MirValue made = ob_mem_slot(b, scalar, MIR_STR);
  const MirValue made_words[2] = {ob_load(b, made, 0, MIR_INT),
                                    ob_str_inline_len(b, ob_load(b, made, OPT_STR_WORD, MIR_INT))};
  mir_b_drop(b, scalar);
  mir_b_br(b, join, made_words, 2);
  mir_b_enter(b, join);
  const MirValue out = mir_b_slot(b, MIR_STR);
  const MirValue tagged = ob_or(b, mir_b_iconst(b, (int64_t)(UINT64_C(1) << OPT_STR_TAG_SHIFT)),
                                ob_shift(b, MSH_SHL, length, OPT_STR_INLINE_LEN_SHIFT));
  ob_store_pair(b, out, bytes, tagged);
  mir_b_ret(b, mir_b_take(b, out, MIR_STR));
}

/* ---- to_bytes and affixes ---- */

static void sf_to_bytes(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[1];
  mir_b_params(b, ps, 1);
  const MirBlock empty = mir_b_new_block(b), slow = mir_b_new_block(b);
  const ObStrBytes text = ob_str_bytes(b, ob_mem_slot(b, ps[0], MIR_STR));
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_EQ, text.len, 0), empty, slow);
  const MirValue made = mir_b_slot(b, MIR_BYTES), zero = mir_b_iconst(b, 0);
  for (int64_t word = 0; word < 3; word++) {
    mir_b_store(b, ob_add(b, made, word * OPT_STR_WORD), zero);
  }
  mir_b_ret(b, mir_b_take(b, made, MIR_BYTES));
  mir_b_switch_to(b, slow);
  mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 1));
}

static MirValue sf_diff_overlapping(MirBuilder *b, MirValue x, MirValue y, MirValue n, int64_t w) {
  const MirValue zero = mir_b_iconst(b, 0), back = ob_int(b, MOP_ISub, n, w);
  const MirValue head = mir_b_binop(b, MOP_Xor, ob_loadu(b, ob_past(b, x, zero), w), ob_loadu(b, ob_past(b, y, zero), w));
  const MirValue tail = mir_b_binop(b, MOP_Xor, ob_loadu(b, ob_past(b, x, back), w), ob_loadu(b, ob_past(b, y, back), w));
  return ob_or(b, head, tail);
}

static void sf_affix(MirBuilder *b, uint32_t slow_ext, bool end, bool equal) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirValue text = ps[0], part = ps[1];
  const MirBlock slow = mir_b_new_block(b), fits = mir_b_new_block(b), empty = mir_b_new_block(b);
  const MirBlock wide = mir_b_new_block(b), mid = mir_b_new_block(b), tiny = mir_b_new_block(b);
  const MirBlock no = mir_b_new_block(b), check = mir_b_new_block(b);
  const MirBlock four_check = mir_b_new_block(b), four = mir_b_new_block(b);
  if (equal) {
    /* Separate non-escaping slots let LLVM SROA scalarize the inline fast path. */
    const MirValue text_words = ob_mem_slot(b, text, MIR_STR), part_words = ob_mem_slot(b, part, MIR_STR);
    const MirBlock both = mir_b_new_block(b), other = mir_b_new_block(b);
    const MirValue tw1 = ob_load(b, text_words, OPT_STR_WORD, MIR_INT);
    const MirValue pw1 = ob_load(b, part_words, OPT_STR_WORD, MIR_INT);
    mir_b_cond_enter(b, ob_and(b, ob_str_is_inline(b, tw1), ob_str_is_inline(b, pw1)), both, other);
    const MirValue same_low = mir_b_icmp(b, MCC_EQ, ob_load(b, text_words, 0, MIR_INT), ob_load(b, part_words, 0, MIR_INT));
    mir_b_ret(b, ob_and(b, same_low, mir_b_icmp(b, MCC_EQ, tw1, pw1)));
    mir_b_switch_to(b, other);
  }
  const MirValue text_slot = ob_mem_slot(b, text, MIR_STR), part_slot = ob_mem_slot(b, part, MIR_STR);
  const ObStrBytes t = ob_str_bytes(b, text_slot), p = ob_str_bytes(b, part_slot);
  mir_b_cond_seal(b, mir_b_icmp(b, equal ? MCC_NE : MCC_GT, p.len, t.len), no, check);
  mir_b_switch_to(b, check);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_GT, p.len, 16), slow, fits);
  mir_b_switch_to(b, fits);
  const MirValue zero = mir_b_iconst(b, 0);
  const MirValue window = ob_past(b, t.data, end ? mir_b_binop(b, MOP_ISub, t.len, p.len) : zero);
  mir_b_cond_seal(b, mir_b_icmp(b, MCC_EQ, p.len, zero), empty, mid);
  mir_b_switch_to(b, mid);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_GE, p.len, 8), wide, four_check);
  mir_b_switch_to(b, four_check);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, p.len, 4), four, tiny);
  mir_b_switch_to(b, wide);
  mir_b_ret(b, ob_icmp_k(b, MCC_EQ, sf_diff_overlapping(b, window, p.data, p.len, 8), 0));
  mir_b_switch_to(b, four);
  mir_b_ret(b, ob_icmp_k(b, MCC_EQ, sf_diff_overlapping(b, window, p.data, p.len, 4), 0));
  mir_b_switch_to(b, tiny);
  const MirValue ks[3] = {zero, ob_shift(b, MSH_USHR, p.len, 1), ob_int(b, MOP_ISub, p.len, 1)};
  MirValue diff = zero;
  for (uint32_t k = 0; k < 3; k++) {
    diff = ob_or(b, diff, mir_b_binop(b, MOP_Xor, ob_byte_at(b, window, ks[k]), ob_byte_at(b, p.data, ks[k])));
  }
  mir_b_ret(b, ob_icmp_k(b, MCC_EQ, diff, 0));
  mir_b_switch_to(b, empty);
  mir_b_ret(b, mir_b_bconst(b, true));
  mir_b_switch_to(b, no);
  mir_b_ret(b, mir_b_bconst(b, false));
  mir_b_switch_to(b, slow);
  mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 2));
}

static void sf_starts_with(MirBuilder *b, uint32_t slow_ext) { sf_affix(b, slow_ext, false, false); }
static void sf_ends_with(MirBuilder *b, uint32_t slow_ext) { sf_affix(b, slow_ext, true, false); }
static void sf_equal(MirBuilder *b, uint32_t slow_ext) { sf_affix(b, slow_ext, false, true); }

/* ---- compare ---- */

static void sf_decide_word(MirBuilder *b, MirValue dx, MirValue dy, MirValue dd, MirValue minus, MirValue plus) {
  const MirValue shift = ob_int(b, MOP_And, mir_b_emit1(b, MOP_BitCount, dd, mir_imm_kind(MBC_CTZ), MIR_INT), -8);
  const MirValue xb = ob_int(b, MOP_And, mir_b_shift(b, MSH_USHR, dx, shift), 255);
  const MirValue yb = ob_int(b, MOP_And, mir_b_shift(b, MSH_USHR, dy, shift), 255);
  mir_b_ret(b, mir_b_select(b, mir_b_icmp(b, MCC_LT, xb, yb), minus, plus));
}

static void sf_compare_inline(MirBuilder *b, MirValue sx, MirValue sy, MirBlock wdiff, MirBlock general, MirValue minus,
                              MirValue plus) {
  const MirBlock inl = mir_b_new_block(b), inl2 = mir_b_new_block(b), lens = mir_b_new_block(b);
  const MirValue x0 = ob_load(b, sx, 0, MIR_INT), x1 = ob_load(b, sx, OPT_STR_WORD, MIR_INT);
  const MirValue y0 = ob_load(b, sy, 0, MIR_INT), y1 = ob_load(b, sy, OPT_STR_WORD, MIR_INT);
  const MirValue inline_pair = ob_icmp_k(b, MCC_EQ, ob_or(b, ob_int(b, MOP_Xor, ob_str_tag(b, x1), 1),
                                                          ob_int(b, MOP_Xor, ob_str_tag(b, y1), 1)), 0);
  mir_b_cond_enter(b, inline_pair, inl, general);
  const MirValue first = mir_b_binop(b, MOP_Xor, x0, y0);
  const MirValue first_args[3] = {x0, y0, first};
  mir_b_br_if(b, ob_icmp_k(b, MCC_EQ, first, 0), inl2, NULL, 0, wdiff, first_args, 3);
  mir_b_enter(b, inl2);
  const int64_t bytes_mask = ((int64_t)1 << OPT_STR_INLINE_LEN_SHIFT) - 1;
  const MirValue m1 = ob_int(b, MOP_And, x1, bytes_mask), m2 = ob_int(b, MOP_And, y1, bytes_mask);
  const MirValue second = mir_b_binop(b, MOP_Xor, m1, m2);
  const MirValue second_args[3] = {m1, m2, second};
  mir_b_br_if(b, ob_icmp_k(b, MCC_EQ, second, 0), lens, NULL, 0, wdiff, second_args, 3);
  mir_b_enter(b, lens);
  const MirValue lx = ob_str_inline_len(b, x1), ly = ob_str_inline_len(b, y1);
  const MirValue more_or_same = mir_b_select(b, mir_b_icmp(b, MCC_GT, lx, ly), plus, mir_b_iconst(b, 0));
  mir_b_ret(b, mir_b_select(b, mir_b_icmp(b, MCC_LT, lx, ly), minus, more_or_same));
}

static void sf_compare(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirBlock scan = mir_b_new_block(b), slow = mir_b_new_block(b), head = mir_b_new_block(b);
  const MirBlock body = mir_b_new_block(b), step = mir_b_new_block(b), tail = mir_b_new_block(b);
  const MirBlock general = mir_b_new_block(b), wdiff = mir_b_new_block(b);
  const MirValue minus = mir_b_iconst(b, -1), plus = mir_b_iconst(b, 1), zero = mir_b_iconst(b, 0);
  const MirValue sx = ob_mem_slot(b, ps[0], MIR_STR), sy = ob_mem_slot(b, ps[1], MIR_STR);
  const MirValue dx = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW);
  const MirValue dy = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW);
  const MirValue dd = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW);
  sf_compare_inline(b, sx, sy, wdiff, general, minus, plus);
  mir_b_switch_to(b, wdiff);
  sf_decide_word(b, dx, dy, dd, minus, plus);
  mir_b_switch_to(b, general);
  const ObStrBytes xs = ob_str_bytes(b, sx), ys = ob_str_bytes(b, sy);
  const MirValue shorter = mir_b_icmp(b, MCC_LT, xs.len, ys.len);
  const MirValue n = mir_b_select(b, shorter, xs.len, ys.len);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_GT, n, 16), slow, scan);
  mir_b_switch_to(b, slow);
  mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 2));
  mir_b_switch_to(b, scan);
  const MirValue i = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const MirBlock whead = mir_b_new_block(b), wbody = mir_b_new_block(b), wstep = mir_b_new_block(b);
  const MirValue w = mir_b_add_block_param(b, whead, MIR_INT, MM_BORROW);
  mir_b_br(b, whead, &zero, 1);
  mir_b_switch_to(b, whead);
  const MirValue end = ob_int(b, MOP_IAdd, w, 8);
  mir_b_br_if(b, mir_b_icmp(b, MCC_LE, end, n), wbody, NULL, 0, head, &w, 1);
  mir_b_enter(b, wbody);
  const MirValue xw = ob_loadu(b, ob_past(b, xs.data, w), 8), yw = ob_loadu(b, ob_past(b, ys.data, w), 8);
  const MirValue diff = mir_b_binop(b, MOP_Xor, xw, yw);
  const MirValue word_args[3] = {xw, yw, diff};
  mir_b_br_if(b, ob_icmp_k(b, MCC_EQ, diff, 0), wstep, NULL, 0, wdiff, word_args, 3);
  mir_b_seal_block(b, wstep);
  mir_b_seal_block(b, wdiff);
  mir_b_switch_to(b, wstep);
  mir_b_br(b, whead, &end, 1);
  mir_b_seal_block(b, whead);
  mir_b_switch_to(b, head);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_LT, i, n), body, tail);
  const MirValue xb = ob_byte_at(b, xs.data, i), yb = ob_byte_at(b, ys.data, i);
  const MirBlock differ = mir_b_new_block(b);
  mir_b_cond_seal(b, mir_b_icmp(b, MCC_EQ, xb, yb), step, differ);
  mir_b_switch_to(b, differ);
  mir_b_ret(b, mir_b_select(b, mir_b_icmp(b, MCC_LT, xb, yb), minus, plus));
  mir_b_switch_to(b, step);
  const MirValue next = ob_int(b, MOP_IAdd, i, 1);
  mir_b_br(b, head, &next, 1);
  mir_b_seal_block(b, head);
  mir_b_switch_to(b, tail);
  const MirValue tail_cmp = mir_b_select(b, mir_b_icmp(b, MCC_GT, xs.len, ys.len), plus, zero);
  mir_b_ret(b, mir_b_select(b, shorter, minus, tail_cmp));
}

typedef struct SfKind {
  uint8_t role;
  const char *name;
  uint32_t nparams;
  MirTy params[4], ret;
  void (*build)(MirBuilder *b, uint32_t slow_ext);
} SfKind;

static const SfKind sf_kinds[] = {
    {MR_STRING_PARSE_INT, "parse_int", 2, {MIR_STR, MIR_PTR}, MIR_BOOL, sf_parse_int},
    {MR_STRING_CONTAINS, "contains_byte", 2, {MIR_STR, MIR_STR}, MIR_BOOL, sf_contains},
    {MR_STRING_STARTS_WITH, "starts_with", 2, {MIR_STR, MIR_STR}, MIR_BOOL, sf_starts_with},
    {MR_STRING_ENDS_WITH, "ends_with", 2, {MIR_STR, MIR_STR}, MIR_BOOL, sf_ends_with},
    {MR_STRING_EQ, "string_equal", 2, {MIR_STR, MIR_STR}, MIR_BOOL, sf_equal},
    {MR_STRING_COMPARE, "string_compare", 2, {MIR_STR, MIR_STR}, MIR_INT, sf_compare},
    {MR_STRING_SCALAR_TEXT, "scalar_text", 2, {MIR_STR, MIR_INT}, MIR_STR, sf_scalar_text},
    {MR_STRING_TO_BYTES, "to_bytes", 1, {MIR_STR}, MIR_BYTES, sf_to_bytes},
    {MR_STRING_SCALAR_AT, "scalar_at", 4, {MIR_STR, MIR_INT, MIR_BOOL, MIR_INT}, MIR_INT, sf_scalar_at},
};

static const SfKind *sf_kind_of(const MirExtern *e) {
  for (uint32_t k = 0; k < sizeof sf_kinds / sizeof *sf_kinds; k++) {
    const SfKind *kind = &sf_kinds[k];
    const bool flag = kind->ret == MIR_BOOL && e->ret == MIR_UINT8;
    if (kind->role != e->role || kind->nparams != e->nparams || (kind->ret != e->ret && !flag)) {
      continue;
    }
    bool same = true;
    for (uint32_t p = 0; p < kind->nparams && same; p++) {
      same = kind->params[p] == e->params[p].ty;
    }
    return same ? kind : NULL;
  }
  return NULL;
}

bool opt_strfast(MirModule *m) {
  const uint32_t original = (uint32_t)m->funcs.len;
  uint32_t helpers[sizeof sf_kinds / sizeof *sf_kinds];
  __builtin_memset(helpers, 0xff, sizeof helpers);
  bool changed = false;
  for (uint32_t fi = 0; fi < original; fi++) {
    for (uint32_t bi = 0; bi < m->funcs.ptr[fi].blocks.len; bi++) {
      for (uint32_t ii = 0; ii < m->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
        MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        const SfKind *kind = inst->op == MOP_CallRt ? sf_kind_of(&m->externs.ptr[inst->imm.a]) : NULL;
        if (kind == NULL) {
          continue;
        }
        uint32_t *helper = &helpers[kind - sf_kinds];
        if (*helper == MIR_NONE) {
          MirParam params[4];
          for (uint32_t p = 0; p < kind->nparams; p++) {
            params[p] = (MirParam){kind->params[p], MM_BORROW};
          }
          MirBuilder b;
          mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text(kind->name)), params, kind->nparams,
                               m->externs.ptr[inst->imm.a].ret);
          kind->build(&b, inst->imm.a);
          *helper = ob_finish(&b);
          inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        }
        if (*helper != MIR_NONE) {
          inst->op = MOP_Call;
          inst->imm = (MirImm){.tag = MI_FUNC, .a = *helper};
          changed = true;
        }
      }
    }
  }
  return changed;
}

/* ---- opt_viewfast ---- */

typedef struct VfView {
  MirValue text, start, end, out, slot, w1;
  MirBlock slow;
} VfView;

static void vf_inline_guard(MirBuilder *b, const VfView *v) {
  const MirValue len = ob_str_inline_len(b, v->w1), zero = mir_b_iconst(b, 0);
  const MirValue low = ob_load(b, v->slot, 0, MIR_INT);
  const MirValue high = ob_int(b, MOP_And, v->w1, ((int64_t)1 << OPT_STR_INLINE_LEN_SHIFT) - 1);
  const MirValue top_bits = ob_int(b, MOP_And, ob_or(b, low, high), (int64_t)0x8080808080808080ULL);
  const MirValue ok[4] = {mir_b_icmp(b, MCC_GE, v->start, zero), mir_b_icmp(b, MCC_LE, v->start, v->end),
                          mir_b_icmp(b, MCC_LE, v->end, len), mir_b_icmp(b, MCC_EQ, top_bits, zero)};
  mir_b_cond_enter(b, ob_all(b, ok, 4), mir_b_new_block(b), v->slow);
}

static MirValue vf_boundary(MirBuilder *b, MirValue bytes, MirValue at) {
  return ob_icmp_k(b, MCC_NE, ob_int(b, MOP_And, ob_byte_at(b, bytes, at), 0xC0), 0x80);
}

static void vf_flat_guard(MirBuilder *b, const VfView *v) {
  const MirValue w1 = ob_load(b, v->slot, OPT_STR_WORD, MIR_INT), zero = mir_b_iconst(b, 0);
  const MirValue flagged = mir_b_icmp(b, MCC_NE, ob_int(b, MOP_And, w1, OPT_STR_ASCII), zero);
  const MirValue len = ob_str_flat_len(b, w1);
  const MirValue ok[4] = {ob_icmp_k(b, MCC_NE, ob_str_tag(b, w1), 1), mir_b_icmp(b, MCC_GE, v->start, zero),
                          mir_b_icmp(b, MCC_LE, v->start, v->end), mir_b_icmp(b, MCC_LE, v->end, len)};
  const MirBlock fast = mir_b_new_block(b), bounded = mir_b_new_block(b), scan = mir_b_new_block(b);
  const MirBlock after_start = mir_b_new_block(b), check_start = mir_b_new_block(b), check_end = mir_b_new_block(b);
  mir_b_cond(b, ob_all(b, ok, 4), bounded, v->slow);
  mir_b_enter(b, bounded);
  mir_b_cond(b, flagged, fast, scan);
  mir_b_enter(b, scan);
  const MirValue bytes = ob_load(b, v->slot, 0, MIR_PTR);
  mir_b_cond(b, mir_b_icmp(b, MCC_EQ, v->start, len), fast, check_start);
  mir_b_enter(b, check_start);
  mir_b_cond(b, vf_boundary(b, bytes, v->start), after_start, v->slow);
  mir_b_enter(b, after_start);
  mir_b_cond(b, mir_b_icmp(b, MCC_EQ, v->end, len), fast, check_end);
  mir_b_enter(b, check_end);
  mir_b_cond(b, vf_boundary(b, bytes, v->end), fast, v->slow);
  mir_b_enter(b, fast);
}

static void vf_short_block(MirBuilder *b, const VfView *v, MirValue p, MirValue n) {
  const MirBlock big = mir_b_new_block(b), rest = mir_b_new_block(b), mid = mir_b_new_block(b);
  const MirBlock tiny = mir_b_new_block(b), small = mir_b_new_block(b), join = mir_b_new_block(b);
  const MirValue zero = mir_b_iconst(b, 0);
  const MirVar low = ob_ivar(b, zero), high = ob_ivar(b, zero);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, n, 8), big, rest);
  const MirValue tail8 = ob_loadu(b, ob_past(b, p, ob_int(b, MOP_ISub, n, 8)), 8);
  const MirValue by8 = ob_shift(b, MSH_SHL, mir_b_binop(b, MOP_ISub, mir_b_iconst(b, 15), n), 3);
  mir_b_def_var(b, low, ob_loadu(b, p, 8));
  mir_b_def_var(b, high, mir_b_shift(b, MSH_USHR, ob_shift(b, MSH_USHR, tail8, 8), by8));
  mir_b_jmp(b, join);
  mir_b_switch_to(b, rest);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, n, 4), mid, tiny);
  const MirValue back4 = ob_int(b, MOP_ISub, n, 4), tail4 = ob_loadu(b, ob_past(b, p, back4), 4);
  mir_b_def_var(b, low, ob_or(b, ob_loadu(b, p, 4), mir_b_shift(b, MSH_SHL, tail4, ob_shift(b, MSH_SHL, back4, 3))));
  mir_b_jmp(b, join);
  mir_b_switch_to(b, tiny);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_GT, n, zero), small, join);
  const MirValue half = ob_shift(b, MSH_USHR, n, 1), last_at = ob_int(b, MOP_ISub, n, 1);
  const MirValue mid_up = mir_b_shift(b, MSH_SHL, ob_byte_at(b, p, half), ob_shift(b, MSH_SHL, half, 3));
  const MirValue last_up = mir_b_shift(b, MSH_SHL, ob_byte_at(b, p, last_at), ob_shift(b, MSH_SHL, last_at, 3));
  mir_b_def_var(b, low, ob_or(b, ob_or(b, ob_loadu(b, p, 1), mid_up), last_up));
  mir_b_jmp(b, join);
  mir_b_enter(b, join);
  const MirValue tagged = ob_int(b, MOP_Or, ob_shift(b, MSH_SHL, n, OPT_STR_INLINE_LEN_SHIFT), (int64_t)1 << OPT_STR_TAG_SHIFT);
  ob_store_pair(b, v->out, mir_b_use_var(b, low), ob_or(b, tagged, mir_b_use_var(b, high)));
}

typedef enum VfKind { VK_NONE, VK_STRING_VIEW, VK_STRING_SLICE, VK_STRING_VIEW_VALUE, VK_BYTES_VIEW } VfKind;

/* The bounds of a view or slice are one word, declared `Int` or `UInt`; the helpers compare them as an `Int` and pass
 * them to the slow call as they came. */
static MirValue vf_word(MirBuilder *b, MirTy ty, MirValue v) {
  return ty == MIR_UINT64 ? mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_INT) : v;
}

static uint32_t vf_build(MirModule *m, uint32_t slow_ext, VfKind kind) {
  const bool borrowed = kind == VK_STRING_VIEW_VALUE, slice = kind == VK_STRING_SLICE || borrowed;
  const MirTy bound = m->externs.ptr[slow_ext].params[1].ty;
  const MirParam params[4] = {{MIR_STR, MM_BORROW}, {bound, MM_BORROW}, {bound, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b;
  mir_b_init_fast_path(
      &b, m, mir_name(m, ms_span_of_text(borrowed ? "string_view_value" : slice ? "string_slice" : "string_view")),
      params, slice ? 3 : 4, slice ? MIR_STR : MIR_VOID);
  b.func.ret_borrowed = borrowed;
  b.func.ret_view = borrowed;
  MirValue ps[4];
  mir_b_params(&b, ps, slice ? 3 : 4);
  VfView v = {ps[0], vf_word(&b, bound, ps[1]), vf_word(&b, bound, ps[2]), slice ? mir_b_slot(&b, MIR_STR) : ps[3], ob_mem_slot(&b, ps[0], MIR_STR), 0,
              mir_b_new_block(&b)};
  v.w1 = ob_load(&b, v.slot, OPT_STR_WORD, MIR_INT);
  const MirBlock join = mir_b_new_block(&b), flat_block = mir_b_new_block(&b), inline_block = mir_b_new_block(&b);
  const MirValue result = slice ? mir_b_add_block_param(&b, join, MIR_STR, borrowed ? MM_BORROW : MM_MOVE) : MIR_NONE;
  mir_b_cond_seal(&b, ob_str_is_inline(&b, v.w1), inline_block, flat_block);
  const MirBlock short_block = mir_b_new_block(&b);
  const MirBlock long_block = kind == VK_STRING_SLICE ? v.slow : mir_b_new_block(&b);
  const MirValue short_p = mir_b_add_block_param(&b, short_block, MIR_PTR, MM_BORROW);
  const MirValue short_n = mir_b_add_block_param(&b, short_block, MIR_INT, MM_BORROW);
  mir_b_switch_to(&b, inline_block);
  vf_inline_guard(&b, &v);
  const MirValue inline_args[2] = {ob_past(&b, v.slot, v.start), mir_b_binop(&b, MOP_ISub, v.end, v.start)};
  mir_b_br(&b, short_block, inline_args, 2);
  mir_b_switch_to(&b, flat_block);
  vf_flat_guard(&b, &v);
  const MirValue flat_from = ob_past(&b, ob_load(&b, v.slot, 0, MIR_PTR), v.start);
  const MirValue flat_n = mir_b_binop(&b, MOP_ISub, v.end, v.start);
  const MirValue flat_args[2] = {flat_from, flat_n};
  mir_b_br_if(&b, ob_icmp_k(&b, MCC_LE, flat_n, OPT_STR_INLINE_MAX), short_block, flat_args, 2, long_block, NULL, 0);
  mir_b_seal_block(&b, short_block);
  if (kind != VK_STRING_SLICE) {
    mir_b_enter(&b, long_block);
    ob_store_pair(&b, v.out, flat_from, ob_int(&b, MOP_Or, flat_n, (int64_t)(3ULL << OPT_STR_TAG_SHIFT)));
    const MirValue view = slice ? mir_b_load_or_take(&b, v.out, MIR_STR, !b.func.ret_borrowed) : MIR_NONE;
    mir_b_br(&b, join, slice ? &view : NULL, slice ? 1 : 0);
  }
  mir_b_switch_to(&b, short_block);
  vf_short_block(&b, &v, short_p, short_n);
  const MirValue piece = slice ? mir_b_load_or_take(&b, v.out, MIR_STR, !b.func.ret_borrowed) : MIR_NONE;
  mir_b_br(&b, join, slice ? &piece : NULL, slice ? 1 : 0);
  mir_b_enter(&b, v.slow);
  const MirValue copy = mir_b_call_rt(&b, slow_ext, ps, slice ? 3 : 4);
  mir_b_br(&b, join, slice ? &copy : NULL, slice ? 1 : 0);
  mir_b_enter(&b, join);
  mir_b_ret(&b, slice ? result : mir_b_unit(&b));
  return ob_finish(&b);
}

static uint32_t vf_build_bytes(MirModule *m, uint32_t slow_ext, MirTy bytes_ty) {
  const MirTy bound = m->externs.ptr[slow_ext].params[1].ty;
  const MirParam params[4] = {{bytes_ty, MM_BORROW}, {bound, MM_BORROW}, {bound, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text(bytes_ty == MIR_PTR ? "bytes_view_at" : "bytes_view")),
                       params, 4, MIR_VOID);
  MirValue ps[4];
  mir_b_params(&b, ps, 4);
  const MirBlock fast = mir_b_new_block(&b), slow = mir_b_new_block(&b), join = mir_b_new_block(&b);
  const MirValue list = ob_mem_slot(&b, ps[0], bytes_ty), len = ob_load(&b, list, OPT_STR_WORD, MIR_INT);
  const MirValue zero = mir_b_iconst(&b, 0);
  const MirValue from = vf_word(&b, bound, ps[1]), upto = vf_word(&b, bound, ps[2]);
  const MirValue ok[3] = {mir_b_icmp(&b, MCC_GE, from, zero), mir_b_icmp(&b, MCC_LT, from, upto),
                          mir_b_icmp(&b, MCC_LE, upto, len)};
  mir_b_cond_enter(&b, ob_all(&b, ok, 3), fast, slow);
  ob_store_pair(&b, ps[3], ob_past(&b, ob_load(&b, list, 0, MIR_PTR), from), mir_b_binop(&b, MOP_ISub, upto, from));
  mir_b_store(&b, ob_add(&b, ps[3], (int64_t)2 * OPT_STR_WORD), zero);
  mir_b_jmp(&b, join);
  mir_b_switch_to(&b, slow);
  (void)mir_b_call_rt(&b, slow_ext, ps, 4);
  mir_b_jmp(&b, join);
  mir_b_enter(&b, join);
  mir_b_ret(&b, mir_b_unit(&b));
  return ob_finish(&b);
}

static bool vf_is_bound(MirTy ty) { return ty == MIR_INT || ty == MIR_UINT64; }

static VfKind vf_kind(const MirExtern *e) {
  if ((e->role == MR_STRING_SLICE || e->role == MR_VIEW_RESULT) && e->nparams == 3 && e->ret == MIR_STR &&
      e->params[0].ty == MIR_STR && vf_is_bound(e->params[1].ty) && e->params[2].ty == e->params[1].ty) {
    return e->role == MR_VIEW_RESULT ? VK_STRING_VIEW_VALUE : VK_STRING_SLICE;
  }
  if (e->role != MR_BORROWS_ARGUMENT || e->nparams != 4 || e->ret != MIR_VOID || !vf_is_bound(e->params[1].ty) ||
      e->params[2].ty != e->params[1].ty || e->params[3].ty != MIR_PTR) {
    return VK_NONE;
  }
  return e->params[0].ty == MIR_STR ? VK_STRING_VIEW
         : (e->params[0].ty == MIR_BYTES || e->params[0].ty == MIR_PTR) ? VK_BYTES_VIEW
                                                                        : VK_NONE;
}

bool opt_viewfast(MirModule *m) {
  const uint32_t original = (uint32_t)m->funcs.len;
  OptCache helpers = {0};
  bool changed = false;
  for (uint32_t fi = 0; fi < original; fi++) {
    for (uint32_t bi = 0; bi < m->funcs.ptr[fi].blocks.len; bi++) {
      for (uint32_t ii = 0; ii < m->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
        MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        const VfKind kind = inst->op == MOP_CallRt ? vf_kind(&m->externs.ptr[inst->imm.a]) : VK_NONE;
        if (kind == VK_NONE) {
          continue;
        }
        const MirTy ty = m->externs.ptr[inst->imm.a].params[0].ty;
        const uint64_t key[3] = {kind, ty, m->externs.ptr[inst->imm.a].params[1].ty};
        uint32_t helper = opt_cache_get(&helpers, key, 3);
        if (helper == MIR_NONE) {
          helper = kind == VK_BYTES_VIEW ? vf_build_bytes(m, inst->imm.a, ty) : vf_build(m, inst->imm.a, kind);
          if (helper == MIR_NONE) {
            continue;
          }
          opt_cache_put(&m->arena, &helpers, key, 3, helper);
          inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        }
        inst->op = MOP_Call;
        inst->imm = (MirImm){.tag = MI_FUNC, .a = helper};
        changed = true;
      }
    }
  }
  return changed;
}

/* ---- opt_appendfast ---- */

enum { AF_MAX_PIECE = 16 };

static void af_copy_ends(MirBuilder *b, MirValue src, MirValue dst, MirValue n, int64_t width, MirBlock done) {
  const MirValue back = ob_int(b, MOP_ISub, n, width);
  ob_storeu(b, dst, ob_loadu(b, src, width), width);
  ob_storeu(b, ob_past(b, dst, back), ob_loadu(b, ob_past(b, src, back), width), width);
  mir_b_jmp(b, done);
}

static void af_copy_short(MirBuilder *b, MirValue src, MirValue dst, MirValue n) {
  const MirBlock big = mir_b_new_block(b), rest = mir_b_new_block(b), mid = mir_b_new_block(b);
  const MirBlock small = mir_b_new_block(b), done = mir_b_new_block(b);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, n, 8), big, rest);
  af_copy_ends(b, src, dst, n, 8, done);
  mir_b_switch_to(b, rest);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, n, 4), mid, small);
  af_copy_ends(b, src, dst, n, 4, done);
  mir_b_switch_to(b, small);
  const MirValue half = ob_shift(b, MSH_USHR, n, 1), last = ob_int(b, MOP_ISub, n, 1);
  ob_storeu(b, dst, ob_loadu(b, src, 1), 1);
  ob_storeu(b, ob_past(b, dst, half), ob_loadu(b, ob_past(b, src, half), 1), 1);
  ob_storeu(b, ob_past(b, dst, last), ob_loadu(b, ob_past(b, src, last), 1), 1);
  mir_b_jmp(b, done);
  mir_b_enter(b, done);
}

static uint32_t af_build(MirModule *m, uint32_t slow) {
  const MirParam params[2] = {{MIR_STR, MM_MOVE}, {MIR_STR, MM_BORROW}};
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("string_append_fast")), params, 2, MIR_STR);
  MirValue ps[2];
  mir_b_params(&b, ps, 2);
  const MirBlock fast = mir_b_new_block(&b), slow_block = mir_b_new_block(&b);
  const MirValue sa = mir_b_slot_with(&b, MIR_STR, ps[0], true), sb = mir_b_slot_with(&b, MIR_STR, ps[1], false);
  const MirValue aw0 = ob_load(&b, sa, 0, MIR_INT), aw1 = ob_load(&b, sa, 8, MIR_INT);
  const MirValue bw0 = ob_load(&b, sb, 0, MIR_INT), bw1 = ob_load(&b, sb, 8, MIR_INT);
  const MirValue zero = mir_b_iconst(&b, 0), la = ob_str_flat_len(&b, aw1), inline_piece = ob_str_is_inline(&b, bw1);
  const MirValue lb = mir_b_select(&b, inline_piece, ob_str_inline_len(&b, bw1), ob_str_flat_len(&b, bw1));
  const MirValue spare = ob_int(&b, MOP_And, ob_shift(&b, MSH_USHR, aw1, OPT_STR_SPARE_SHIFT), OPT_STR_SPARE_FIELD);
  const MirValue end = mir_b_binop(&b, MOP_IAdd, aw0, la);
  const MirValue apart = ob_or(&b, inline_piece, ob_or(&b, mir_b_icmp(&b, MCC_LT, bw0, aw0), mir_b_icmp(&b, MCC_GT, bw0, end)));
  const MirValue bits_ascii = mir_b_icmp(&b, MCC_EQ, ob_or(&b, ob_int(&b, MOP_And, bw0, (int64_t)UINT64_C(0x8080808080808080)),
                                                           ob_int(&b, MOP_And, bw1, INT64_C(0x0080808080808080))), zero);
  const MirValue ascii = ob_or(&b, mir_b_icmp(&b, MCC_EQ, ob_int(&b, MOP_And, aw1, OPT_STR_ASCII), zero),
                               mir_b_select(&b, inline_piece, bits_ascii,
                                            mir_b_icmp(&b, MCC_NE, ob_int(&b, MOP_And, bw1, OPT_STR_ASCII), zero)));
  const MirValue conds[7] = {mir_b_icmp(&b, MCC_EQ, ob_str_tag(&b, aw1), zero), mir_b_icmp(&b, MCC_GT, la, zero),
                             mir_b_icmp(&b, MCC_GT, lb, zero), ob_icmp_k(&b, MCC_LE, lb, AF_MAX_PIECE),
                             mir_b_icmp(&b, MCC_GE, spare, lb), apart, ascii};
  mir_b_cond_enter(&b, ob_all(&b, conds, 7), fast, slow_block);
  const MirValue from = mir_b_select(&b, inline_piece, sb, ob_load(&b, sb, 0, MIR_PTR));
  af_copy_short(&b, from, ob_past(&b, ob_load(&b, sa, 0, MIR_PTR), la), lb);
  const MirValue tagged = mir_b_binop(&b, MOP_ISub, mir_b_binop(&b, MOP_IAdd, aw1, lb), ob_shift(&b, MSH_SHL, lb, OPT_STR_SPARE_SHIFT));
  mir_b_store(&b, ob_add(&b, sa, 8), tagged);
  mir_b_ret(&b, mir_b_take(&b, sa, MIR_STR));
  mir_b_switch_to(&b, slow_block);
  const MirValue taken[2] = {mir_b_take(&b, sa, MIR_STR), ps[1]};
  mir_b_ret(&b, mir_b_call_rt(&b, slow, taken, 2));
  return ob_finish(&b);
}

bool opt_appendfast(MirModule *m) {
  uint32_t slow = MIR_NONE;
  for (uint32_t fi = 0; fi < m->funcs.len && slow == MIR_NONE; fi++) {
    if (m->funcs.ptr[fi].inline_hint == MINL_ALWAYS) continue;
    for (uint32_t bi = 0; bi < m->funcs.ptr[fi].blocks.len && slow == MIR_NONE; bi++) {
      for (uint32_t ii = 0; ii < m->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        if (opt_ext_role(m, inst) == MR_STRING_APPEND) {
          slow = inst->imm.a;
          break;
        }
      }
    }
  }
  const uint32_t original = (uint32_t)m->funcs.len;
  const uint32_t helper = slow == MIR_NONE ? MIR_NONE : af_build(m, slow);
  if (helper == MIR_NONE) {
    return false;
  }
  for (uint32_t fi = 0; fi < original; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    if (f->inline_hint == MINL_ALWAYS) continue;
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
        if (opt_ext_role(m, inst) == MR_STRING_APPEND) {
          inst->op = MOP_Call;
          inst->imm = (MirImm){.tag = MI_FUNC, .a = helper};
        }
      }
    }
  }
  return true;
}
