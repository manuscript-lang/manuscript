/* opt_strfast.c: inline string fast paths (`opt_strfast`: parse_int, contains, starts_with, ends_with, equal,
 * compare, scalar_text, to_bytes, scalar_at) and inline slice/view fast paths (`opt_viewfast`). */
#include "compiler/opt/opt_internal.h"

static MirValue sf_slot_of(MirBuilder *b, MirValue text) { return mir_b_slot_with(b, MIR_STR, text, false); }

static void sf_store_words(MirBuilder *b, MirValue out, MirValue lo, MirValue hi) {
  mir_b_store(b, out, lo);
  mir_b_store(b, ob_add(b, out, OPT_STR_WORD), hi);
}

typedef struct SfBytes {
  MirValue data, len;
} SfBytes;

static SfBytes sf_bytes_of(MirBuilder *b, MirValue s) {
  const MirValue w0 = ob_load(b, s, 0, MIR_PTR);
  const MirValue w1 = ob_load(b, s, OPT_STR_WORD, MIR_INT);
  const MirValue is_inline = ob_icmp_k(b, MCC_EQ, ob_int(b, MOP_Ushr, w1, OPT_STR_TAG_SHIFT), 1);
  const MirValue shorter = ob_int(b, MOP_And, ob_int(b, MOP_Ushr, w1, OPT_STR_INLINE_LEN_SHIFT), OPT_STR_INLINE_MAX);
  const MirValue longer = ob_int(b, MOP_And, w1, OPT_STR_LEN_MASK);
  return (SfBytes){mir_b_select(b, is_inline, s, w0), mir_b_select(b, is_inline, shorter, longer)};
}

static MirValue sf_byte_at(MirBuilder *b, MirValue p, MirValue i) { return ob_loadu(b, ob_past(b, p, i), 1); }

static MirValue sf_byte_of_text(MirBuilder *b, MirValue text, MirValue at) {
  return mir_b_emit2(b, MOP_StrByte, text, at, mir_imm_none(), MIR_INT);
}

static void sf_call_slow(MirBuilder *b, uint32_t slow_ext, const MirValue *args, uint32_t nargs) {
  mir_b_ret(b, mir_b_call_rt(b, slow_ext, args, nargs));
}

/* ---- parse_int ---- */

static void sf_parse_int(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirValue text = ps[0], out = ps[1];
  const MirBlock fail = mir_b_new_block(b), slow = mir_b_new_block(b), scan = mir_b_new_block(b);
  const MirBlock header = mir_b_new_block(b), body = mir_b_new_block(b), step = mir_b_new_block(b);
  const MirBlock done = mir_b_new_block(b), first = mir_b_new_block(b), long_check = mir_b_new_block(b);
  const SfBytes t = sf_bytes_of(b, sf_slot_of(b, text));
  const MirValue zero = mir_b_iconst(b, 0), one = mir_b_iconst(b, 1);
  mir_b_cond(b, mir_b_icmp(b, MCC_EQ, t.len, zero), fail, first);
  mir_b_enter(b, first);
  const MirValue c0 = sf_byte_at(b, t.data, zero);
  const MirValue minus = ob_icmp_k(b, MCC_EQ, c0, '-');
  const MirValue plus = ob_icmp_k(b, MCC_EQ, c0, '+');
  const MirValue yes = mir_b_bconst(b, true);
  const MirValue has_sign = mir_b_select(b, minus, yes, plus);
  const MirValue start = mir_b_select(b, has_sign, one, zero);
  const MirValue n = mir_b_binop(b, MOP_ISub, t.len, start);
  mir_b_cond(b, mir_b_icmp(b, MCC_LE, n, zero), fail, long_check);
  mir_b_enter(b, long_check);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_GT, n, 18), slow, scan);
  mir_b_switch_to(b, scan);
  const MirVar acc = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  const MirVar at = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  mir_b_def_var(b, acc, zero);
  mir_b_def_var(b, at, start);
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  const MirValue i = mir_b_use_var(b, at);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_LT, i, t.len), body, done);
  const MirValue digit = ob_int(b, MOP_ISub, sf_byte_at(b, t.data, i), '0');
  const MirValue below = mir_b_icmp(b, MCC_LT, digit, zero);
  const MirValue above = ob_icmp_k(b, MCC_GT, digit, 9);
  mir_b_cond(b, mir_b_select(b, below, yes, above), fail, step);
  mir_b_enter(b, step);
  const MirValue sum = mir_b_binop(b, MOP_IAdd, ob_int(b, MOP_IMul, mir_b_use_var(b, acc), 10), digit);
  mir_b_def_var(b, acc, sum);
  mir_b_def_var(b, at, ob_int(b, MOP_IAdd, i, 1));
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  mir_b_enter(b, fail);
  mir_b_ret(b, ob_flag(b, b->func.ret, 0));
  mir_b_switch_to(b, slow);
  const MirValue rest[2] = {text, out};
  sf_call_slow(b, slow_ext, rest, 2);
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
  const SfBytes h = sf_bytes_of(b, sf_slot_of(b, hay));
  const SfBytes n = sf_bytes_of(b, sf_slot_of(b, needle));
  const MirValue fits = ob_and(b, ob_icmp_k(b, MCC_LT, h.len, 32), ob_icmp_k(b, MCC_EQ, n.len, 1));
  mir_b_cond_enter(b, fits, one_byte, slow);
  const MirValue zero = mir_b_iconst(b, 0);
  const MirValue c = sf_byte_at(b, n.data, zero);
  const MirVar at = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  mir_b_def_var(b, at, zero);
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  const MirValue i = mir_b_use_var(b, at);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_LT, i, h.len), body, miss);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_EQ, sf_byte_at(b, h.data, i), c), hit, step);
  mir_b_switch_to(b, step);
  mir_b_def_var(b, at, ob_int(b, MOP_IAdd, i, 1));
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  mir_b_switch_to(b, hit);
  mir_b_ret(b, ob_flag(b, b->func.ret, 1));
  mir_b_switch_to(b, miss);
  mir_b_ret(b, ob_flag(b, b->func.ret, 0));
  mir_b_switch_to(b, slow);
  const MirValue rest[2] = {hay, needle};
  sf_call_slow(b, slow_ext, rest, 2);
}

