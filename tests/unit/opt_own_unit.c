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

static uint32_t extern_takes_dying(MirModule *m) {
  MirParam *ps = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, 1);
  ps[0] = (MirParam){MIR_STR, MM_BORROW};
  const MirExtern ext = {.name = mir_name(m, ms_span_of_text("msrt_bytes_decode_utf8")),
                         .params = ps,
                         .nparams = 1,
                         .ret = MIR_STR,
                         .fresh = true,
                         .leaf = true,
                         .role = MR_TAKES_DYING};
  return mir_extern_intern(m, &ext);
}

static bool has_extern_name(const MirModule *m, const MirFunc *f, const char *name) {
  const MsSpan want = ms_span_of_text(name);
  for (size_t b = 0; b < f->blocks.len; b++) {
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (mir_call_ext(in) && ms_span_equal(ms_names_span(&m->names, m->externs.ptr[in->imm.a].name), want))
        return true;
    }
  }
  return false;
}

/* opt_bytetake must reject loops, conditional drops, and escaping pre-stores, while converting safe straight-line sites. */
static void test_bytetake_guards(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t dec = extern_takes_dying(&m);

  /* Case A: conditional drop(cond, v). */
  const MirParam p_cond[2] = {{MIR_STR, MM_MOVE}, {MIR_BOOL, MM_BORROW}};
  MirBuilder b1;
  MirValue pv1[2];
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("bt_cond")), p_cond, 2, MIR_STR);
  mir_b_params(&b1, pv1, 2);
  const MirValue r1 = mir_b_call_rt(&b1, dec, &pv1[0], 1);
  (void)mir_b_emit2(&b1, MOP_Drop, pv1[1], pv1[0], mir_imm_none(), MIR_NONE);
  mir_b_ret(&b1, r1);
  uint32_t id1 = MIR_NONE;
  CHECK(mir_b_finish(&b1, &id1));

  /* Case B: call inside a loop reachable from itself. */
  const MirParam p_loop[2] = {{MIR_STR, MM_MOVE}, {MIR_BOOL, MM_BORROW}};
  MirBuilder b2;
  MirValue pv2[2];
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("bt_loop")), p_loop, 2, MIR_STR);
  mir_b_params(&b2, pv2, 2);
  const MirBlock loop = mir_b_new_block(&b2), done = mir_b_new_block(&b2);
  mir_b_jmp(&b2, loop);
  mir_b_switch_to(&b2, loop);
  const MirValue r2 = mir_b_call_rt(&b2, dec, &pv2[0], 1);
  mir_b_cond(&b2, pv2[1], loop, done);
  mir_b_switch_to(&b2, done);
  mir_b_drop(&b2, pv2[0]);
  mir_b_ret(&b2, r2);
  uint32_t id2 = MIR_NONE;
  CHECK(mir_b_finish(&b2, &id2));

  /* Case C: pre-use stores v into a slot before the call. */
  const MirParam p_store[1] = {{MIR_STR, MM_MOVE}};
  MirBuilder b3;
  MirValue v3;
  mir_b_init(&b3, &m, mir_name(&m, ms_span_of_text("bt_store")), p_store, 1, MIR_STR);
  mir_b_params(&b3, &v3, 1);
  const MirValue slot = mir_b_slot(&b3, MIR_STR);
  mir_b_store(&b3, slot, v3);
  const MirValue r3 = mir_b_call_rt(&b3, dec, &v3, 1);
  mir_b_drop(&b3, v3);
  mir_b_ret(&b3, r3);
  uint32_t id3 = MIR_NONE;
  CHECK(mir_b_finish(&b3, &id3));

  /* Case D: safe straight-line call followed by unconditional drop. */
  MirBuilder b4;
  MirValue v4;
  mir_b_init(&b4, &m, mir_name(&m, ms_span_of_text("bt_safe")), p_store, 1, MIR_STR);
  mir_b_params(&b4, &v4, 1);
  const MirValue r4 = mir_b_call_rt(&b4, dec, &v4, 1);
  mir_b_drop(&b4, v4);
  mir_b_ret(&b4, r4);
  uint32_t id4 = MIR_NONE;
  CHECK(mir_b_finish(&b4, &id4));
  CHECK(verifies(&m));

  CHECK(opt_bytetake(&m));
  CHECK(verifies(&m));
  CHECK(!has_extern_name(&m, &m.funcs.ptr[id1], "msrt_bytes_decode_utf8_take"));
  CHECK(!has_extern_name(&m, &m.funcs.ptr[id2], "msrt_bytes_decode_utf8_take"));
  CHECK(!has_extern_name(&m, &m.funcs.ptr[id3], "msrt_bytes_decode_utf8_take"));
  CHECK(has_extern_name(&m, &m.funcs.ptr[id4], "msrt_bytes_decode_utf8_take"));
  CHECK(!has_op(&m.funcs.ptr[id4], MOP_Drop));
  mir_module_free(&m);
}

