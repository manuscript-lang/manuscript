/* opt_sortgen_drift.c: MIR builders for mergesort and stable driftsort specialized for a comparator. */
#include "compiler/opt/opt_internal.h"

enum { SD_SMALL = 20 };

typedef struct SdEm {
  MirBuilder *b;
  MirTy elem;
  uint32_t g;
} SdEm;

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
  return ob_icmp_k(e->b, MCC_EQ, sd_b2i(e, sd_less(e, env, x, y)), 0);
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

static void sd_build_mergesort(SdEm *e, const SdParts *parts) {
  MirValue a[5];
  mir_b_params(e->b, a, 5);
  const MirValue items = a[0], buf = a[1], lo = a[2], hi = a[3], env = a[4];
  const MirValue n = mir_b_binop(e->b, MOP_ISub, hi, lo);
  const MirBlock rest = ob_if_ret(e->b, ob_icmp_k(e->b, MCC_LE, n, SD_SMALL));
  const MirValue ins_args[4] = {items, lo, hi, env};
  (void)mir_b_call(e->b, parts->ins, ins_args, 4);
  sd_unit_ret(e);
  mir_b_switch_to(e->b, rest);
  const MirValue mid = mir_b_binop(e->b, MOP_IAdd, lo, ob_int(e->b, MOP_Sshr, n, 1));
  const MirValue l[5] = {items, buf, lo, mid, env}, r[5] = {items, buf, mid, hi, env};
  (void)mir_b_call(e->b, parts->mergesort, l, 5);
  (void)mir_b_call(e->b, parts->mergesort, r, 5);
  const MirValue merge_args[6] = {items, buf, lo, mid, hi, env};
  (void)mir_b_call(e->b, parts->merge, merge_args, 6);
  sd_unit_ret(e);
}

/* ---- driftsort ---- */

static void sd_build_ins(SdEm *e) {
  MirValue a[4];
  mir_b_params(e->b, a, 4);
  const MirValue items = a[0], lo = a[1], hi = a[2], env = a[3];
  const MirVar iv = ob_ivar(e->b, ob_int(e->b, MOP_IAdd, lo, 1));
  const ObLoop outer = ob_loop(e->b);
  MirValue i = mir_b_use_var(e->b, iv);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_GE, i, hi), outer.exit);
  const MirValue x = sd_ld(e, items, i);
  const MirVar jv = ob_ivar(e->b, i);
  const ObLoop inner = ob_loop(e->b);
  MirValue j = mir_b_use_var(e->b, jv);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_LE, j, lo), inner.exit);
  const MirValue jm = ob_int(e->b, MOP_IAdd, j, -1), y = sd_ld(e, items, jm);
  ob_brk_if(e->b, sd_not_less(e, env, x, y), inner.exit);
  sd_st(e, items, j, y);
  mir_b_def_var(e->b, jv, jm);
  ob_loop_end(e->b, &inner);
  sd_st(e, items, mir_b_use_var(e->b, jv), x);
  i = mir_b_use_var(e->b, iv);
  mir_b_def_var(e->b, iv, ob_int(e->b, MOP_IAdd, i, 1));
  ob_loop_end(e->b, &outer);
  sd_unit_ret(e);
}

static void sd_copy_range(SdEm *e, MirValue items, MirValue buf, MirValue from, MirValue to) {
  const MirVar kv = ob_ivar(e->b, from);
  const ObLoop loop = ob_loop(e->b);
  const MirValue k = mir_b_use_var(e->b, kv);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_GE, k, to), loop.exit);
  sd_st(e, buf, k, sd_ld(e, items, k));
  mir_b_def_var(e->b, kv, ob_int(e->b, MOP_IAdd, k, 1));
  ob_loop_end(e->b, &loop);
}

