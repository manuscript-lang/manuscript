/* compiler/opt/opt_strfast.c: inline string fast paths (`opt_strfast`), slice/view fast paths (`opt_viewfast`), and string append (`opt_appendfast`). */
#include "compiler/opt/opt_internal.h"

/* ---- opt_strfast ---- */

static void sf_parse_int(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2]; mir_b_params(b, ps, 2);
  const MirBlock fail = mir_b_new_block(b), slow = mir_b_new_block(b), scan = mir_b_new_block(b);
  const MirBlock first = mir_b_new_block(b), long_check = mir_b_new_block(b);
  const ObStrBytes t = ob_str_bytes(b, ob_mem_slot(b, ps[0], MIR_STR));
  const MirValue zero = mir_b_iconst(b, 0), one = mir_b_iconst(b, 1);
  mir_b_cond(b, mir_b_icmp(b, MCC_EQ, t.len, zero), fail, first);
  mir_b_enter(b, first);
  const MirValue c0 = ob_byte_at(b, t.data, zero);
  const MirValue minus = ob_icmp_k(b, MCC_EQ, c0, '-'), start = mir_b_select(b, ob_or(b, minus, ob_icmp_k(b, MCC_EQ, c0, '+')), one, zero);
  const MirValue n = mir_b_binop(b, MOP_ISub, t.len, start);
  mir_b_cond(b, mir_b_icmp(b, MCC_LE, n, zero), fail, long_check);
  mir_b_enter(b, long_check);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_GT, n, 18), slow, scan);
  mir_b_switch_to(b, scan);
  const MirVar acc = ob_ivar(b, zero), at = ob_ivar(b, start);
  const ObLoop loop = ob_loop(b);
  const MirValue i = mir_b_use_var(b, at);
  ob_brk_if(b, mir_b_icmp(b, MCC_GE, i, t.len), loop.exit);
  const MirValue digit = ob_int(b, MOP_ISub, ob_byte_at(b, t.data, i), '0');
  const MirBlock step = mir_b_new_block(b);
  mir_b_cond(b, ob_or(b, mir_b_icmp(b, MCC_LT, digit, zero), ob_icmp_k(b, MCC_GT, digit, 9)), fail, step);
  mir_b_enter(b, step);
  mir_b_def_var(b, acc, mir_b_binop(b, MOP_IAdd, ob_int(b, MOP_IMul, mir_b_use_var(b, acc), 10), digit));
  mir_b_def_var(b, at, ob_int(b, MOP_IAdd, i, 1));
  ob_loop_end(b, &loop);
  const MirValue mag = mir_b_use_var(b, acc);
  mir_b_store(b, ps[1], mir_b_select(b, minus, mir_b_binop(b, MOP_ISub, zero, mag), mag));
  mir_b_ret(b, ob_flag(b, b->func.ret, 1));
  mir_b_enter(b, fail); mir_b_ret(b, ob_flag(b, b->func.ret, 0));
  mir_b_switch_to(b, slow); mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 2));
}

static void sf_contains(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2]; mir_b_params(b, ps, 2);
  const MirBlock slow = mir_b_new_block(b), one_byte = mir_b_new_block(b);
  const ObStrBytes h = ob_str_bytes(b, ob_mem_slot(b, ps[0], MIR_STR)), n = ob_str_bytes(b, ob_mem_slot(b, ps[1], MIR_STR));
  mir_b_cond_enter(b, ob_and(b, ob_icmp_k(b, MCC_LT, h.len, 32), ob_icmp_k(b, MCC_EQ, n.len, 1)), one_byte, slow);
  const MirValue zero = mir_b_iconst(b, 0), c = ob_byte_at(b, n.data, zero);
  const MirVar at = ob_ivar(b, zero);
  const ObLoop loop = ob_loop(b);
  const MirValue i = mir_b_use_var(b, at);
  ob_brk_if(b, mir_b_icmp(b, MCC_GE, i, h.len), loop.exit);
  ob_ret_if(b, mir_b_icmp(b, MCC_EQ, ob_byte_at(b, h.data, i), c), ob_flag(b, b->func.ret, 1));
  mir_b_def_var(b, at, ob_int(b, MOP_IAdd, i, 1));
  ob_loop_end(b, &loop);
  mir_b_ret(b, ob_flag(b, b->func.ret, 0));
  mir_b_switch_to(b, slow); mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 2));
}

static MirValue sf_cont(MirBuilder *b, MirValue text, MirValue offset, int64_t k) {
  return ob_int(b, MOP_And, mir_b_str_byte(b, text, ob_int(b, MOP_IAdd, offset, k)), 0x3F);
}

