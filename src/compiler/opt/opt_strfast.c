/* compiler/opt/opt_strfast.c: inline string fast paths (eq, compare, starts_with, ends_with, contains,
 * parse_int, view, slice, append) and non-escaping split specialization (split_first, split_view_into). */
#include "base/string.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/opt/opt_internal.h"

enum {
  SF_WORD = 8,
  SF_TAG_INLINE = 1,
  SF_SPARE_SHIFT = 31,
  SF_MAX_APPEND = 16,
  SV_FRAME_PIECES = 8,
};
#define SF_SPARE_MASK ((UINT64_C(1) << 30) - 1)
#define SF_ASCII_FLAG (UINT64_C(1) << 61)
#define SF_INLINE_BYTES_MASK ((INT64_C(1) << MS_STRING_INLINE_SHIFT) - 1)

/* ---- MIR builder micro-helpers ---- */

static MirValue sf_add(MirBuilder *b, MirValue p, int64_t off) {
  return off == 0 ? p : mir_b_emit2(b, MOP_PtrAdd, p, mir_b_iconst(b, off), mir_imm_none(), MIR_PTR);
}
static MirValue sf_past(MirBuilder *b, MirValue p, MirValue off) {
  return mir_b_emit2(b, MOP_PtrAdd, p, off, mir_imm_none(), MIR_PTR);
}
static MirValue sf_load(MirBuilder *b, MirValue p, int64_t off, MirTy ty) { return mir_b_load(b, sf_add(b, p, off), ty); }
static MirValue sf_loadu(MirBuilder *b, MirValue p, int64_t w) {
  const MirTy ty = w == 1 ? MIR_UINT8 : w == 4 ? MIR_UINT32 : MIR_INT;
  const MirValue v = mir_b_emit1(b, MOP_Load, p, (MirImm){.tag = MI_TY, .a = ty, .b = 1}, ty);
  return ty == MIR_INT ? v : mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_INT);
}
static void sf_storeu(MirBuilder *b, MirValue p, MirValue v, int64_t w) {
  const MirTy ty = w == 1 ? MIR_UINT8 : w == 4 ? MIR_UINT32 : MIR_INT;
  const MirValue narrowed = ty == MIR_INT ? v : mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), ty);
  (void)mir_b_emit2(b, MOP_Store, p, narrowed, (MirImm){.tag = MI_NONE, .b = 1}, MIR_NONE);
}
static void sf_store_pair(MirBuilder *b, MirValue p, MirValue w0, MirValue w1) {
  mir_b_store(b, p, w0);
  mir_b_store(b, sf_add(b, p, SF_WORD), w1);
}
static MirValue sf_byte(MirBuilder *b, MirValue p, MirValue i) { return sf_loadu(b, sf_past(b, p, i), 1); }
static MirValue sf_int(MirBuilder *b, MirOp op, MirValue x, int64_t k) { return mir_b_binop(b, op, x, mir_b_iconst(b, k)); }
static MirValue sf_shift(MirBuilder *b, MirBin s, MirValue x, int64_t k) { return mir_b_binary(b, s, x, mir_b_iconst(b, k)); }
static MirValue sf_icmp_k(MirBuilder *b, MirCc cc, MirValue x, int64_t k) { return mir_b_icmp(b, cc, x, mir_b_iconst(b, k)); }
static MirValue sf_and(MirBuilder *b, MirValue a, MirValue c) { return mir_b_binop(b, MOP_And, a, c); }
static MirValue sf_or(MirBuilder *b, MirValue a, MirValue c) { return mir_b_binop(b, MOP_Or, a, c); }
static MirValue sf_all(MirBuilder *b, const MirValue *cs, uint32_t n) {
  MirValue a = cs[0];
  for (uint32_t i = 1; i < n; i++) a = sf_and(b, a, cs[i]);
  return a;
}
static MirVar sf_ivar(MirBuilder *b, MirValue init) {
  const MirVar v = mir_b_declare_var(b, MIR_INT, MM_BORROW);
  mir_b_def_var(b, v, init);
  return v;
}
static MirValue sf_str_tag(MirBuilder *b, MirValue w1) { return sf_shift(b, MB_LSHR, w1, MS_STRING_TAG_SHIFT); }
static MirValue sf_str_is_inline(MirBuilder *b, MirValue w1) { return sf_icmp_k(b, MCC_EQ, sf_str_tag(b, w1), SF_TAG_INLINE); }
static MirValue sf_str_inline_len(MirBuilder *b, MirValue w1) {
  return sf_int(b, MOP_And, sf_shift(b, MB_LSHR, w1, MS_STRING_INLINE_SHIFT), MS_STRING_INLINE_MAX);
}
static MirValue sf_str_flat_len(MirBuilder *b, MirValue w1) { return sf_int(b, MOP_And, w1, (int64_t)MS_STRING_LENGTH_MASK); }

typedef struct SfBytes { MirValue data, len; } SfBytes;

static SfBytes sf_str_bytes(MirBuilder *b, MirValue slot) {
  const MirValue w1 = sf_load(b, slot, SF_WORD, MIR_INT);
  const MirValue inl = sf_str_is_inline(b, w1);
  return (SfBytes){
      .data = mir_b_select(b, inl, slot, sf_load(b, slot, 0, MIR_PTR)),
      .len = mir_b_select(b, inl, sf_str_inline_len(b, w1), sf_str_flat_len(b, w1)),
  };
}

static MirValue sf_slot_of(MirBuilder *b, MirValue v, MirTy ty) {
  return ty == MIR_PTR ? v : mir_b_slot_with(b, ty, v, false);
}

static void sf_init(MirBuilder *b, MirModule *m, const char *name, const MirParam *params, uint32_t nparams, MirTy ret) {
  mir_b_init(b, m, mir_name(m, ms_span_of_text(name)), params, nparams, ret);
}

static uint32_t sf_finish(MirBuilder *b) {
  uint32_t id = MIR_NONE;
  return mir_b_finish(b, &id) ? id : MIR_NONE;
}

/* ---- eq, starts_with, ends_with ---- */

static MirValue sf_diff_overlap(MirBuilder *b, MirValue x, MirValue y, MirValue n, int64_t w) {
  const MirValue back = sf_int(b, MOP_ISub, n, w);
  const MirValue head = mir_b_binop(b, MOP_Xor, sf_loadu(b, x, w), sf_loadu(b, y, w));
  const MirValue tail = mir_b_binop(b, MOP_Xor, sf_loadu(b, sf_past(b, x, back), w), sf_loadu(b, sf_past(b, y, back), w));
  return sf_or(b, head, tail);
}