/* ---- scalar_at and scalar_text ---- */

static MirValue sf_continuation(MirBuilder *b, MirValue text, MirValue offset, int64_t k) {
  return ob_int(b, MOP_And, sf_byte_of_text(b, text, ob_int(b, MOP_IAdd, offset, k)), 0x3F);
}

static void sf_decode(MirBuilder *b, MirValue text, MirValue offset, MirValue b0, MirBlock slow) {
  const MirBlock lead_ok = mir_b_new_block(b), two = mir_b_new_block(b), wide = mir_b_new_block(b);
  const MirBlock three = mir_b_new_block(b), four = mir_b_new_block(b);
  mir_b_cond(b, ob_icmp_k(b, MCC_GE, b0, 0xC0), lead_ok, slow);
  mir_b_enter(b, lead_ok);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_LT, b0, 0xE0), two, wide);
  MirValue r = mir_b_binop(b, MOP_Or, ob_int(b, MOP_Shl, ob_int(b, MOP_And, b0, 0x1F), 6), sf_continuation(b, text, offset, 1));
  mir_b_ret(b, r);
  mir_b_switch_to(b, wide);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_LT, b0, 0xF0), three, four);
  const MirValue x = ob_int(b, MOP_Shl, ob_int(b, MOP_And, b0, 0x0F), 12);
  const MirValue y = ob_int(b, MOP_Shl, sf_continuation(b, text, offset, 1), 6);
  r = mir_b_binop(b, MOP_Or, mir_b_binop(b, MOP_Or, x, y), sf_continuation(b, text, offset, 2));
  mir_b_ret(b, r);
  mir_b_switch_to(b, four);
  const MirValue w = ob_int(b, MOP_Shl, ob_int(b, MOP_And, b0, 0x07), 18);
  const MirValue x4 = ob_int(b, MOP_Shl, sf_continuation(b, text, offset, 1), 12);
  const MirValue y4 = ob_int(b, MOP_Shl, sf_continuation(b, text, offset, 2), 6);
  r = mir_b_binop(b, MOP_Or, mir_b_binop(b, MOP_Or, mir_b_binop(b, MOP_Or, w, x4), y4), sf_continuation(b, text, offset, 3));
  mir_b_ret(b, r);
}

static void sf_scalar_at(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[4];
  mir_b_params(b, ps, 4);
  const MirValue text = ps[0], offset = ps[1];
  const MirBlock slow = mir_b_new_block(b), ascii = mir_b_new_block(b), multi = mir_b_new_block(b);
  const MirBlock read = mir_b_new_block(b);
  const MirValue len = mir_b_emit1(b, MOP_StrBytes, text, mir_imm_none(), MIR_INT);
  const MirValue inside = ob_and(b, ob_icmp_k(b, MCC_GE, offset, 0), mir_b_icmp(b, MCC_LT, offset, len));
  mir_b_cond(b, inside, read, slow);
  mir_b_enter(b, read);
  const MirValue b0 = sf_byte_of_text(b, text, offset);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_LT, b0, 128), ascii, multi);
  mir_b_ret(b, b0);
  mir_b_switch_to(b, multi);
  sf_decode(b, text, offset, b0, slow);
  mir_b_enter(b, slow);
  sf_call_slow(b, slow_ext, ps, 4);
}

static void sf_scalar_text(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirBlock slow = mir_b_new_block(b), ascii = mir_b_new_block(b), join = mir_b_new_block(b);
  const MirValue bytes = mir_b_add_block_param(b, join, MIR_INT, MM_BORROW);
  const MirValue length = mir_b_add_block_param(b, join, MIR_INT, MM_BORROW);
  const MirValue b0 = sf_byte_of_text(b, ps[0], ps[1]);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_LT, b0, 128), ascii, slow);
  const MirValue ascii_words[2] = {b0, mir_b_iconst(b, 1)};
  mir_b_br(b, join, ascii_words, 2);
  mir_b_enter(b, slow);
  const MirValue scalar = mir_b_call_rt(b, slow_ext, ps, 2);
  const MirValue made = sf_slot_of(b, scalar);
  const MirValue made_words[2] = {
      ob_load(b, made, 0, MIR_INT),
      ob_int(b, MOP_And, ob_int(b, MOP_Ushr, ob_load(b, made, OPT_STR_WORD, MIR_INT), OPT_STR_INLINE_LEN_SHIFT),
             OPT_STR_INLINE_MAX)};
  mir_b_drop(b, scalar);
  mir_b_br(b, join, made_words, 2);
  mir_b_enter(b, join);
  const MirValue out = mir_b_slot(b, MIR_STR);
  mir_b_store(b, out, bytes);
  const MirValue tagged = mir_b_binop(b, MOP_Or, mir_b_iconst(b, (int64_t)(UINT64_C(1) << OPT_STR_TAG_SHIFT)),
                                      ob_int(b, MOP_Shl, length, OPT_STR_INLINE_LEN_SHIFT));
  mir_b_store(b, ob_add(b, out, OPT_STR_WORD), tagged);
  mir_b_ret(b, mir_b_take(b, out, MIR_STR));
}

