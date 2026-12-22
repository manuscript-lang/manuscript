/* Unit tests for parking analysis and shield preservation across MOP_Drop and masked MOP_Release. */
#include <stdio.h>

#include "base/arena.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/opt/opt.h"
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
  if (!ok && errs.errors.len > 0) {
    MsStrBuild msg = ms_strbuild_new();
    mir_verify_error_text(&errs.errors.ptr[0], &msg);
    const MsSpan ms = ms_strbuild_span(&msg);
    (void)fprintf(stderr, "mir_verify failed: %.*s\n", (int)ms.len, (const char *)ms.ptr);
    ms_strbuild_free(&msg);
  }
  mir_verify_errors_free(&errs);
  return ok;
}

static uint32_t add_handle_type(MirModule *m, const char *name, bool parks, uint32_t *drop_fn_out) {
  const uint32_t tid = mir_add_type(m, mir_name(m, ms_span_of_text(name)));
  MirField *fields = MS_ARENA_NEW_ARRAY(&m->arena, MirField, 1);
  fields[0] = (MirField){.name = mir_name(m, ms_span_of_text("raw")), .ty = MIR_INT};
  m->type_defs.ptr[tid].fields = fields;
  m->type_defs.ptr[tid].nfields = 1;
  const MirTy ty = mir_ty_type(m, tid);

  const uint32_t ext = mir_extern_get(m, ms_span_of_text(parks ? "rt_park_close" : "rt_leaf_free"), NULL, 0, MIR_VOID,
                                      !parks, MR_NONE);
  const MirParam param = {ty, MM_MOVE};
  MirBuilder b;
  MirValue self;
  mir_b_init(&b, m, mir_name(m, ms_span_of_text(parks ? "ParkingHandle.drop" : "LeafHandle.drop")), &param, 1,
             MIR_VOID);
  mir_b_params(&b, &self, 1);
  (void)mir_b_call_rt(&b, ext, NULL, 0);
  mir_b_type_release(&b, self, tid, 0);
  mir_b_ret(&b, MIR_NONE);
  uint32_t df = MIR_NONE;
  CHECK(mir_b_finish(&b, &df));
  m->type_defs.ptr[tid].drop_fn1 = df + 1;
  if (drop_fn_out != NULL) *drop_fn_out = df;
  return tid;
}

static uint32_t count_shields(const MirModule *m, uint32_t func_id) {
  const MirFunc *f = &m->funcs.ptr[func_id];
  uint32_t count = 0;
  for (size_t b = 0; b < f->blocks.len; b++) {
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *in = &f->blocks.ptr[b].insts.ptr[i];
      if (!mir_call_ext(in) || in->imm.a >= m->externs.len) continue;
      const uint8_t role = m->externs.ptr[in->imm.a].role;
      if (role == MR_SHIELD_ENTER || role == MR_SHIELD_EXIT) count++;
    }
  }
  return count;
}

static uint32_t add_shielded_drop(MirModule *m, const char *name, MirTy ty, uint32_t enter_ext, uint32_t exit_ext) {
  const MirParam param = {ty, MM_MOVE};
  MirBuilder b;
  MirValue v;
  mir_b_init(&b, m, mir_name(m, ms_span_of_text(name)), &param, 1, MIR_VOID);
  b.func.linkage = ML_EXPORT;
  mir_b_params(&b, &v, 1);
  (void)mir_b_call_rt(&b, enter_ext, NULL, 0);
  mir_b_drop(&b, v);
  (void)mir_b_call_rt(&b, exit_ext, NULL, 0);
  mir_b_ret(&b, MIR_NONE);
  uint32_t id = MIR_NONE;
  CHECK(mir_b_finish(&b, &id));
  return id;
}

