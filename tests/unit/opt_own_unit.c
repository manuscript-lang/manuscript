/* Unit tests for optimizer ownership safety: opt_strfuse and opt_copyelim_func UAF guards. */
#include <stdio.h>

#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/opt/opt_internal.h"

static int failures = 0;

#define CHECK(cond)                                                                                          \
  do {                                                                                                       \
    if (!(cond)) {                                                                                           \
      (void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);                         \
      failures++;                                                                                            \
    }                                                                                                        \
  } while (0)

static bool verifies(const MirModule *m) {
  MirVerifyErrors errs = {0};
  const bool ok = mir_verify_module(m, false, &errs);
  mir_verify_errors_free(&errs);
  return ok;
}

static bool has_ext_role(const MirModule *m, const MirFunc *f, MirRole role) {
  for (size_t b = 0; b < f->blocks.len; b++) {
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      if (opt_ext_role(m, &f->blocks.ptr[b].insts.ptr[i]) == role) return true;
    }
  }
  return false;
}

static bool has_op(const MirFunc *f, MirOp op) {
  for (size_t b = 0; b < f->blocks.len; b++) {
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      if (f->blocks.ptr[b].insts.ptr[i].op == op) return true;
    }
  }
  return false;
}

static uint32_t extern_concat(MirModule *m) {
  MirParam *ps = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, 2);
  ps[0] = (MirParam){MIR_STR, MM_BORROW};
  ps[1] = (MirParam){MIR_STR, MM_BORROW};
  const MirExtern ext = {.name = mir_name(m, ms_span_of_text("msrt_string_concat")),
                         .params = ps,
                         .nparams = 2,
                         .ret = MIR_STR,
                         .fresh = true,
                         .leaf = true,
                         .role = MR_STRING_CONCAT};
  return mir_extern_intern(m, &ext);
}

static uint32_t extern_slice(MirModule *m) {
  MirParam *ps = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, 1);
  ps[0] = (MirParam){MIR_STR, MM_BORROW};
  const MirExtern ext = {.name = mir_name(m, ms_span_of_text("msrt_string_slice_view")),
                         .params = ps,
                         .nparams = 1,
                         .ret = MIR_STR,
                         .leaf = true,
                         .views = true,
                         .role = MR_VIEW_RESULT};
  return mir_extern_intern(m, &ext);
}

static uint32_t extern_use_str(MirModule *m) {
  MirParam *ps = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, 1);
  ps[0] = (MirParam){MIR_STR, MM_BORROW};
  const MirExtern ext = {.name = mir_name(m, ms_span_of_text("msrt_use_str")),
                         .params = ps,
                         .nparams = 1,
                         .ret = MIR_VOID,
                         .leaf = true};
  return mir_extern_intern(m, &ext);
}

/* opt_strfuse must not fuse concat(a, b) + conditional drop(cond, a) into unconditional append(a, b). */
static void test_strfuse_skips_conditional_drop(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t cat = extern_concat(&m);
  const MirParam params[3] = {{MIR_STR, MM_BORROW}, {MIR_STR, MM_BORROW}, {MIR_BOOL, MM_BORROW}};
  MirBuilder b;
  MirValue pv[3];
  mir_b_init(&b, &m, mir_name(&m, ms_span_of_text("f_cond")), params, 3, MIR_STR);
  mir_b_params(&b, pv, 3);
  const MirValue args[2] = {pv[0], pv[1]};
  const MirValue out = mir_b_call_rt(&b, cat, args, 2);
  (void)mir_b_emit2(&b, MOP_Drop, pv[2], pv[0], mir_imm_none(), MIR_NONE);
  mir_b_ret(&b, out);
  uint32_t id = MIR_NONE;
  CHECK(mir_b_finish(&b, &id));
  CHECK(verifies(&m));

  (void)opt_strfuse(&m);
  CHECK(verifies(&m));
  const MirFunc *f = &m.funcs.ptr[id];
  CHECK(!has_ext_role(&m, f, MR_STRING_APPEND));
  CHECK(has_op(f, MOP_Drop));
  mir_module_free(&m);
}