static void sf_affix(MirBuilder *b, uint32_t slow_ext, bool end, bool equal) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirBlock slow = mir_b_new_block(b), fits = mir_b_new_block(b), empty = mir_b_new_block(b);
  const MirBlock wide = mir_b_new_block(b), mid = mir_b_new_block(b), tiny = mir_b_new_block(b);
  const MirBlock no = mir_b_new_block(b), check = mir_b_new_block(b);
  const MirBlock four_chk = mir_b_new_block(b), four = mir_b_new_block(b);
  if (equal) {
    /* Separate non-escaping slots let LLVM SROA keep inline equality in registers. */
    const MirValue ts = mir_b_slot_with(b, MIR_STR, ps[0], false), qs = mir_b_slot_with(b, MIR_STR, ps[1], false);
    const MirBlock both = mir_b_new_block(b), other = mir_b_new_block(b);
    const MirValue tw1 = sf_load(b, ts, SF_WORD, MIR_INT), qw1 = sf_load(b, qs, SF_WORD, MIR_INT);
    mir_b_cond_enter(b, sf_and(b, sf_str_is_inline(b, tw1), sf_str_is_inline(b, qw1)), both, other);
    const MirValue eq0 = mir_b_icmp(b, MCC_EQ, sf_load(b, ts, 0, MIR_INT), sf_load(b, qs, 0, MIR_INT));
    mir_b_ret(b, sf_and(b, eq0, mir_b_icmp(b, MCC_EQ, tw1, qw1)));
    mir_b_switch_to(b, other);
  }
  const SfBytes t = sf_str_bytes(b, mir_b_slot_with(b, MIR_STR, ps[0], false));
  const SfBytes p = sf_str_bytes(b, mir_b_slot_with(b, MIR_STR, ps[1], false));
  mir_b_cond_seal(b, mir_b_icmp(b, equal ? MCC_NE : MCC_GT, p.len, t.len), no, check);
  mir_b_switch_to(b, check);
  mir_b_cond_seal(b, sf_icmp_k(b, MCC_GT, p.len, 16), slow, fits);
  mir_b_switch_to(b, fits);
  const MirValue zero = mir_b_iconst(b, 0);
  const MirValue win = end ? sf_past(b, t.data, mir_b_binop(b, MOP_ISub, t.len, p.len)) : t.data;
  mir_b_cond_seal(b, mir_b_icmp(b, MCC_EQ, p.len, zero), empty, mid);
  mir_b_switch_to(b, mid);
  mir_b_cond_seal(b, sf_icmp_k(b, MCC_GE, p.len, 8), wide, four_chk);
  mir_b_switch_to(b, four_chk);
  mir_b_cond_enter(b, sf_icmp_k(b, MCC_GE, p.len, 4), four, tiny);
  mir_b_switch_to(b, wide);
  mir_b_ret(b, sf_icmp_k(b, MCC_EQ, sf_diff_overlap(b, win, p.data, p.len, 8), 0));
  mir_b_switch_to(b, four);
  mir_b_ret(b, sf_icmp_k(b, MCC_EQ, sf_diff_overlap(b, win, p.data, p.len, 4), 0));
  mir_b_switch_to(b, tiny);
  const MirValue ks[3] = {zero, sf_shift(b, MB_LSHR, p.len, 1), sf_int(b, MOP_ISub, p.len, 1)};
  MirValue diff = zero;
  for (uint32_t k = 0; k < 3; k++) diff = sf_or(b, diff, mir_b_binop(b, MOP_Xor, sf_byte(b, win, ks[k]), sf_byte(b, p.data, ks[k])));
  mir_b_ret(b, sf_icmp_k(b, MCC_EQ, diff, 0));
  mir_b_switch_to(b, empty);
  mir_b_ret(b, mir_b_bconst(b, true));
  mir_b_switch_to(b, no);
  mir_b_ret(b, mir_b_bconst(b, false));
  mir_b_switch_to(b, slow);
  mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 2));
}

static void sf_eq(MirBuilder *b, uint32_t slow) { sf_affix(b, slow, false, true); }
static void sf_starts_with(MirBuilder *b, uint32_t slow) { sf_affix(b, slow, false, false); }
static void sf_ends_with(MirBuilder *b, uint32_t slow) { sf_affix(b, slow, true, false); }

/* ---- compare ---- */

static void sf_compare(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirBlock scan = mir_b_new_block(b), slow = mir_b_new_block(b), head = mir_b_new_block(b);
  const MirBlock body = mir_b_new_block(b), step = mir_b_new_block(b), tail = mir_b_new_block(b);
  const MirBlock general = mir_b_new_block(b), wdiff = mir_b_new_block(b);
  const MirBlock inl = mir_b_new_block(b), inl2 = mir_b_new_block(b), lens = mir_b_new_block(b);
  const MirValue minus = mir_b_iconst(b, -1), plus = mir_b_iconst(b, 1), zero = mir_b_iconst(b, 0);
  const MirValue sx = mir_b_slot_with(b, MIR_STR, ps[0], false), sy = mir_b_slot_with(b, MIR_STR, ps[1], false);
  const MirValue dx = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW);
  const MirValue dy = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW);
  const MirValue dd = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW);
  const MirValue x0 = sf_load(b, sx, 0, MIR_INT), x1 = sf_load(b, sx, SF_WORD, MIR_INT);
  const MirValue y0 = sf_load(b, sy, 0, MIR_INT), y1 = sf_load(b, sy, SF_WORD, MIR_INT);
  const MirValue both_inl = sf_and(b, sf_str_is_inline(b, x1), sf_str_is_inline(b, y1));
  mir_b_cond_enter(b, both_inl, inl, general);
  const MirValue d0 = mir_b_binop(b, MOP_Xor, x0, y0);
  const MirValue a0[3] = {x0, y0, d0};
  mir_b_br_if(b, sf_icmp_k(b, MCC_EQ, d0, 0), inl2, NULL, 0, wdiff, a0, 3);
  mir_b_enter(b, inl2);
  const MirValue m1 = sf_int(b, MOP_And, x1, SF_INLINE_BYTES_MASK), m2 = sf_int(b, MOP_And, y1, SF_INLINE_BYTES_MASK);
  const MirValue d1 = mir_b_binop(b, MOP_Xor, m1, m2);
  const MirValue a1[3] = {m1, m2, d1};
  mir_b_br_if(b, sf_icmp_k(b, MCC_EQ, d1, 0), lens, NULL, 0, wdiff, a1, 3);
  mir_b_enter(b, lens);
  const MirValue lx = sf_str_inline_len(b, x1), ly = sf_str_inline_len(b, y1);
  mir_b_ret(b, mir_b_select(b, mir_b_icmp(b, MCC_LT, lx, ly), minus, mir_b_select(b, mir_b_icmp(b, MCC_GT, lx, ly), plus, zero)));
  mir_b_switch_to(b, wdiff);
  const MirValue sh = sf_int(b, MOP_And, mir_b_emit1(b, MOP_Unary, dd, mir_imm_kind(MU_CTZ), MIR_INT), -8);
  const MirValue xb = sf_int(b, MOP_And, mir_b_binary(b, MB_LSHR, dx, sh), 255);
  const MirValue yb = sf_int(b, MOP_And, mir_b_binary(b, MB_LSHR, dy, sh), 255);
  mir_b_ret(b, mir_b_select(b, mir_b_icmp(b, MCC_LT, xb, yb), minus, plus));
  mir_b_switch_to(b, general);
  const SfBytes xs = sf_str_bytes(b, sx), ys = sf_str_bytes(b, sy);
  const MirValue shorter = mir_b_icmp(b, MCC_LT, xs.len, ys.len);
  const MirValue n = mir_b_select(b, shorter, xs.len, ys.len);
  mir_b_cond_seal(b, sf_icmp_k(b, MCC_GT, n, 16), slow, scan);
  mir_b_switch_to(b, slow);
  mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 2));
  mir_b_switch_to(b, scan);
  const MirValue i = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const MirBlock whead = mir_b_new_block(b), wbody = mir_b_new_block(b), wstep = mir_b_new_block(b);
  const MirValue w = mir_b_add_block_param(b, whead, MIR_INT, MM_BORROW);
  mir_b_br(b, whead, &zero, 1);
  mir_b_switch_to(b, whead);
  const MirValue end = sf_int(b, MOP_IAdd, w, 8);
  mir_b_br_if(b, mir_b_icmp(b, MCC_LE, end, n), wbody, NULL, 0, head, &w, 1);
  mir_b_enter(b, wbody);
  const MirValue xw = sf_loadu(b, sf_past(b, xs.data, w), 8), yw = sf_loadu(b, sf_past(b, ys.data, w), 8);
  const MirValue dw = mir_b_binop(b, MOP_Xor, xw, yw);
  const MirValue wa[3] = {xw, yw, dw};
  mir_b_br_if(b, sf_icmp_k(b, MCC_EQ, dw, 0), wstep, NULL, 0, wdiff, wa, 3);
  mir_b_seal_block(b, wstep);
  mir_b_seal_block(b, wdiff);
  mir_b_switch_to(b, wstep);
  mir_b_br(b, whead, &end, 1);
  mir_b_seal_block(b, whead);
  mir_b_switch_to(b, head);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_LT, i, n), body, tail);
  const MirValue bx = sf_byte(b, xs.data, i), by = sf_byte(b, ys.data, i);
  const MirBlock differ = mir_b_new_block(b);
  mir_b_cond_seal(b, mir_b_icmp(b, MCC_EQ, bx, by), step, differ);
  mir_b_switch_to(b, differ);
  mir_b_ret(b, mir_b_select(b, mir_b_icmp(b, MCC_LT, bx, by), minus, plus));
  mir_b_switch_to(b, step);
  const MirValue next = sf_int(b, MOP_IAdd, i, 1);
  mir_b_br(b, head, &next, 1);
  mir_b_seal_block(b, head);
  mir_b_switch_to(b, tail);
  mir_b_ret(b, mir_b_select(b, shorter, minus, mir_b_select(b, mir_b_icmp(b, MCC_GT, xs.len, ys.len), plus, zero)));
}