static void sd_run_merge_side(SdEm *e, MirValue items, MirValue buf, MirValue lo, MirValue mid, MirValue hi, MirValue env,
                              MirValue mm1, bool fwd) {
  sd_copy_range(e, items, buf, fwd ? lo : mid, fwd ? mid : hi);
  const MirVar lv = ob_ivar(e->b, fwd ? lo : mm1), rv = ob_ivar(e->b, fwd ? mid : hi), ov = ob_ivar(e->b, fwd ? lo : hi);
  const ObLoop main = ob_loop(e->b);
  const MirValue l = mir_b_use_var(e->b, lv), r = mir_b_use_var(e->b, rv);
  ob_brk_if(e->b, mir_b_icmp(e->b, fwd ? MCC_GE : MCC_LT, l, fwd ? mid : lo), main.exit);
  ob_brk_if(e->b, mir_b_icmp(e->b, fwd ? MCC_GE : MCC_LE, r, fwd ? hi : mid), main.exit);
  const MirValue r_idx = fwd ? r : ob_int(e->b, MOP_IAdd, r, -1);
  const MirValue pr = sd_at(e, fwd ? items : buf, r_idx), pl = sd_at(e, fwd ? buf : items, l);
  const MirValue take = sd_less(e, env, sd_load_at(e, pr), sd_load_at(e, pl));
  const MirValue o = mir_b_use_var(e->b, ov), o_back = fwd ? MIR_NONE : ob_int(e->b, MOP_IAdd, o, -1);
  sd_st(e, items, fwd ? o : o_back, sd_load_at(e, mir_b_select(e->b, take, fwd ? pr : pl, fwd ? pl : pr)));
  const MirValue tk = sd_b2i(e, take), keep = mir_b_binop(e->b, MOP_ISub, mir_b_iconst(e->b, 1), tk);
  if (fwd) {
    mir_b_def_var(e->b, rv, mir_b_binop(e->b, MOP_IAdd, r, tk));
    mir_b_def_var(e->b, lv, mir_b_binop(e->b, MOP_IAdd, l, keep));
  } else {
    mir_b_def_var(e->b, lv, mir_b_binop(e->b, MOP_ISub, l, tk));
    mir_b_def_var(e->b, rv, mir_b_binop(e->b, MOP_ISub, r, keep));
  }
  mir_b_def_var(e->b, ov, fwd ? ob_int(e->b, MOP_IAdd, o, 1) : o_back);
  ob_loop_end(e->b, &main);
  const ObLoop rest = ob_loop(e->b);
  const MirVar cur_v = fwd ? lv : rv;
  const MirValue cur = mir_b_use_var(e->b, cur_v);
  ob_brk_if(e->b, mir_b_icmp(e->b, fwd ? MCC_GE : MCC_LE, cur, mid), rest.exit);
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
  ob_loop_end(e->b, &rest);
  sd_unit_ret(e);
}

static void sd_build_run_merge(SdEm *e) {
  MirValue a[6];
  mir_b_params(e->b, a, 6);
  const MirValue items = a[0], buf = a[1], lo = a[2], mid = a[3], hi = a[4], env = a[5];
  const MirValue first = sd_ld(e, items, mid), mm1 = ob_int(e->b, MOP_IAdd, mid, -1), last = sd_ld(e, items, mm1);
  const MirBlock rest = ob_if_ret(e->b, sd_not_less(e, env, first, last));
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
  const ObPick p = ob_pick(e->b, MIR_BOOL, non_strict);
  ob_pick_else(e->b, &p, sd_not_less(e, env, pivot, x));
  return ob_pick_end(e->b, &p, sd_less(e, env, x, pivot));
}