/* ---- to_bytes and affixes ---- */

static void sf_to_bytes(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[1];
  mir_b_params(b, ps, 1);
  const MirBlock empty = mir_b_new_block(b), slow = mir_b_new_block(b);
  const SfBytes text = sf_bytes_of(b, sf_slot_of(b, ps[0]));
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_EQ, text.len, 0), empty, slow);
  const MirValue made = mir_b_slot(b, MIR_BYTES);
  const MirValue zero = mir_b_iconst(b, 0);
  for (int64_t word = 0; word < 3; word++) {
    mir_b_store(b, ob_add(b, made, word * OPT_STR_WORD), zero);
  }
  mir_b_ret(b, mir_b_take(b, made, MIR_BYTES));
  mir_b_switch_to(b, slow);
  sf_call_slow(b, slow_ext, ps, 1);
}

static MirValue sf_diff_overlapping(MirBuilder *b, MirValue x, MirValue y, MirValue n, int64_t w) {
  const MirValue zero = mir_b_iconst(b, 0);
  const MirValue back = ob_int(b, MOP_ISub, n, w);
  const MirValue head = mir_b_binop(b, MOP_Xor, ob_loadu(b, ob_past(b, x, zero), w), ob_loadu(b, ob_past(b, y, zero), w));
  const MirValue tail = mir_b_binop(b, MOP_Xor, ob_loadu(b, ob_past(b, x, back), w), ob_loadu(b, ob_past(b, y, back), w));
  return mir_b_binop(b, MOP_Or, head, tail);
}

static void sf_return_same(MirBuilder *b, MirValue diff) { mir_b_ret(b, ob_icmp_k(b, MCC_EQ, diff, 0)); }

static void sf_affix(MirBuilder *b, uint32_t slow_ext, bool end, bool equal) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirValue text = ps[0], part = ps[1];
  const MirBlock slow = mir_b_new_block(b), fits = mir_b_new_block(b), empty = mir_b_new_block(b);
  const MirBlock wide = mir_b_new_block(b), mid = mir_b_new_block(b), tiny = mir_b_new_block(b);
  const MirBlock no = mir_b_new_block(b), check = mir_b_new_block(b);
  const MirBlock four_check = mir_b_new_block(b), four = mir_b_new_block(b);
  if (equal) {
    const MirValue text_words = sf_slot_of(b, text), part_words = sf_slot_of(b, part);
    const MirBlock both = mir_b_new_block(b), other = mir_b_new_block(b);
    const MirValue tw1 = ob_load(b, text_words, OPT_STR_WORD, MIR_INT);
    const MirValue pw1 = ob_load(b, part_words, OPT_STR_WORD, MIR_INT);
    const MirValue text_inline = ob_icmp_k(b, MCC_EQ, ob_int(b, MOP_Ushr, tw1, OPT_STR_TAG_SHIFT), 1);
    const MirValue part_inline = ob_icmp_k(b, MCC_EQ, ob_int(b, MOP_Ushr, pw1, OPT_STR_TAG_SHIFT), 1);
    mir_b_cond_enter(b, mir_b_select(b, text_inline, part_inline, mir_b_bconst(b, false)), both, other);
    const MirValue tw0 = ob_load(b, text_words, 0, MIR_INT), pw0 = ob_load(b, part_words, 0, MIR_INT);
    const MirValue same_low = mir_b_icmp(b, MCC_EQ, tw0, pw0);
    mir_b_ret(b, mir_b_select(b, same_low, mir_b_icmp(b, MCC_EQ, tw1, pw1), mir_b_bconst(b, false)));
    mir_b_switch_to(b, other);
  }
  const MirValue text_slot = sf_slot_of(b, text), part_slot = sf_slot_of(b, part);
  const SfBytes t = sf_bytes_of(b, text_slot);
  const SfBytes p = sf_bytes_of(b, part_slot);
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
  sf_return_same(b, sf_diff_overlapping(b, window, p.data, p.len, 8));
  mir_b_switch_to(b, four);
  sf_return_same(b, sf_diff_overlapping(b, window, p.data, p.len, 4));
  mir_b_switch_to(b, tiny);
  const MirValue half = ob_int(b, MOP_Ushr, p.len, 1);
  const MirValue last = ob_int(b, MOP_ISub, p.len, 1);
  const MirValue ks[3] = {zero, half, last};
  MirValue diff = zero;
  for (uint32_t k = 0; k < 3; k++) {
    diff = mir_b_binop(b, MOP_Or, diff, mir_b_binop(b, MOP_Xor, sf_byte_at(b, window, ks[k]), sf_byte_at(b, p.data, ks[k])));
  }
  sf_return_same(b, diff);
  mir_b_switch_to(b, empty);
  mir_b_ret(b, mir_b_bconst(b, true));
  mir_b_switch_to(b, no);
  mir_b_ret(b, mir_b_bconst(b, false));
  mir_b_switch_to(b, slow);
  sf_call_slow(b, slow_ext, ps, 2);
}

