/* opt_sortgen_drift.c: MIR builders for mergesort and stable driftsort specialized for a comparator. */
#include "compiler/opt/opt_internal.h"

enum { SD_INSERTION_MAX = 12, SD_SMALL = 20 };

typedef struct SdEm {
  MirBuilder *b;
  MirTy elem;
  uint32_t g;
} SdEm;

typedef struct SdPick {
  MirBlock other, join;
  MirValue out;
} SdPick;

typedef struct SdLoop {
  MirBlock head, exit;
} SdLoop;

typedef struct SdMergeVars {
  MirVar l, le, r, re, s;
} SdMergeVars;

typedef struct SdStep {
  MirValue le, re, l1, r1;
} SdStep;

typedef struct SdParts {
  uint32_t ins, merge, part, pivot, quick, msort, mergesort;
} SdParts;

typedef struct SdScan {
  MirValue items, ends, env, n, min_run, zero, one;
} SdScan;

/* ---- builder primitives ---- */

static inline MirValue sd_b2i(SdEm *e, MirValue flag) {
  return mir_b_emit1(e->b, MOP_B2I, flag, mir_imm_none(), MIR_INT);
}

static inline MirVar sd_var(SdEm *e, MirValue init) {
  const MirVar v = mir_b_declare_var(e->b, MIR_INT, MM_BORROW);
  mir_b_def_var(e->b, v, init);
  return v;
}

static inline MirValue sd_at(SdEm *e, MirValue list, MirValue i) {
  return mir_b_emit2(e->b, MOP_ListAddrU, list, i, mir_imm_none(), MIR_PTR);
}

static inline MirValue sd_load_at(SdEm *e, MirValue p) { return mir_b_load(e->b, p, e->elem); }
static inline MirValue sd_ld(SdEm *e, MirValue list, MirValue i) { return sd_load_at(e, sd_at(e, list, i)); }
static inline void sd_st(SdEm *e, MirValue list, MirValue i, MirValue v) { mir_b_store(e->b, sd_at(e, list, i), v); }
static inline MirValue sd_ld_int(SdEm *e, MirValue ints, MirValue i) { return mir_b_load(e->b, sd_at(e, ints, i), MIR_INT); }
static inline void sd_unit_ret(SdEm *e) { mir_b_ret(e->b, mir_b_unit(e->b)); }

static MirValue sd_less(SdEm *e, MirValue env, MirValue x, MirValue y) {
  const MirValue args[3] = {env, x, y};
  const MirValue c = mir_b_call(e->b, e->g, args, 3);
  return mir_b_icmp(e->b, MCC_LT, c, mir_b_iconst(e->b, 0));
}

static MirValue sd_not_less(SdEm *e, MirValue env, MirValue x, MirValue y) {
  const MirValue f = sd_b2i(e, sd_less(e, env, x, y));
  return mir_b_icmp(e->b, MCC_EQ, f, mir_b_iconst(e->b, 0));
}

static MirBlock sd_if(SdEm *e, MirValue cond) {
  const MirBlock t = mir_b_new_block(e->b), join = mir_b_new_block(e->b);
  mir_b_cond(e->b, cond, t, join);
  mir_b_enter(e->b, t);
  return join;
}

static MirBlock sd_if_ret(SdEm *e, MirValue cond) {
  const MirBlock t = mir_b_new_block(e->b), rest = mir_b_new_block(e->b);
  mir_b_cond_enter(e->b, cond, t, rest);
  return rest;
}

static SdPick sd_pick(SdEm *e, MirTy ty, MirValue cond) {
  const MirBlock ta = mir_b_new_block(e->b), tc = mir_b_new_block(e->b), join = mir_b_new_block(e->b);
  const MirValue out = mir_b_add_block_param(e->b, join, ty, MM_BORROW);
  mir_b_cond_enter(e->b, cond, ta, tc);
  return (SdPick){tc, join, out};
}

static void sd_pick_else(SdEm *e, const SdPick *p, MirValue first) {
  mir_b_br(e->b, p->join, &first, 1);
  mir_b_switch_to(e->b, p->other);
}

static MirValue sd_pick_end(SdEm *e, const SdPick *p, MirValue second) {
  mir_b_br(e->b, p->join, &second, 1);
  mir_b_enter(e->b, p->join);
  return p->out;
}

static SdLoop sd_loop(SdEm *e) {
  const MirBlock head = mir_b_new_block(e->b), exit = mir_b_new_block(e->b);
  mir_b_jmp(e->b, head);
  mir_b_switch_to(e->b, head);
  return (SdLoop){head, exit};
}

static void sd_loop_end(SdEm *e, const SdLoop *l) {
  mir_b_jmp(e->b, l->head);
  mir_b_seal_block(e->b, l->head);
  mir_b_enter(e->b, l->exit);
}

static void sd_brk_if(SdEm *e, MirValue cond, MirBlock exit) {
  const MirBlock go = mir_b_new_block(e->b);
  mir_b_cond(e->b, cond, exit, go);
  mir_b_enter(e->b, go);
}

/* ---- declarations ---- */