static void sd_build_part(SdEm *e) {
  MirValue a[7];
  mir_b_params(e->b, a, 7);
  const MirValue items = a[0], buf = a[1], lo = a[2], hi = a[3], pivot = a[4], le = a[5], env = a[6];
  const MirValue zero = mir_b_iconst(e->b, 0);
  const MirVar iv = ob_ivar(e->b, lo), ltv = ob_ivar(e->b, zero), gev = ob_ivar(e->b, zero);
  const MirValue non_strict = mir_b_icmp(e->b, MCC_NE, le, zero);
  const ObLoop loop = ob_loop(e->b);
  const MirValue i = mir_b_use_var(e->b, iv);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_GE, i, hi), loop.exit);
  const MirValue x = sd_ld(e, items, i), before = sd_before(e, non_strict, env, pivot, x);
  const MirValue lt = mir_b_use_var(e->b, ltv), ge = mir_b_use_var(e->b, gev);
  const MirValue pf = sd_at(e, items, mir_b_binop(e->b, MOP_IAdd, lo, lt));
  const MirValue pb = sd_at(e, buf, mir_b_binop(e->b, MOP_IAdd, lo, ge));
  mir_b_store(e->b, mir_b_select(e->b, before, pf, pb), x);
  const MirValue c = sd_b2i(e, before), one = mir_b_iconst(e->b, 1);
  mir_b_def_var(e->b, ltv, mir_b_binop(e->b, MOP_IAdd, lt, c));
  mir_b_def_var(e->b, gev, mir_b_binop(e->b, MOP_IAdd, ge, mir_b_binop(e->b, MOP_ISub, one, c)));
  mir_b_def_var(e->b, iv, ob_int(e->b, MOP_IAdd, i, 1));
  ob_loop_end(e->b, &loop);
  const MirValue lt2 = mir_b_use_var(e->b, ltv), ge2 = mir_b_use_var(e->b, gev);
  const MirValue dst = mir_b_binop(e->b, MOP_IAdd, lo, lt2);
  const MirVar kv = ob_ivar(e->b, zero);
  const ObLoop copy = ob_loop(e->b);
  const MirValue k = mir_b_use_var(e->b, kv);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_GE, k, ge2), copy.exit);
  sd_st(e, items, mir_b_binop(e->b, MOP_IAdd, dst, k), sd_ld(e, buf, mir_b_binop(e->b, MOP_IAdd, lo, k)));
  mir_b_def_var(e->b, kv, ob_int(e->b, MOP_IAdd, k, 1));
  ob_loop_end(e->b, &copy);
  mir_b_ret(e->b, lt2);
}

static void sd_build_pivot(SdEm *e, const SdParts *parts) {
  MirValue a[6];
  mir_b_params(e->b, a, 6);
  const MirValue items = a[0], n = a[4], env = a[5], deep = ob_icmp_k(e->b, MCC_GE, n, 8);
  const MirValue n8 = ob_int(e->b, MOP_Sshr, n, 3);
  const MirValue s4 = mir_b_binop(e->b, MOP_IMul, n8, mir_b_iconst(e->b, 4));
  const MirValue s7 = mir_b_binop(e->b, MOP_IMul, n8, mir_b_iconst(e->b, 7));
  MirValue refined[3];
  for (uint32_t k = 0; k < 3; k++) {
    const MirValue at = a[1 + k];
    const ObPick p = ob_pick(e->b, MIR_INT, deep);
    const MirValue args[6] = {items, at, mir_b_binop(e->b, MOP_IAdd, at, s4), mir_b_binop(e->b, MOP_IAdd, at, s7), n8,
                              env};
    ob_pick_else(e->b, &p, mir_b_call(e->b, parts->pivot, args, 6));
    refined[k] = ob_pick_end(e->b, &p, at);
  }
  const MirValue vx = sd_ld(e, items, refined[0]), vy = sd_ld(e, items, refined[1]), vz = sd_ld(e, items, refined[2]);
  const MirValue xy = sd_b2i(e, sd_less(e, env, vx, vy));
  const MirValue xz = sd_b2i(e, sd_less(e, env, vx, vz));
  const MirValue yz = sd_b2i(e, sd_less(e, env, vy, vz));
  const MirValue agree = mir_b_icmp(e->b, MCC_EQ, xy, xz);
  const MirValue other = mir_b_select(e->b, ob_icmp_k(e->b, MCC_NE, mir_b_binop(e->b, MOP_Xor, yz, xy), 0), refined[2],
                                      refined[1]);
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
  const MirValue items = a[0], lo = a[2], env = a[7], n8 = ob_int(e->b, MOP_Sshr, n, 3);
  const MirValue s4 = mir_b_binop(e->b, MOP_IMul, n8, mir_b_iconst(e->b, 4));
  const MirValue s7 = mir_b_binop(e->b, MOP_IMul, n8, mir_b_iconst(e->b, 7));
  const MirValue depth = mir_b_select(e->b, ob_icmp_k(e->b, MCC_GE, n, 64), n8, zero);
  const MirValue pivot_args[6] = {items, lo, mir_b_binop(e->b, MOP_IAdd, lo, s4), mir_b_binop(e->b, MOP_IAdd, lo, s7),
                                  depth, env};
  return sd_ld(e, items, mir_b_call(e->b, parts->pivot, pivot_args, 6));
}