/* opt_strfuse must not fuse concat(a, view_of_a) or concat(a, b) while a view of `a` is used before drop(a). */
static void test_strfuse_skips_live_view_alias(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t cat = extern_concat(&m), sl = extern_slice(&m), use = extern_use_str(&m);
  const MirParam p1[1] = {{MIR_STR, MM_MOVE}};
  const MirParam p2[2] = {{MIR_STR, MM_MOVE}, {MIR_STR, MM_BORROW}};

  /* Case A: concat(a, slice(a)) followed immediately by drop(a). */
  MirBuilder b1;
  MirValue a1;
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("f_self_view")), p1, 1, MIR_STR);
  mir_b_params(&b1, &a1, 1);
  const MirValue v1 = mir_b_call_rt(&b1, sl, &a1, 1);
  const MirValue cargs1[2] = {a1, v1};
  const MirValue out1 = mir_b_call_rt(&b1, cat, cargs1, 2);
  mir_b_drop(&b1, a1);
  mir_b_ret(&b1, out1);
  uint32_t id1 = MIR_NONE;
  CHECK(mir_b_finish(&b1, &id1));

  /* Case B: v = slice(a); out = concat(a, b); use(v); drop(a). */
  MirBuilder b2;
  MirValue pv2[2];
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("f_intervening_view")), p2, 2, MIR_STR);
  mir_b_params(&b2, pv2, 2);
  const MirValue v2 = mir_b_call_rt(&b2, sl, &pv2[0], 1);
  const MirValue cargs2[2] = {pv2[0], pv2[1]};
  const MirValue out2 = mir_b_call_rt(&b2, cat, cargs2, 2);
  (void)mir_b_call_rt(&b2, use, &v2, 1);
  mir_b_drop(&b2, pv2[0]);
  mir_b_ret(&b2, out2);
  uint32_t id2 = MIR_NONE;
  CHECK(mir_b_finish(&b2, &id2));
  CHECK(verifies(&m));

  (void)opt_strfuse(&m);
  CHECK(verifies(&m));
  CHECK(!has_ext_role(&m, &m.funcs.ptr[id1], MR_STRING_APPEND));
  CHECK(!has_ext_role(&m, &m.funcs.ptr[id2], MR_STRING_APPEND));
  mir_module_free(&m);
}

static MirTy make_pair_alt(MirModule *m, uint32_t *alt_out) {
  MirField *fs = MS_ARENA_NEW_ARRAY(&m->arena, MirField, 2);
  fs[0] = (MirField){.name = mir_name(m, ms_span_of_text("a")), .ty = MIR_STR};
  fs[1] = (MirField){.name = mir_name(m, ms_span_of_text("b")), .ty = MIR_STR};
  MirCaseDef *cs = MS_ARENA_NEW_ARRAY(&m->arena, MirCaseDef, 1);
  cs[0] = (MirCaseDef){.name = mir_name(m, ms_span_of_text("Pair")), .fields = fs, .nfields = 2};
  const uint32_t aid = mir_add_alt(m, mir_name(m, ms_span_of_text("PairAlt")));
  m->alts.ptr[aid].cases = cs;
  m->alts.ptr[aid].ncases = 1;
  if (alt_out != NULL) *alt_out = aid;
  return mir_ty_alt(m, aid);
}

/* cpe_unbox_dead_sources must not turn conditional drop(cond, v) into unconditional release(v, mask)
 * or hoist release(v, mask) above a later use of an earlier AltGet field of v. */
static void test_unbox_dead_sources_guards(void) {
  MirModule m;
  mir_module_init(&m);
  uint32_t aid = 0;
  const MirTy aty = make_pair_alt(&m, &aid);
  const uint32_t use = extern_use_str(&m);

  /* Case A: conditional drop(cond, v). */
  const MirParam p1[2] = {{aty, MM_BORROW}, {MIR_BOOL, MM_BORROW}};
  MirBuilder b1;
  MirValue pv1[2];
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("u_cond")), p1, 2, MIR_STR);
  mir_b_params(&b1, pv1, 2);
  const MirValue p = mir_b_alt_get(&b1, pv1[0], aid, 0, 0, MIR_STR);
  const MirValue c = mir_b_clone(&b1, p, MIR_STR);
  (void)mir_b_emit2(&b1, MOP_Drop, pv1[1], pv1[0], mir_imm_none(), MIR_NONE);
  mir_b_ret(&b1, c);
  uint32_t id1 = MIR_NONE;
  CHECK(mir_b_finish(&b1, &id1));

  /* Case B: earlier AltGet q = alt.get(v, 0) used after clone of alt.get(v, 1) and before drop(v). */
  const MirParam p2[1] = {{aty, MM_MOVE}};
  MirBuilder b2;
  MirValue v2;
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("u_earlier_field")), p2, 1, MIR_STR);
  mir_b_params(&b2, &v2, 1);
  const MirValue q = mir_b_alt_get(&b2, v2, aid, 0, 0, MIR_STR);
  const MirValue r = mir_b_alt_get(&b2, v2, aid, 0, 1, MIR_STR);
  const MirValue rc = mir_b_clone(&b2, r, MIR_STR);
  (void)mir_b_call_rt(&b2, use, &q, 1);
  mir_b_drop(&b2, v2);
  mir_b_ret(&b2, rc);
  uint32_t id2 = MIR_NONE;
  CHECK(mir_b_finish(&b2, &id2));
  CHECK(verifies(&m));

  (void)opt_copyelim_func(&m, &m.funcs.ptr[id1]);
  (void)opt_copyelim_func(&m, &m.funcs.ptr[id2]);
  CHECK(verifies(&m));
  CHECK(!has_op(&m.funcs.ptr[id1], MOP_Release));
  CHECK(has_op(&m.funcs.ptr[id1], MOP_Drop));
  CHECK(!has_op(&m.funcs.ptr[id2], MOP_Release));
  CHECK(has_op(&m.funcs.ptr[id2], MOP_Drop));
  mir_module_free(&m);
}

