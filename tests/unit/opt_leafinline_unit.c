/* Unit tests for opt_leafinline: what it copies, what it leaves as a call, and the scope a copy gets. */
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

static uint32_t calls_in(const MirModule *m, uint32_t func) {
  uint32_t count = 0;
  const MirFunc *f = &m->funcs.ptr[func];
  for (size_t b = 0; b < f->blocks.len; b++) {
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++) count += f->blocks.ptr[b].insts.ptr[i].op == MOP_Call;
  }
  return count;
}

static const MirParam int_param = {MIR_INT, MM_BORROW};

/* `fn name(x) { return x + 1 }`, written on `line` of file 0; `kind` and a self-loop make it not a leaf. */
static uint32_t add_one(MirModule *m, const char *name, uint32_t line, MirFuncKind kind, bool loops) {
  MirBuilder b;
  MirValue x;
  mir_b_init(&b, m, mir_name(m, ms_span_of_text(name)), &int_param, 1, MIR_INT);
  mir_b_params(&b, &x, 1);
  b.func.loc = (MirLoc){0, line, 1, 0};
  b.func.kind = (uint8_t)kind;
  mir_b_set_loc(&b, (MirLoc){0, line, 5, 0});
  if (loops) {
    const MirBlock again = mir_b_new_block(&b), out = mir_b_new_block(&b);
    mir_b_jmp(&b, again);
    mir_b_switch_to(&b, again);
    mir_b_cond(&b, mir_b_icmp(&b, MCC_LT, x, mir_b_iconst(&b, 0)), again, out);
    mir_b_switch_to(&b, out);
  }
  mir_b_ret(&b, mir_b_binop(&b, MOP_IAdd, x, mir_b_iconst(&b, 1)));
  uint32_t id = MIR_NONE;
  CHECK(mir_b_finish(&b, &id));
  return id;
}

/* `fn twice(x) { return callee(callee(x)) }`, the calls on lines 20 and 21. */
static uint32_t add_caller(MirModule *m, uint32_t callee) {
  MirBuilder b;
  MirValue x;
  mir_b_init(&b, m, mir_name(m, ms_span_of_text("twice")), &int_param, 1, MIR_INT);
  mir_b_params(&b, &x, 1);
  b.func.loc = (MirLoc){0, 19, 1, 0};
  mir_b_set_loc(&b, (MirLoc){0, 20, 5, 0});
  const MirValue first = mir_b_call1(&b, callee, x);
  mir_b_set_loc(&b, (MirLoc){0, 21, 5, 0});
  mir_b_ret(&b, mir_b_call1(&b, callee, first));
  uint32_t id = MIR_NONE;
  CHECK(mir_b_finish(&b, &id));
  return id;
}

static void test_copies_a_leaf_with_its_scope(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t leaf = add_one(&m, "leaf", 3, MFK_NORMAL, false), caller = add_caller(&m, leaf);
  CHECK(verifies(&m));
  CHECK(!opt_leafinline(&m)); /* a back end that inlines keeps the calls */
  CHECK(calls_in(&m, caller) == 2);
  m.inline_leaves = true;
  CHECK(opt_leafinline(&m));
  CHECK(verifies(&m));
  CHECK(calls_in(&m, caller) == 0);
  const MirFunc *f = &m.funcs.ptr[caller];
  CHECK(f->scopes.len == 2);
  if (f->scopes.len == 2) {
    CHECK(f->scopes.ptr[0].parent == 0 && f->scopes.ptr[0].call_line == 20);
    CHECK(f->scopes.ptr[1].parent == 0 && f->scopes.ptr[1].call_line == 21);
    CHECK(f->scopes.ptr[0].name == m.funcs.ptr[leaf].name);
  }
  /* Every copied instruction keeps the callee's line and names its copy's scope. */
  uint32_t copied = 0;
  for (size_t b = 0; b < f->blocks.len; b++) {
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirLoc loc = f->blocks.ptr[b].insts.ptr[i].loc;
      if (loc.scope == 0) continue;
      CHECK(loc.line == 3 && loc.scope <= 2);
      copied++;
    }
  }
  CHECK(copied == 4); /* `iconst` and `iadd`, twice */
  mir_module_free(&m);
}