static void sd_build_quick(SdEm *e, const SdParts *parts) {
  MirValue a[8];
  mir_b_params(e->b, a, 8);
  const MirValue items = a[0], buf = a[1], lo = a[2], hi = a[3], anc_set = a[4], anc = a[5], limit = a[6], env = a[7];
  const MirValue n = mir_b_binop(e->b, MOP_ISub, hi, lo);
  MirBlock rest = ob_if_ret(e->b, ob_icmp_k(e->b, MCC_LE, n, SD_SMALL));
  const MirValue ins_args[4] = {items, lo, hi, env};
  (void)mir_b_call(e->b, parts->ins, ins_args, 4);
  sd_unit_ret(e);
  mir_b_switch_to(e->b, rest);
  const MirValue zero = mir_b_iconst(e->b, 0);
  rest = ob_if_ret(e->b, mir_b_icmp(e->b, MCC_LE, limit, zero));
  const MirValue m_args[5] = {items, buf, lo, hi, env};
  (void)mir_b_call(e->b, parts->mergesort, m_args, 5);
  sd_unit_ret(e);
  mir_b_switch_to(e->b, rest);
  const MirValue pv = sd_quick_pivot(e, parts, a, n, zero), next = ob_int(e->b, MOP_IAdd, limit, -1);
  const ObPick pick = ob_pick(e->b, MIR_BOOL, mir_b_icmp(e->b, MCC_NE, anc_set, zero));
  ob_pick_else(e->b, &pick, sd_not_less(e, env, anc, pv));
  const MirValue equal = ob_pick_end(e->b, &pick, mir_b_bconst(e->b, false)), one = mir_b_iconst(e->b, 1);
  rest = ob_if_ret(e->b, equal);
  sd_quick_equal_tail(e, parts, a, pv, zero, one, next);
  mir_b_switch_to(e->b, rest);
  const MirValue part_args[7] = {items, buf, lo, hi, pv, zero, env};
  const MirValue c = mir_b_call(e->b, parts->part, part_args, 7);
  rest = ob_if_ret(e->b, mir_b_icmp(e->b, MCC_EQ, c, zero));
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
  const MirVar kv = ob_ivar(e->b, first);
  const ObLoop loop = ob_loop(e->b);
  const MirValue k = mir_b_use_var(e->b, kv);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_GE, k, last), loop.exit);
  const MirValue reach = sd_end_of(e, ends, ob_int(e->b, MOP_IAdd, k, -1), one);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_GE, reach, target), loop.exit);
  mir_b_def_var(e->b, kv, ob_int(e->b, MOP_IAdd, k, 1));
  ob_loop_end(e->b, &loop);
  return mir_b_use_var(e->b, kv);
}