static MsName sd_name(MirModule *m, const char *prefix, uint32_t g) {
  const MsSpan tag = ms_names_span(&m->names, m->funcs.ptr[g].name);
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, prefix);
  ms_strbuild_append(&text, tag);
  const MsName name = mir_name(m, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

static uint32_t sd_declare(MirModule *m, MsName name, const MirTy *types, uint32_t n, MirTy ret) {
  MirParam params[8];
  for (uint32_t i = 0; i < n; i++) {
    params[i] = (MirParam){types[i], MM_BORROW};
  }
  MirFunc f;
  mir_func_init(m, &f, name, params, n, ret);
  return mir_add_func(m, &f);
}

static void sd_start(MirBuilder *b, MirModule *m, uint32_t id, MirTy ret) {
  const MirFunc *d = &m->funcs.ptr[id];
  mir_b_init(b, m, d->name, d->params, d->nparams, ret);
  mir_b_func(b)->raw_scratch = true;
}

static void sd_finish(MirBuilder *b, MirModule *m, uint32_t id) {
  MirFunc f = {0};
  (void)mir_b_into_func(b, &f);
  mir_func_release(&m->funcs.ptr[id]);
  m->funcs.ptr[id] = f;
}

/* ---- merge sort ---- */

static void sd_merge_insertion(SdEm *e, MirValue items, MirValue lo, MirValue hi, MirValue env, MirValue one,
                               MirBlock insertion) {
  mir_b_switch_to(e->b, insertion);
  const MirVar iv = mir_b_declare_var(e->b, MIR_INT, MM_BORROW), jv = mir_b_declare_var(e->b, MIR_INT, MM_BORROW);
  mir_b_def_var(e->b, iv, mir_b_binop(e->b, MOP_IAdd, lo, one));
  const MirBlock outer = mir_b_new_block(e->b), outer_body = mir_b_new_block(e->b);
  const MirBlock inner = mir_b_new_block(e->b), inner_body = mir_b_new_block(e->b);
  const MirBlock shift = mir_b_new_block(e->b), place = mir_b_new_block(e->b), done = mir_b_new_block(e->b);
  mir_b_jmp(e->b, outer);
  mir_b_switch_to(e->b, outer);
  MirValue i = mir_b_use_var(e->b, iv);
  mir_b_cond_enter(e->b, mir_b_icmp(e->b, MCC_LT, i, hi), outer_body, done);
  i = mir_b_use_var(e->b, iv);
  const MirValue x = sd_ld(e, items, i);
  mir_b_def_var(e->b, jv, i);
  mir_b_jmp(e->b, inner);
  mir_b_switch_to(e->b, inner);
  MirValue j = mir_b_use_var(e->b, jv);
  mir_b_cond(e->b, mir_b_icmp(e->b, MCC_GT, j, lo), inner_body, place);
  mir_b_enter(e->b, inner_body);
  j = mir_b_use_var(e->b, jv);
  const MirValue jm = mir_b_binop(e->b, MOP_ISub, j, one);
  const MirValue y = sd_ld(e, items, jm);
  mir_b_cond_enter(e->b, sd_less(e, env, x, y), shift, place);
  j = mir_b_use_var(e->b, jv);
  sd_st(e, items, j, y);
  mir_b_def_var(e->b, jv, jm);
  mir_b_jmp(e->b, inner);
  mir_b_seal_block(e->b, inner);
  mir_b_switch_to(e->b, place);
  j = mir_b_use_var(e->b, jv);
  sd_st(e, items, j, x);
  i = mir_b_use_var(e->b, iv);
  mir_b_def_var(e->b, iv, mir_b_binop(e->b, MOP_IAdd, i, one));
  mir_b_jmp(e->b, outer);
  mir_b_seal_block(e->b, outer);
  mir_b_switch_to(e->b, done);
  sd_unit_ret(e);
}

static void sd_merge_copy_back(SdEm *e, MirValue buf, MirValue items, MirValue lo, MirValue hi, MirValue one,
                               MirBlock finish) {
  mir_b_switch_to(e->b, finish);
  const MirVar kv = sd_var(e, lo);
  const MirBlock head = mir_b_new_block(e->b), body = mir_b_new_block(e->b), copied = mir_b_new_block(e->b);
  mir_b_jmp(e->b, head);
  mir_b_switch_to(e->b, head);
  MirValue k = mir_b_use_var(e->b, kv);
  mir_b_cond_enter(e->b, mir_b_icmp(e->b, MCC_LT, k, hi), body, copied);
  k = mir_b_use_var(e->b, kv);
  sd_st(e, items, k, sd_ld(e, buf, k));
  mir_b_def_var(e->b, kv, mir_b_binop(e->b, MOP_IAdd, k, one));
  mir_b_jmp(e->b, head);
  mir_b_seal_block(e->b, head);
  mir_b_switch_to(e->b, copied);
  sd_unit_ret(e);
}

static MirValue sd_merge_decide(SdEm *e, MirValue buf, MirValue env, MirValue one, MirValue first_done,
                                MirValue more_a, MirValue more_b, MirValue ia, MirValue ib, bool dec_one) {
  const MirBlock bt = mir_b_new_block(e->b), bchk = mir_b_new_block(e->b);
  const MirBlock bcmp = mir_b_new_block(e->b), bjoin = mir_b_new_block(e->b);
  const MirValue take = mir_b_add_block_param(e->b, bjoin, MIR_BOOL, MM_BORROW);
  mir_b_cond_enter(e->b, first_done, bt, bchk);
  MirValue flag = mir_b_bconst(e->b, true);
  mir_b_br(e->b, bjoin, &flag, 1);
  mir_b_switch_to(e->b, bchk);
  const MirValue more = mir_b_icmp(e->b, MCC_LT, more_a, more_b);
  const MirValue no = mir_b_bconst(e->b, false);
  mir_b_br_if(e->b, more, bcmp, NULL, 0, bjoin, &no, 1);
  mir_b_enter(e->b, bcmp);
  const MirValue a = dec_one ? mir_b_binop(e->b, MOP_ISub, ia, one) : ia;
  const MirValue b = dec_one ? mir_b_binop(e->b, MOP_ISub, ib, one) : ib;
  const MirValue xa = sd_ld(e, buf, a), yb = sd_ld(e, buf, b);
  flag = sd_less(e, env, xa, yb);
  mir_b_br(e->b, bjoin, &flag, 1);
  mir_b_enter(e->b, bjoin);
  return take;
}

static SdStep sd_merge_front(SdEm *e, const SdMergeVars *v, MirValue buf, MirValue items, MirValue lo, MirValue env,
                             MirValue one) {
  const MirValue l = mir_b_use_var(e->b, v->l), le = mir_b_use_var(e->b, v->le);
  const MirValue r = mir_b_use_var(e->b, v->r), re = mir_b_use_var(e->b, v->re);
  const MirValue take_r = sd_merge_decide(e, buf, env, one, mir_b_icmp(e->b, MCC_EQ, l, le), r, re, r, l, false);
  const MirValue val = sd_ld(e, buf, mir_b_select(e->b, take_r, r, l));
  const MirValue s = mir_b_use_var(e->b, v->s);
  sd_st(e, items, mir_b_binop(e->b, MOP_IAdd, lo, s), val);
  const MirValue tr = sd_b2i(e, take_r);
  const MirValue r1 = mir_b_binop(e->b, MOP_IAdd, r, tr);
  const MirValue one_minus = mir_b_binop(e->b, MOP_ISub, one, tr);
  const MirValue l1 = mir_b_binop(e->b, MOP_IAdd, l, one_minus);
  return (SdStep){le, re, l1, r1};
}

static void sd_merge_back(SdEm *e, const SdMergeVars *v, MirValue buf, MirValue items, MirValue hi, MirValue env,
                          MirValue one, const SdStep *step, MirBlock head) {
  const MirValue le = step->le, re = step->re, l1 = step->l1, r1 = step->r1;
  const MirValue take_l = sd_merge_decide(e, buf, env, one, mir_b_icmp(e->b, MCC_EQ, re, r1), l1, le, re, le, true);
  const MirValue rem1 = mir_b_binop(e->b, MOP_ISub, re, one);
  const MirValue lem1 = mir_b_binop(e->b, MOP_ISub, le, one);
  const MirValue val = sd_ld(e, buf, mir_b_select(e->b, take_l, lem1, rem1));
  const MirValue s = mir_b_use_var(e->b, v->s);
  const MirValue back = mir_b_binop(e->b, MOP_ISub, hi, one);
  sd_st(e, items, mir_b_binop(e->b, MOP_ISub, back, s), val);
  const MirValue tl = sd_b2i(e, take_l);
  const MirValue le1 = mir_b_binop(e->b, MOP_ISub, le, tl);
  const MirValue keep = mir_b_binop(e->b, MOP_ISub, one, tl);
  const MirValue re1 = mir_b_binop(e->b, MOP_ISub, re, keep);
  const MirValue s1 = mir_b_binop(e->b, MOP_IAdd, s, one);
  mir_b_def_var(e->b, v->l, l1);
  mir_b_def_var(e->b, v->le, le1);
  mir_b_def_var(e->b, v->r, r1);
  mir_b_def_var(e->b, v->re, re1);
  mir_b_def_var(e->b, v->s, s1);
  mir_b_jmp(e->b, head);
  mir_b_seal_block(e->b, head);
}

static void sd_merge_runs(SdEm *e, MirValue buf, MirValue items, MirValue lo, MirValue mid, MirValue hi, MirValue env,
                          MirValue n, MirValue one, MirBlock merged) {
  mir_b_switch_to(e->b, merged);
  const MirValue zero = mir_b_iconst(e->b, 0), steps = mir_b_binop(e->b, MOP_Sshr, n, one);
  SdMergeVars v = {sd_var(e, lo), sd_var(e, mid), sd_var(e, mid), sd_var(e, hi), sd_var(e, zero)};
  const MirBlock head = mir_b_new_block(e->b), step = mir_b_new_block(e->b), tail = mir_b_new_block(e->b);
  mir_b_jmp(e->b, head);
  mir_b_switch_to(e->b, head);
  const MirValue s = mir_b_use_var(e->b, v.s);
  mir_b_cond_enter(e->b, mir_b_icmp(e->b, MCC_LT, s, steps), step, tail);
  const SdStep moved = sd_merge_front(e, &v, buf, items, lo, env, one);
  sd_merge_back(e, &v, buf, items, hi, env, one, &moved, head);
  mir_b_switch_to(e->b, tail);
  const MirValue l = mir_b_use_var(e->b, v.l), le = mir_b_use_var(e->b, v.le), r = mir_b_use_var(e->b, v.r);
  const MirValue odd_bit = mir_b_binop(e->b, MOP_And, n, one);
  const MirValue odd = mir_b_icmp(e->b, MCC_NE, odd_bit, mir_b_iconst(e->b, 0));
  const MirBlock middle = mir_b_new_block(e->b), end = mir_b_new_block(e->b);
  mir_b_cond_enter(e->b, odd, middle, end);
  const MirValue idx = mir_b_select(e->b, mir_b_icmp(e->b, MCC_LT, l, le), l, r);
  const MirValue val = sd_ld(e, buf, idx);
  sd_st(e, items, mir_b_binop(e->b, MOP_IAdd, lo, steps), val);
  mir_b_jmp(e->b, end);
  mir_b_switch_to(e->b, end);
  sd_unit_ret(e);
}

static uint32_t sd_build_merge(MirModule *m, uint32_t g, MirTy elem) {
  const MirTy list_ty = mir_ty_list(m, elem);
  const MirTy types[5] = {list_ty, list_ty, MIR_INT, MIR_INT, MIR_PTR};
  const uint32_t id = sd_declare(m, sd_name(m, "sort.mergesort.", g), types, 5, MIR_VOID);
  MirBuilder b;
  sd_start(&b, m, id, MIR_VOID);
  SdEm em = {&b, elem, g}, *e = &em;
  MirValue args[5];
  mir_b_params(&b, args, 5);
  const MirValue buf = args[0], items = args[1], lo = args[2], hi = args[3], env = args[4];
  const MirValue one = mir_b_iconst(&b, 1), n = mir_b_binop(&b, MOP_ISub, hi, lo);
  const MirBlock insertion = mir_b_new_block(&b), big = mir_b_new_block(&b);
  mir_b_cond_seal(&b, ob_icmp_k(&b, MCC_LE, n, SD_INSERTION_MAX), insertion, big);
  sd_merge_insertion(e, items, lo, hi, env, one, insertion);
  mir_b_switch_to(&b, big);
  const MirValue mid = mir_b_binop(&b, MOP_IAdd, lo, mir_b_binop(&b, MOP_Sshr, n, one));
  const MirValue left_args[5] = {items, buf, lo, mid, env}, right_args[5] = {items, buf, mid, hi, env};
  (void)mir_b_call(&b, id, left_args, 5);
  (void)mir_b_call(&b, id, right_args, 5);
  const MirValue a = sd_ld(e, buf, mid), c = sd_ld(e, buf, mir_b_binop(&b, MOP_ISub, mid, one));
  const MirBlock merge = mir_b_new_block(&b), finish = mir_b_new_block(&b);
  mir_b_cond_seal(&b, sd_less(e, env, a, c), merge, finish);
  sd_merge_copy_back(e, buf, items, lo, hi, one, finish);
  sd_merge_runs(e, buf, items, lo, mid, hi, env, n, one, merge);
  sd_finish(&b, m, id);
  return id;
}

/* ---- driftsort ---- */

static void sd_build_ins(SdEm *e) {
  MirValue a[4];
  mir_b_params(e->b, a, 4);
  const MirValue items = a[0], lo = a[1], hi = a[2], env = a[3];
  const MirVar iv = sd_var(e, ob_int(e->b, MOP_IAdd, lo, 1));
  const SdLoop outer = sd_loop(e);
  MirValue i = mir_b_use_var(e->b, iv);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_GE, i, hi), outer.exit);
  const MirValue x = sd_ld(e, items, i);
  const MirVar jv = sd_var(e, i);
  const SdLoop inner = sd_loop(e);
  MirValue j = mir_b_use_var(e->b, jv);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_LE, j, lo), inner.exit);
  const MirValue jm = ob_int(e->b, MOP_IAdd, j, -1);
  const MirValue y = sd_ld(e, items, jm);
  sd_brk_if(e, sd_not_less(e, env, x, y), inner.exit);
  sd_st(e, items, j, y);
  mir_b_def_var(e->b, jv, jm);
  sd_loop_end(e, &inner);
  sd_st(e, items, mir_b_use_var(e->b, jv), x);
  i = mir_b_use_var(e->b, iv);
  mir_b_def_var(e->b, iv, ob_int(e->b, MOP_IAdd, i, 1));
  sd_loop_end(e, &outer);
  sd_unit_ret(e);
}