static void test_leaves_other_bodies_as_calls(void) {
  static const struct { const char *name; MirFuncKind kind; bool loops; } cases[] = {
      {"closure", MFK_CLOSURE, false}, {"looping", MFK_NORMAL, true}};
  for (size_t at = 0; at < sizeof cases / sizeof cases[0]; at++) {
    MirModule m;
    mir_module_init(&m);
    m.inline_leaves = true;
    const uint32_t callee = add_one(&m, cases[at].name, 3, cases[at].kind, cases[at].loops), caller = add_caller(&m, callee);
    CHECK(!opt_leafinline(&m));
    CHECK(calls_in(&m, caller) == 2);
    mir_module_free(&m);
  }
  /* A function that calls is not a leaf, but the leaf it calls is copied into it. */
  MirModule m;
  mir_module_init(&m);
  m.inline_leaves = true;
  const uint32_t leaf = add_one(&m, "leaf", 3, MFK_NORMAL, false), mid = add_caller(&m, leaf), top = add_caller(&m, mid);
  CHECK(opt_leafinline(&m));
  CHECK(verifies(&m));
  CHECK(calls_in(&m, mid) == 0 && calls_in(&m, top) == 2);
  mir_module_free(&m);
}

/* A compiler-made adapter (no source file) that calls only leaves is copied too, and adds no frame of its own: the
 * leaf's frames are called from the line of the call to the adapter. */
static void test_copies_an_adapter_around_a_leaf(void) {
  MirModule m;
  mir_module_init(&m);
  m.inline_leaves = true;
  const uint32_t leaf = add_one(&m, "leaf", 3, MFK_NORMAL, false), adapter = add_caller(&m, leaf);
  m.funcs.ptr[adapter].loc.file = MIR_NONE;
  const uint32_t top = add_caller(&m, adapter);
  CHECK(opt_leafinline(&m));
  CHECK(verifies(&m));
  CHECK(calls_in(&m, adapter) == 0 && calls_in(&m, top) == 0);
  const MirFunc *f = &m.funcs.ptr[top];
  CHECK(f->scopes.len == 4);
  for (size_t k = 0; k < f->scopes.len; k++) {
    CHECK(f->scopes.ptr[k].name == m.funcs.ptr[leaf].name && f->scopes.ptr[k].parent == 0);
    CHECK(f->scopes.ptr[k].call_line == (k < 2 ? 20u : 21u));
  }
  mir_module_free(&m);
}

static void test_strips_non_parking_shields(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t quiet = add_one(&m, "quiet_close", 3, MFK_NORMAL, false);
  const uint32_t sh_in = mir_extern_get(&m, ms_span_of_text("msrt_shield_enter"), NULL, 0, MIR_VOID, false, MR_SHIELD_ENTER);
  const uint32_t sh_out = mir_extern_get(&m, ms_span_of_text("msrt_shield_exit"), NULL, 0, MIR_VOID, false, MR_SHIELD_EXIT);
  const uint32_t unw = mir_extern_get(&m, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  const uint32_t park_ext = mir_extern_get(&m, ms_span_of_text("msrt_park"), NULL, 0, MIR_VOID, false, MR_NONE);
  /* Parking closer: calls a non-leaf extern, so its shield must survive. */
  MirBuilder pb;
  MirValue px;
  mir_b_init(&pb, &m, mir_name(&m, ms_span_of_text("park_close")), &int_param, 1, MIR_INT);
  mir_b_params(&pb, &px, 1);
  (void)mir_b_call_rt(&pb, park_ext, NULL, 0);
  mir_b_ret(&pb, px);
  uint32_t parking = MIR_NONE;
  CHECK(mir_b_finish(&pb, &parking));
  /* Caller 1: shields around non-parking closer -> stripped, unwinding folded. */
  MirBuilder b1;
  MirValue x1;
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("call_quiet")), &int_param, 1, MIR_BOOL);
  mir_b_params(&b1, &x1, 1);
  (void)mir_b_call_rt(&b1, sh_in, NULL, 0);
  (void)mir_b_call1(&b1, quiet, x1);
  (void)mir_b_call_rt(&b1, sh_out, NULL, 0);
  const MirValue u1 = mir_b_call_rt(&b1, unw, NULL, 0);
  mir_b_ret(&b1, u1);
  uint32_t c1 = MIR_NONE;
  CHECK(mir_b_finish(&b1, &c1));
  /* Caller 2: shields around parking closer -> kept. */
  MirBuilder b2;
  MirValue x2;
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("call_park")), &int_param, 1, MIR_BOOL);
  mir_b_params(&b2, &x2, 1);
  (void)mir_b_call_rt(&b2, sh_in, NULL, 0);
  (void)mir_b_call1(&b2, parking, x2);
  (void)mir_b_call_rt(&b2, sh_out, NULL, 0);
  const MirValue u2 = mir_b_call_rt(&b2, unw, NULL, 0);
  mir_b_ret(&b2, u2);
  uint32_t c2 = MIR_NONE;
  CHECK(mir_b_finish(&b2, &c2));
  CHECK(verifies(&m));
  CHECK(opt_unwind_sites(&m));
  CHECK(verifies(&m));
  CHECK(calls_in(&m, c1) == 1); /* only quiet_close remains; enter, exit, unwinding removed/folded */
  CHECK(calls_in(&m, c2) == 4); /* enter, park_close, exit, unwinding all remain */
  mir_module_free(&m);
}