static void sf_starts_with(MirBuilder *b, uint32_t slow_ext) { sf_affix(b, slow_ext, false, false); }
static void sf_ends_with(MirBuilder *b, uint32_t slow_ext) { sf_affix(b, slow_ext, true, false); }
static void sf_equal(MirBuilder *b, uint32_t slow_ext) { sf_affix(b, slow_ext, false, true); }

/* ---- compare ---- */

static void sf_decide_word(MirBuilder *b, MirValue dx, MirValue dy, MirValue dd, MirValue minus, MirValue plus) {
  const MirValue low = mir_b_emit1(b, MOP_Ctz, dd, mir_imm_none(), MIR_INT);
  const MirValue shift = ob_int(b, MOP_And, low, -8);
  const MirValue xb = ob_int(b, MOP_And, mir_b_binop(b, MOP_Ushr, dx, shift), 255);
  const MirValue yb = ob_int(b, MOP_And, mir_b_binop(b, MOP_Ushr, dy, shift), 255);
  mir_b_ret(b, mir_b_select(b, mir_b_icmp(b, MCC_LT, xb, yb), minus, plus));
}

static void sf_compare_inline(MirBuilder *b, MirValue sx, MirValue sy, MirBlock wdiff, MirBlock general, MirValue minus,
                              MirValue plus) {
  const MirBlock inl = mir_b_new_block(b), inl2 = mir_b_new_block(b), lens = mir_b_new_block(b);
  const MirValue x0 = ob_load(b, sx, 0, MIR_INT), x1 = ob_load(b, sx, OPT_STR_WORD, MIR_INT);
  const MirValue y0 = ob_load(b, sy, 0, MIR_INT), y1 = ob_load(b, sy, OPT_STR_WORD, MIR_INT);
  const MirValue nx = ob_int(b, MOP_Xor, ob_int(b, MOP_Ushr, x1, OPT_STR_TAG_SHIFT), 1);
  const MirValue ny = ob_int(b, MOP_Xor, ob_int(b, MOP_Ushr, y1, OPT_STR_TAG_SHIFT), 1);
  const MirValue inline_pair = ob_icmp_k(b, MCC_EQ, mir_b_binop(b, MOP_Or, nx, ny), 0);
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
  const MirValue lx = ob_int(b, MOP_And, ob_int(b, MOP_Ushr, x1, OPT_STR_INLINE_LEN_SHIFT), OPT_STR_INLINE_MAX);
  const MirValue ly = ob_int(b, MOP_And, ob_int(b, MOP_Ushr, y1, OPT_STR_INLINE_LEN_SHIFT), OPT_STR_INLINE_MAX);
  const MirValue more_or_same = mir_b_select(b, mir_b_icmp(b, MCC_GT, lx, ly), plus, mir_b_iconst(b, 0));
  mir_b_ret(b, mir_b_select(b, mir_b_icmp(b, MCC_LT, lx, ly), minus, more_or_same));
}

typedef struct SfCompare {
  MirBuilder *b;
  MirBlock head, body, step, tail, wdiff;
  MirValue minus, plus, n, shorter;
  SfBytes xs, ys;
} SfCompare;

static void sf_compare_words(const SfCompare *c) {
  MirBuilder *b = c->b;
  const MirBlock head = c->head, wdiff = c->wdiff;
  const MirValue n = c->n;
  const SfBytes xs = c->xs, ys = c->ys;
  const MirBlock whead = mir_b_new_block(b), wbody = mir_b_new_block(b), wstep = mir_b_new_block(b);
  const MirValue w = mir_b_add_block_param(b, whead, MIR_INT, MM_BORROW);
  const MirValue zero = mir_b_iconst(b, 0);
  mir_b_br(b, whead, &zero, 1);
  mir_b_switch_to(b, whead);
  const MirValue end = ob_int(b, MOP_IAdd, w, 8);
  mir_b_br_if(b, mir_b_icmp(b, MCC_LE, end, n), wbody, NULL, 0, head, &w, 1);
  mir_b_enter(b, wbody);
  const MirValue xw = ob_loadu(b, ob_past(b, xs.data, w), 8), yw = ob_loadu(b, ob_past(b, ys.data, w), 8);
  const MirValue diff = mir_b_binop(b, MOP_Xor, xw, yw);
  const MirValue word_args[3] = {xw, yw, diff};
  mir_b_br_if(b, mir_b_icmp(b, MCC_EQ, diff, zero), wstep, NULL, 0, wdiff, word_args, 3);
  mir_b_seal_block(b, wstep);
  mir_b_seal_block(b, wdiff);
  mir_b_switch_to(b, wstep);
  mir_b_br(b, whead, &end, 1);
  mir_b_seal_block(b, whead);
}