/* ---- contains & parse_int ---- */

static void sf_contains(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2];
  mir_b_params(b, ps, 2);
  const MirBlock slow = mir_b_new_block(b), header = mir_b_new_block(b), body = mir_b_new_block(b);
  const MirBlock step = mir_b_new_block(b), hit = mir_b_new_block(b), miss = mir_b_new_block(b), one = mir_b_new_block(b);
  const SfBytes h = sf_str_bytes(b, mir_b_slot_with(b, MIR_STR, ps[0], false));
  const SfBytes n = sf_str_bytes(b, mir_b_slot_with(b, MIR_STR, ps[1], false));
  mir_b_cond_enter(b, sf_and(b, sf_icmp_k(b, MCC_LT, h.len, 32), sf_icmp_k(b, MCC_EQ, n.len, 1)), one, slow);
  const MirValue zero = mir_b_iconst(b, 0), c = sf_byte(b, n.data, zero);
  const MirVar at = sf_ivar(b, zero);
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  const MirValue i = mir_b_use_var(b, at);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_LT, i, h.len), body, miss);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_EQ, sf_byte(b, h.data, i), c), hit, step);
  mir_b_switch_to(b, step);
  mir_b_def_var(b, at, sf_int(b, MOP_IAdd, i, 1));
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  mir_b_switch_to(b, hit);
  mir_b_ret(b, mir_b_bconst(b, true));
  mir_b_switch_to(b, miss);
  mir_b_ret(b, mir_b_bconst(b, false));
  mir_b_switch_to(b, slow);
  mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 2));
}

static void sf_parse_int(MirBuilder *b, uint32_t slow_ext) {
  const bool opt_ret = mir_ty_data(b->module, b->func.ret)->is_opt;
  MirValue ps[2];
  mir_b_params(b, ps, opt_ret ? 1 : 2);
  const MirBlock fail = mir_b_new_block(b), slow = mir_b_new_block(b), scan = mir_b_new_block(b);
  const MirBlock header = mir_b_new_block(b), body = mir_b_new_block(b), step = mir_b_new_block(b);
  const MirBlock done = mir_b_new_block(b), first = mir_b_new_block(b), long_chk = mir_b_new_block(b);
  const SfBytes t = sf_str_bytes(b, mir_b_slot_with(b, MIR_STR, ps[0], false));
  const MirValue zero = mir_b_iconst(b, 0), one = mir_b_iconst(b, 1);
  mir_b_cond(b, mir_b_icmp(b, MCC_EQ, t.len, zero), fail, first);
  mir_b_enter(b, first);
  const MirValue c0 = sf_byte(b, t.data, zero);
  const MirValue minus = sf_icmp_k(b, MCC_EQ, c0, '-'), plus = sf_icmp_k(b, MCC_EQ, c0, '+');
  const MirValue start = mir_b_select(b, sf_or(b, minus, plus), one, zero);
  const MirValue n = mir_b_binop(b, MOP_ISub, t.len, start);
  mir_b_cond(b, mir_b_icmp(b, MCC_LE, n, zero), fail, long_chk);
  mir_b_enter(b, long_chk);
  mir_b_cond_seal(b, sf_icmp_k(b, MCC_GT, n, 18), slow, scan);
  mir_b_switch_to(b, scan);
  const MirVar acc = sf_ivar(b, zero), at = sf_ivar(b, start);
  mir_b_jmp(b, header);
  mir_b_switch_to(b, header);
  const MirValue i = mir_b_use_var(b, at);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_LT, i, t.len), body, done);
  const MirValue digit = sf_int(b, MOP_ISub, sf_byte(b, t.data, i), '0');
  mir_b_cond(b, sf_icmp_k(b, MCC_UGT, digit, 9), fail, step);
  mir_b_enter(b, step);
  mir_b_def_var(b, acc, mir_b_binop(b, MOP_IAdd, sf_int(b, MOP_IMul, mir_b_use_var(b, acc), 10), digit));
  mir_b_def_var(b, at, sf_int(b, MOP_IAdd, i, 1));
  mir_b_jmp(b, header);
  mir_b_seal_block(b, header);
  mir_b_enter(b, fail);
  mir_b_ret(b, opt_ret ? mir_b_opt_none(b, b->func.ret) : mir_b_emit0(b, MOP_Const, mir_imm_int(0), b->func.ret));
  mir_b_switch_to(b, slow);
  mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, opt_ret ? 1 : 2));
  mir_b_switch_to(b, done);
  const MirValue mag = mir_b_use_var(b, acc);
  const MirValue res = mir_b_select(b, minus, mir_b_binop(b, MOP_ISub, zero, mag), mag);
  if (opt_ret) {
    mir_b_ret(b, mir_b_opt_some(b, res, b->func.ret));
  } else {
    mir_b_store(b, ps[1], res);
    mir_b_ret(b, mir_b_emit0(b, MOP_Const, mir_imm_int(1), b->func.ret));
  }
}

/* ---- view & slice ---- */

static void sf_pack_inline(MirBuilder *b, MirValue out, MirValue p, MirValue n) {
  const MirBlock big = mir_b_new_block(b), rest = mir_b_new_block(b), mid = mir_b_new_block(b);
  const MirBlock tiny = mir_b_new_block(b), small = mir_b_new_block(b), join = mir_b_new_block(b);
  const MirValue zero = mir_b_iconst(b, 0);
  const MirVar low = sf_ivar(b, zero), high = sf_ivar(b, zero);
  mir_b_cond_enter(b, sf_icmp_k(b, MCC_GE, n, 8), big, rest);
  const MirValue tail8 = sf_loadu(b, sf_past(b, p, sf_int(b, MOP_ISub, n, 8)), 8);
  const MirValue by8 = sf_shift(b, MB_SHL, mir_b_binop(b, MOP_ISub, mir_b_iconst(b, 15), n), 3);
  mir_b_def_var(b, low, sf_loadu(b, p, 8));
  mir_b_def_var(b, high, mir_b_binary(b, MB_LSHR, sf_shift(b, MB_LSHR, tail8, 8), by8));
  mir_b_jmp(b, join);
  mir_b_switch_to(b, rest);
  mir_b_cond_enter(b, sf_icmp_k(b, MCC_GE, n, 4), mid, tiny);
  const MirValue back4 = sf_int(b, MOP_ISub, n, 4), tail4 = sf_loadu(b, sf_past(b, p, back4), 4);
  mir_b_def_var(b, low, sf_or(b, sf_loadu(b, p, 4), mir_b_binary(b, MB_SHL, tail4, sf_shift(b, MB_SHL, back4, 3))));
  mir_b_jmp(b, join);
  mir_b_switch_to(b, tiny);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_GT, n, zero), small, join);
  const MirValue half = sf_shift(b, MB_LSHR, n, 1), last = sf_int(b, MOP_ISub, n, 1);
  const MirValue mid_up = mir_b_binary(b, MB_SHL, sf_byte(b, p, half), sf_shift(b, MB_SHL, half, 3));
  const MirValue last_up = mir_b_binary(b, MB_SHL, sf_byte(b, p, last), sf_shift(b, MB_SHL, last, 3));
  mir_b_def_var(b, low, sf_or(b, sf_or(b, sf_loadu(b, p, 1), mid_up), last_up));
  mir_b_jmp(b, join);
  mir_b_enter(b, join);
  const MirValue tagged = sf_int(b, MOP_Or, sf_shift(b, MB_SHL, n, MS_STRING_INLINE_SHIFT), (int64_t)(UINT64_C(1) << MS_STRING_TAG_SHIFT));
  sf_store_pair(b, out, mir_b_use_var(b, low), sf_or(b, tagged, mir_b_use_var(b, high)));
}