static void sd_copy_range(SdEm *e, MirValue items, MirValue buf, MirValue from, MirValue to) {
  const MirVar kv = sd_var(e, from);
  const SdLoop loop = sd_loop(e);
  const MirValue k = mir_b_use_var(e->b, kv);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_GE, k, to), loop.exit);
  sd_st(e, buf, k, sd_ld(e, items, k));
  mir_b_def_var(e->b, kv, ob_int(e->b, MOP_IAdd, k, 1));
  sd_loop_end(e, &loop);
}

static void sd_run_merge_side(SdEm *e, MirValue items, MirValue buf, MirValue lo, MirValue mid, MirValue hi, MirValue env,
                              MirValue mm1, bool fwd) {
  sd_copy_range(e, items, buf, fwd ? lo : mid, fwd ? mid : hi);
  const MirVar lv = sd_var(e, fwd ? lo : mm1), rv = sd_var(e, fwd ? mid : hi), ov = sd_var(e, fwd ? lo : hi);
  const SdLoop main = sd_loop(e);
  const MirValue l = mir_b_use_var(e->b, lv), r = mir_b_use_var(e->b, rv);
  sd_brk_if(e, mir_b_icmp(e->b, fwd ? MCC_GE : MCC_LT, l, fwd ? mid : lo), main.exit);
  sd_brk_if(e, mir_b_icmp(e->b, fwd ? MCC_GE : MCC_LE, r, fwd ? hi : mid), main.exit);
  const MirValue r_idx = fwd ? r : ob_int(e->b, MOP_IAdd, r, -1);
  const MirValue pr = sd_at(e, fwd ? items : buf, r_idx), pl = sd_at(e, fwd ? buf : items, l);
  const MirValue xr = sd_load_at(e, pr), xl = sd_load_at(e, pl);
  const MirValue take = sd_less(e, env, xr, xl);
  const MirValue o = mir_b_use_var(e->b, ov);
  const MirValue o_back = fwd ? MIR_NONE : ob_int(e->b, MOP_IAdd, o, -1);
  const MirValue from = mir_b_select(e->b, take, fwd ? pr : pl, fwd ? pl : pr);
  sd_st(e, items, fwd ? o : o_back, sd_load_at(e, from));
  const MirValue tk = sd_b2i(e, take);
  if (fwd) {
    mir_b_def_var(e->b, rv, mir_b_binop(e->b, MOP_IAdd, r, tk));
    const MirValue one = mir_b_iconst(e->b, 1), keep = mir_b_binop(e->b, MOP_ISub, one, tk);
    mir_b_def_var(e->b, lv, mir_b_binop(e->b, MOP_IAdd, l, keep));
  } else {
    const MirValue one = mir_b_iconst(e->b, 1), keep = mir_b_binop(e->b, MOP_ISub, one, tk);
    mir_b_def_var(e->b, lv, mir_b_binop(e->b, MOP_ISub, l, tk));
    mir_b_def_var(e->b, rv, mir_b_binop(e->b, MOP_ISub, r, keep));
  }
  const MirValue o1 = fwd ? ob_int(e->b, MOP_IAdd, o, 1) : o_back;
  mir_b_def_var(e->b, ov, o1);
  sd_loop_end(e, &main);
  const SdLoop rest = sd_loop(e);
  const MirVar cur_v = fwd ? lv : rv;
  const MirValue cur = mir_b_use_var(e->b, cur_v);
  sd_brk_if(e, mir_b_icmp(e->b, fwd ? MCC_GE : MCC_LE, cur, mid), rest.exit);
  const MirValue o2 = mir_b_use_var(e->b, ov);
  MirValue next = MIR_NONE, o3 = MIR_NONE;
  if (fwd) {
    sd_st(e, items, o2, sd_ld(e, buf, cur));
    next = ob_int(e->b, MOP_IAdd, cur, 1);
    o3 = ob_int(e->b, MOP_IAdd, o2, 1);
  } else {
    next = ob_int(e->b, MOP_IAdd, cur, -1);
    o3 = ob_int(e->b, MOP_IAdd, o2, -1);
    sd_st(e, items, o3, sd_ld(e, buf, next));
  }
  mir_b_def_var(e->b, cur_v, next);
  mir_b_def_var(e->b, ov, o3);
  sd_loop_end(e, &rest);
  sd_unit_ret(e);
}