static void sf_compare_bytes(const SfCompare *c, MirValue i) {
  MirBuilder *b = c->b;
  const MirBlock head = c->head, body = c->body, step = c->step, tail = c->tail;
  const MirValue minus = c->minus, plus = c->plus, n = c->n, shorter = c->shorter;
  const SfBytes xs = c->xs, ys = c->ys;
  mir_b_switch_to(b, head);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_LT, i, n), body, tail);
  const MirValue xb = sf_byte_at(b, xs.data, i), yb = sf_byte_at(b, ys.data, i);
  const MirBlock differ = mir_b_new_block(b);
  mir_b_cond_seal(b, mir_b_icmp(b, MCC_EQ, xb, yb), step, differ);
  mir_b_switch_to(b, differ);
  mir_b_ret(b, mir_b_select(b, mir_b_icmp(b, MCC_LT, xb, yb), minus, plus));
  mir_b_switch_to(b, step);
  const MirValue next = ob_int(b, MOP_IAdd, i, 1);
  mir_b_br(b, head, &next, 1);
  mir_b_seal_block(b, head);
  mir_b_switch_to(b, tail);
  const MirValue zero = mir_b_iconst(b, 0);
  const MirValue tail_cmp = mir_b_select(b, mir_b_icmp(b, MCC_GT, xs.len, ys.len), plus, zero);
  mir_b_ret(b, mir_b_select(b, shorter, minus, tail_cmp));
}

static void sf_compare(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirValue x = ps[0], y = ps[1];
  const MirBlock scan = mir_b_new_block(b), slow = mir_b_new_block(b), head = mir_b_new_block(b);
  const MirBlock body = mir_b_new_block(b), step = mir_b_new_block(b), tail = mir_b_new_block(b);
  const MirBlock general = mir_b_new_block(b), wdiff = mir_b_new_block(b);
  const MirValue minus = mir_b_iconst(b, -1), plus = mir_b_iconst(b, 1);
  const MirValue sx = sf_slot_of(b, x), sy = sf_slot_of(b, y);
  const MirValue dx = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW);
  const MirValue dy = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW);
  const MirValue dd = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW);
  sf_compare_inline(b, sx, sy, wdiff, general, minus, plus);
  mir_b_switch_to(b, wdiff);
  sf_decide_word(b, dx, dy, dd, minus, plus);
  mir_b_switch_to(b, general);
  const SfBytes xs = sf_bytes_of(b, sx), ys = sf_bytes_of(b, sy);
  const MirValue shorter = mir_b_icmp(b, MCC_LT, xs.len, ys.len);
  const MirValue n = mir_b_select(b, shorter, xs.len, ys.len);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_GT, n, 16), slow, scan);
  mir_b_switch_to(b, slow);
  sf_call_slow(b, slow_ext, ps, 2);
  mir_b_switch_to(b, scan);
  const MirValue i = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const SfCompare c = {b, head, body, step, tail, wdiff, minus, plus, n, shorter, xs, ys};
  sf_compare_words(&c);
  sf_compare_bytes(&c, i);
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
    for (uint32_t p = 0; p < kind->nparams; p++) {
      same = same && kind->params[p] == e->params[p].ty;
    }
    return same ? kind : NULL;
  }
  return NULL;
}

static uint32_t sf_build(MirModule *m, const SfKind *kind, uint32_t slow_ext, MirTy ret) {
  MirParam params[4];
  for (uint32_t p = 0; p < kind->nparams; p++) {
    params[p] = (MirParam){kind->params[p], MM_BORROW};
  }
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text(kind->name)), params, kind->nparams, ret);
  kind->build(&b, slow_ext);
  return ob_finish(&b);
}

bool opt_strfast(MirModule *m) {
  const uint32_t original = (uint32_t)m->funcs.len;
  uint32_t helpers[sizeof sf_kinds / sizeof *sf_kinds];
  for (uint32_t k = 0; k < sizeof helpers / sizeof *helpers; k++) {
    helpers[k] = MIR_NONE;
  }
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
          *helper = sf_build(m, kind, inst->imm.a, m->externs.ptr[inst->imm.a].ret);
          inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        }
        if (*helper == MIR_NONE) {
          continue;
        }
        inst->op = MOP_Call;
        inst->imm = (MirImm){.tag = MI_FUNC, .a = *helper};
        changed = true;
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
  const MirValue len = ob_int(b, MOP_And, ob_int(b, MOP_Ushr, v->w1, OPT_STR_INLINE_LEN_SHIFT), OPT_STR_INLINE_MAX);
  const MirValue zero = mir_b_iconst(b, 0);
  const MirValue not_negative = mir_b_icmp(b, MCC_GE, v->start, zero);
  const MirValue ordered = mir_b_icmp(b, MCC_LE, v->start, v->end);
  const MirValue inside = mir_b_icmp(b, MCC_LE, v->end, len);
  const MirValue low = ob_load(b, v->slot, 0, MIR_INT);
  const MirValue high = ob_int(b, MOP_And, v->w1, ((int64_t)1 << OPT_STR_INLINE_LEN_SHIFT) - 1);
  const MirValue top_bits = ob_int(b, MOP_And, mir_b_binop(b, MOP_Or, low, high), (int64_t)0x8080808080808080ULL);
  const MirValue ascii = mir_b_icmp(b, MCC_EQ, top_bits, zero);
  MirValue ok = ob_and(b, not_negative, ordered);
  ok = ob_and(b, ok, inside);
  ok = ob_and(b, ok, ascii);
  const MirBlock fast = mir_b_new_block(b);
  mir_b_cond(b, ok, fast, v->slow);
  mir_b_enter(b, fast);
}