static void sf_scalar_at(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[4]; mir_b_params(b, ps, 4);
  const MirValue text = ps[0], off = ps[1], len = mir_b_emit1(b, MOP_StrBytes, text, mir_imm_none(), MIR_INT);
  const MirBlock slow = mir_b_new_block(b), read = mir_b_new_block(b), lead = mir_b_new_block(b);
  mir_b_cond_enter(b, ob_and(b, ob_icmp_k(b, MCC_GE, off, 0), mir_b_icmp(b, MCC_LT, off, len)), read, slow);
  const MirValue b0 = mir_b_str_byte(b, text, off);
  ob_ret_if(b, ob_icmp_k(b, MCC_LT, b0, 128), b0);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, b0, 0xC0), lead, slow);
  ob_ret_if(b, ob_icmp_k(b, MCC_LT, b0, 0xE0), ob_or(b, ob_shift(b, MSH_SHL, ob_int(b, MOP_And, b0, 0x1F), 6), sf_cont(b, text, off, 1)));
  ob_ret_if(b, ob_icmp_k(b, MCC_LT, b0, 0xF0),
            ob_or(b, ob_or(b, ob_shift(b, MSH_SHL, ob_int(b, MOP_And, b0, 0x0F), 12), ob_shift(b, MSH_SHL, sf_cont(b, text, off, 1), 6)), sf_cont(b, text, off, 2)));
  mir_b_ret(b, ob_or(b, ob_or(b, ob_or(b, ob_shift(b, MSH_SHL, ob_int(b, MOP_And, b0, 0x07), 18), ob_shift(b, MSH_SHL, sf_cont(b, text, off, 1), 12)),
                              ob_shift(b, MSH_SHL, sf_cont(b, text, off, 2), 6)), sf_cont(b, text, off, 3)));
  mir_b_enter(b, slow); mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 4));
}

static void sf_scalar_text(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2]; mir_b_params(b, ps, 2);
  const MirBlock slow = mir_b_new_block(b), ascii = mir_b_new_block(b), join = mir_b_new_block(b);
  const MirValue bytes = mir_b_add_block_param(b, join, MIR_INT, MM_BORROW), length = mir_b_add_block_param(b, join, MIR_INT, MM_BORROW);
  const MirValue b0 = mir_b_str_byte(b, ps[0], ps[1]);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_LT, b0, 128), ascii, slow);
  mir_b_br(b, join, (const MirValue[]){b0, mir_b_iconst(b, 1)}, 2);
  mir_b_enter(b, slow);
  const MirValue scalar = mir_b_call_rt(b, slow_ext, ps, 2), made = ob_mem_slot(b, scalar, MIR_STR);
  const MirValue mw[2] = {ob_load(b, made, 0, MIR_INT), ob_str_inline_len(b, ob_load(b, made, OPT_STR_WORD, MIR_INT))};
  mir_b_drop(b, scalar); mir_b_br(b, join, mw, 2);
  mir_b_enter(b, join);
  const MirValue out = mir_b_slot(b, MIR_STR);
  ob_store_pair(b, out, bytes, ob_or(b, mir_b_iconst(b, (int64_t)(UINT64_C(1) << OPT_STR_TAG_SHIFT)), ob_shift(b, MSH_SHL, length, OPT_STR_INLINE_LEN_SHIFT)));
  mir_b_ret(b, mir_b_take(b, out, MIR_STR));
}

static void sf_to_bytes(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[1]; mir_b_params(b, ps, 1);
  const MirBlock empty = mir_b_new_block(b), slow = mir_b_new_block(b);
  const ObStrBytes text = ob_str_bytes(b, ob_mem_slot(b, ps[0], MIR_STR));
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_EQ, text.len, 0), empty, slow);
  const MirValue made = mir_b_slot(b, MIR_BYTES), zero = mir_b_iconst(b, 0);
  for (int64_t w = 0; w < 3; w++) mir_b_store(b, ob_add(b, made, w * OPT_STR_WORD), zero);
  mir_b_ret(b, mir_b_take(b, made, MIR_BYTES));
  mir_b_switch_to(b, slow); mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 1));
}

static MirValue sf_diff_overlapping(MirBuilder *b, MirValue x, MirValue y, MirValue n, int64_t w) {
  const MirValue back = ob_int(b, MOP_ISub, n, w);
  return ob_or(b, mir_b_binop(b, MOP_Xor, ob_loadu(b, x, w), ob_loadu(b, y, w)),
               mir_b_binop(b, MOP_Xor, ob_loadu(b, ob_past(b, x, back), w), ob_loadu(b, ob_past(b, y, back), w)));
}