static void sd_build_run_merge(SdEm *e) {
  MirValue a[6];
  mir_b_params(e->b, a, 6);
  const MirValue items = a[0], buf = a[1], lo = a[2], mid = a[3], hi = a[4], env = a[5];
  const MirValue first = sd_ld(e, items, mid), mm1 = ob_int(e->b, MOP_IAdd, mid, -1), last = sd_ld(e, items, mm1);
  const MirBlock rest = sd_if_ret(e, sd_not_less(e, env, first, last));
  sd_unit_ret(e);
  mir_b_switch_to(e->b, rest);
  const MirValue left_len = mir_b_binop(e->b, MOP_ISub, mid, lo), right_len = mir_b_binop(e->b, MOP_ISub, hi, mid);
  const MirBlock fwd = mir_b_new_block(e->b), back = mir_b_new_block(e->b);
  mir_b_cond_enter(e->b, mir_b_icmp(e->b, MCC_LE, left_len, right_len), fwd, back);
  sd_run_merge_side(e, items, buf, lo, mid, hi, env, mm1, true);
  mir_b_switch_to(e->b, back);
  sd_run_merge_side(e, items, buf, lo, mid, hi, env, mm1, false);
}

static MirValue sd_before(SdEm *e, MirValue non_strict, MirValue env, MirValue pivot, MirValue x) {
  const SdPick p = sd_pick(e, MIR_BOOL, non_strict);
  sd_pick_else(e, &p, sd_not_less(e, env, pivot, x));
  return sd_pick_end(e, &p, sd_less(e, env, x, pivot));
}