/* cpe_alias_stable must keep clone(root) when a view derived from the clone is used after drop(root). */
static void test_alias_stable_tracks_derived_borrow(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t sl = extern_slice(&m), use = extern_use_str(&m);
  const MirParam ps[1] = {{MIR_STR, MM_MOVE}};
  MirBuilder b;
  MirValue root;
  mir_b_init(&b, &m, mir_name(&m, ms_span_of_text("a_derived")), ps, 1, MIR_VOID);
  mir_b_params(&b, &root, 1);
  const MirValue c = mir_b_clone(&b, root, MIR_STR);
  const MirValue view = mir_b_call_rt(&b, sl, &c, 1);
  (void)mir_b_call_rt(&b, use, &root, 1);
  mir_b_drop(&b, root);
  (void)mir_b_call_rt(&b, use, &view, 1);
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

/* cpe_take_type_fields must skip types with custom drop_fn1 and borrowed fields. */
static void test_take_type_fields_guards(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t drop_ext = extern_use_str(&m);

  /* Type A: custom drop_fn1 != 0. */
  const uint32_t tid_custom = mir_add_type(&m, mir_name(&m, ms_span_of_text("CustomDrop")));
  MirField *f1 = MS_ARENA_NEW_ARRAY(&m.arena, MirField, 1);
  f1[0] = (MirField){.name = mir_name(&m, ms_span_of_text("s")), .ty = MIR_STR};
  m.type_defs.ptr[tid_custom].fields = f1;
  m.type_defs.ptr[tid_custom].nfields = 1;
  const MirTy ty_custom = mir_ty_type(&m, tid_custom);
  const MirParam dp[1] = {{ty_custom, MM_MOVE}};
  MirBuilder db;
  MirValue dv;
  mir_b_init(&db, &m, mir_name(&m, ms_span_of_text("CustomDrop.drop")), dp, 1, MIR_VOID);
  mir_b_params(&db, &dv, 1);
  const MirValue ds = mir_b_type_get(&db, dv, tid_custom, 0, MIR_STR);
  (void)mir_b_call_rt(&db, drop_ext, &ds, 1);
  mir_b_type_release(&db, dv, tid_custom, 0);
  mir_b_ret(&db, MIR_NONE);
  uint32_t df = MIR_NONE;
  CHECK(mir_b_finish(&db, &df));
  m.type_defs.ptr[tid_custom].drop_fn1 = df + 1;

  MirBuilder b1;
  MirValue v1;
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("take_custom")), dp, 1, MIR_STR);
  mir_b_params(&b1, &v1, 1);
  const MirValue g1 = mir_b_type_get(&b1, v1, tid_custom, 0, MIR_STR);
  const MirValue c1 = mir_b_clone(&b1, g1, MIR_STR);
  mir_b_drop(&b1, v1);
  mir_b_ret(&b1, c1);
  uint32_t id1 = MIR_NONE;
  CHECK(mir_b_finish(&b1, &id1));

  /* Type B: borrowed field. */
  const uint32_t tid_bor = mir_add_type(&m, mir_name(&m, ms_span_of_text("BorrowedField")));
  MirField *f2 = MS_ARENA_NEW_ARRAY(&m.arena, MirField, 2);
  f2[0] = (MirField){.name = mir_name(&m, ms_span_of_text("b")), .ty = MIR_STR, .borrowed = true};
  f2[1] = (MirField){.name = mir_name(&m, ms_span_of_text("o")), .ty = MIR_STR, .borrowed = false};
  m.type_defs.ptr[tid_bor].fields = f2;
  m.type_defs.ptr[tid_bor].nfields = 2;
  const MirTy ty_bor = mir_ty_type(&m, tid_bor);
  const MirParam bp[1] = {{ty_bor, MM_MOVE}};
  MirBuilder b2;
  MirValue v2;
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("take_borrowed")), bp, 1, MIR_STR);
  mir_b_params(&b2, &v2, 1);
  const MirValue g2 = mir_b_type_get(&b2, v2, tid_bor, 0, MIR_STR);
  const MirValue c2 = mir_b_clone(&b2, g2, MIR_STR);
  mir_b_drop(&b2, v2);
  mir_b_ret(&b2, c2);
  uint32_t id2 = MIR_NONE;
  CHECK(mir_b_finish(&b2, &id2));
  CHECK(verifies(&m));

  (void)opt_copyelim_takes(&m);
  CHECK(verifies(&m));
  CHECK(!has_op(&m.funcs.ptr[id1], MOP_Release));
  CHECK(has_op(&m.funcs.ptr[id1], MOP_Drop));
  CHECK(!has_op(&m.funcs.ptr[id2], MOP_Release));
  CHECK(has_op(&m.funcs.ptr[id2], MOP_Drop));
  mir_module_free(&m);
}