static void sf_affix(MirBuilder *b, uint32_t slow_ext, bool end, bool equal) {
  MirValue ps[2]; mir_b_params(b, ps, 2);
  if (equal) {
    const MirValue tw = ob_mem_slot(b, ps[0], MIR_STR), pw = ob_mem_slot(b, ps[1], MIR_STR);
    const MirValue tw1 = ob_load(b, tw, OPT_STR_WORD, MIR_INT), pw1 = ob_load(b, pw, OPT_STR_WORD, MIR_INT);
    const MirBlock both = mir_b_new_block(b), other = mir_b_new_block(b);
    mir_b_cond_enter(b, ob_and(b, ob_str_is_inline(b, tw1), ob_str_is_inline(b, pw1)), both, other);
    mir_b_ret(b, ob_and(b, mir_b_icmp(b, MCC_EQ, ob_load(b, tw, 0, MIR_INT), ob_load(b, pw, 0, MIR_INT)), mir_b_icmp(b, MCC_EQ, tw1, pw1)));
    mir_b_switch_to(b, other);
  }
  const ObStrBytes t = ob_str_bytes(b, ob_mem_slot(b, ps[0], MIR_STR)), p = ob_str_bytes(b, ob_mem_slot(b, ps[1], MIR_STR));
  ob_ret_if(b, mir_b_icmp(b, equal ? MCC_NE : MCC_GT, p.len, t.len), mir_b_bconst(b, false));
  const MirBlock slow = mir_b_new_block(b), fits = mir_b_new_block(b);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_GT, p.len, 16), slow, fits);
  mir_b_switch_to(b, fits);
  const MirValue zero = mir_b_iconst(b, 0), win = ob_past(b, t.data, end ? mir_b_binop(b, MOP_ISub, t.len, p.len) : zero);
  ob_ret_if(b, mir_b_icmp(b, MCC_EQ, p.len, zero), mir_b_bconst(b, true));
  ob_ret_if(b, ob_icmp_k(b, MCC_GE, p.len, 8), ob_icmp_k(b, MCC_EQ, sf_diff_overlapping(b, win, p.data, p.len, 8), 0));
  ob_ret_if(b, ob_icmp_k(b, MCC_GE, p.len, 4), ob_icmp_k(b, MCC_EQ, sf_diff_overlapping(b, win, p.data, p.len, 4), 0));
  const MirValue ks[3] = {zero, ob_shift(b, MSH_USHR, p.len, 1), ob_int(b, MOP_ISub, p.len, 1)};
  MirValue diff = zero;
  for (uint32_t k = 0; k < 3; k++) diff = ob_or(b, diff, mir_b_binop(b, MOP_Xor, ob_byte_at(b, win, ks[k]), ob_byte_at(b, p.data, ks[k])));
  mir_b_ret(b, ob_icmp_k(b, MCC_EQ, diff, 0));
  mir_b_switch_to(b, slow); mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 2));
}

static void sf_starts_with(MirBuilder *b, uint32_t s) { sf_affix(b, s, false, false); }
static void sf_ends_with(MirBuilder *b, uint32_t s) { sf_affix(b, s, true, false); }
static void sf_equal(MirBuilder *b, uint32_t s) { sf_affix(b, s, false, true); }