static void sd_build_part(SdEm *e) {
  MirValue a[7];
  mir_b_params(e->b, a, 7);
  const MirValue items = a[0], buf = a[1], lo = a[2], hi = a[3], pivot = a[4], le = a[5], env = a[6];
  const MirValue zero = mir_b_iconst(e->b, 0);
  const MirVar iv = sd_var(e, lo), ltv = sd_var(e, zero), gev = sd_var(e, zero);
  const MirValue non_strict = mir_b_icmp(e->b, MCC_NE, le, zero);
  const SdLoop loop = sd_loop(e);
  const MirValue i = mir_b_use_var(e->b, iv);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_GE, i, hi), loop.exit);
  const MirValue x = sd_ld(e, items, i), before = sd_before(e, non_strict, env, pivot, x);
  const MirValue lt = mir_b_use_var(e->b, ltv), ge = mir_b_use_var(e->b, gev);
  const MirValue front = mir_b_binop(e->b, MOP_IAdd, lo, lt), back = mir_b_binop(e->b, MOP_IAdd, lo, ge);
  const MirValue pf = sd_at(e, items, front), pb = sd_at(e, buf, back);
  mir_b_store(e->b, mir_b_select(e->b, before, pf, pb), x);
  const MirValue c = sd_b2i(e, before), one = mir_b_iconst(e->b, 1);
  const MirValue rest = mir_b_binop(e->b, MOP_ISub, one, c);
  mir_b_def_var(e->b, ltv, mir_b_binop(e->b, MOP_IAdd, lt, c));
  mir_b_def_var(e->b, gev, mir_b_binop(e->b, MOP_IAdd, ge, rest));
  mir_b_def_var(e->b, iv, ob_int(e->b, MOP_IAdd, i, 1));
  sd_loop_end(e, &loop);
  const MirValue lt2 = mir_b_use_var(e->b, ltv), ge2 = mir_b_use_var(e->b, gev);
  const MirValue dst = mir_b_binop(e->b, MOP_IAdd, lo, lt2);
  const MirVar kv = sd_var(e, zero);
  const SdLoop copy = sd_loop(e);
  const MirValue k = mir_b_use_var(e->b, kv);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_GE, k, ge2), copy.exit);
  const MirValue y = sd_ld(e, buf, mir_b_binop(e->b, MOP_IAdd, lo, k));
  sd_st(e, items, mir_b_binop(e->b, MOP_IAdd, dst, k), y);
  mir_b_def_var(e->b, kv, ob_int(e->b, MOP_IAdd, k, 1));
  sd_loop_end(e, &copy);
  mir_b_ret(e->b, lt2);
}

static void sd_build_pivot(SdEm *e, const SdParts *parts) {
  MirValue a[6];
  mir_b_params(e->b, a, 6);
  const MirValue items = a[0], n = a[4], env = a[5];
  const MirValue deep = ob_icmp_k(e->b, MCC_GE, n, 8);
  const MirValue n8 = ob_int(e->b, MOP_Sshr, n, 3);
  const MirValue four = mir_b_iconst(e->b, 4), seven = mir_b_iconst(e->b, 7);
  const MirValue s4 = mir_b_binop(e->b, MOP_IMul, n8, four), s7 = mir_b_binop(e->b, MOP_IMul, n8, seven);
  MirValue refined[3];
  for (uint32_t k = 0; k < 3; k++) {
    const MirValue at = a[1 + k];
    const SdPick p = sd_pick(e, MIR_INT, deep);
    const MirValue args[6] = {items, at, mir_b_binop(e->b, MOP_IAdd, at, s4), mir_b_binop(e->b, MOP_IAdd, at, s7), n8,
                              env};
    sd_pick_else(e, &p, mir_b_call(e->b, parts->pivot, args, 6));
    refined[k] = sd_pick_end(e, &p, at);
  }
  const MirValue vx = sd_ld(e, items, refined[0]), vy = sd_ld(e, items, refined[1]), vz = sd_ld(e, items, refined[2]);
  const MirValue lxy = sd_less(e, env, vx, vy), lxz = sd_less(e, env, vx, vz), lyz = sd_less(e, env, vy, vz);
  const MirValue xy = sd_b2i(e, lxy), xz = sd_b2i(e, lxz), yz = sd_b2i(e, lyz);
  const MirValue agree = mir_b_icmp(e->b, MCC_EQ, xy, xz);
  const MirValue flipped = ob_icmp_k(e->b, MCC_NE, mir_b_binop(e->b, MOP_Xor, yz, xy), 0);
  const MirValue other = mir_b_select(e->b, flipped, refined[2], refined[1]);
  mir_b_ret(e->b, mir_b_select(e->b, agree, other, refined[0]));
}

static void sd_quick_equal_tail(SdEm *e, const SdParts *parts, const MirValue *a, MirValue pv, MirValue zero,
                                MirValue one, MirValue next) {
  const MirValue items = a[0], buf = a[1], lo = a[2], hi = a[3], env = a[7];
  const MirValue part_args[7] = {items, buf, lo, hi, pv, one, env};
  const MirValue from = mir_b_binop(e->b, MOP_IAdd, lo, mir_b_call(e->b, parts->part, part_args, 7));
  const MirValue quick_args[8] = {items, buf, from, hi, zero, pv, next, env};
  (void)mir_b_call(e->b, parts->quick, quick_args, 8);
  sd_unit_ret(e);
}