static MirValue sf_utf8_boundary(MirBuilder *b, MirValue bytes, MirValue at) {
  return sf_icmp_k(b, MCC_NE, sf_int(b, MOP_And, sf_byte(b, bytes, at), 0xC0), 0x80);
}

static uint32_t sf_build_view(MirModule *m, uint32_t slow_ext, bool borrowed) {
  const MirExtern *e = &m->externs.ptr[slow_ext];
  const MirTy s0 = e->params[0].ty, bty = e->params[1].ty;
  const MirParam params[3] = {{s0, MM_BORROW}, {bty, MM_BORROW}, {bty, MM_BORROW}};
  MirBuilder b;
  sf_init(&b, m, borrowed ? "string_view_fast" : "string_slice_fast", params, 3, MIR_STR);
  if (borrowed) b.func.inline_hint = MINL_ALWAYS;
  b.func.ret_borrowed = borrowed;
  b.func.ret_view = borrowed;
  MirValue ps[3];
  mir_b_params(&b, ps, 3);
  const MirValue start = bty == MIR_INT ? ps[1] : mir_b_emit1(&b, MOP_Conv, ps[1], mir_imm_none(), MIR_INT);
  const MirValue end = bty == MIR_INT ? ps[2] : mir_b_emit1(&b, MOP_Conv, ps[2], mir_imm_none(), MIR_INT);
  const MirValue slot = sf_slot_of(&b, ps[0], s0), out = mir_b_slot(&b, MIR_STR);
  const MirValue w1 = sf_load(&b, slot, SF_WORD, MIR_INT), zero = mir_b_iconst(&b, 0);
  const MirBlock slow = mir_b_new_block(&b), join = mir_b_new_block(&b);
  const MirBlock inl = mir_b_new_block(&b), flat = mir_b_new_block(&b), short_b = mir_b_new_block(&b);
  const MirBlock long_b = borrowed ? mir_b_new_block(&b) : slow;
  const MirValue result = mir_b_add_block_param(&b, join, MIR_STR, borrowed ? MM_BORROW : MM_MOVE);
  const MirValue sp = mir_b_add_block_param(&b, short_b, MIR_PTR, MM_BORROW);
  const MirValue sn = mir_b_add_block_param(&b, short_b, MIR_INT, MM_BORROW);
  mir_b_cond_seal(&b, sf_str_is_inline(&b, w1), inl, flat);
  /* Inline path: verify bounds + ASCII (all top bits zero). */
  mir_b_switch_to(&b, inl);
  const MirValue ilen = sf_str_inline_len(&b, w1);
  const MirValue hi = sf_int(&b, MOP_And, w1, SF_INLINE_BYTES_MASK);
  const MirValue top = sf_int(&b, MOP_And, sf_or(&b, sf_load(&b, slot, 0, MIR_INT), hi), (int64_t)UINT64_C(0x8080808080808080));
  const MirValue iok[3] = {mir_b_icmp(&b, MCC_ULE, start, end), mir_b_icmp(&b, MCC_ULE, end, ilen), mir_b_icmp(&b, MCC_EQ, top, zero)};
  mir_b_cond_enter(&b, sf_all(&b, iok, 3), mir_b_new_block(&b), slow);
  const MirValue ia[2] = {sf_past(&b, slot, start), mir_b_binop(&b, MOP_ISub, end, start)};
  mir_b_br(&b, short_b, ia, 2);
  /* Flat path: bounds + known-ASCII or UTF-8 boundary checks. */
  mir_b_switch_to(&b, flat);
  const MirValue flen = sf_str_flat_len(&b, w1);
  const MirValue ascii_bit = sf_int(&b, MOP_And, w1, (int64_t)SF_ASCII_FLAG);
  const MirValue fok[2] = {mir_b_icmp(&b, MCC_ULE, start, end), mir_b_icmp(&b, MCC_ULE, end, flen)};
  const MirBlock bnd = mir_b_new_block(&b), scan = mir_b_new_block(&b), fast = mir_b_new_block(&b);
  const MirBlock chk_s = mir_b_new_block(&b), after_s = mir_b_new_block(&b), chk_e = mir_b_new_block(&b);
  mir_b_cond(&b, sf_all(&b, fok, 2), bnd, slow);
  mir_b_enter(&b, bnd);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_NE, ascii_bit, zero), fast, scan);
  mir_b_enter(&b, scan);
  const MirValue fptr = sf_load(&b, slot, 0, MIR_PTR);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_EQ, start, flen), fast, chk_s);
  mir_b_enter(&b, chk_s);
  mir_b_cond(&b, sf_utf8_boundary(&b, fptr, start), after_s, slow);
  mir_b_enter(&b, after_s);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_EQ, end, flen), fast, chk_e);
  mir_b_enter(&b, chk_e);
  mir_b_cond(&b, sf_utf8_boundary(&b, fptr, end), fast, slow);
  mir_b_enter(&b, fast);
  const MirValue ffrom = sf_past(&b, sf_load(&b, slot, 0, MIR_PTR), start);
  const MirValue fn = mir_b_binop(&b, MOP_ISub, end, start);
  const MirValue fa[2] = {ffrom, fn};
  mir_b_br_if(&b, sf_icmp_k(&b, MCC_LE, fn, MS_STRING_INLINE_MAX), short_b, fa, 2, long_b, NULL, 0);
  mir_b_seal_block(&b, short_b);
  if (borrowed) {
    mir_b_enter(&b, long_b);
    const MirValue vtag = sf_or(&b, sf_int(&b, MOP_Or, fn, (int64_t)(UINT64_C(3) << MS_STRING_TAG_SHIFT)), ascii_bit);
    sf_store_pair(&b, out, ffrom, vtag);
    const MirValue view = mir_b_load(&b, out, MIR_STR);
    mir_b_br(&b, join, &view, 1);
  }
  mir_b_switch_to(&b, short_b);
  sf_pack_inline(&b, out, sp, sn);
  const MirValue piece = mir_b_load_or_take(&b, out, MIR_STR, !borrowed);
  mir_b_br(&b, join, &piece, 1);
  mir_b_enter(&b, slow);
  const MirValue copy = mir_b_call_rt(&b, slow_ext, ps, 3);
  mir_b_br(&b, join, &copy, 1);
  mir_b_enter(&b, join);
  mir_b_ret(&b, result);
  return sf_finish(&b);
}

/* ---- append ---- */

static void sf_copy_short(MirBuilder *b, MirValue src, MirValue dst, MirValue n) {
  const MirBlock big = mir_b_new_block(b), rest = mir_b_new_block(b), mid = mir_b_new_block(b);
  const MirBlock small = mir_b_new_block(b), done = mir_b_new_block(b);
  mir_b_cond_enter(b, sf_icmp_k(b, MCC_GE, n, 8), big, rest);
  const MirValue b8 = sf_int(b, MOP_ISub, n, 8);
  sf_storeu(b, dst, sf_loadu(b, src, 8), 8);
  sf_storeu(b, sf_past(b, dst, b8), sf_loadu(b, sf_past(b, src, b8), 8), 8);
  mir_b_jmp(b, done);
  mir_b_switch_to(b, rest);
  mir_b_cond_enter(b, sf_icmp_k(b, MCC_GE, n, 4), mid, small);
  const MirValue b4 = sf_int(b, MOP_ISub, n, 4);
  sf_storeu(b, dst, sf_loadu(b, src, 4), 4);
  sf_storeu(b, sf_past(b, dst, b4), sf_loadu(b, sf_past(b, src, b4), 4), 4);
  mir_b_jmp(b, done);
  mir_b_switch_to(b, small);
  const MirValue half = sf_shift(b, MB_LSHR, n, 1), last = sf_int(b, MOP_ISub, n, 1);
  sf_storeu(b, dst, sf_loadu(b, src, 1), 1);
  sf_storeu(b, sf_past(b, dst, half), sf_loadu(b, sf_past(b, src, half), 1), 1);
  sf_storeu(b, sf_past(b, dst, last), sf_loadu(b, sf_past(b, src, last), 1), 1);
  mir_b_jmp(b, done);
  mir_b_enter(b, done);
}