static MirValue vf_boundary(MirBuilder *b, MirValue bytes, MirValue at) {
  const MirValue byte = sf_byte_at(b, bytes, at);
  return ob_icmp_k(b, MCC_NE, ob_int(b, MOP_And, byte, 0xC0), 0x80);
}

static void vf_flat_guard(MirBuilder *b, const VfView *v) {
  const MirValue w1 = ob_load(b, v->slot, OPT_STR_WORD, MIR_INT);
  const MirValue flat = ob_icmp_k(b, MCC_NE, ob_int(b, MOP_Ushr, w1, OPT_STR_TAG_SHIFT), 1);
  const MirValue ascii_bit = ob_int(b, MOP_And, w1, OPT_STR_ASCII);
  const MirValue zero = mir_b_iconst(b, 0);
  const MirValue flagged = mir_b_icmp(b, MCC_NE, ascii_bit, zero);
  const MirValue len = ob_int(b, MOP_And, w1, OPT_STR_LEN_MASK);
  const MirValue not_negative = mir_b_icmp(b, MCC_GE, v->start, zero);
  const MirValue ordered = mir_b_icmp(b, MCC_LE, v->start, v->end);
  const MirValue inside = mir_b_icmp(b, MCC_LE, v->end, len);
  MirValue ok = ob_and(b, flat, not_negative);
  ok = ob_and(b, ok, ordered);
  ok = ob_and(b, ok, inside);
  const MirBlock fast = mir_b_new_block(b), bounded = mir_b_new_block(b), scan = mir_b_new_block(b);
  const MirBlock after_start = mir_b_new_block(b), check_start = mir_b_new_block(b), check_end = mir_b_new_block(b);
  mir_b_cond(b, ok, bounded, v->slow);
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

typedef struct VfPack {
  MirBlock big, rest, mid, tiny, small, join;
  MirVar low, high;
  MirValue zero;
} VfPack;

static void vf_pack_eight(MirBuilder *b, const VfPack *k, MirValue p, MirValue n) {
  const MirValue a = ob_loadu(b, p, 8);
  const MirValue tail = ob_loadu(b, ob_past(b, p, ob_int(b, MOP_ISub, n, 8)), 8);
  const MirValue shifted = ob_int(b, MOP_Ushr, tail, 8);
  const MirValue by = ob_int(b, MOP_Shl, mir_b_binop(b, MOP_ISub, mir_b_iconst(b, 15), n), 3);
  mir_b_def_var(b, k->low, a);
  mir_b_def_var(b, k->high, mir_b_binop(b, MOP_Ushr, shifted, by));
  mir_b_jmp(b, k->join);
}

static void vf_pack_four(MirBuilder *b, const VfPack *k, MirValue p, MirValue n) {
  const MirValue a = ob_loadu(b, p, 4);
  const MirValue back = ob_int(b, MOP_ISub, n, 4);
  const MirValue tail = ob_loadu(b, ob_past(b, p, back), 4);
  const MirValue by = ob_int(b, MOP_Shl, back, 3);
  mir_b_def_var(b, k->low, mir_b_binop(b, MOP_Or, a, mir_b_binop(b, MOP_Shl, tail, by)));
  mir_b_jmp(b, k->join);
}

static void vf_pack_three(MirBuilder *b, const VfPack *k, MirValue p, MirValue n) {
  const MirValue first = ob_loadu(b, p, 1);
  const MirValue half = ob_int(b, MOP_Ushr, n, 1);
  const MirValue middle = ob_loadu(b, ob_past(b, p, half), 1);
  const MirValue last_at = ob_int(b, MOP_ISub, n, 1);
  const MirValue last = ob_loadu(b, ob_past(b, p, last_at), 1);
  const MirValue middle_up = mir_b_binop(b, MOP_Shl, middle, ob_int(b, MOP_Shl, half, 3));
  const MirValue last_up = mir_b_binop(b, MOP_Shl, last, ob_int(b, MOP_Shl, last_at, 3));
  mir_b_def_var(b, k->low, mir_b_binop(b, MOP_Or, mir_b_binop(b, MOP_Or, first, middle_up), last_up));
  mir_b_jmp(b, k->join);
}

static void vf_pack_short(MirBuilder *b, MirValue p, MirValue n, VfPack *k) {
  k->big = mir_b_new_block(b);
  k->rest = mir_b_new_block(b);
  k->mid = mir_b_new_block(b);
  k->tiny = mir_b_new_block(b);
  k->small = mir_b_new_block(b);
  k->join = mir_b_new_block(b);
  k->low = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  k->high = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  k->zero = mir_b_iconst(b, 0);
  mir_b_def_var(b, k->low, k->zero);
  mir_b_def_var(b, k->high, k->zero);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, n, 8), k->big, k->rest);
  vf_pack_eight(b, k, p, n);
  mir_b_switch_to(b, k->rest);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, n, 4), k->mid, k->tiny);
  vf_pack_four(b, k, p, n);
  mir_b_switch_to(b, k->tiny);
  mir_b_cond(b, mir_b_icmp(b, MCC_GT, n, k->zero), k->small, k->join);
  mir_b_enter(b, k->small);
  vf_pack_three(b, k, p, n);
  mir_b_enter(b, k->join);
}