static void test_specializes_closure_call(void) {
  MirModule m;
  mir_module_init(&m);
  const MirTy farg = MIR_INT;
  const MirTy fn_ty = mir_ty_fn(&m, &farg, 1, MIR_INT, 0, false);
  const MirParam cl_params[2] = {{MIR_PTR, MM_BORROW}, {MIR_INT, MM_BORROW}};
  MirBuilder cb;
  MirValue cps[2];
  mir_b_init(&cb, &m, mir_name(&m, ms_span_of_text("cl_body")), cl_params, 2, MIR_INT);
  cb.func.kind = MFK_CLOSURE;
  mir_b_params(&cb, cps, 2);
  mir_b_ret(&cb, mir_b_binop(&cb, MOP_IAdd, cps[1], mir_b_iconst(&cb, 7)));
  uint32_t cl_id = MIR_NONE;
  CHECK(mir_b_finish(&cb, &cl_id));
  /* Higher-order function: fn apply(f fn(Int) Int, x Int) Int { return f(x) } */
  const MirParam ap_params[2] = {{fn_ty, MM_BORROW}, {MIR_INT, MM_BORROW}};
  MirBuilder ab;
  MirValue aps[2];
  mir_b_init(&ab, &m, mir_name(&m, ms_span_of_text("apply")), ap_params, 2, MIR_INT);
  mir_b_params(&ab, aps, 2);
  const MirValue iargs[2] = {aps[0], aps[1]};
  mir_b_ret(&ab, mir_b_emit(&ab, MOP_Call, iargs, 2, mir_imm_none(), MIR_INT));
  uint32_t apply_id = MIR_NONE;
  CHECK(mir_b_finish(&ab, &apply_id));
  /* Caller: constructs closure and calls apply(cl, x). */
  MirBuilder mb;
  MirValue mx;
  mir_b_init(&mb, &m, mir_name(&m, ms_span_of_text("caller")), &int_param, 1, MIR_INT);
  mir_b_params(&mb, &mx, 1);
  const MirValue cl = mir_b_emit(&mb, MOP_ClosureNew, NULL, 0, mir_imm_func(cl_id), fn_ty);
  const MirValue res = mir_b_call2(&mb, apply_id, cl, mx);
  mir_b_drop(&mb, cl);
  mir_b_ret(&mb, res);
  uint32_t caller_id = MIR_NONE;
  CHECK(mir_b_finish(&mb, &caller_id));
  CHECK(verifies(&m));
  CHECK(opt_closure_spec(&m));
  CHECK(verifies(&m));
  CHECK(m.funcs.ptr[cl_id].inline_hint == MINL_ALWAYS);
  /* Caller now calls a specialized clone of apply whose call instruction is direct to cl_id. */
  uint32_t spec_id = MIR_NONE;
  const MirBlockData *mb0 = &m.funcs.ptr[caller_id].blocks.ptr[0];
  for (size_t i = 0; i < mb0->insts.len; i++) {
    if (mir_call_fn(&mb0->insts.ptr[i])) spec_id = mb0->insts.ptr[i].imm.a;
  }
  CHECK(spec_id != MIR_NONE && spec_id != apply_id);
  if (spec_id != MIR_NONE) {
    bool direct_to_cl = false;
    const MirBlockData *sb0 = &m.funcs.ptr[spec_id].blocks.ptr[0];
    for (size_t i = 0; i < sb0->insts.len; i++) {
      if (mir_call_fn(&sb0->insts.ptr[i]) && sb0->insts.ptr[i].imm.a == cl_id) direct_to_cl = true;
    }
    CHECK(direct_to_cl);
  }
  mir_module_free(&m);
}