static uint32_t sf_build_append(MirModule *m, uint32_t slow_ext) {
  const MirParam params[2] = {{MIR_STR, MM_MOVE}, {MIR_STR, MM_BORROW}};
  MirBuilder b;
  sf_init(&b, m, "string_append_fast", params, 2, MIR_STR);
  MirValue ps[2];
  mir_b_params(&b, ps, 2);
  const MirBlock fast = mir_b_new_block(&b), slow = mir_b_new_block(&b);
  const MirValue sa = mir_b_slot_with(&b, MIR_STR, ps[0], true), sb = mir_b_slot_with(&b, MIR_STR, ps[1], false);
  const MirValue aw0 = sf_load(&b, sa, 0, MIR_INT), aw1 = sf_load(&b, sa, SF_WORD, MIR_INT);
  const MirValue bw0 = sf_load(&b, sb, 0, MIR_INT), bw1 = sf_load(&b, sb, SF_WORD, MIR_INT);
  const MirValue zero = mir_b_iconst(&b, 0), la = sf_str_flat_len(&b, aw1), inl_b = sf_str_is_inline(&b, bw1);
  const MirValue lb = mir_b_select(&b, inl_b, sf_str_inline_len(&b, bw1), sf_str_flat_len(&b, bw1));
  const MirValue spare = sf_int(&b, MOP_And, sf_shift(&b, MB_LSHR, aw1, SF_SPARE_SHIFT), (int64_t)SF_SPARE_MASK);
  const MirValue end = mir_b_binop(&b, MOP_IAdd, aw0, la);
  const MirValue apart = sf_or(&b, inl_b, sf_or(&b, mir_b_icmp(&b, MCC_ULT, bw0, aw0), mir_b_icmp(&b, MCC_UGT, bw0, end)));
  const MirValue b_ascii_inl = mir_b_icmp(
      &b, MCC_EQ,
      sf_or(&b, sf_int(&b, MOP_And, bw0, (int64_t)UINT64_C(0x8080808080808080)),
            sf_int(&b, MOP_And, bw1, INT64_C(0x0080808080808080))),
      zero);
  const MirValue ascii_ok = sf_or(
      &b, mir_b_icmp(&b, MCC_EQ, sf_int(&b, MOP_And, aw1, (int64_t)SF_ASCII_FLAG), zero),
      mir_b_select(&b, inl_b, b_ascii_inl, mir_b_icmp(&b, MCC_NE, sf_int(&b, MOP_And, bw1, (int64_t)SF_ASCII_FLAG), zero)));
  const MirValue conds[7] = {mir_b_icmp(&b, MCC_EQ, sf_str_tag(&b, aw1), zero), mir_b_icmp(&b, MCC_GT, la, zero),
                             mir_b_icmp(&b, MCC_GT, lb, zero), sf_icmp_k(&b, MCC_LE, lb, SF_MAX_APPEND),
                             mir_b_icmp(&b, MCC_GE, spare, lb), apart, ascii_ok};
  mir_b_cond_enter(&b, sf_all(&b, conds, 7), fast, slow);
  const MirValue from = mir_b_select(&b, inl_b, sb, sf_load(&b, sb, 0, MIR_PTR));
  sf_copy_short(&b, from, sf_past(&b, sf_load(&b, sa, 0, MIR_PTR), la), lb);
  const MirValue tagged = mir_b_binop(&b, MOP_ISub, mir_b_binop(&b, MOP_IAdd, aw1, lb), sf_shift(&b, MB_SHL, lb, SF_SPARE_SHIFT));
  mir_b_store(&b, sf_add(&b, sa, SF_WORD), tagged);
  mir_b_ret(&b, mir_b_take(&b, sa, MIR_STR));
  mir_b_switch_to(&b, slow);
  const MirValue taken[2] = {mir_b_take(&b, sa, MIR_STR), ps[1]};
  mir_b_ret(&b, mir_b_call_rt(&b, slow_ext, taken, 2));
  return sf_finish(&b);
}

/* ---- opt_strfast driver ---- */

typedef enum SfKind {
  SF_NONE, SF_EQ, SF_COMPARE, SF_STARTS_WITH, SF_ENDS_WITH, SF_CONTAINS,
  SF_PARSE_INT, SF_VIEW, SF_SLICE, SF_APPEND
} SfKind;

static bool sf_is_bound(MirTy ty) { return ty == MIR_INT || ty == MIR_UINT64; }

static SfKind sf_classify(const MirModule *m, const MirExtern *e) {
  const MsSpan nm = ms_names_span(&m->names, e->name);
  if (e->nparams == 2 && e->params[0].ty == MIR_STR && e->params[1].ty == MIR_STR) {
    if (e->ret == MIR_BOOL) {
      if (ms_span_is_text(nm, "msrt_string_eq")) return SF_EQ;
      if (ms_span_is_text(nm, "msrt_string_starts_with")) return SF_STARTS_WITH;
      if (ms_span_is_text(nm, "msrt_string_ends_with")) return SF_ENDS_WITH;
      if (ms_span_is_text(nm, "msrt_string_contains")) return SF_CONTAINS;
    } else if (e->ret == MIR_INT && ms_span_is_text(nm, "msrt_string_compare")) {
      return SF_COMPARE;
    } else if (e->ret == MIR_STR && e->role == MR_STRING_APPEND && e->params[0].mode == MM_MOVE &&
               ms_span_is_text(nm, "msrt_string_append")) {
      return SF_APPEND;
    }
  } else if (ms_span_is_text(nm, "msrt_string_parse_int")) {
    const MirTyData *rd = mir_ty_data(m, e->ret);
    if (e->nparams == 1 && e->params[0].ty == MIR_STR && rd->is_opt && rd->elem == MIR_INT) return SF_PARSE_INT;
    if (e->nparams == 2 && e->params[0].ty == MIR_STR && e->params[1].ty == MIR_PTR && e->ret == MIR_UINT8) return SF_PARSE_INT;
  } else if (e->nparams == 3 && e->ret == MIR_STR && (e->params[0].ty == MIR_STR || e->params[0].ty == MIR_PTR) &&
             sf_is_bound(e->params[1].ty) && e->params[2].ty == e->params[1].ty) {
    if (e->role == MR_VIEW_RESULT && ms_span_is_text(nm, "msrt_string_view")) return SF_VIEW;
    if (e->params[0].ty == MIR_STR && ms_span_is_text(nm, "msrt_string_slice")) return SF_SLICE;
  }
  return SF_NONE;
}

static uint32_t sf_build_for(MirModule *m, uint32_t ext, SfKind kind) {
  if (kind == SF_VIEW || kind == SF_SLICE) return sf_build_view(m, ext, kind == SF_VIEW);
  if (kind == SF_APPEND) return sf_build_append(m, ext);
  const MirExtern *e = &m->externs.ptr[ext];
  MirParam ps[2];
  for (uint32_t i = 0; i < e->nparams; i++) ps[i] = (MirParam){e->params[i].ty, MM_BORROW};
  static const char *const names[] = {
      [SF_EQ] = "string_eq_fast", [SF_COMPARE] = "string_compare_fast", [SF_STARTS_WITH] = "string_starts_with_fast",
      [SF_ENDS_WITH] = "string_ends_with_fast", [SF_CONTAINS] = "string_contains_fast", [SF_PARSE_INT] = "string_parse_int_fast",
  };
  MirBuilder b;
  sf_init(&b, m, names[kind], ps, e->nparams, e->ret);
  if (kind == SF_COMPARE || kind == SF_EQ) b.func.inline_hint = MINL_ALWAYS;
  switch (kind) {
  case SF_EQ: sf_eq(&b, ext); break;
  case SF_COMPARE: sf_compare(&b, ext); break;
  case SF_STARTS_WITH: sf_starts_with(&b, ext); break;
  case SF_ENDS_WITH: sf_ends_with(&b, ext); break;
  case SF_CONTAINS: sf_contains(&b, ext); break;
  case SF_PARSE_INT: sf_parse_int(&b, ext); break;
  default: return MIR_NONE;
  }
  return sf_finish(&b);
}