static void vf_short_block(MirBuilder *b, const VfView *v, MirValue p, MirValue n) {
  VfPack k;
  vf_pack_short(b, p, n, &k);
  const MirValue low = mir_b_use_var(b, k.low);
  const MirValue high = mir_b_use_var(b, k.high);
  MirValue tagged = ob_int(b, MOP_Or, ob_int(b, MOP_Shl, n, OPT_STR_INLINE_LEN_SHIFT), (int64_t)1 << OPT_STR_TAG_SHIFT);
  tagged = mir_b_binop(b, MOP_Or, tagged, high);
  sf_store_words(b, v->out, low, tagged);
}

static void vf_entry(MirBuilder *b, VfView *v, MirBlock inline_block, MirBlock flat_block) {
  v->slot = sf_slot_of(b, v->text);
  v->w1 = ob_load(b, v->slot, OPT_STR_WORD, MIR_INT);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_EQ, ob_int(b, MOP_Ushr, v->w1, OPT_STR_TAG_SHIFT), 1), inline_block, flat_block);
}

static MirValue vf_piece(MirBuilder *b, MirValue out) {
  return mir_b_load_or_take(b, out, MIR_STR, !b->func.ret_borrowed);
}

static void vf_short_join(MirBuilder *bp, const VfView *vp, MirBlock short_block, MirValue short_p, MirValue short_n,
                          MirBlock join, bool slice) {
  const VfView v = *vp;
  mir_b_switch_to(bp, short_block);
  vf_short_block(bp, &v, short_p, short_n);
  if (slice) {
    const MirValue piece = vf_piece(bp, v.out);
    mir_b_br(bp, join, &piece, 1);
  } else {
    mir_b_jmp(bp, join);
  }
}

static void vf_slow_block(MirBuilder *bp, const VfView *v_, uint32_t slow_ext, MirBlock join, bool slice) {
  const VfView v = *v_;
  mir_b_enter(bp, v.slow);
  if (slice) {
    const MirValue rest[3] = {v.text, v.start, v.end};
    const MirValue copy = mir_b_call_rt(bp, slow_ext, rest, 3);
    mir_b_br(bp, join, &copy, 1);
  } else {
    const MirValue rest[4] = {v.text, v.start, v.end, v.out};
    (void)mir_b_call_rt(bp, slow_ext, rest, 4);
    mir_b_jmp(bp, join);
  }
}

typedef enum VfKind { VK_NONE, VK_STRING_VIEW, VK_STRING_SLICE, VK_STRING_VIEW_VALUE, VK_BYTES_VIEW } VfKind;