static void sf_compare(MirBuilder *b, uint32_t slow_ext) {
  MirValue ps[2]; mir_b_params(b, ps, 2);
  const MirBlock scan = mir_b_new_block(b), slow = mir_b_new_block(b), general = mir_b_new_block(b), wdiff = mir_b_new_block(b);
  const MirBlock inl = mir_b_new_block(b), inl2 = mir_b_new_block(b), lens = mir_b_new_block(b);
  const MirValue minus = mir_b_iconst(b, -1), plus = mir_b_iconst(b, 1), zero = mir_b_iconst(b, 0);
  const MirValue sx = ob_mem_slot(b, ps[0], MIR_STR), sy = ob_mem_slot(b, ps[1], MIR_STR);
  const MirValue dx = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW), dy = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW), dd = mir_b_add_block_param(b, wdiff, MIR_INT, MM_BORROW);
  const MirValue x0 = ob_load(b, sx, 0, MIR_INT), x1 = ob_load(b, sx, OPT_STR_WORD, MIR_INT);
  const MirValue y0 = ob_load(b, sy, 0, MIR_INT), y1 = ob_load(b, sy, OPT_STR_WORD, MIR_INT);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_EQ, ob_or(b, ob_int(b, MOP_Xor, ob_str_tag(b, x1), 1), ob_int(b, MOP_Xor, ob_str_tag(b, y1), 1)), 0), inl, general);
  const MirValue first = mir_b_binop(b, MOP_Xor, x0, y0);
  mir_b_br_if(b, ob_icmp_k(b, MCC_EQ, first, 0), inl2, NULL, 0, wdiff, (const MirValue[]){x0, y0, first}, 3);
  mir_b_enter(b, inl2);
  const int64_t bmask = ((int64_t)1 << OPT_STR_INLINE_LEN_SHIFT) - 1;
  const MirValue m1 = ob_int(b, MOP_And, x1, bmask), m2 = ob_int(b, MOP_And, y1, bmask), sec = mir_b_binop(b, MOP_Xor, m1, m2);
  mir_b_br_if(b, ob_icmp_k(b, MCC_EQ, sec, 0), lens, NULL, 0, wdiff, (const MirValue[]){m1, m2, sec}, 3);
  mir_b_enter(b, lens);
  const MirValue lx = ob_str_inline_len(b, x1), ly = ob_str_inline_len(b, y1);
  mir_b_ret(b, mir_b_select(b, mir_b_icmp(b, MCC_LT, lx, ly), minus, mir_b_select(b, mir_b_icmp(b, MCC_GT, lx, ly), plus, zero)));
  mir_b_switch_to(b, wdiff);
  const MirValue sh = ob_int(b, MOP_And, mir_b_emit1(b, MOP_BitCount, dd, mir_imm_kind(MBC_CTZ), MIR_INT), -8);
  mir_b_ret(b, mir_b_select(b, mir_b_icmp(b, MCC_LT, ob_int(b, MOP_And, mir_b_shift(b, MSH_USHR, dx, sh), 255), ob_int(b, MOP_And, mir_b_shift(b, MSH_USHR, dy, sh), 255)), minus, plus));
  mir_b_switch_to(b, general);
  const ObStrBytes xs = ob_str_bytes(b, sx), ys = ob_str_bytes(b, sy);
  const MirValue shorter = mir_b_icmp(b, MCC_LT, xs.len, ys.len), n = mir_b_select(b, shorter, xs.len, ys.len);
  mir_b_cond_seal(b, ob_icmp_k(b, MCC_GT, n, 16), slow, scan);
  mir_b_switch_to(b, slow); mir_b_ret(b, mir_b_call_rt(b, slow_ext, ps, 2));
  mir_b_switch_to(b, scan);
  const MirVar at = ob_ivar(b, zero);
  const ObLoop wl = ob_loop(b);
  const MirValue w = mir_b_use_var(b, at), wend = ob_int(b, MOP_IAdd, w, 8);
  ob_brk_if(b, mir_b_icmp(b, MCC_GT, wend, n), wl.exit);
  const MirValue xw = ob_loadu(b, ob_past(b, xs.data, w), 8), yw = ob_loadu(b, ob_past(b, ys.data, w), 8), df = mir_b_binop(b, MOP_Xor, xw, yw);
  const MirBlock wstep = mir_b_new_block(b);
  mir_b_br_if(b, ob_icmp_k(b, MCC_EQ, df, 0), wstep, NULL, 0, wdiff, (const MirValue[]){xw, yw, df}, 3);
  mir_b_seal_block(b, wdiff); mir_b_enter(b, wstep); mir_b_def_var(b, at, wend);
  ob_loop_end(b, &wl);
  const ObLoop bl = ob_loop(b);
  const MirValue i = mir_b_use_var(b, at);
  ob_brk_if(b, mir_b_icmp(b, MCC_GE, i, n), bl.exit);
  const MirValue xb = ob_byte_at(b, xs.data, i), yb = ob_byte_at(b, ys.data, i);
  ob_ret_if(b, mir_b_icmp(b, MCC_NE, xb, yb), mir_b_select(b, mir_b_icmp(b, MCC_LT, xb, yb), minus, plus));
  mir_b_def_var(b, at, ob_int(b, MOP_IAdd, i, 1));
  ob_loop_end(b, &bl);
  mir_b_ret(b, mir_b_select(b, shorter, minus, mir_b_select(b, mir_b_icmp(b, MCC_GT, xs.len, ys.len), plus, zero)));
}

typedef struct SfKind { uint8_t role; const char *name; uint32_t nparams; MirTy params[4], ret; void (*build)(MirBuilder *b, uint32_t slow_ext); } SfKind;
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

static bool sf_rewrite(MirModule *m, MsArena *a, OptCache *cache, uint32_t fi, uint32_t bi, uint32_t ii) {
  MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
  const MirExtern *e = &m->externs.ptr[inst->imm.a];
  const SfKind *kind = NULL;
  for (uint32_t k = 0; k < MS_COUNT_OF(sf_kinds); k++) {
    const SfKind *c = &sf_kinds[k];
    if (c->role != e->role || c->nparams != e->nparams || (c->ret != e->ret && !(c->ret == MIR_BOOL && e->ret == MIR_UINT8))) continue;
    bool same = true; for (uint32_t p = 0; p < c->nparams && same; p++) same = c->params[p] == e->params[p].ty;
    if (same) { kind = c; break; }
  }
  if (kind == NULL) return false;
  const uint64_t key[2] = {(uint64_t)(kind - sf_kinds), e->ret};
  uint32_t helper = opt_cache_get(cache, key, 2);
  if (helper == MIR_NONE) {
    MirParam params[4]; for (uint32_t p = 0; p < kind->nparams; p++) params[p] = (MirParam){kind->params[p], MM_BORROW};
    MirBuilder b; mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text(kind->name)), params, kind->nparams, e->ret);
    kind->build(&b, inst->imm.a);
    if ((helper = ob_finish(&b)) == MIR_NONE) return false;
    opt_cache_put(a, cache, key, 2, helper);
    inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
  }
  opt_call_set_fn(inst, helper);
  return true;
}