static uint32_t sf_build_affix_lit(MirModule *m, SfKind kind, uint32_t lit_len) {
  const MirParam ps[2] = {{MIR_STR, MM_BORROW}, {MIR_STR, MM_BORROW}};
  const bool equal = kind == SF_EQ, end = kind == SF_ENDS_WITH;
  MirBuilder b;
  sf_init(&b, m, equal ? "string_eq_lit" : end ? "string_ends_with_lit" : "string_starts_with_lit", ps, 2, MIR_BOOL);
  MirValue args[2];
  mir_b_params(&b, args, 2);
  const MirBlock check = mir_b_new_block(&b), no = mir_b_new_block(&b);
  if (equal) {
    const MirValue ts = mir_b_slot_with(&b, MIR_STR, args[0], false), qs = mir_b_slot_with(&b, MIR_STR, args[1], false);
    const MirBlock inl = mir_b_new_block(&b), other = mir_b_new_block(&b);
    const MirValue tw1 = sf_load(&b, ts, SF_WORD, MIR_INT), qw1 = sf_load(&b, qs, SF_WORD, MIR_INT);
    mir_b_cond_enter(&b, sf_str_is_inline(&b, tw1), inl, other);
    const MirValue eq0 = mir_b_icmp(&b, MCC_EQ, sf_load(&b, ts, 0, MIR_INT), sf_load(&b, qs, 0, MIR_INT));
    mir_b_ret(&b, sf_and(&b, eq0, mir_b_icmp(&b, MCC_EQ, tw1, qw1)));
    mir_b_switch_to(&b, other);
  }
  const SfBytes t = sf_str_bytes(&b, mir_b_slot_with(&b, MIR_STR, args[0], false));
  const MirValue pslot = mir_b_slot_with(&b, MIR_STR, args[1], false);
  const MirValue plen = mir_b_iconst(&b, (int64_t)lit_len);
  mir_b_cond_seal(&b, mir_b_icmp(&b, equal ? MCC_NE : MCC_LT, t.len, plen), no, check);
  mir_b_switch_to(&b, check);
  const MirValue win = end ? sf_past(&b, t.data, mir_b_binop(&b, MOP_ISub, t.len, plen)) : t.data;
  if (lit_len >= 8) {
    mir_b_ret(&b, sf_icmp_k(&b, MCC_EQ, sf_diff_overlap(&b, win, pslot, plen, 8), 0));
  } else if (lit_len >= 4) {
    mir_b_ret(&b, sf_icmp_k(&b, MCC_EQ, sf_diff_overlap(&b, win, pslot, plen, 4), 0));
  } else {
    MirValue diff = mir_b_iconst(&b, 0);
    for (uint32_t k = 0; k < lit_len; k++) {
      const MirValue off = mir_b_iconst(&b, (int64_t)k);
      diff = sf_or(&b, diff, mir_b_binop(&b, MOP_Xor, sf_byte(&b, win, off), sf_byte(&b, pslot, off)));
    }
    mir_b_ret(&b, sf_icmp_k(&b, MCC_EQ, diff, 0));
  }
  mir_b_switch_to(&b, no);
  mir_b_ret(&b, mir_b_bconst(&b, false));
  return sf_finish(&b);
}

bool opt_strfast(MirModule *m) {
  const uint32_t original = (uint32_t)m->funcs.len;
  OptCache cache = {0};
  bool changed = false;
  MsArena scratch = ms_arena_new();
  for (uint32_t fi = 0; fi < original; fi++) {
    const MirFunc *f = &m->funcs.ptr[fi];
    const MirInst **defs = NULL;
    opt_defs(&scratch, f, &defs, NULL);
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
        if (!mir_call_ext(inst)) continue;
        const uint32_t ext = inst->imm.a;
        const SfKind kind = sf_classify(m, &m->externs.ptr[ext]);
        if (kind == SF_NONE) continue;
        const MirExtern *e = &m->externs.ptr[ext];
        uint32_t lit_len = 0;
        if ((kind == SF_EQ || kind == SF_STARTS_WITH || kind == SF_ENDS_WITH) && inst->nargs == 2) {
          const MirInst *d1 = defs[inst->args[1]];
          if (d1 != NULL && mir_lit_str(d1)) {
            const size_t n = ms_names_span(&m->strings, d1->imm.a).len;
            if (n >= 1 && n <= MS_STRING_INLINE_MAX) lit_len = (uint32_t)n;
          }
        }
        const uint64_t key[3] = {((uint64_t)kind << 8) | lit_len, ((uint64_t)e->params[0].ty << 32) | e->ret,
                                 e->nparams > 1 ? e->params[1].ty : 0};
        uint32_t helper = opt_cache_get(&cache, key, 3);
        if (helper == MIR_NONE) {
          helper = lit_len > 0 ? sf_build_affix_lit(m, kind, lit_len) : sf_build_for(m, ext, kind);
          if (helper == MIR_NONE) continue;
          opt_cache_put(&m->arena, &cache, key, 3, helper);
          f = &m->funcs.ptr[fi];
          inst = &f->blocks.ptr[bi].insts.ptr[ii];
        }
        inst->op = MOP_Call;
        inst->imm = (MirImm){.tag = MI_FUNC, .a = helper};
        changed = true;
      }
    }
  }
  ms_arena_free(&scratch);
  return changed;
}

/* ---- opt_splitview: non-escaping msrt_string_split -> split_first / split_view_into ---- */

typedef struct SvFirst {
  bool ok;
  MirBlock call_blk, load_blk;
  MirValue buf_v, opt_ptr_v, len_v, conv_v, ptr_v, chk_v, fsite_v, mul_v, addr_v, load_v;
  uint32_t fsite_idx;
} SvFirst;

static bool sv_is_const_int(const MirInst *const *defs, MirValue v, int64_t k) {
  return defs[v] != NULL && mir_const_int(defs[v]) && defs[v]->imm.i == k;
}

static bool sv_is_nonempty_lit(const MirModule *m, const MirInst *const *defs, MirValue v) {
  return defs[v] != NULL && mir_lit_str(defs[v]) &&
         ms_names_span(&m->strings, defs[v]->imm.a).len > 0;
}

static bool sv_pure_between(const MirBlockData *blk, uint32_t from, uint32_t to) {
  for (uint32_t i = from; i < to; i++) {
    if ((mir_inst_effects(&blk->insts.ptr[i]) &
         (MIR_E_WRITES | MIR_E_FAULTS | MIR_E_IO | MIR_E_OWNERSHIP | MIR_E_ALLOC)) != 0)
      return false;
  }
  return true;
}

typedef struct SvUses {
  uint32_t *off;
  const MirInst **inst;
  bool *in_term;
  uint32_t nv;
} SvUses;

static void sv_term_mark_cb(void *ctx, MirValue v) {
  SvUses *u = ctx;
  if (v < u->nv) u->in_term[v] = true;
}

static SvUses sv_build_uses(MsArena *arena, const MirFunc *f) {
  const uint32_t nv = (uint32_t)f->values.len;
  SvUses u = {.off = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nv + 2),
              .in_term = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)nv + 1),
              .nv = nv};
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    mir_term_each_value(&blk->term, sv_term_mark_cb, &u);
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      for (uint32_t k = 0; k < in->nargs; k++) {
        const MirValue v = in->args[k];
        if (v >= nv) continue;
        bool dup = false;
        for (uint32_t j = 0; j < k; j++) if (in->args[j] == v) { dup = true; break; }
        if (!dup) u.off[v + 1]++;
      }
    }
  }
  for (uint32_t v = 0; v < nv; v++) u.off[v + 1] += u.off[v];
  u.inst = MS_ARENA_NEW_ARRAY(arena, const MirInst *, (size_t)u.off[nv] + 1);
  uint32_t *cur = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)nv + 1);
  __builtin_memcpy(cur, u.off, sizeof(uint32_t) * nv);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      for (uint32_t k = 0; k < in->nargs; k++) {
        const MirValue v = in->args[k];
        if (v >= nv) continue;
        bool dup = false;
        for (uint32_t j = 0; j < k; j++) if (in->args[j] == v) { dup = true; break; }
        if (!dup) u.inst[cur[v]++] = in;
      }
    }
  }
  return u;
}