static MirValue sd_quick_pivot(SdEm *e, const SdParts *parts, const MirValue *a, MirValue n, MirValue zero) {
  const MirValue items = a[0], lo = a[2], env = a[7];
  const MirValue n8 = ob_int(e->b, MOP_Sshr, n, 3);
  const MirValue four = mir_b_iconst(e->b, 4), seven = mir_b_iconst(e->b, 7);
  const MirValue s4 = mir_b_binop(e->b, MOP_IMul, n8, four), s7 = mir_b_binop(e->b, MOP_IMul, n8, seven);
  const MirValue pb = mir_b_binop(e->b, MOP_IAdd, lo, s4), pc = mir_b_binop(e->b, MOP_IAdd, lo, s7);
  const MirValue depth = mir_b_select(e->b, ob_icmp_k(e->b, MCC_GE, n, 64), n8, zero);
  const MirValue pivot_args[6] = {items, lo, pb, pc, depth, env};
  return sd_ld(e, items, mir_b_call(e->b, parts->pivot, pivot_args, 6));
}

static void sd_build_quick(SdEm *e, const SdParts *parts) {
  MirValue a[8];
  mir_b_params(e->b, a, 8);
  const MirValue items = a[0], buf = a[1], lo = a[2], hi = a[3], anc_set = a[4], anc = a[5], limit = a[6], env = a[7];
  const MirValue n = mir_b_binop(e->b, MOP_ISub, hi, lo);
  MirBlock rest = sd_if_ret(e, ob_icmp_k(e->b, MCC_LE, n, SD_SMALL));
  const MirValue ins_args[4] = {items, lo, hi, env};
  (void)mir_b_call(e->b, parts->ins, ins_args, 4);
  sd_unit_ret(e);
  mir_b_switch_to(e->b, rest);
  const MirValue zero = mir_b_iconst(e->b, 0);
  rest = sd_if_ret(e, mir_b_icmp(e->b, MCC_LE, limit, zero));
  sd_copy_range(e, items, buf, lo, hi);
  const MirValue m_args[5] = {buf, items, lo, hi, env};
  (void)mir_b_call(e->b, parts->mergesort, m_args, 5);
  sd_unit_ret(e);
  mir_b_switch_to(e->b, rest);
  const MirValue pv = sd_quick_pivot(e, parts, a, n, zero), next = ob_int(e->b, MOP_IAdd, limit, -1);
  const SdPick pick = sd_pick(e, MIR_BOOL, mir_b_icmp(e->b, MCC_NE, anc_set, zero));
  sd_pick_else(e, &pick, sd_not_less(e, env, anc, pv));
  const MirValue equal = sd_pick_end(e, &pick, mir_b_bconst(e->b, false)), one = mir_b_iconst(e->b, 1);
  rest = sd_if_ret(e, equal);
  sd_quick_equal_tail(e, parts, a, pv, zero, one, next);
  mir_b_switch_to(e->b, rest);
  const MirValue part_args[7] = {items, buf, lo, hi, pv, zero, env};
  const MirValue c = mir_b_call(e->b, parts->part, part_args, 7);
  rest = sd_if_ret(e, mir_b_icmp(e->b, MCC_EQ, c, zero));
  sd_quick_equal_tail(e, parts, a, pv, zero, one, next);
  mir_b_switch_to(e->b, rest);
  const MirValue mid = mir_b_binop(e->b, MOP_IAdd, lo, c);
  const MirValue lq[8] = {items, buf, lo, mid, anc_set, anc, next, env};
  const MirValue rq[8] = {items, buf, mid, hi, one, pv, next, env};
  (void)mir_b_call(e->b, parts->quick, lq, 8);
  (void)mir_b_call(e->b, parts->quick, rq, 8);
  sd_unit_ret(e);
}

static MirValue sd_end_of(SdEm *e, MirValue ends, MirValue k, MirValue one) {
  return mir_b_binop(e->b, MOP_Sshr, sd_ld_int(e, ends, k), one);
}

static MirValue sd_split_point(SdEm *e, MirValue ends, MirValue first, MirValue last, MirValue target, MirValue one) {
  const MirVar kv = sd_var(e, first);
  const SdLoop loop = sd_loop(e);
  const MirValue k = mir_b_use_var(e->b, kv);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_GE, k, last), loop.exit);
  const MirValue reach = sd_end_of(e, ends, ob_int(e->b, MOP_IAdd, k, -1), one);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_GE, reach, target), loop.exit);
  mir_b_def_var(e->b, kv, ob_int(e->b, MOP_IAdd, k, 1));
  sd_loop_end(e, &loop);
  return mir_b_use_var(e->b, kv);
}

static void sd_build_runs(SdEm *e, const SdParts *parts) {
  MirValue a[7];
  mir_b_params(e->b, a, 7);
  const MirValue items = a[0], buf = a[1], ends = a[2], i = a[3], j = a[4], limit = a[5], env = a[6];
  const MirValue zero = mir_b_iconst(e->b, 0), one = mir_b_iconst(e->b, 1);
  MirBlock rest = sd_if_ret(e, mir_b_icmp(e->b, MCC_EQ, mir_b_binop(e->b, MOP_ISub, j, i), one));
  mir_b_ret(e->b, mir_b_binop(e->b, MOP_ISub, one, mir_b_binop(e->b, MOP_And, sd_ld_int(e, ends, i), one)));
  mir_b_switch_to(e->b, rest);
  const SdPick pick = sd_pick(e, MIR_INT, mir_b_icmp(e->b, MCC_GT, i, zero));
  sd_pick_else(e, &pick, sd_end_of(e, ends, ob_int(e->b, MOP_IAdd, i, -1), one));
  const MirValue start = sd_pick_end(e, &pick, mir_b_iconst(e->b, 0)), last = ob_int(e->b, MOP_IAdd, j, -1);
  const MirValue finish = sd_end_of(e, ends, last, one);
  const MirValue target = mir_b_binop(e->b, MOP_IAdd, start,
                                      mir_b_binop(e->b, MOP_Sshr, mir_b_binop(e->b, MOP_ISub, finish, start), one));
  const MirValue k = sd_split_point(e, ends, ob_int(e->b, MOP_IAdd, i, 1), last, target, one);
  const MirValue mid = sd_end_of(e, ends, ob_int(e->b, MOP_IAdd, k, -1), one);
  const MirValue la[7] = {items, buf, ends, i, k, limit, env}, ra[7] = {items, buf, ends, k, j, limit, env};
  const MirValue left = mir_b_call(e->b, parts->msort, la, 7), right = mir_b_call(e->b, parts->msort, ra, 7);
  rest = sd_if_ret(e, mir_b_icmp(e->b, MCC_NE, mir_b_binop(e->b, MOP_And, left, right), zero));
  mir_b_ret(e->b, one);
  mir_b_switch_to(e->b, rest);
  const MirValue dummy = sd_ld(e, items, start);
  MirBlock join = sd_if(e, mir_b_icmp(e->b, MCC_NE, left, zero));
  const MirValue lq[8] = {items, buf, start, mid, zero, dummy, limit, env};
  (void)mir_b_call(e->b, parts->quick, lq, 8);
  mir_b_jmp_enter(e->b, join);
  join = sd_if(e, mir_b_icmp(e->b, MCC_NE, right, zero));
  const MirValue rq[8] = {items, buf, mid, finish, zero, dummy, limit, env};
  (void)mir_b_call(e->b, parts->quick, rq, 8);
  mir_b_jmp_enter(e->b, join);
  const MirValue merge_args[6] = {items, buf, start, mid, finish, env};
  (void)mir_b_call(e->b, parts->merge, merge_args, 6);
  mir_b_ret(e->b, zero);
}