bool opt_strfast(MirModule *m) { return opt_rewrite_ext_calls(m, sf_rewrite); }

/* ---- opt_viewfast ---- */

typedef struct VfView { MirValue text, start, end, out, slot, w1; MirBlock slow; } VfView;
typedef enum VfKind { VK_NONE, VK_STRING_VIEW, VK_STRING_SLICE, VK_STRING_VIEW_VALUE, VK_BYTES_VIEW } VfKind;

static void vf_short_block(MirBuilder *b, const VfView *v, MirValue p, MirValue n) {
  const MirBlock big = mir_b_new_block(b), rest = mir_b_new_block(b), mid = mir_b_new_block(b), tiny = mir_b_new_block(b), small = mir_b_new_block(b), join = mir_b_new_block(b);
  const MirValue zero = mir_b_iconst(b, 0); const MirVar low = ob_ivar(b, zero), high = ob_ivar(b, zero);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, n, 8), big, rest);
  mir_b_def_var(b, low, ob_loadu(b, p, 8));
  mir_b_def_var(b, high, mir_b_shift(b, MSH_USHR, ob_shift(b, MSH_USHR, ob_loadu(b, ob_past(b, p, ob_int(b, MOP_ISub, n, 8)), 8), 8),
                                     ob_shift(b, MSH_SHL, mir_b_binop(b, MOP_ISub, mir_b_iconst(b, 15), n), 3)));
  mir_b_jmp(b, join);
  mir_b_switch_to(b, rest);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, n, 4), mid, tiny);
  const MirValue back4 = ob_int(b, MOP_ISub, n, 4);
  mir_b_def_var(b, low, ob_or(b, ob_loadu(b, p, 4), mir_b_shift(b, MSH_SHL, ob_loadu(b, ob_past(b, p, back4), 4), ob_shift(b, MSH_SHL, back4, 3))));
  mir_b_jmp(b, join);
  mir_b_switch_to(b, tiny);
  mir_b_cond_enter(b, mir_b_icmp(b, MCC_GT, n, zero), small, join);
  const MirValue half = ob_shift(b, MSH_USHR, n, 1), last_at = ob_int(b, MOP_ISub, n, 1);
  mir_b_def_var(b, low, ob_or(b, ob_or(b, ob_loadu(b, p, 1), mir_b_shift(b, MSH_SHL, ob_byte_at(b, p, half), ob_shift(b, MSH_SHL, half, 3))),
                              mir_b_shift(b, MSH_SHL, ob_byte_at(b, p, last_at), ob_shift(b, MSH_SHL, last_at, 3))));
  mir_b_jmp_enter(b, join);
  ob_store_pair(b, v->out, mir_b_use_var(b, low), ob_or(b, ob_int(b, MOP_Or, ob_shift(b, MSH_SHL, n, OPT_STR_INLINE_LEN_SHIFT), (int64_t)1 << OPT_STR_TAG_SHIFT), mir_b_use_var(b, high)));
}