static bool func_has_op(const MirModule *m, uint32_t fi, MirOp op) {
  const MirFunc *f = &m->funcs.ptr[fi];
  for (size_t b = 0; b < f->blocks.len; b++)
    for (size_t i = 0; i < f->blocks.ptr[b].insts.len; i++)
      if (mir_key(&f->blocks.ptr[b].insts.ptr[i]) == op) return true;
  return false;
}

static void test_folds_safe_checked_div_rem(void) {
  MirModule m;
  mir_module_init(&m);
  const MirParam params[2] = {{MIR_INT, MM_BORROW}, {MIR_UINT64, MM_BORROW}};
  MirBuilder b;
  MirValue ps[2];
  mir_b_init(&b, &m, mir_name(&m, ms_span_of_text("divrem")), params, 2, MIR_INT);
  mir_b_params(&b, ps, 2);
  /* Signed rem by 7: safe, folds to MOP_SRem and FaultSite folds away. */
  const MirValue sr = mir_b_emit2(&b, MOP_SRemChk, ps[0], mir_b_iconst(&b, 7), mir_imm_none(), MIR_INT);
  const MirValue sf1 = mir_b_emit1(&b, MOP_FaultSite, sr, mir_imm_none(), MIR_BOOL);
  /* Unsigned div by 8: power-of-2, folds to MOP_Bin(MB_LSHR) and FaultSite folds away. */
  const MirValue ud = mir_b_emit2(&b, MOP_UDivChk, ps[1], mir_b_emit0(&b, MOP_Const, mir_imm_int(8), MIR_UINT64),
                                  mir_imm_none(), MIR_UINT64);
  const MirValue sf2 = mir_b_emit1(&b, MOP_FaultSite, ud, mir_imm_none(), MIR_BOOL);
  const MirValue bad = mir_b_binop(&b, MOP_Or, sf1, sf2);
  const MirValue ud_i = mir_b_emit1(&b, MOP_Conv, ud, mir_imm_none(), MIR_INT);
  mir_b_ret(&b, mir_b_select(&b, bad, mir_b_iconst(&b, -1), mir_b_binop(&b, MOP_IAdd, sr, ud_i)));
  uint32_t fi = MIR_NONE;
  CHECK(mir_b_finish(&b, &fi));
  CHECK(verifies(&m));
  CHECK(opt_simplify_func(&m, &m.funcs.ptr[fi]));
  CHECK(verifies(&m));
  CHECK(!func_has_op(&m, fi, MOP_SRemChk));
  CHECK(!func_has_op(&m, fi, MOP_UDivChk));
  CHECK(!func_has_op(&m, fi, MOP_FaultSite));
  CHECK(func_has_op(&m, fi, MOP_SRem));
  bool shifted = false;
  const MirBlockData *block = &m.funcs.ptr[fi].blocks.ptr[0];
  for (size_t i = 0; i < block->insts.len; i++) {
    const MirInst *in = &block->insts.ptr[i];
    if (in->res == ud && in->op == MOP_Bin && in->imm.a == MB_LSHR) shifted = true;
  }
  CHECK(shifted);
  mir_module_free(&m);
}