static void sd_build_runs(SdEm *e, const SdParts *parts) {
  MirValue a[7];
  mir_b_params(e->b, a, 7);
  const MirValue items = a[0], buf = a[1], ends = a[2], i = a[3], j = a[4], limit = a[5], env = a[6];
  const MirValue zero = mir_b_iconst(e->b, 0), one = mir_b_iconst(e->b, 1);
  MirBlock rest = ob_if_ret(e->b, mir_b_icmp(e->b, MCC_EQ, mir_b_binop(e->b, MOP_ISub, j, i), one));
  mir_b_ret(e->b, mir_b_binop(e->b, MOP_ISub, one, mir_b_binop(e->b, MOP_And, sd_ld_int(e, ends, i), one)));
  mir_b_switch_to(e->b, rest);
  const ObPick pick = ob_pick(e->b, MIR_INT, mir_b_icmp(e->b, MCC_GT, i, zero));
  ob_pick_else(e->b, &pick, sd_end_of(e, ends, ob_int(e->b, MOP_IAdd, i, -1), one));
  const MirValue start = ob_pick_end(e->b, &pick, mir_b_iconst(e->b, 0)), last = ob_int(e->b, MOP_IAdd, j, -1);
  const MirValue finish = sd_end_of(e, ends, last, one);
  const MirValue target = mir_b_binop(e->b, MOP_IAdd, start,
                                      mir_b_binop(e->b, MOP_Sshr, mir_b_binop(e->b, MOP_ISub, finish, start), one));
  const MirValue k = sd_split_point(e, ends, ob_int(e->b, MOP_IAdd, i, 1), last, target, one);
  const MirValue mid = sd_end_of(e, ends, ob_int(e->b, MOP_IAdd, k, -1), one);
  const MirValue la[7] = {items, buf, ends, i, k, limit, env}, ra[7] = {items, buf, ends, k, j, limit, env};
  const MirValue left = mir_b_call(e->b, parts->msort, la, 7), right = mir_b_call(e->b, parts->msort, ra, 7);
  rest = ob_if_ret(e->b, mir_b_icmp(e->b, MCC_NE, mir_b_binop(e->b, MOP_And, left, right), zero));
  mir_b_ret(e->b, one);
  mir_b_switch_to(e->b, rest);
  const MirValue dummy = sd_ld(e, items, start);
  MirBlock join = ob_if(e->b, mir_b_icmp(e->b, MCC_NE, left, zero));
  const MirValue lq[8] = {items, buf, start, mid, zero, dummy, limit, env};
  (void)mir_b_call(e->b, parts->quick, lq, 8);
  mir_b_jmp_enter(e->b, join);
  join = ob_if(e->b, mir_b_icmp(e->b, MCC_NE, right, zero));
  const MirValue rq[8] = {items, buf, mid, finish, zero, dummy, limit, env};
  (void)mir_b_call(e->b, parts->quick, rq, 8);
  mir_b_jmp_enter(e->b, join);
  const MirValue merge_args[6] = {items, buf, start, mid, finish, env};
  (void)mir_b_call(e->b, parts->merge, merge_args, 6);
  mir_b_ret(e->b, zero);
}

static void sd_reverse(SdEm *e, MirValue items, MirValue from, MirValue to) {
  const MirVar fv = ob_ivar(e->b, from), bv = ob_ivar(e->b, to);
  const ObLoop loop = ob_loop(e->b);
  const MirValue f = mir_b_use_var(e->b, fv), b1 = ob_int(e->b, MOP_IAdd, mir_b_use_var(e->b, bv), -1);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_GE, f, b1), loop.exit);
  const MirValue x = sd_ld(e, items, f), y = sd_ld(e, items, b1);
  sd_st(e, items, f, y);
  sd_st(e, items, b1, x);
  mir_b_def_var(e->b, fv, ob_int(e->b, MOP_IAdd, f, 1));
  mir_b_def_var(e->b, bv, b1);
  ob_loop_end(e->b, &loop);
}

static MirValue sd_min_run(SdEm *e, MirValue n, MirValue one) {
  const MirValue sixty_four = mir_b_iconst(e->b, 64), is_long = ob_icmp_k(e->b, MCC_GT, n, 4096);
  const MirValue upper = mir_b_binop(e->b, MOP_ISub, n, mir_b_binop(e->b, MOP_Sshr, n, one));
  const MirValue short_min = mir_b_select(e->b, mir_b_icmp(e->b, MCC_LT, upper, sixty_four), upper, sixty_four);
  const MirVar sv = ob_ivar(e->b, sixty_four);
  const MirBlock join = ob_if(e->b, is_long);
  const ObLoop loop = ob_loop(e->b);
  const MirValue s = mir_b_use_var(e->b, sv);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_GE, mir_b_binop(e->b, MOP_IMul, s, s), n), loop.exit);
  mir_b_def_var(e->b, sv, ob_int(e->b, MOP_IMul, s, 2));
  ob_loop_end(e->b, &loop);
  mir_b_jmp_enter(e->b, join);
  return mir_b_select(e->b, is_long, mir_b_use_var(e->b, sv), short_min);
}