static uint32_t vf_build(MirModule *m, uint32_t slow_ext, VfKind kind) {
  const bool borrowed = kind == VK_STRING_VIEW_VALUE, slice = kind == VK_STRING_SLICE || borrowed;
  const MirTy bound = m->externs.ptr[slow_ext].params[1].ty;
  const MirParam params[4] = {{MIR_STR, MM_BORROW}, {bound, MM_BORROW}, {bound, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text(borrowed ? "string_view_value" : slice ? "string_slice" : "string_view")), params, slice ? 3 : 4, slice ? MIR_STR : MIR_VOID);
  b.func.ret_borrowed = b.func.ret_view = borrowed;
  MirValue ps[4]; mir_b_params(&b, ps, slice ? 3 : 4);
  VfView v = {ps[0], ob_word(&b, ps[1], bound), ob_word(&b, ps[2], bound), slice ? mir_b_slot(&b, MIR_STR) : ps[3], ob_mem_slot(&b, ps[0], MIR_STR), 0, mir_b_new_block(&b)};
  v.w1 = ob_load(&b, v.slot, OPT_STR_WORD, MIR_INT);
  const MirBlock join = mir_b_new_block(&b), flat_b = mir_b_new_block(&b), inl_b = mir_b_new_block(&b), short_b = mir_b_new_block(&b);
  const MirBlock long_b = kind == VK_STRING_SLICE ? v.slow : mir_b_new_block(&b);
  const MirValue res = slice ? mir_b_add_block_param(&b, join, MIR_STR, borrowed ? MM_BORROW : MM_MOVE) : MIR_NONE;
  const MirValue sp = mir_b_add_block_param(&b, short_b, MIR_PTR, MM_BORROW), sn = mir_b_add_block_param(&b, short_b, MIR_INT, MM_BORROW);
  const MirValue zero = mir_b_iconst(&b, 0);
  mir_b_cond_seal(&b, ob_str_is_inline(&b, v.w1), inl_b, flat_b);
  mir_b_switch_to(&b, inl_b);
  const MirValue top_bits = ob_int(&b, MOP_And, ob_or(&b, ob_load(&b, v.slot, 0, MIR_INT), ob_int(&b, MOP_And, v.w1, ((int64_t)1 << OPT_STR_INLINE_LEN_SHIFT) - 1)), (int64_t)0x8080808080808080ULL);
  const MirValue iok[4] = {mir_b_icmp(&b, MCC_GE, v.start, zero), mir_b_icmp(&b, MCC_LE, v.start, v.end), mir_b_icmp(&b, MCC_LE, v.end, ob_str_inline_len(&b, v.w1)), mir_b_icmp(&b, MCC_EQ, top_bits, zero)};
  mir_b_cond_enter(&b, ob_all(&b, iok, 4), mir_b_new_block(&b), v.slow);
  mir_b_br(&b, short_b, (const MirValue[]){ob_past(&b, v.slot, v.start), mir_b_binop(&b, MOP_ISub, v.end, v.start)}, 2);
  mir_b_switch_to(&b, flat_b);
  const MirValue flen = ob_str_flat_len(&b, v.w1);
  const MirValue fok[4] = {ob_icmp_k(&b, MCC_NE, ob_str_tag(&b, v.w1), 1), mir_b_icmp(&b, MCC_GE, v.start, zero), mir_b_icmp(&b, MCC_LE, v.start, v.end), mir_b_icmp(&b, MCC_LE, v.end, flen)};
  const MirBlock fast = mir_b_new_block(&b), bnd = mir_b_new_block(&b), scan = mir_b_new_block(&b), as = mir_b_new_block(&b), cs = mir_b_new_block(&b), ce = mir_b_new_block(&b);
  mir_b_cond(&b, ob_all(&b, fok, 4), bnd, v.slow); mir_b_enter(&b, bnd);
  const MirValue bytes = ob_load(&b, v.slot, 0, MIR_PTR);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_NE, ob_int(&b, MOP_And, v.w1, OPT_STR_ASCII), zero), fast, scan); mir_b_enter(&b, scan);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_EQ, v.start, flen), fast, cs); mir_b_enter(&b, cs);
  mir_b_cond(&b, ob_icmp_k(&b, MCC_NE, ob_int(&b, MOP_And, ob_byte_at(&b, bytes, v.start), 0xC0), 0x80), as, v.slow); mir_b_enter(&b, as);
  mir_b_cond(&b, mir_b_icmp(&b, MCC_EQ, v.end, flen), fast, ce); mir_b_enter(&b, ce);
  mir_b_cond(&b, ob_icmp_k(&b, MCC_NE, ob_int(&b, MOP_And, ob_byte_at(&b, bytes, v.end), 0xC0), 0x80), fast, v.slow); mir_b_enter(&b, fast);
  const MirValue ffrom = ob_past(&b, bytes, v.start), fn = mir_b_binop(&b, MOP_ISub, v.end, v.start);
  mir_b_br_if(&b, ob_icmp_k(&b, MCC_LE, fn, OPT_STR_INLINE_MAX), short_b, (const MirValue[]){ffrom, fn}, 2, long_b, NULL, 0);
  mir_b_seal_block(&b, short_b);
  if (kind != VK_STRING_SLICE) {
    mir_b_enter(&b, long_b);
    ob_store_pair(&b, v.out, ffrom, ob_int(&b, MOP_Or, fn, (int64_t)(3ULL << OPT_STR_TAG_SHIFT)));
    const MirValue vw = slice ? mir_b_load_or_take(&b, v.out, MIR_STR, !b.func.ret_borrowed) : MIR_NONE;
    mir_b_br(&b, join, slice ? &vw : NULL, slice ? 1 : 0);
  }
  mir_b_switch_to(&b, short_b); vf_short_block(&b, &v, sp, sn);
  const MirValue pc = slice ? mir_b_load_or_take(&b, v.out, MIR_STR, !b.func.ret_borrowed) : MIR_NONE;
  mir_b_br(&b, join, slice ? &pc : NULL, slice ? 1 : 0);
  mir_b_enter(&b, v.slow);
  const MirValue cp = mir_b_call_rt(&b, slow_ext, ps, slice ? 3 : 4);
  mir_b_br(&b, join, slice ? &cp : NULL, slice ? 1 : 0);
  mir_b_enter(&b, join); mir_b_ret(&b, slice ? res : mir_b_unit(&b));
  return ob_finish(&b);
}