static void test_drop_parking_preserves_shields(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t park_tid = add_handle_type(&m, "ParkingHandle", true, NULL);
  const uint32_t leaf_tid = add_handle_type(&m, "LeafHandle", false, NULL);
  const MirTy park_ty = mir_ty_type(&m, park_tid);
  const MirTy leaf_ty = mir_ty_type(&m, leaf_tid);

  const uint32_t wrap_tid = mir_add_type(&m, mir_name(&m, ms_span_of_text("ParkingWrapper")));
  MirField *wfields = MS_ARENA_NEW_ARRAY(&m.arena, MirField, 1);
  wfields[0] = (MirField){.name = mir_name(&m, ms_span_of_text("inner")), .ty = park_ty};
  m.type_defs.ptr[wrap_tid].fields = wfields;
  m.type_defs.ptr[wrap_tid].nfields = 1;
  const MirTy wrap_ty = mir_ty_type(&m, wrap_tid);

  const uint32_t enter_ext =
      mir_extern_get(&m, ms_span_of_text("msrt_shield_enter"), NULL, 0, MIR_VOID, true, MR_SHIELD_ENTER);
  const uint32_t exit_ext =
      mir_extern_get(&m, ms_span_of_text("msrt_shield_exit"), NULL, 0, MIR_VOID, true, MR_SHIELD_EXIT);

  const uint32_t drop_park = add_shielded_drop(&m, "drop_park", park_ty, enter_ext, exit_ext);
  const uint32_t drop_wrap = add_shielded_drop(&m, "drop_wrap", wrap_ty, enter_ext, exit_ext);
  const uint32_t drop_leaf = add_shielded_drop(&m, "drop_leaf", leaf_ty, enter_ext, exit_ext);
  CHECK(verifies(&m));

  MsArena arena = ms_arena_new();
  const bool *parks = mir_parking_funcs(&arena, &m);
  CHECK(parks[drop_park]);
  CHECK(parks[drop_wrap]);
  CHECK(!parks[drop_leaf]);
  ms_arena_free(&arena);

  /* Local shield simplification must not drop shields around any MOP_Drop. */
  (void)opt_simplify_func(&m, &m.funcs.ptr[drop_park]);
  (void)opt_simplify_func(&m, &m.funcs.ptr[drop_wrap]);
  CHECK(count_shields(&m, drop_park) == 2);
  CHECK(count_shields(&m, drop_wrap) == 2);

  /* Full optimization keeps shields around parking drops and strips them around non-parking drops. */
  MsStrBuild err = ms_strbuild_new();
  CHECK(mir_optimize(&m, true, &err));
  CHECK(count_shields(&m, drop_park) == 2);
  CHECK(count_shields(&m, drop_wrap) == 2);
  CHECK(count_shields(&m, drop_leaf) == 0);
  ms_strbuild_free(&err);
  mir_module_free(&m);
}