static bool sv_ptr_read_only(const SvUses *u, MirValue opt_p) {
  if (opt_p >= u->nv || u->in_term[opt_p]) return false;
  for (uint32_t p = u->off[opt_p]; p < u->off[opt_p + 1]; p++) {
    const MirInst *pi = u->inst[p];
    if (pi->op != MOP_AltGet || mir_alt_is_tag(pi) || pi->res == MIR_NONE) return false;
    const MirValue raw_p = pi->res;
    if (raw_p >= u->nv || u->in_term[raw_p]) return false;
    for (uint32_t r = u->off[raw_p]; r < u->off[raw_p + 1]; r++) {
      const MirInst *ri = u->inst[r];
      if (ri->op == MOP_Load && ri->nargs == 1 && ri->args[0] == raw_p) continue;
      if (ri->op != MOP_PtrAdd || ri->args[0] != raw_p || ri->res == MIR_NONE) return false;
      const MirValue ep = ri->res;
      if (ep >= u->nv || u->in_term[ep]) return false;
      for (uint32_t t = u->off[ep]; t < u->off[ep + 1]; t++) {
        const MirInst *ti = u->inst[t];
        if (ti->op == MOP_Load && ti->nargs == 1 && ti->args[0] == ep) continue;
        if (ti->op != MOP_Conv || ti->nargs != 1 || ti->args[0] != ep || ti->res == MIR_NONE) return false;
        const MirValue rv = ti->res;
        if (rv >= u->nv || u->in_term[rv]) return false;
        for (uint32_t w = u->off[rv]; w < u->off[rv + 1]; w++) {
          const MirInst *wi = u->inst[w];
          if (wi->op != MOP_Load || wi->nargs != 1 || wi->args[0] != rv) return false;
        }
      }
    }
  }
  return true;
}

static bool sv_list_val_read_only(const SvUses *u, uint32_t list_ty_id, uint32_t buf_ty_id, MirValue lv,
                                  uint32_t *nbufs, MirValue *single_buf) {
  if (lv >= u->nv || u->in_term[lv]) return false;
  for (uint32_t i = u->off[lv]; i < u->off[lv + 1]; i++) {
    const MirInst *in = u->inst[i];
    if (mir_drop_plain(in) || mir_release_is_forget(in)) continue;
    if (in->op != MOP_TypeGet || in->imm.a != list_ty_id || in->imm.b != 0 || in->res == MIR_NONE) return false;
    (*nbufs)++;
    *single_buf = in->res;
    const MirValue bv = in->res;
    if (bv >= u->nv || u->in_term[bv]) return false;
    for (uint32_t y = u->off[bv]; y < u->off[bv + 1]; y++) {
      const MirInst *ui = u->inst[y];
      if (ui->op != MOP_TypeGet || ui->imm.a != buf_ty_id || (ui->imm.b != 0 && ui->imm.b != 1) || ui->res == MIR_NONE)
        return false;
      if (ui->imm.b == 0 && !sv_ptr_read_only(u, ui->res)) return false;
    }
  }
  return true;
}

static bool sv_only_dropped(const SvUses *u, MirValue v) {
  if (v >= u->nv || u->in_term[v]) return false;
  for (uint32_t i = u->off[v]; i < u->off[v + 1]; i++) {
    const MirInst *in = u->inst[i];
    if (!mir_drop_plain(in) && !mir_release_is_forget(in)) return false;
  }
  return true;
}

static bool sv_buf_read_only(const MirModule *m, const MirFunc *f, const MirInst *const *defs, const uint32_t *uses,
                             const SvUses *u, MirValue list_v, MirBlock call_blk, uint32_t call_idx, SvFirst *first) {
  first->ok = false;
  if (list_v >= u->nv || u->in_term[list_v]) return false;
  const uint32_t list_ty_id = mir_ty_data(m, mir_value_ty(f, list_v))->id;
  const uint32_t buf_ty_id = mir_ty_data(m, m->type_defs.ptr[list_ty_id].fields[0].ty)->id;
  uint32_t nbufs = 0;
  MirValue single_buf = MIR_NONE, slot = MIR_NONE;
  bool direct = true;
  for (uint32_t i = u->off[list_v]; i < u->off[list_v + 1]; i++) {
    const MirInst *in = u->inst[i];
    if (mir_store_is_put(in) && in->nargs == 2 && in->args[1] == list_v && defs[in->args[0]] != NULL &&
        defs[in->args[0]]->op == MOP_Slot) {
      if (slot != MIR_NONE) return false;
      slot = in->args[0];
      direct = false;
    } else if (!mir_drop_plain(in) && !mir_release_is_forget(in) &&
               !(in->op == MOP_TypeGet && in->imm.a == list_ty_id && in->imm.b == 0)) {
      return false;
    }
  }
  if (!direct) {
    if (slot == MIR_NONE || slot >= u->nv || u->in_term[slot]) return false;
    for (uint32_t i = u->off[slot]; i < u->off[slot + 1]; i++) {
      const MirInst *in = u->inst[i];
      if (mir_store_is_put(in) && in->nargs == 2 && in->args[0] == slot && in->args[1] == list_v) continue;
      if (mir_drop_cond(in) && in->args[1] == slot) continue;
      if (mir_load_is_take(in) && in->nargs == 1 && in->args[0] == slot && in->res != MIR_NONE &&
          sv_only_dropped(u, in->res))
        continue;
      if (in->op == MOP_Load && !mir_load_is_take(in) && in->nargs == 1 && in->args[0] == slot && in->res != MIR_NONE &&
          sv_list_val_read_only(u, list_ty_id, buf_ty_id, in->res, &nbufs, &single_buf))
        continue;
      return false;
    }
    return nbufs > 0;
  }
  if (!sv_list_val_read_only(u, list_ty_id, buf_ty_id, list_v, &nbufs, &single_buf) || nbufs == 0) return false;
  /* Check if this is the single `[0]` pattern (SV_FIRST): one .buf extraction in call_blk followed by bounds.chk(0, len). */
  if (nbufs != 1) return true;
  const MirBlockData *cb = &f->blocks.ptr[call_blk];
  if (cb->term.kind != MT_CONDBR || uses[single_buf] != 2) return true;
  MirValue opt_p = MIR_NONE, len_v = MIR_NONE, conv_v = MIR_NONE, ptr_v = MIR_NONE;
  MirValue chk_v = MIR_NONE, fsite_v = MIR_NONE;
  uint32_t chk_idx = UINT32_MAX, fsite_idx = UINT32_MAX;
  for (uint32_t i = call_idx + 1; i < cb->insts.len; i++) {
    const MirInst *in = &cb->insts.ptr[i];
    if (in->op == MOP_TypeGet && in->args[0] == single_buf && in->imm.b == 0) opt_p = in->res;
    else if (in->op == MOP_TypeGet && in->args[0] == single_buf && in->imm.b == 1) len_v = in->res;
    else if (in->op == MOP_Conv && len_v != MIR_NONE && in->args[0] == len_v) conv_v = in->res;
    else if (in->op == MOP_AltGet && !mir_alt_is_tag(in) && opt_p != MIR_NONE && in->args[0] == opt_p) ptr_v = in->res;
    else if (mir_key(in) == MOP_BoundsChk && in->nargs == 2 && sv_is_const_int(defs, in->args[0], 0) &&
             (in->args[1] == conv_v || in->args[1] == len_v)) {
      chk_v = in->res;
      chk_idx = i;
    } else if (in->op == MOP_FaultSite && chk_v != MIR_NONE && in->args[0] == chk_v) {
      fsite_v = in->res;
      fsite_idx = i;
    }
  }
  if (opt_p != MIR_NONE && len_v != MIR_NONE && ptr_v != MIR_NONE && chk_v != MIR_NONE && fsite_v != MIR_NONE &&
      cb->term.value == fsite_v && uses[opt_p] == 1 && uses[len_v] == 1 && (conv_v == MIR_NONE || uses[conv_v] == 1) &&
      uses[ptr_v] == 1 && (uses[chk_v] == 1 || uses[chk_v] == 2) && sv_pure_between(cb, call_idx + 1, chk_idx) &&
      sv_pure_between(cb, chk_idx + 1, fsite_idx)) {
    const MirBlock lb = cb->term.b.block;
    const MirBlockData *lbd = &f->blocks.ptr[lb];
    uint32_t lb_preds = 0;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirTerm *tm = &f->blocks.ptr[b].term;
      for (uint32_t t = 0; t < mir_term_ntargets(tm); t++) lb_preds += mir_term_target_const(tm, t)->block == lb;
    }
    if (lb_preds == 1) {
      MirValue mul_v = MIR_NONE, addr_v = MIR_NONE, load_v = MIR_NONE;
      for (uint32_t i = 0; i < lbd->insts.len; i++) {
        const MirInst *in = &lbd->insts.ptr[i];
        if (in->op == MOP_Bin && in->imm.a == MB_MUL && in->args[0] == chk_v && sv_is_const_int(defs, in->args[1], 16))
          mul_v = in->res;
        else if (in->op == MOP_PtrAdd && in->args[0] == ptr_v &&
                 ((mul_v != MIR_NONE && in->args[1] == mul_v) || sv_is_const_int(defs, in->args[1], 0)))
          addr_v = in->res;
        else if (in->op == MOP_Load && in->args[0] == addr_v && mir_value_ty(f, in->res) == MIR_STR) {
          load_v = in->res;
          break;
        }
      }
      if (load_v != MIR_NONE && uses[addr_v] == 1 && (mul_v == MIR_NONE || uses[mul_v] == 1)) {
        *first = (SvFirst){true, call_blk, lb, single_buf, opt_p, len_v, conv_v, ptr_v, chk_v, fsite_v, mul_v, addr_v, load_v, fsite_idx};
      }
    }
  }
  return true;
}