/* sm_put_takes must not eliminate put/take on a non-slot pointer parameter or across a faulting call when another block reads the slot. */
static void test_sm_put_takes_guards(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t fault_ext =
      mir_extern_get(&m, ms_span_of_text("rt_may_fault"), NULL, 0, MIR_BOOL, false, MR_NONE);

  /* Case A: put/take on a pointer parameter (not MOP_Slot). */
  const MirParam p1[2] = {{MIR_PTR, MM_BORROW}, {MIR_INT, MM_BORROW}};
  MirBuilder b1;
  MirValue pv1[2];
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("pt_param")), p1, 2, MIR_INT);
  mir_b_params(&b1, pv1, 2);
  mir_b_put(&b1, pv1[0], pv1[1]);
  (void)mir_b_call_rt(&b1, fault_ext, NULL, 0);
  const MirValue r1 = mir_b_take(&b1, pv1[0], MIR_INT);
  mir_b_ret(&b1, r1);
  uint32_t id1 = MIR_NONE;
  CHECK(mir_b_finish(&b1, &id1));

  /* Case B: private MOP_Slot read in another block across a faulting call. */
  const MirParam p2[1] = {{MIR_INT, MM_BORROW}};
  MirBuilder b2;
  MirValue v2;
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("pt_fault_multi")), p2, 1, MIR_INT);
  mir_b_params(&b2, &v2, 1);
  const MirValue slot = mir_b_slot(&b2, MIR_INT);
  mir_b_put(&b2, slot, v2);
  const MirValue cond = mir_b_call_rt(&b2, fault_ext, NULL, 0);
  const MirValue taken = mir_b_take(&b2, slot, MIR_INT);
  const MirBlock ok_blk = mir_b_new_block(&b2), unwind_blk = mir_b_new_block(&b2);
  mir_b_cond(&b2, cond, ok_blk, unwind_blk);
  mir_b_switch_to(&b2, ok_blk);
  mir_b_ret(&b2, taken);
  mir_b_switch_to(&b2, unwind_blk);
  mir_b_ret(&b2, mir_b_take(&b2, slot, MIR_INT));
  uint32_t id2 = MIR_NONE;
  CHECK(mir_b_finish(&b2, &id2));
  CHECK(verifies(&m));

  (void)opt_simplify_func(&m, &m.funcs.ptr[id1]);
  (void)opt_simplify_func(&m, &m.funcs.ptr[id2]);
  CHECK(verifies(&m));
  CHECK(has_op(&m.funcs.ptr[id1], MOP_Store));
  CHECK(has_op(&m.funcs.ptr[id2], MOP_Store));
  mir_module_free(&m);
}