static void test_typemask_release_respects_skip_mask(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t park_tid = add_handle_type(&m, "ParkingHandle", true, NULL);
  const uint32_t leaf_tid = add_handle_type(&m, "LeafHandle", false, NULL);
  const MirTy park_ty = mir_ty_type(&m, park_tid);
  const MirTy leaf_ty = mir_ty_type(&m, leaf_tid);

  const uint32_t outer_tid = mir_add_type(&m, mir_name(&m, ms_span_of_text("Outer")));
  MirField *ofields = MS_ARENA_NEW_ARRAY(&m.arena, MirField, 2);
  ofields[0] = (MirField){.name = mir_name(&m, ms_span_of_text("park")), .ty = park_ty};
  ofields[1] = (MirField){.name = mir_name(&m, ms_span_of_text("leaf")), .ty = leaf_ty};
  m.type_defs.ptr[outer_tid].fields = ofields;
  m.type_defs.ptr[outer_tid].nfields = 2;
  const MirTy outer_ty = mir_ty_type(&m, outer_tid);

  /* Outer.drop calls no parking extern directly, only MI_TYPEMASK releasing its fields (including park). */
  const MirParam param = {outer_ty, MM_MOVE};
  MirBuilder b;
  MirValue self;
  mir_b_init(&b, &m, mir_name(&m, ms_span_of_text("Outer.drop")), &param, 1, MIR_VOID);
  mir_b_params(&b, &self, 1);
  mir_b_type_release(&b, self, outer_tid, 0);
  mir_b_ret(&b, MIR_NONE);
  uint32_t outer_drop = MIR_NONE;
  CHECK(mir_b_finish(&b, &outer_drop));
  m.type_defs.ptr[outer_tid].drop_fn1 = outer_drop + 1;

  /* Skipping field 0 (park) leaves only field 1 (leaf), so releasing does not park. */
  MirBuilder b2;
  MirValue v2;
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("release_leaf_only")), &param, 1, MIR_VOID);
  mir_b_params(&b2, &v2, 1);
  mir_b_type_release(&b2, v2, outer_tid, 1u);
  mir_b_ret(&b2, MIR_NONE);
  uint32_t release_leaf = MIR_NONE;
  CHECK(mir_b_finish(&b2, &release_leaf));

  MsArena arena = ms_arena_new();
  const bool *parks = mir_parking_funcs(&arena, &m);
  CHECK(parks[outer_drop]);
  CHECK(!parks[release_leaf]);
  ms_arena_free(&arena);
  mir_module_free(&m);
}

static void test_altmask_release_respects_skip_mask(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t park_tid = add_handle_type(&m, "ParkingHandle", true, NULL);
  const uint32_t leaf_tid = add_handle_type(&m, "LeafHandle", false, NULL);
  const MirTy park_ty = mir_ty_type(&m, park_tid);
  const MirTy leaf_ty = mir_ty_type(&m, leaf_tid);

  const uint32_t alt_id = mir_add_alt(&m, mir_name(&m, ms_span_of_text("Choice")));
  MirCaseDef *cases = MS_ARENA_NEW_ARRAY(&m.arena, MirCaseDef, 1);
  MirField *cfields = MS_ARENA_NEW_ARRAY(&m.arena, MirField, 2);
  cfields[0] = (MirField){.name = mir_name(&m, ms_span_of_text("park")), .ty = park_ty};
  cfields[1] = (MirField){.name = mir_name(&m, ms_span_of_text("leaf")), .ty = leaf_ty};
  cases[0] = (MirCaseDef){.name = mir_name(&m, ms_span_of_text("Both")), .fields = cfields, .nfields = 2};
  m.alts.ptr[alt_id].cases = cases;
  m.alts.ptr[alt_id].ncases = 1;
  const MirTy alt_ty = mir_ty_alt(&m, alt_id);

  const MirParam param = {alt_ty, MM_MOVE};
  MirBuilder b1;
  MirValue v1;
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("alt_release_all")), &param, 1, MIR_VOID);
  mir_b_params(&b1, &v1, 1);
  mir_b_alt_release(&b1, v1, alt_id, 0, 0);
  mir_b_ret(&b1, MIR_NONE);
  uint32_t rel_all = MIR_NONE;
  CHECK(mir_b_finish(&b1, &rel_all));

  MirBuilder b2;
  MirValue v2;
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("alt_release_leaf_only")), &param, 1, MIR_VOID);
  mir_b_params(&b2, &v2, 1);
  mir_b_alt_release(&b2, v2, alt_id, 0, 1u);
  mir_b_ret(&b2, MIR_NONE);
  uint32_t rel_leaf = MIR_NONE;
  CHECK(mir_b_finish(&b2, &rel_leaf));

  MsArena arena = ms_arena_new();
  const bool *parks = mir_parking_funcs(&arena, &m);
  CHECK(parks[rel_all]);
  CHECK(!parks[rel_leaf]);
  ms_arena_free(&arena);
  mir_module_free(&m);
}