static uint32_t vf_build_bytes(MirModule *m, uint32_t slow_ext, MirTy bty) {
  const MirTy bound = m->externs.ptr[slow_ext].params[1].ty;
  const MirParam params[4] = {{bty, MM_BORROW}, {bound, MM_BORROW}, {bound, MM_BORROW}, {MIR_PTR, MM_BORROW}};
  MirBuilder b; mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text(bty == MIR_PTR ? "bytes_view_at" : "bytes_view")), params, 4, MIR_VOID);
  MirValue ps[4]; mir_b_params(&b, ps, 4);
  const MirBlock fast = mir_b_new_block(&b), slow = mir_b_new_block(&b), join = mir_b_new_block(&b);
  const MirValue list = ob_mem_slot(&b, ps[0], bty), len = ob_load(&b, list, OPT_STR_WORD, MIR_INT), zero = mir_b_iconst(&b, 0);
  const MirValue from = ob_word(&b, ps[1], bound), upto = ob_word(&b, ps[2], bound);
  const MirValue ok[3] = {mir_b_icmp(&b, MCC_GE, from, zero), mir_b_icmp(&b, MCC_LT, from, upto), mir_b_icmp(&b, MCC_LE, upto, len)};
  mir_b_cond_enter(&b, ob_all(&b, ok, 3), fast, slow);
  ob_store_pair(&b, ps[3], ob_past(&b, ob_load(&b, list, 0, MIR_PTR), from), mir_b_binop(&b, MOP_ISub, upto, from));
  mir_b_store(&b, ob_add(&b, ps[3], 2 * OPT_STR_WORD), zero); mir_b_jmp(&b, join);
  mir_b_switch_to(&b, slow); (void)mir_b_call_rt(&b, slow_ext, ps, 4); mir_b_jmp_enter(&b, join);
  mir_b_ret(&b, mir_b_unit(&b));
  return ob_finish(&b);
}

static bool vf_rewrite(MirModule *m, MsArena *a, OptCache *cache, uint32_t fi, uint32_t bi, uint32_t ii) {
  MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
  const MirExtern *e = &m->externs.ptr[inst->imm.a];
  VfKind kind = VK_NONE;
  if ((e->role == MR_STRING_SLICE || e->role == MR_VIEW_RESULT) && e->nparams == 3 && e->ret == MIR_STR &&
      e->params[0].ty == MIR_STR && ob_is_word(e->params[1].ty) && e->params[2].ty == e->params[1].ty) {
    kind = e->role == MR_VIEW_RESULT ? VK_STRING_VIEW_VALUE : VK_STRING_SLICE;
  } else if (e->role == MR_BORROWS_ARGUMENT && e->nparams == 4 && e->ret == MIR_VOID && ob_is_word(e->params[1].ty) &&
             e->params[2].ty == e->params[1].ty && e->params[3].ty == MIR_PTR) {
    kind = e->params[0].ty == MIR_STR ? VK_STRING_VIEW : (e->params[0].ty == MIR_BYTES || e->params[0].ty == MIR_PTR) ? VK_BYTES_VIEW : VK_NONE;
  }
  if (kind == VK_NONE) return false;
  const MirTy ty = e->params[0].ty;
  const uint64_t key[3] = {kind, ty, e->params[1].ty};
  uint32_t helper = opt_cache_get(cache, key, 3);
  if (helper == MIR_NONE) {
    helper = kind == VK_BYTES_VIEW ? vf_build_bytes(m, inst->imm.a, ty) : vf_build(m, inst->imm.a, kind);
    if (helper == MIR_NONE) return false;
    opt_cache_put(a, cache, key, 3, helper);
    inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
  }
  opt_call_set_fn(inst, helper);
  return true;
}

bool opt_viewfast(MirModule *m) { return opt_rewrite_ext_calls(m, vf_rewrite); }

/* ---- opt_appendfast ---- */

static void af_copy_ends(MirBuilder *b, MirValue src, MirValue dst, MirValue n, int64_t w, MirBlock done) {
  const MirValue back = ob_int(b, MOP_ISub, n, w);
  ob_storeu(b, dst, ob_loadu(b, src, w), w);
  ob_storeu(b, ob_past(b, dst, back), ob_loadu(b, ob_past(b, src, back), w), w);
  mir_b_jmp(b, done);
}