/* sm_known_alt_drops specializes drops after single-edge alt.tag branches, and skips merged blocks. */
static void test_known_alt_drops_specializes_and_guards(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t alt_id = mir_add_alt(&m, mir_name(&m, ms_span_of_text("Res")));
  MirCaseDef *cases = MS_ARENA_NEW_ARRAY(&m.arena, MirCaseDef, 2);
  MirField *f0 = MS_ARENA_NEW_ARRAY(&m.arena, MirField, 1);
  f0[0] = (MirField){.name = mir_name(&m, ms_span_of_text("v")), .ty = MIR_INT};
  MirField *f1 = MS_ARENA_NEW_ARRAY(&m.arena, MirField, 1);
  f1[0] = (MirField){.name = mir_name(&m, ms_span_of_text("e")), .ty = MIR_STR};
  cases[0] = (MirCaseDef){.name = mir_name(&m, ms_span_of_text("ok")), .fields = f0, .nfields = 1};
  cases[1] = (MirCaseDef){.name = mir_name(&m, ms_span_of_text("err")), .fields = f1, .nfields = 1};
  m.alts.ptr[alt_id].cases = cases;
  m.alts.ptr[alt_id].ncases = 2;
  const MirTy res_ty = mir_ty_alt(&m, alt_id);
  const MirParam params[1] = {{res_ty, MM_MOVE}};

  /* Case 1: drop in single-edge ok/err branches -> specialized to MOP_Release(MI_ALTMASK). */
  MirBuilder b1;
  MirValue v1;
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("alt_drop_split")), params, 1, MIR_INT);
  mir_b_params(&b1, &v1, 1);
  const MirValue tag1 = mir_b_alt_tag(&b1, v1);
  const MirValue is_ok1 = mir_b_icmp(&b1, MCC_EQ, tag1, mir_b_iconst(&b1, 0));
  const MirBlock ok1 = mir_b_new_block(&b1), err1 = mir_b_new_block(&b1);
  mir_b_cond(&b1, is_ok1, ok1, err1);
  mir_b_switch_to(&b1, ok1);
  const MirValue out1 = mir_b_alt_get(&b1, v1, alt_id, 0, 0, MIR_INT);
  mir_b_drop(&b1, v1);
  mir_b_ret(&b1, out1);
  mir_b_switch_to(&b1, err1);
  mir_b_drop(&b1, v1);
  mir_b_ret(&b1, mir_b_iconst(&b1, -1));
  uint32_t id1 = MIR_NONE;
  CHECK(mir_b_finish(&b1, &id1));
  CHECK(verifies(&m));

  /* Case 2: drop in merged join block -> must stay MOP_Drop. */
  MirBuilder b2;
  MirValue v2;
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("alt_drop_join")), params, 1, MIR_INT);
  mir_b_params(&b2, &v2, 1);
  const MirValue tag2 = mir_b_alt_tag(&b2, v2);
  const MirValue is_ok2 = mir_b_icmp(&b2, MCC_EQ, tag2, mir_b_iconst(&b2, 0));
  const MirBlock ok2 = mir_b_new_block(&b2), err2 = mir_b_new_block(&b2), join2 = mir_b_new_block(&b2);
  const MirValue jp = mir_b_add_block_param(&b2, join2, MIR_INT, MM_BORROW);
  mir_b_cond(&b2, is_ok2, ok2, err2);
  mir_b_switch_to(&b2, ok2);
  const MirValue okv = mir_b_alt_get(&b2, v2, alt_id, 0, 0, MIR_INT);
  mir_b_br(&b2, join2, &okv, 1);
  mir_b_switch_to(&b2, err2);
  const MirValue ev = mir_b_iconst(&b2, -1);
  mir_b_br(&b2, join2, &ev, 1);
  mir_b_switch_to(&b2, join2);
  mir_b_drop(&b2, v2);
  mir_b_ret(&b2, jp);
  uint32_t id2 = MIR_NONE;
  CHECK(mir_b_finish(&b2, &id2));
  CHECK(verifies(&m));

  CHECK(opt_known_alt_drops_func(&m, &m.funcs.ptr[id1]));
  (void)opt_known_alt_drops_func(&m, &m.funcs.ptr[id2]);
  CHECK(verifies(&m));
  CHECK(!has_op(&m.funcs.ptr[id1], MOP_Drop));
  CHECK(has_op(&m.funcs.ptr[id1], MOP_Release));
  CHECK(has_op(&m.funcs.ptr[id2], MOP_Drop));
  mir_module_free(&m);
}