static void test_elides_clone_from_immutable_local(void) {
  MirModule m;
  mir_module_init(&m);
  const uint32_t box_id = mir_add_type(&m, mir_name(&m, ms_span_of_text("Box")));
  MirField *fields = MS_ARENA_NEW_ARRAY(&m.arena, MirField, 1);
  fields[0] = (MirField){.name = mir_name(&m, ms_span_of_text("s")), .ty = MIR_STR};
  m.type_defs.ptr[box_id].fields = fields;
  m.type_defs.ptr[box_id].nfields = 1;
  const MirTy box_ty = mir_ty_type(&m, box_id);
  MirParam str_param = {MIR_STR, MM_BORROW};
  const uint32_t use_ext = mir_add_extern(&m, &(const MirExtern){.name = mir_name(&m, ms_span_of_text("use_str")),
                                                                 .params = &str_param, .nparams = 1, .ret = MIR_INT});
  /* Safe case: local `box` is dropped AFTER `c` is used and dropped. */
  MirBuilder b1;
  MirValue s1;
  mir_b_init(&b1, &m, mir_name(&m, ms_span_of_text("safe_local")), &str_param, 1, MIR_INT);
  mir_b_params(&b1, &s1, 1);
  const MirValue sc1 = mir_b_clone(&b1, s1, MIR_STR);
  const MirValue box1 = mir_b_emit(&b1, MOP_TypeNew, &sc1, 1, mir_imm_type(box_id), box_ty);
  const MirValue f1 = mir_b_type_get(&b1, box1, box_id, 0, MIR_STR);
  const MirValue c1 = mir_b_clone(&b1, f1, MIR_STR);
  const MirValue r1 = mir_b_call_rt(&b1, use_ext, &c1, 1);
  mir_b_drop(&b1, c1);
  mir_b_drop(&b1, box1);
  mir_b_ret(&b1, r1);
  uint32_t fi1 = MIR_NONE;
  CHECK(mir_b_finish(&b1, &fi1));
  /* Unsafe case: local `box` is dropped BEFORE `c` is used -> clone must stay! */
  MirBuilder b2;
  MirValue s2;
  mir_b_init(&b2, &m, mir_name(&m, ms_span_of_text("unsafe_local")), &str_param, 1, MIR_INT);
  mir_b_params(&b2, &s2, 1);
  const MirValue sc2 = mir_b_clone(&b2, s2, MIR_STR);
  const MirValue box2 = mir_b_emit(&b2, MOP_TypeNew, &sc2, 1, mir_imm_type(box_id), box_ty);
  const MirValue f2 = mir_b_type_get(&b2, box2, box_id, 0, MIR_STR);
  const MirValue c2 = mir_b_clone(&b2, f2, MIR_STR);
  mir_b_drop(&b2, box2);
  const MirValue r2 = mir_b_call_rt(&b2, use_ext, &c2, 1);
  mir_b_drop(&b2, c2);
  mir_b_ret(&b2, r2);
  uint32_t fi2 = MIR_NONE;
  CHECK(mir_b_finish(&b2, &fi2));
  CHECK(verifies(&m));
  CHECK(opt_copyelim_func(&m, &m.funcs.ptr[fi1]));
  (void)opt_copyelim_func(&m, &m.funcs.ptr[fi2]);
  CHECK(verifies(&m));
  /* fi1 should have only 1 MOP_Clone (sc1); fi2 must keep both (sc2 and c2). */
  uint32_t clones1 = 0, clones2 = 0;
  for (size_t i = 0; i < m.funcs.ptr[fi1].blocks.ptr[0].insts.len; i++)
    clones1 += m.funcs.ptr[fi1].blocks.ptr[0].insts.ptr[i].op == MOP_Clone;
  for (size_t i = 0; i < m.funcs.ptr[fi2].blocks.ptr[0].insts.len; i++)
    clones2 += m.funcs.ptr[fi2].blocks.ptr[0].insts.ptr[i].op == MOP_Clone;
  CHECK(clones1 == 1);
  CHECK(clones2 == 2);
  mir_module_free(&m);
}

static void test_inlines_void_call_with_mir_none_res(void) {
  MirModule m;
  mir_module_init(&m);
  m.inline_leaves = true;
  MirBuilder lb;
  mir_b_init(&lb, &m, mir_name(&m, ms_span_of_text("noop")), NULL, 0, MIR_VOID);
  mir_b_ret(&lb, MIR_NONE);
  uint32_t leaf = MIR_NONE;
  CHECK(mir_b_finish(&lb, &leaf));

  MirBuilder cb;
  mir_b_init(&cb, &m, mir_name(&m, ms_span_of_text("caller_none")), NULL, 0, MIR_VOID);
  (void)mir_b_emit(&cb, MOP_Call, NULL, 0, mir_imm_func(leaf), MIR_NONE);
  mir_b_ret(&cb, MIR_NONE);
  uint32_t caller = MIR_NONE;
  CHECK(mir_b_finish(&cb, &caller));

  CHECK(opt_leafinline(&m));
  CHECK(verifies(&m));
  CHECK(calls_in(&m, caller) == 0);
  mir_module_free(&m);
}

int main(void) {
  test_copies_a_leaf_with_its_scope();
  test_leaves_other_bodies_as_calls();
  test_copies_an_adapter_around_a_leaf();
  test_strips_non_parking_shields();
  test_specializes_closure_call();
  test_folds_safe_checked_div_rem();
  test_elides_clone_from_immutable_local();
  test_inlines_void_call_with_mir_none_res();
  return failures == 0 ? 0 : 1;
}