static MirTy sv_frame_type(MirModule *m) {
  const MsName name = mir_name(m, ms_span_of_text("SplitFrame"));
  uint32_t id = mir_type_by_name(m, name);
  if (id == MIR_NONE) {
    id = mir_add_type(m, name);
    MirField *fields = MS_ARENA_NEW_ARRAY(&m->arena, MirField, SV_FRAME_PIECES);
    for (uint32_t k = 0; k < SV_FRAME_PIECES; k++) fields[k] = (MirField){mir_name(m, ms_span_of_text("piece")), MIR_STR, 0, false};
    m->type_defs.ptr[id].fields = fields;
    m->type_defs.ptr[id].nfields = SV_FRAME_PIECES;
  }
  return mir_ty_type(m, id);
}

static uint32_t sv_view_extern(MirModule *m, const char *name, const MirTy *ptys, uint32_t nparams, MirTy ret) {
  MirParam *ps = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, nparams);
  for (uint32_t i = 0; i < nparams; i++) ps[i] = (MirParam){ptys[i], MM_BORROW};
  return mir_extern_intern(m, &(const MirExtern){.name = mir_name(m, ms_span_of_text(name)), .params = ps, .nparams = nparams,
                                                 .ret = ret, .views = true, .role = (uint8_t)MR_VIEW_RESULT});
}

static bool sv_is_dead_first(const SvFirst *sf, MirValue v) {
  return v != MIR_NONE && (v == sf->buf_v || v == sf->opt_ptr_v || v == sf->len_v || v == sf->conv_v ||
                           v == sf->ptr_v || v == sf->chk_v || v == sf->mul_v || v == sf->addr_v || v == sf->load_v);
}

static bool sv_rewrite_one(MirModule *m, MirFunc *f, uint32_t split_ext) {
  bool has_split = false;
  for (uint32_t b = 0; b < f->blocks.len && !has_split; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (mir_call_ext(in) && in->imm.a == split_ext && in->nargs == 2 && in->res != MIR_NONE) { has_split = true; break; }
    }
  }
  if (!has_split) return false;
  MsArena scratch = ms_arena_new();
  const uint32_t *uses = mir_use_counts(&scratch, f);
  const MirInst **defs = NULL;
  opt_defs(&scratch, f, &defs, NULL);
  const SvUses u = sv_build_uses(&scratch, f);
  bool changed = false;
  for (uint32_t b = 0; b < f->blocks.len && !changed; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len && !changed; i++) {
      MirInst *call = &f->blocks.ptr[b].insts.ptr[i];
      if (!mir_call_ext(call) || call->imm.a != split_ext || call->nargs != 2 || call->res == MIR_NONE) continue;
      MirTy elem = MIR_NONE;
      if (!mir_ty_is_list(m, mir_value_ty(f, call->res), &elem) || elem != MIR_STR) continue;
      SvFirst first = {0};
      if (!sv_buf_read_only(m, f, defs, uses, &u, call->res, b, i, &first)) continue;
      const MirValue text = call->args[0], sep = call->args[1], list_v = call->res;
      MirBlockData *blk = &f->blocks.ptr[b];
      if (!first.ok) {
        const MirTy pt[3] = {MIR_STR, MIR_STR, MIR_PTR};
        const uint32_t into = sv_view_extern(m, "msrt_string_split_view_into", pt, 3, mir_value_ty(f, list_v));
        const MirValue buf = mir_new_value(f, MIR_PTR);
        const MirInst slot = mir_inst(MOP_Slot, mir_imm_ty(sv_frame_type(m)), buf, call->loc, NULL, 0);
        mir_block_insert(blk, i, &slot);
        call = &blk->insts.ptr[i + 1];
        const MirValue args[3] = {text, sep, buf};
        call->args = mir_args_copy(m, args, 3);
        call->nargs = 3;
        call->imm = mir_imm_ext(into);
        changed = true;
        break;
      }
      const MirTy pt[2] = {MIR_STR, MIR_STR};
      const uint32_t fn_first = sv_view_extern(m, "msrt_string_split_first", pt, 2, MIR_STR);
      const MirValue piece = mir_new_value(f, MIR_STR);
      call->res = piece;
      call->imm = mir_imm_ext(fn_first);
      MirInst *fs = &blk->insts.ptr[first.fsite_idx];
      if (sv_is_nonempty_lit(m, defs, sep)) {
        fs->op = MOP_Const;
        fs->args = NULL;
        fs->nargs = 0;
        fs->imm = (MirImm){.tag = MI_BOOL, .a = 0};
      } else {
        const uint32_t unw = mir_extern_get(m, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
        fs->op = MOP_Call;
        fs->args = NULL;
        fs->nargs = 0;
        fs->imm = mir_imm_ext(unw);
      }
      OptSubst rep = opt_subst_new(&scratch, (uint32_t)f->values.len + 1);
      opt_subst_set(&rep, first.load_v, piece);
      opt_subst_apply(f, &rep);
      for (uint32_t x = 0; x < f->blocks.len; x++) {
        MirBlockData *ob = &f->blocks.ptr[x];
        uint32_t kept = 0;
        for (uint32_t y = 0; y < ob->insts.len; y++) {
          MirInst in = ob->insts.ptr[y];
          if (sv_is_dead_first(&first, in.res)) continue;
          if ((in.op == MOP_Drop || mir_release_is_forget(&in)) && in.nargs == 1 && in.args[0] == list_v) in.args[0] = piece;
          ob->insts.ptr[kept++] = in;
        }
        ob->insts.len = kept;
      }
      changed = true;
    }
  }
  ms_arena_free(&scratch);
  return changed;
}

bool opt_splitview(MirModule *m) {
  uint32_t split_ext = MIR_NONE;
  for (uint32_t e = 0; e < m->externs.len; e++) {
    if (ms_span_is_text(ms_names_span(&m->names, m->externs.ptr[e].name), "msrt_string_split")) { split_ext = e; break; }
  }
  if (split_ext == MIR_NONE) return false;
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    while (sv_rewrite_one(m, &m->funcs.ptr[fi], split_ext)) changed = true;
  }
  return changed;
}