static void test_clone_parking_preserves_shields(void) {
  MirModule m;
  mir_module_init(&m);

  const uint32_t park_tid = mir_add_type(&m, mir_name(&m, ms_span_of_text("ParkClone")));
  MirField *pf = MS_ARENA_NEW_ARRAY(&m.arena, MirField, 1);
  pf[0] = (MirField){.name = mir_name(&m, ms_span_of_text("raw")), .ty = MIR_INT};
  m.type_defs.ptr[park_tid].fields = pf;
  m.type_defs.ptr[park_tid].nfields = 1;
  const MirTy park_ty = mir_ty_type(&m, park_tid);
  const uint32_t park_ext = mir_extern_get(&m, ms_span_of_text("rt_clone_park"), NULL, 0, MIR_VOID, false, MR_NONE);
  const MirParam cp = {park_ty, MM_BORROW};
  MirBuilder cb;
  MirValue cv;
  mir_b_init(&cb, &m, mir_name(&m, ms_span_of_text("ParkClone.clone")), &cp, 1, park_ty);
  mir_b_params(&cb, &cv, 1);
  (void)mir_b_call_rt(&cb, park_ext, NULL, 0);
  mir_b_ret(&cb, cv);
  uint32_t clone_fn = MIR_NONE;
  CHECK(mir_b_finish(&cb, &clone_fn));
  m.type_defs.ptr[park_tid].clone_fn1 = clone_fn + 1;

  const uint32_t leaf_tid = mir_add_type(&m, mir_name(&m, ms_span_of_text("LeafClone")));
  MirField *lf = MS_ARENA_NEW_ARRAY(&m.arena, MirField, 1);
  lf[0] = (MirField){.name = mir_name(&m, ms_span_of_text("raw")), .ty = MIR_INT};
  m.type_defs.ptr[leaf_tid].fields = lf;
  m.type_defs.ptr[leaf_tid].nfields = 1;
  const MirTy leaf_ty = mir_ty_type(&m, leaf_tid);

  const uint32_t iid = mir_add_iface(&m, mir_name(&m, ms_span_of_text("AnyIface")));
  const MirTy iface_ty = mir_ty_iface(&m, iid);

  MirBuilder b1;
  MirValue v1;
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("do_clone_park")), &cp, 1, park_ty);
  mir_b_params(&b1, &v1, 1);
  mir_b_ret(&b1, mir_b_clone(&b1, v1, park_ty));
  uint32_t fn_park = MIR_NONE;
  CHECK(mir_b_finish(&b1, &fn_park));

  const MirParam ip = {iface_ty, MM_BORROW};
  MirBuilder b2;
  MirValue v2;
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("do_clone_iface")), &ip, 1, iface_ty);
  mir_b_params(&b2, &v2, 1);
  mir_b_ret(&b2, mir_b_clone(&b2, v2, iface_ty));
  uint32_t fn_iface = MIR_NONE;
  CHECK(mir_b_finish(&b2, &fn_iface));

  const MirParam lp = {leaf_ty, MM_BORROW};
  MirBuilder b3;
  MirValue v3;
  mir_b_init(&b3, &m, mir_name(&m, ms_span_of_text("do_clone_leaf")), &lp, 1, leaf_ty);
  mir_b_params(&b3, &v3, 1);
  mir_b_ret(&b3, mir_b_clone(&b3, v3, leaf_ty));
  uint32_t fn_leaf = MIR_NONE;
  CHECK(mir_b_finish(&b3, &fn_leaf));
  CHECK(verifies(&m));

  MsArena arena = ms_arena_new();
  const bool *parks = mir_parking_funcs(&arena, &m);
  CHECK(parks[fn_park]);
  CHECK(parks[fn_iface]);
  CHECK(!parks[fn_leaf]);
  ms_arena_free(&arena);
  mir_module_free(&m);
}

int main(void) {
  test_drop_parking_preserves_shields();
  test_typemask_release_respects_skip_mask();
  test_altmask_release_respects_skip_mask();
  test_clone_parking_preserves_shields();
  return failures == 0 ? 0 : 1;
}