static MirValue sd_depth_limit(SdEm *e, MirValue n, MirValue zero, MirValue one) {
  const MirVar tv = ob_ivar(e->b, n), lv = ob_ivar(e->b, zero);
  const ObLoop loop = ob_loop(e->b);
  const MirValue t = mir_b_use_var(e->b, tv);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_LE, t, one), loop.exit);
  mir_b_def_var(e->b, tv, mir_b_binop(e->b, MOP_Sshr, t, one));
  mir_b_def_var(e->b, lv, ob_int(e->b, MOP_IAdd, mir_b_use_var(e->b, lv), 1));
  ob_loop_end(e->b, &loop);
  const MirValue l = mir_b_use_var(e->b, lv);
  return mir_b_binop(e->b, MOP_IAdd, l, l);
}

static MirVar sd_natural_run(SdEm *e, const SdScan *s, MirValue pos, MirVar *descv) {
  const MirValue left = mir_b_binop(e->b, MOP_ISub, s->n, pos), two = mir_b_iconst(e->b, 2);
  const MirVar lenv = ob_ivar(e->b, s->one);
  *descv = ob_ivar(e->b, s->zero);
  const MirBlock join = ob_if(e->b, mir_b_icmp(e->b, MCC_GE, left, two));
  const MirValue x1 = sd_ld(e, s->items, ob_int(e->b, MOP_IAdd, pos, 1)), x0 = sd_ld(e, s->items, pos);
  mir_b_def_var(e->b, *descv, sd_b2i(e, sd_less(e, s->env, x1, x0)));
  mir_b_def_var(e->b, lenv, two);
  const ObLoop stop = ob_loop(e->b);
  const MirValue len = mir_b_use_var(e->b, lenv), at = mir_b_binop(e->b, MOP_IAdd, pos, len);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_GE, at, s->n), stop.exit);
  const MirValue cur = sd_ld(e, s->items, at), prev = sd_ld(e, s->items, ob_int(e->b, MOP_IAdd, at, -1));
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_NE, sd_b2i(e, sd_less(e, s->env, cur, prev)), mir_b_use_var(e->b, *descv)),
            stop.exit);
  mir_b_def_var(e->b, lenv, ob_int(e->b, MOP_IAdd, len, 1));
  ob_loop_end(e->b, &stop);
  mir_b_jmp_enter(e->b, join);
  return lenv;
}

static MirValue sd_run_entry(SdEm *e, const SdScan *s, MirValue pos, MirVar lenv, MirVar descv) {
  const MirValue len = mir_b_use_var(e->b, lenv);
  const ObPick pick = ob_pick(e->b, MIR_INT, mir_b_icmp(e->b, MCC_GE, len, s->min_run));
  const MirValue flip = mir_b_icmp(e->b, MCC_NE, mir_b_use_var(e->b, descv), s->zero);
  const MirValue end = mir_b_binop(e->b, MOP_IAdd, pos, len);
  const MirBlock join = ob_if(e->b, flip);
  sd_reverse(e, s->items, pos, end);
  mir_b_jmp_enter(e->b, join);
  ob_pick_else(e->b, &pick, mir_b_binop(e->b, MOP_Or, mir_b_binop(e->b, MOP_Shl, end, s->one), s->one));
  const MirValue rest = mir_b_binop(e->b, MOP_ISub, s->n, pos);
  const MirValue chunk = mir_b_select(e->b, mir_b_icmp(e->b, MCC_LT, rest, s->min_run), rest, s->min_run);
  return ob_pick_end(e->b, &pick, mir_b_binop(e->b, MOP_Shl, mir_b_binop(e->b, MOP_IAdd, pos, chunk), s->one));
}

static MirValue sd_cut_runs(SdEm *e, const SdScan *s) {
  const MirVar pv = ob_ivar(e->b, s->zero), rv = ob_ivar(e->b, s->zero);
  const ObLoop loop = ob_loop(e->b);
  const MirValue pos = mir_b_use_var(e->b, pv);
  ob_brk_if(e->b, mir_b_icmp(e->b, MCC_GE, pos, s->n), loop.exit);
  MirVar descv = 0;
  const MirVar lenv = sd_natural_run(e, s, pos, &descv);
  const MirValue entry = sd_run_entry(e, s, pos, lenv, descv);
  const MirValue end = mir_b_binop(e->b, MOP_Sshr, entry, s->one), r = mir_b_use_var(e->b, rv);
  sd_st(e, s->ends, r, entry);
  mir_b_def_var(e->b, rv, ob_int(e->b, MOP_IAdd, r, 1));
  mir_b_def_var(e->b, pv, end);
  ob_loop_end(e->b, &loop);
  return mir_b_use_var(e->b, rv);
}