/* opt_lastuse_func must neither drop a leaf-inlined constructor on its unwind branch nor hoist a drop
 * across a mixed-ownership merge block (where one predecessor already dropped the value). */
static void test_lastuse_leafinline_unwind_and_mixed_merge(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t tid = mir_add_type(&m, mir_name(&m, ms_span_of_text("BoxStr")));
  MirField *tf = MS_ARENA_NEW_ARRAY(&m.arena, MirField, 1);
  tf[0] = (MirField){.name = mir_name(&m, ms_span_of_text("s")), .ty = MIR_STR};
  m.type_defs.ptr[tid].fields = tf;
  m.type_defs.ptr[tid].nfields = 1;
  const MirTy box_ty = mir_ty_type(&m, tid);
  const uint32_t unw_ext =
      mir_extern_get(&m, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  const MirTy rep_p[1] = {MIR_STR};
  const uint32_t make_str = mir_extern_get(&m, ms_span_of_text("msrt_string_clone"), rep_p, 1, MIR_STR, true, MR_NONE);
  const MirTy upd_p[2] = {MIR_PTR, box_ty};
  const uint32_t upd_ext = mir_extern_get(&m, ms_span_of_text("use_slot_and_box"), upd_p, 2, MIR_VOID, false, MR_NONE);
  const MirTy use_p[1] = {MIR_STR};
  const uint32_t use_ext = mir_extern_get(&m, ms_span_of_text("use_str"), use_p, 1, MIR_VOID, false, MR_NONE);

  /* Case 1: MOP_TypeNew before msrt_unwinding() whose unwind branch merges with a post-drop unwind block
   * that loads a slot passed alongside the BoxStr to a call (putting the slot in BoxStr's lu_family). */
  MirBuilder b;
  const MirParam ps[1] = {{MIR_STR, MM_BORROW}};
  MirValue pv[1];
  mir_b_init(&b, &m, mir_name(&m, ms_span_of_text("lu_leafinline_unw")), ps, 1, MIR_VOID);
  mir_b_params(&b, pv, 1);
  const MirValue slot = mir_b_slot(&b, MIR_STR);
  mir_b_store(&b, slot, pv[0]);
  const MirValue s = mir_b_call_rt(&b, make_str, &pv[0], 1);
  const MirValue box = mir_b_emit(&b, MOP_TypeNew, &s, 1, mir_imm_type(tid), box_ty);
  const MirValue u0 = mir_b_call_rt(&b, unw_ext, NULL, 0);
  const MirBlock b_unw0 = mir_b_new_block(&b), b_ok0 = mir_b_new_block(&b);
  const MirBlock b_unw1 = mir_b_new_block(&b), b_ok1 = mir_b_new_block(&b);
  const MirBlock b_shared = mir_b_new_block(&b);
  mir_b_cond(&b, u0, b_unw0, b_ok0);

  mir_b_switch_to(&b, b_unw0);
  mir_b_jmp(&b, b_shared);

  mir_b_switch_to(&b, b_ok0);
  const MirValue uargs[2] = {slot, box};
  (void)mir_b_call_rt(&b, upd_ext, uargs, 2);
  const MirValue u1 = mir_b_call_rt(&b, unw_ext, NULL, 0);
  mir_b_cond(&b, u1, b_unw1, b_ok1);

  mir_b_switch_to(&b, b_unw1);
  mir_b_drop(&b, box);
  mir_b_jmp(&b, b_shared);

  mir_b_switch_to(&b, b_shared);
  const MirValue lv = mir_b_load(&b, slot, MIR_STR);
  (void)mir_b_call_rt(&b, use_ext, &lv, 1);
  mir_b_ret(&b, MIR_NONE);

  mir_b_switch_to(&b, b_ok1);
  mir_b_drop(&b, box);
  mir_b_ret(&b, MIR_NONE);

  uint32_t id = MIR_NONE;
  CHECK(mir_b_finish(&b, &id));
  CHECK(verifies(&m));

  (void)opt_lastuse_func(&m, &m.funcs.ptr[id]);
  CHECK(verifies(&m));
  const MirFunc *fn = &m.funcs.ptr[id];
  /* Neither b_unw0 nor b_shared may contain a drop of `box` (would drop unowned value or double-free). */
  for (uint32_t ii = 0; ii < fn->blocks.ptr[b_unw0].insts.len; ii++) {
    const MirInst *in = &fn->blocks.ptr[b_unw0].insts.ptr[ii];
    CHECK(!(in->op == MOP_Drop && in->args[0] == box));
  }
  for (uint32_t ii = 0; ii < fn->blocks.ptr[b_shared].insts.len; ii++) {
    const MirInst *in = &fn->blocks.ptr[b_shared].insts.ptr[ii];
    CHECK(!(in->op == MOP_Drop && in->args[0] == box));
  }
  mir_module_free(&m);
}

/* opt_bytetake must not rewrite MR_TAKES_DYING when an earlier non-fresh scalar call also takes a MIR_PTR slot. */
static void test_bytetake_ptr_call_capture(void) {
  MirModule m;
  mir_module_init(&m);
  const MirTy p_stash[2] = {MIR_PTR, MIR_STR};
  const uint32_t stash = mir_extern_get(&m, ms_span_of_text("stash_view_bool"), p_stash, 2, MIR_BOOL, false, MR_NONE);
  const MirTy p_take[1] = {MIR_STR};
  const uint32_t take = mir_extern_get(&m, ms_span_of_text("msrt_string_upper"), p_take, 1, MIR_STR, true, MR_TAKES_DYING);
  const MirParam ps[1] = {{MIR_STR, MM_MOVE}};
  MirBuilder b;
  MirValue v;
  mir_b_init(&b, &m, mir_name(&m, ms_span_of_text("bt_ptr_cap")), ps, 1, MIR_STR);
  mir_b_params(&b, &v, 1);
  const MirValue slot = mir_b_slot(&b, MIR_STR);
  const MirValue sa[2] = {slot, v};
  (void)mir_b_call_rt(&b, stash, sa, 2);
  const MirValue out = mir_b_call_rt(&b, take, &v, 1);
  mir_b_drop(&b, v);
  mir_b_ret(&b, out);
  uint32_t id = MIR_NONE;
  CHECK(mir_b_finish(&b, &id));
  CHECK(verifies(&m));

  (void)opt_bytetake(&m);
  CHECK(verifies(&m));
  CHECK(has_ext_role(&m, &m.funcs.ptr[id], MR_TAKES_DYING));
  CHECK(has_op(&m.funcs.ptr[id], MOP_Drop));
  mir_module_free(&m);
}

/* cpe_alias_stable must keep clone(a) when stashed into a slot via a call and must validate chained clones against surviving roots. */
static void test_alias_stable_slot_and_chained_clones(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t use = extern_use_str(&m);
  const MirTy p_stash[2] = {MIR_PTR, MIR_STR};
  const uint32_t stash = mir_extern_get(&m, ms_span_of_text("stash_view_void"), p_stash, 2, MIR_VOID, false, MR_NONE);

  /* Case A: v = clone(a); stash(slot, v); drop(a); use(load(slot)); drop(v) */
  const MirParam p1[1] = {{MIR_STR, MM_MOVE}};
  MirBuilder b1;
  MirValue a1;
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("cpe_slot_stash")), p1, 1, MIR_VOID);
  mir_b_params(&b1, &a1, 1);
  const MirValue slot = mir_b_slot(&b1, MIR_STR);
  const MirValue v1 = mir_b_clone(&b1, a1, MIR_STR);
  const MirValue sa[2] = {slot, v1};
  (void)mir_b_call_rt(&b1, stash, sa, 2);
  (void)mir_b_call_rt(&b1, use, &a1, 1);
  mir_b_drop(&b1, a1);
  const MirValue lv = mir_b_load(&b1, slot, MIR_STR);
  (void)mir_b_call_rt(&b1, use, &lv, 1);
  mir_b_drop(&b1, v1);
  mir_b_ret(&b1, MIR_NONE);
  uint32_t id1 = MIR_NONE;
  CHECK(mir_b_finish(&b1, &id1));

  /* Case B: chained clones c1 = clone(a); c2 = clone(c1); use(a); drop(a); use(c2); drop(c1); drop(c2) */
  MirBuilder b2;
  MirValue a2;
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("cpe_chained")), p1, 1, MIR_VOID);
  mir_b_params(&b2, &a2, 1);
  const MirValue c1 = mir_b_clone(&b2, a2, MIR_STR);
  const MirValue c2 = mir_b_clone(&b2, c1, MIR_STR);
  (void)mir_b_call_rt(&b2, use, &a2, 1);
  mir_b_drop(&b2, a2);
  (void)mir_b_call_rt(&b2, use, &c2, 1);
  mir_b_drop(&b2, c1);
  mir_b_drop(&b2, c2);
  mir_b_ret(&b2, MIR_NONE);
  uint32_t id2 = MIR_NONE;
  CHECK(mir_b_finish(&b2, &id2));
  CHECK(verifies(&m));

  (void)opt_copyelim_func(&m, &m.funcs.ptr[id1]);
  (void)opt_copyelim_func(&m, &m.funcs.ptr[id2]);
  CHECK(verifies(&m));
  CHECK(has_op(&m.funcs.ptr[id1], MOP_Clone));
  CHECK(has_op(&m.funcs.ptr[id2], MOP_Clone));
  mir_module_free(&m);
}

int main(void) {
  test_strfuse_skips_conditional_drop();
  test_strfuse_skips_live_view_alias();
  test_unbox_dead_sources_guards();
  test_alias_stable_tracks_conditional_drop();
  test_safe_optimizations_still_fire();
  test_bytetake_guards();
  test_alias_stable_tracks_derived_borrow();
  test_take_type_fields_guards();
  test_sm_put_takes_guards();
  test_known_alt_drops_specializes_and_guards();
  test_lastuse_leafinline_unwind_and_mixed_merge();
  test_bytetake_ptr_call_capture();
  test_alias_stable_slot_and_chained_clones();
  return failures == 0 ? 0 : 1;
}