static uint32_t af_build(MirModule *m, uint32_t slow) {
  const MirParam params[2] = {{MIR_STR, MM_MOVE}, {MIR_STR, MM_BORROW}};
  MirBuilder b; mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("string_append_fast")), params, 2, MIR_STR);
  MirValue ps[2]; mir_b_params(&b, ps, 2);
  const MirBlock fast = mir_b_new_block(&b), slow_b = mir_b_new_block(&b);
  const MirValue sa = mir_b_slot_with(&b, MIR_STR, ps[0], true), sb = mir_b_slot_with(&b, MIR_STR, ps[1], false);
  const MirValue aw0 = ob_load(&b, sa, 0, MIR_INT), aw1 = ob_load(&b, sa, 8, MIR_INT);
  const MirValue bw0 = ob_load(&b, sb, 0, MIR_INT), bw1 = ob_load(&b, sb, 8, MIR_INT);
  const MirValue zero = mir_b_iconst(&b, 0), la = ob_str_flat_len(&b, aw1), inl = ob_str_is_inline(&b, bw1);
  const MirValue lb = mir_b_select(&b, inl, ob_str_inline_len(&b, bw1), ob_str_flat_len(&b, bw1));
  const MirValue spare = ob_int(&b, MOP_And, ob_shift(&b, MSH_USHR, aw1, OPT_STR_SPARE_SHIFT), OPT_STR_SPARE_FIELD);
  const MirValue apart = ob_or(&b, inl, ob_or(&b, mir_b_icmp(&b, MCC_LT, bw0, aw0), mir_b_icmp(&b, MCC_GT, bw0, mir_b_binop(&b, MOP_IAdd, aw0, la))));
  const MirValue bits_ascii = mir_b_icmp(&b, MCC_EQ, ob_or(&b, ob_int(&b, MOP_And, bw0, (int64_t)UINT64_C(0x8080808080808080)), ob_int(&b, MOP_And, bw1, INT64_C(0x0080808080808080))), zero);
  const MirValue ascii = ob_or(&b, mir_b_icmp(&b, MCC_EQ, ob_int(&b, MOP_And, aw1, OPT_STR_ASCII), zero),
                               mir_b_select(&b, inl, bits_ascii, mir_b_icmp(&b, MCC_NE, ob_int(&b, MOP_And, bw1, OPT_STR_ASCII), zero)));
  const MirValue conds[7] = {mir_b_icmp(&b, MCC_EQ, ob_str_tag(&b, aw1), zero), mir_b_icmp(&b, MCC_GT, la, zero),
                             mir_b_icmp(&b, MCC_GT, lb, zero), ob_icmp_k(&b, MCC_LE, lb, 16), mir_b_icmp(&b, MCC_GE, spare, lb), apart, ascii};
  mir_b_cond_enter(&b, ob_all(&b, conds, 7), fast, slow_b);
  const MirValue from = mir_b_select(&b, inl, sb, ob_load(&b, sb, 0, MIR_PTR)), dst = ob_past(&b, ob_load(&b, sa, 0, MIR_PTR), la);
  const MirBlock big = mir_b_new_block(&b), rest = mir_b_new_block(&b), mid = mir_b_new_block(&b), small = mir_b_new_block(&b), done = mir_b_new_block(&b);
  mir_b_cond_enter(&b, ob_icmp_k(&b, MCC_GE, lb, 8), big, rest); af_copy_ends(&b, from, dst, lb, 8, done);
  mir_b_switch_to(&b, rest); mir_b_cond_enter(&b, ob_icmp_k(&b, MCC_GE, lb, 4), mid, small); af_copy_ends(&b, from, dst, lb, 4, done);
  mir_b_switch_to(&b, small);
  const MirValue half = ob_shift(&b, MSH_USHR, lb, 1), last = ob_int(&b, MOP_ISub, lb, 1);
  ob_storeu(&b, dst, ob_loadu(&b, from, 1), 1);
  ob_storeu(&b, ob_past(&b, dst, half), ob_loadu(&b, ob_past(&b, from, half), 1), 1);
  ob_storeu(&b, ob_past(&b, dst, last), ob_loadu(&b, ob_past(&b, from, last), 1), 1);
  mir_b_jmp_enter(&b, done);
  mir_b_store(&b, ob_add(&b, sa, 8), mir_b_binop(&b, MOP_ISub, mir_b_binop(&b, MOP_IAdd, aw1, lb), ob_shift(&b, MSH_SHL, lb, OPT_STR_SPARE_SHIFT)));
  mir_b_ret(&b, mir_b_take(&b, sa, MIR_STR));
  mir_b_switch_to(&b, slow_b);
  mir_b_ret(&b, mir_b_call_rt(&b, slow, (const MirValue[]){mir_b_take(&b, sa, MIR_STR), ps[1]}, 2));
  return ob_finish(&b);
}

static bool af_rewrite(MirModule *m, MsArena *a, OptCache *cache, uint32_t fi, uint32_t bi, uint32_t ii) {
  if (m->funcs.ptr[fi].inline_hint == MINL_ALWAYS) return false;
  MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
  if (opt_ext_role(m, inst) != MR_STRING_APPEND) return false;
  const uint64_t key = inst->imm.a;
  uint32_t helper = opt_cache_get(cache, &key, 1);
  if (helper == MIR_NONE) {
    if ((helper = af_build(m, inst->imm.a)) == MIR_NONE) return false;
    opt_cache_put(a, cache, &key, 1, helper);
    inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
  }
  opt_call_set_fn(inst, helper);
  return true;
}

bool opt_appendfast(MirModule *m) { return opt_rewrite_ext_calls(m, af_rewrite); }