static void sd_build_top(SdEm *e, const SdParts *parts) {
  MirValue a[5];
  mir_b_params(e->b, a, 5);
  const MirValue buf = a[0], items = a[1], n = a[3], env = a[4];
  const MirValue zero = mir_b_iconst(e->b, 0), one = mir_b_iconst(e->b, 1);
  const MirBlock rest = ob_if_ret(e->b, ob_icmp_k(e->b, MCC_LE, n, SD_SMALL));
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
  const MirBlock join = ob_if(e->b, mir_b_icmp(e->b, MCC_NE, open, zero));
  const MirValue quick_args[8] = {items, buf, zero, n, zero, dummy, limit, env};
  (void)mir_b_call(e->b, parts->quick, quick_args, 8);
  mir_b_jmp_enter(e->b, join);
  mir_b_drop(e->b, ends);
  sd_unit_ret(e);
}

uint32_t opt_sortgen_drift(MirModule *m, uint32_t g, MirTy elem) {
  const MirTy list_ty = mir_ty_list(m, elem), i = MIR_INT, p = MIR_PTR;
  SdParts parts = {0};
  const MirTy ins_types[4] = {list_ty, i, i, p};
  parts.ins = sd_declare(m, sd_name(m, "sort.ins.", g), ins_types, 4, MIR_VOID);
  const MirTy merge_types[6] = {list_ty, list_ty, i, i, i, p};
  parts.merge = sd_declare(m, sd_name(m, "sort.run_merge.", g), merge_types, 6, MIR_VOID);
  const MirTy drift_types[5] = {list_ty, list_ty, i, i, p};
  parts.mergesort = sd_declare(m, sd_name(m, "sort.mergesort.", g), drift_types, 5, MIR_VOID);
  const MirTy part_types[7] = {list_ty, list_ty, i, i, elem, i, p};
  parts.part = sd_declare(m, sd_name(m, "sort.part.", g), part_types, 7, MIR_INT);
  const MirTy pivot_types[6] = {list_ty, i, i, i, i, p};
  parts.pivot = sd_declare(m, sd_name(m, "sort.pivot.", g), pivot_types, 6, MIR_INT);
  const MirTy quick_types[8] = {list_ty, list_ty, i, i, i, elem, i, p};
  parts.quick = sd_declare(m, sd_name(m, "sort.quick.", g), quick_types, 8, MIR_VOID);
  const MirTy runs_types[7] = {list_ty, list_ty, mir_ty_list(m, MIR_INT), i, i, i, p};
  parts.msort = sd_declare(m, sd_name(m, "sort.runs.", g), runs_types, 7, MIR_INT);
  const uint32_t drift = sd_declare(m, sd_name(m, "sort.drift.", g), drift_types, 5, MIR_VOID);

  MirBuilder b;
  SdEm e = {&b, elem, g};
  sd_start(&b, m, parts.ins, MIR_VOID); sd_build_ins(&e); sd_finish(&b, m, parts.ins);
  sd_start(&b, m, parts.merge, MIR_VOID); sd_build_run_merge(&e); sd_finish(&b, m, parts.merge);
  sd_start(&b, m, parts.mergesort, MIR_VOID); sd_build_mergesort(&e, &parts); sd_finish(&b, m, parts.mergesort);
  sd_start(&b, m, parts.part, MIR_INT); sd_build_part(&e); sd_finish(&b, m, parts.part);
  sd_start(&b, m, parts.pivot, MIR_INT); sd_build_pivot(&e, &parts); sd_finish(&b, m, parts.pivot);
  sd_start(&b, m, parts.quick, MIR_VOID); sd_build_quick(&e, &parts); sd_finish(&b, m, parts.quick);
  sd_start(&b, m, parts.msort, MIR_INT); sd_build_runs(&e, &parts); sd_finish(&b, m, parts.msort);
  sd_start(&b, m, drift, MIR_VOID); sd_build_top(&e, &parts); sd_finish(&b, m, drift);
  return drift;
}