static void sd_reverse(SdEm *e, MirValue items, MirValue from, MirValue to) {
  const MirVar fv = sd_var(e, from), bv = sd_var(e, to);
  const SdLoop loop = sd_loop(e);
  const MirValue f = mir_b_use_var(e->b, fv), b1 = ob_int(e->b, MOP_IAdd, mir_b_use_var(e->b, bv), -1);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_GE, f, b1), loop.exit);
  const MirValue x = sd_ld(e, items, f), y = sd_ld(e, items, b1);
  sd_st(e, items, f, y);
  sd_st(e, items, b1, x);
  mir_b_def_var(e->b, fv, ob_int(e->b, MOP_IAdd, f, 1));
  mir_b_def_var(e->b, bv, b1);
  sd_loop_end(e, &loop);
}

static MirValue sd_min_run(SdEm *e, MirValue n, MirValue one) {
  const MirValue sixty_four = mir_b_iconst(e->b, 64), is_long = ob_icmp_k(e->b, MCC_GT, n, 4096);
  const MirValue upper = mir_b_binop(e->b, MOP_ISub, n, mir_b_binop(e->b, MOP_Sshr, n, one));
  const MirValue short_min = mir_b_select(e->b, mir_b_icmp(e->b, MCC_LT, upper, sixty_four), upper, sixty_four);
  const MirVar sv = sd_var(e, sixty_four);
  const MirBlock join = sd_if(e, is_long);
  const SdLoop loop = sd_loop(e);
  const MirValue s = mir_b_use_var(e->b, sv);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_GE, mir_b_binop(e->b, MOP_IMul, s, s), n), loop.exit);
  mir_b_def_var(e->b, sv, ob_int(e->b, MOP_IMul, s, 2));
  sd_loop_end(e, &loop);
  mir_b_jmp_enter(e->b, join);
  return mir_b_select(e->b, is_long, mir_b_use_var(e->b, sv), short_min);
}

static MirValue sd_depth_limit(SdEm *e, MirValue n, MirValue zero, MirValue one) {
  const MirVar tv = sd_var(e, n), lv = sd_var(e, zero);
  const SdLoop loop = sd_loop(e);
  const MirValue t = mir_b_use_var(e->b, tv);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_LE, t, one), loop.exit);
  mir_b_def_var(e->b, tv, mir_b_binop(e->b, MOP_Sshr, t, one));
  mir_b_def_var(e->b, lv, ob_int(e->b, MOP_IAdd, mir_b_use_var(e->b, lv), 1));
  sd_loop_end(e, &loop);
  const MirValue l = mir_b_use_var(e->b, lv);
  return mir_b_binop(e->b, MOP_IAdd, l, l);
}

static MirVar sd_natural_run(SdEm *e, const SdScan *s, MirValue pos, MirVar *descv) {
  const MirValue left = mir_b_binop(e->b, MOP_ISub, s->n, pos), two = mir_b_iconst(e->b, 2);
  const MirVar lenv = sd_var(e, s->one);
  *descv = sd_var(e, s->zero);
  const MirBlock join = sd_if(e, mir_b_icmp(e->b, MCC_GE, left, two));
  const MirValue x1 = sd_ld(e, s->items, ob_int(e->b, MOP_IAdd, pos, 1)), x0 = sd_ld(e, s->items, pos);
  mir_b_def_var(e->b, *descv, sd_b2i(e, sd_less(e, s->env, x1, x0)));
  mir_b_def_var(e->b, lenv, two);
  const SdLoop stop = sd_loop(e);
  const MirValue len = mir_b_use_var(e->b, lenv), at = mir_b_binop(e->b, MOP_IAdd, pos, len);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_GE, at, s->n), stop.exit);
  const MirValue before = ob_int(e->b, MOP_IAdd, at, -1);
  const MirValue cur = sd_ld(e, s->items, at), prev = sd_ld(e, s->items, before);
  const MirValue st = sd_b2i(e, sd_less(e, s->env, cur, prev));
  sd_brk_if(e, mir_b_icmp(e->b, MCC_NE, st, mir_b_use_var(e->b, *descv)), stop.exit);
  mir_b_def_var(e->b, lenv, ob_int(e->b, MOP_IAdd, len, 1));
  sd_loop_end(e, &stop);
  mir_b_jmp_enter(e->b, join);
  return lenv;
}