/* cpe_alias_stable must not eliminate clone(a) when conditional drop(cond, a) precedes a use of the clone. */
static void test_alias_stable_tracks_conditional_drop(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t use = extern_use_str(&m);
  const MirParam params[2] = {{MIR_STR, MM_BORROW}, {MIR_BOOL, MM_BORROW}};
  MirBuilder b;
  MirValue pv[2];
  mir_b_init(&b, &m, mir_name(&m, ms_span_of_text("a_cond_drop")), params, 2, MIR_VOID);
  mir_b_params(&b, pv, 2);
  const MirValue c = mir_b_clone(&b, pv[0], MIR_STR);
  (void)mir_b_emit2(&b, MOP_Drop, pv[1], pv[0], mir_imm_none(), MIR_NONE);
  (void)mir_b_call_rt(&b, use, &c, 1);
  mir_b_drop(&b, c);
  mir_b_ret(&b, MIR_NONE);
  uint32_t id = MIR_NONE;
  CHECK(mir_b_finish(&b, &id));
  CHECK(verifies(&m));

  (void)opt_copyelim_func(&m, &m.funcs.ptr[id]);
  CHECK(verifies(&m));
  CHECK(has_op(&m.funcs.ptr[id], MOP_Clone));
  mir_module_free(&m);
}

/* Safe cases without conditional drops or live view aliases must still optimize. */
static void test_safe_optimizations_still_fire(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t cat = extern_concat(&m);
  const MirParam ps[2] = {{MIR_STR, MM_MOVE}, {MIR_STR, MM_BORROW}};
  MirBuilder b1;
  MirValue pv1[2];
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("ok_fuse")), ps, 2, MIR_STR);
  mir_b_params(&b1, pv1, 2);
  const MirValue out = mir_b_call_rt(&b1, cat, pv1, 2);
  mir_b_drop(&b1, pv1[0]);
  mir_b_ret(&b1, out);
  uint32_t id1 = MIR_NONE;
  CHECK(mir_b_finish(&b1, &id1));

  uint32_t aid = 0;
  const MirTy aty = make_pair_alt(&m, &aid);
  const MirParam pa[1] = {{aty, MM_MOVE}};
  MirBuilder b2;
  MirValue v2;
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("ok_unbox")), pa, 1, MIR_STR);
  mir_b_params(&b2, &v2, 1);
  const MirValue p = mir_b_alt_get(&b2, v2, aid, 0, 0, MIR_STR);
  const MirValue c = mir_b_clone(&b2, p, MIR_STR);
  mir_b_drop(&b2, v2);
  mir_b_ret(&b2, c);
  uint32_t id2 = MIR_NONE;
  CHECK(mir_b_finish(&b2, &id2));
  CHECK(verifies(&m));

  CHECK(opt_strfuse(&m));
  CHECK(opt_copyelim_func(&m, &m.funcs.ptr[id2]));
  CHECK(verifies(&m));
  CHECK(has_ext_role(&m, &m.funcs.ptr[id1], MR_STRING_APPEND));
  CHECK(!has_op(&m.funcs.ptr[id1], MOP_Drop));
  CHECK(has_op(&m.funcs.ptr[id2], MOP_Release));
  CHECK(!has_op(&m.funcs.ptr[id2], MOP_Drop));
  mir_module_free(&m);
}

int main(void) {
  test_strfuse_skips_conditional_drop();
  test_strfuse_skips_live_view_alias();
  test_unbox_dead_sources_guards();
  test_alias_stable_tracks_conditional_drop();
  test_safe_optimizations_still_fire();
  return failures == 0 ? 0 : 1;
}