static uint32_t vf_build(MirModule *m, uint32_t slow_ext, VfKind kind) {
  const bool borrowed = kind == VK_STRING_VIEW_VALUE;
  const bool slice = kind == VK_STRING_SLICE || borrowed;
  const MirParam params[4] = {{MIR_STR, MM_BORROW}, {MIR_INT, MM_BORROW}, {MIR_INT, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b;
  mir_b_init_fast_path(
      &b, m, mir_name(m, ms_span_of_text(borrowed ? "string_view_value" : slice ? "string_slice" : "string_view")),
      params, slice ? 3 : 4, slice ? MIR_STR : MIR_VOID);
  b.func.ret_borrowed = borrowed;
  VfView v = {0};
  MirValue ps[4];
  mir_b_params(&b, ps, slice ? 3 : 4);
  v.text = ps[0];
  v.start = ps[1];
  v.end = ps[2];
  v.out = ps[3];
  v.slow = mir_b_new_block(&b);
  const MirBlock join = mir_b_new_block(&b);
  const MirValue result = slice ? mir_b_add_block_param(&b, join, MIR_STR, borrowed ? MM_BORROW : MM_MOVE) : MIR_NONE;
  const MirBlock flat_block = mir_b_new_block(&b), inline_block = mir_b_new_block(&b);
  vf_entry(&b, &v, inline_block, flat_block);
  if (slice) {
    v.out = mir_b_slot(&b, MIR_STR);
  }
  const MirBlock short_block = mir_b_new_block(&b);
  const MirBlock long_block = kind == VK_STRING_SLICE ? v.slow : mir_b_new_block(&b);
  const MirValue short_p = mir_b_add_block_param(&b, short_block, MIR_PTR, MM_BORROW);
  const MirValue short_n = mir_b_add_block_param(&b, short_block, MIR_INT, MM_BORROW);
  mir_b_switch_to(&b, inline_block);
  vf_inline_guard(&b, &v);
  const MirValue inline_from = ob_past(&b, v.slot, v.start);
  const MirValue inline_n = mir_b_binop(&b, MOP_ISub, v.end, v.start);
  const MirValue inline_args[2] = {inline_from, inline_n};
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
    sf_store_words(&b, v.out, flat_from, ob_int(&b, MOP_Or, flat_n, (int64_t)(3ULL << OPT_STR_TAG_SHIFT)));
    if (slice) {
      const MirValue view = vf_piece(&b, v.out);
      mir_b_br(&b, join, &view, 1);
    } else {
      mir_b_jmp(&b, join);
    }
  }
  vf_short_join(&b, &v, short_block, short_p, short_n, join, slice);
  vf_slow_block(&b, &v, slow_ext, join, slice);
  mir_b_enter(&b, join);
  mir_b_ret(&b, slice ? result : mir_b_unit(&b));
  return ob_finish(&b);
}

static uint32_t vf_build_bytes(MirModule *m, uint32_t slow_ext, MirTy bytes_ty) {
  const MirParam params[4] = {{bytes_ty, MM_BORROW}, {MIR_INT, MM_BORROW}, {MIR_INT, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text(bytes_ty == MIR_PTR ? "bytes_view_at" : "bytes_view")),
                       params, 4, MIR_VOID);
  MirValue ps[4];
  mir_b_params(&b, ps, 4);
  const MirValue bytes = ps[0], start = ps[1], end = ps[2], out = ps[3];
  const MirBlock fast = mir_b_new_block(&b), slow = mir_b_new_block(&b), join = mir_b_new_block(&b);
  const MirValue list = bytes_ty != MIR_PTR ? mir_b_slot_with(&b, bytes_ty, bytes, false) : bytes;
  const MirValue len = ob_load(&b, list, OPT_STR_WORD, MIR_INT);
  const MirValue zero = mir_b_iconst(&b, 0);
  MirValue ok = ob_and(&b, mir_b_icmp(&b, MCC_GE, start, zero), mir_b_icmp(&b, MCC_LT, start, end));
  ok = ob_and(&b, ok, mir_b_icmp(&b, MCC_LE, end, len));
  mir_b_cond_enter(&b, ok, fast, slow);
  const MirValue data = ob_load(&b, list, 0, MIR_PTR);
  sf_store_words(&b, out, ob_past(&b, data, start), mir_b_binop(&b, MOP_ISub, end, start));
  mir_b_store(&b, ob_add(&b, out, (int64_t)2 * OPT_STR_WORD), zero);
  mir_b_jmp(&b, join);
  mir_b_switch_to(&b, slow);
  (void)mir_b_call_rt(&b, slow_ext, ps, 4);
  mir_b_jmp(&b, join);
  mir_b_enter(&b, join);
  mir_b_ret(&b, mir_b_unit(&b));
  return ob_finish(&b);
}

static VfKind vf_kind(const MirExtern *e) {
  if (e->role == MR_STRING_SLICE || e->role == MR_VIEW_RESULT) {
    const bool shape = e->nparams == 3 && e->ret == MIR_STR && e->params[0].ty == MIR_STR &&
                       e->params[1].ty == MIR_INT && e->params[2].ty == MIR_INT;
    return !shape ? VK_NONE : e->role == MR_VIEW_RESULT ? VK_STRING_VIEW_VALUE : VK_STRING_SLICE;
  }
  if (e->role != MR_BORROWS_ARGUMENT || e->nparams != 4 || e->ret != MIR_VOID || e->params[1].ty != MIR_INT ||
      e->params[2].ty != MIR_INT || e->params[3].ty != MIR_PTR) {
    return VK_NONE;
  }
  return e->params[0].ty == MIR_STR ? VK_STRING_VIEW
         : (e->params[0].ty == MIR_BYTES || e->params[0].ty == MIR_PTR) ? VK_BYTES_VIEW
                                                                        : VK_NONE;
}

typedef struct VfHelper {
  VfKind kind;
  MirTy ty;
  uint32_t func;
} VfHelper;

bool opt_viewfast(MirModule *m) {
  const uint32_t original = (uint32_t)m->funcs.len;
  VfHelper *helpers = NULL;
  uint32_t nhelpers = 0, chelpers = 0;
  bool changed = false;
  for (uint32_t fi = 0; fi < original; fi++) {
    for (uint32_t bi = 0; bi < m->funcs.ptr[fi].blocks.len; bi++) {
      for (uint32_t ii = 0; ii < m->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
        MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        if (inst->op != MOP_CallRt) {
          continue;
        }
        const VfKind kind = vf_kind(&m->externs.ptr[inst->imm.a]);
        if (kind == VK_NONE) {
          continue;
        }
        const MirTy ty = m->externs.ptr[inst->imm.a].params[0].ty;
        uint32_t helper = MIR_NONE;
        for (uint32_t h = 0; h < nhelpers; h++) {
          if (helpers[h].kind == kind && helpers[h].ty == ty) {
            helper = helpers[h].func;
          }
        }
        if (helper == MIR_NONE) {
          helper = kind == VK_BYTES_VIEW ? vf_build_bytes(m, inst->imm.a, ty) : vf_build(m, inst->imm.a, kind);
          if (helper == MIR_NONE) {
            continue;
          }
          OPT_PUSH(&m->arena, helpers, nhelpers, chelpers, VfHelper, ((VfHelper){kind, ty, helper}));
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