static MirValue sd_run_entry(SdEm *e, const SdScan *s, MirValue pos, MirVar lenv, MirVar descv) {
  const MirValue len = mir_b_use_var(e->b, lenv);
  const SdPick pick = sd_pick(e, MIR_INT, mir_b_icmp(e->b, MCC_GE, len, s->min_run));
  const MirValue flip = mir_b_icmp(e->b, MCC_NE, mir_b_use_var(e->b, descv), s->zero);
  const MirValue end = mir_b_binop(e->b, MOP_IAdd, pos, len);
  const MirBlock join = sd_if(e, flip);
  sd_reverse(e, s->items, pos, end);
  mir_b_jmp_enter(e->b, join);
  sd_pick_else(e, &pick, mir_b_binop(e->b, MOP_Or, mir_b_binop(e->b, MOP_Shl, end, s->one), s->one));
  const MirValue rest = mir_b_binop(e->b, MOP_ISub, s->n, pos);
  const MirValue chunk = mir_b_select(e->b, mir_b_icmp(e->b, MCC_LT, rest, s->min_run), rest, s->min_run);
  return sd_pick_end(e, &pick, mir_b_binop(e->b, MOP_Shl, mir_b_binop(e->b, MOP_IAdd, pos, chunk), s->one));
}

static MirValue sd_cut_runs(SdEm *e, const SdScan *s) {
  const MirVar pv = sd_var(e, s->zero), rv = sd_var(e, s->zero);
  const SdLoop loop = sd_loop(e);
  const MirValue pos = mir_b_use_var(e->b, pv);
  sd_brk_if(e, mir_b_icmp(e->b, MCC_GE, pos, s->n), loop.exit);
  MirVar descv = 0;
  const MirVar lenv = sd_natural_run(e, s, pos, &descv);
  const MirValue entry = sd_run_entry(e, s, pos, lenv, descv);
  const MirValue end = mir_b_binop(e->b, MOP_Sshr, entry, s->one), r = mir_b_use_var(e->b, rv);
  sd_st(e, s->ends, r, entry);
  mir_b_def_var(e->b, rv, ob_int(e->b, MOP_IAdd, r, 1));
  mir_b_def_var(e->b, pv, end);
  sd_loop_end(e, &loop);
  return mir_b_use_var(e->b, rv);
}

static void sd_build_top(SdEm *e, const SdParts *parts) {
  MirValue a[5];
  mir_b_params(e->b, a, 5);
  const MirValue buf = a[0], items = a[1], n = a[3], env = a[4];
  const MirValue zero = mir_b_iconst(e->b, 0), one = mir_b_iconst(e->b, 1);
  const MirBlock rest = sd_if_ret(e, ob_icmp_k(e->b, MCC_LE, n, SD_SMALL));
  const MirValue ins_args[4] = {items, zero, n, env};
  (void)mir_b_call(e->b, parts->ins, ins_args, 4);
  sd_unit_ret(e);
  mir_b_switch_to(e->b, rest);
  const MirValue min_run = sd_min_run(e, n, one), limit = sd_depth_limit(e, n, zero, one);
  const MirValue cap = ob_int(e->b, MOP_IAdd, mir_b_binop(e->b, MOP_SDiv, n, min_run), 2);
  const MirValue ends = mir_b_list_new(e->b, MIR_INT, cap);
  const SdScan scan = {items, ends, env, n, min_run, zero, one};
  const MirValue runs = sd_cut_runs(e, &scan);
  const MirValue msort_args[7] = {items, buf, ends, zero, runs, limit, env};
  const MirValue open = mir_b_call(e->b, parts->msort, msort_args, 7), dummy = sd_ld(e, items, zero);
  const MirBlock join = sd_if(e, mir_b_icmp(e->b, MCC_NE, open, zero));
  const MirValue quick_args[8] = {items, buf, zero, n, zero, dummy, limit, env};
  (void)mir_b_call(e->b, parts->quick, quick_args, 8);
  mir_b_jmp_enter(e->b, join);
  mir_b_drop(e->b, ends);
  sd_unit_ret(e);
}

uint32_t opt_sortgen_drift(MirModule *m, uint32_t g, MirTy elem) {
  const MirTy list_ty = mir_ty_list(m, elem), i = MIR_INT, p = MIR_PTR;
  SdParts parts = {.mergesort = sd_build_merge(m, g, elem)};
  const MirTy ins_types[4] = {list_ty, i, i, p};
  parts.ins = sd_declare(m, sd_name(m, "sort.ins.", g), ins_types, 4, MIR_VOID);
  const MirTy merge_types[6] = {list_ty, list_ty, i, i, i, p};
  parts.merge = sd_declare(m, sd_name(m, "sort.run_merge.", g), merge_types, 6, MIR_VOID);
  const MirTy part_types[7] = {list_ty, list_ty, i, i, elem, i, p};
  parts.part = sd_declare(m, sd_name(m, "sort.part.", g), part_types, 7, MIR_INT);
  const MirTy pivot_types[6] = {list_ty, i, i, i, i, p};
  parts.pivot = sd_declare(m, sd_name(m, "sort.pivot.", g), pivot_types, 6, MIR_INT);
  const MirTy quick_types[8] = {list_ty, list_ty, i, i, i, elem, i, p};
  parts.quick = sd_declare(m, sd_name(m, "sort.quick.", g), quick_types, 8, MIR_VOID);
  const MirTy runs_types[7] = {list_ty, list_ty, mir_ty_list(m, MIR_INT), i, i, i, p};
  parts.msort = sd_declare(m, sd_name(m, "sort.runs.", g), runs_types, 7, MIR_INT);
  const MirTy drift_types[5] = {list_ty, list_ty, i, i, p};
  const uint32_t drift = sd_declare(m, sd_name(m, "sort.drift.", g), drift_types, 5, MIR_VOID);

  MirBuilder b;
  SdEm e = {&b, elem, g};
  sd_start(&b, m, parts.ins, MIR_VOID); sd_build_ins(&e); sd_finish(&b, m, parts.ins);
  sd_start(&b, m, parts.merge, MIR_VOID); sd_build_run_merge(&e); sd_finish(&b, m, parts.merge);
  sd_start(&b, m, parts.part, MIR_INT); sd_build_part(&e); sd_finish(&b, m, parts.part);
  sd_start(&b, m, parts.pivot, MIR_INT); sd_build_pivot(&e, &parts); sd_finish(&b, m, parts.pivot);
  sd_start(&b, m, parts.quick, MIR_VOID); sd_build_quick(&e, &parts); sd_finish(&b, m, parts.quick);
  sd_start(&b, m, parts.msort, MIR_INT); sd_build_runs(&e, &parts); sd_finish(&b, m, parts.msort);
  sd_start(&b, m, drift, MIR_VOID); sd_build_top(&e, &parts); sd_finish(&b, m, drift);
  return drift;
}
