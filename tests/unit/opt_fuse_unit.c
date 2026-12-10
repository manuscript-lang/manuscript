/* Unit tests for opt_fuse soundness and robustness (#7039). */
#include <stdio.h>

#include "compiler/mir/mir_pass.h"
#include "compiler/mir/mir_verify.h"
#include "compiler/opt/opt_internal.h"

static int failures = 0;

#define CHECK(cond)                                                                                          \
  do {                                                                                                       \
    if (!(cond)) {                                                                                           \
      (void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);                         \
      failures++;                                                                                            \
    }                                                                                                        \
  } while (0)

static bool verify_mod(const MirModule *m) {
  MirVerifyErrors errs = {0};
  const bool ok = mir_verify_module(m, false, &errs);
  if (!ok) {
    MsStrBuild out = ms_strbuild_new();
    for (size_t i = 0; i < errs.errors.len; i++) {
      mir_verify_error_text(&errs.errors.ptr[i], &out);
      ms_strbuild_append_byte(&out, '\n');
    }
    (void)fprintf(stderr, "verify failed:\n%.*s", (int)out.bytes.len, (const char *)out.bytes.ptr);
    ms_strbuild_free(&out);
  }
  mir_verify_errors_free(&errs);
  return ok;
}

typedef struct TestBuilder {
  MirModule m;
  MirFunc *f;
  MirTy list_ty;
  MirValue zero, one, limit;
  MirValue slot_s;
  MirBlock b_pre, b_hdr, b_site, b_entry, b_rdr, b_body, b_exit, b_ret;
  MirValue v_bi, v_ri, v_racc, v_list, v_len, v_elem, v_next;
} TestBuilder;

static MirBlock add_blk(MirFunc *f) {
  return mir_new_block(f);
}

static MirValue add_param(MirFunc *f, MirBlock b, MirTy ty, MirMode mode) {
  MirValue v = mir_new_value(f, ty);
  mir_block_param_list_push(&f->blocks.ptr[b].params, (MirBlockParam){.value = v, .mode = (uint8_t)mode});
  return v;
}

static MirValue emit(MirModule *m, MirFunc *f, MirBlock b, MirOp op, const MirValue *args, uint32_t nargs,
                     MirImm imm, MirTy ty) {
  return mir_block_emit(m, f, &f->blocks.ptr[b], op, args, nargs, imm, ty, MIR_LOC_NONE);
}

static void set_condbr(MirModule *m, MirFunc *f, MirBlock b, MirValue cond, MirBlock t_blk, const MirValue *t_args,
                       uint32_t t_n, MirBlock f_blk, const MirValue *f_args, uint32_t f_n) {
  MirTerm *t = &f->blocks.ptr[b].term;
  *t = (MirTerm){
      .kind = MT_CONDBR,
      .value = cond,
      .a = {.block = t_blk, .args = mir_args_copy(m, t_args, t_n), .nargs = t_n},
      .b = {.block = f_blk, .args = mir_args_copy(m, f_args, f_n), .nargs = f_n},
  };
}

static void set_br(MirModule *m, MirFunc *f, MirBlock b, MirBlock to, const MirValue *args, uint32_t nargs) {
  opt_term_set_br(&f->blocks.ptr[b].term, (MirTarget){to, mir_args_copy(m, args, nargs), nargs});
}

static void set_ret(MirFunc *f, MirBlock b, MirValue val) {
  f->blocks.ptr[b].term = (MirTerm){.kind = MT_RET, .value = val};
}

static MirImm ty_imm(MirTy ty) {
  return (MirImm){.tag = MI_TY, .a = ty};
}

/* Builds a clean baseline fusible builder+reader function in `tb` for further mutation. */
static void build_base(TestBuilder *tb) {
  *tb = (TestBuilder){0};
  mir_module_init(&tb->m);
  tb->list_ty = mir_ty_list(&tb->m, MIR_INT);
  MirFunc fn = {0};
  const MirParam params[1] = {{.ty = MIR_INT, .mode = MM_BORROW}};
  mir_func_init(&tb->m, &fn, mir_name(&tb->m, ms_span_of_text("test_fn")), params, 1, MIR_INT);
  const uint32_t fi = mir_add_func(&tb->m, &fn);
  tb->f = &tb->m.funcs.ptr[fi];
  tb->limit = tb->f->blocks.ptr[0].params.ptr[0].value;

  tb->b_pre = 0;
  tb->b_hdr = add_blk(tb->f);
  tb->b_site = add_blk(tb->f);
  tb->b_entry = add_blk(tb->f);
  tb->b_rdr = add_blk(tb->f);
  tb->b_body = add_blk(tb->f);
  tb->b_exit = add_blk(tb->f);
  tb->b_ret = tb->b_exit;

  tb->zero = emit(&tb->m, tb->f, 0, MOP_IConst, NULL, 0, mir_imm_int(0), MIR_INT);
  tb->one = emit(&tb->m, tb->f, 0, MOP_IConst, NULL, 0, mir_imm_int(1), MIR_INT);
  tb->slot_s = emit(&tb->m, tb->f, 0, MOP_Slot, NULL, 0, ty_imm(tb->list_ty), MIR_PTR);
  const MirValue l0 = emit(&tb->m, tb->f, 0, MOP_ListNew, &tb->zero, 1, mir_imm_none(), tb->list_ty);
  (void)emit(&tb->m, tb->f, 0, MOP_Put, (MirValue[]){tb->slot_s, l0}, 2, mir_imm_none(), MIR_NONE);
  set_br(&tb->m, tb->f, 0, tb->b_hdr, &tb->zero, 1);

  tb->v_bi = add_param(tb->f, tb->b_hdr, MIR_INT, MM_BORROW);
  const MirValue bcmp = emit(&tb->m, tb->f, tb->b_hdr, MOP_ICmp, (MirValue[]){tb->v_bi, tb->limit}, 2,
                             mir_imm_cc(MCC_LT), MIR_BOOL);
  set_condbr(&tb->m, tb->f, tb->b_hdr, bcmp, tb->b_site, NULL, 0, tb->b_entry, NULL, 0);

  const MirValue t1 = emit(&tb->m, tb->f, tb->b_site, MOP_Take, &tb->slot_s, 1, ty_imm(tb->list_ty), tb->list_ty);
  const MirValue t2 = emit(&tb->m, tb->f, tb->b_site, MOP_ListPush, (MirValue[]){t1, tb->v_bi}, 2,
                           mir_imm_none(), tb->list_ty);
  (void)emit(&tb->m, tb->f, tb->b_site, MOP_Put, (MirValue[]){tb->slot_s, t2}, 2, mir_imm_none(), MIR_NONE);
  const MirValue bnext = emit(&tb->m, tb->f, tb->b_site, MOP_IAdd, (MirValue[]){tb->v_bi, tb->one}, 2,
                              mir_imm_none(), MIR_INT);
  set_br(&tb->m, tb->f, tb->b_site, tb->b_hdr, &bnext, 1);

  tb->v_list = emit(&tb->m, tb->f, tb->b_entry, MOP_Take, &tb->slot_s, 1, ty_imm(tb->list_ty), tb->list_ty);
  tb->v_len = emit(&tb->m, tb->f, tb->b_entry, MOP_Leaf, &tb->v_list, 1, mir_imm_kind(MWD_LEN), MIR_INT);
  set_br(&tb->m, tb->f, tb->b_entry, tb->b_rdr, (MirValue[]){tb->zero, tb->zero}, 2);

  tb->v_ri = add_param(tb->f, tb->b_rdr, MIR_INT, MM_BORROW);
  tb->v_racc = add_param(tb->f, tb->b_rdr, MIR_INT, MM_BORROW);
  const MirValue rcmp = emit(&tb->m, tb->f, tb->b_rdr, MOP_ICmp, (MirValue[]){tb->v_ri, tb->v_len}, 2,
                             mir_imm_cc(MCC_LT), MIR_BOOL);
  set_condbr(&tb->m, tb->f, tb->b_rdr, rcmp, tb->b_body, NULL, 0, tb->b_exit, NULL, 0);

  tb->v_elem = emit(&tb->m, tb->f, tb->b_body, MOP_ListGetU, (MirValue[]){tb->v_list, tb->v_ri}, 2,
                    mir_imm_none(), MIR_INT);
  const MirValue sum = emit(&tb->m, tb->f, tb->b_body, MOP_IAdd, (MirValue[]){tb->v_racc, tb->v_elem}, 2,
                            mir_imm_none(), MIR_INT);
  tb->v_next = emit(&tb->m, tb->f, tb->b_body, MOP_IAdd, (MirValue[]){tb->v_ri, tb->one}, 2,
                    mir_imm_none(), MIR_INT);
  set_br(&tb->m, tb->f, tb->b_body, tb->b_rdr, (MirValue[]){tb->v_next, sum}, 2);

  (void)emit(&tb->m, tb->f, tb->b_exit, MOP_Drop, &tb->v_list, 1, mir_imm_none(), MIR_NONE);
  set_ret(tb->f, tb->b_exit, tb->v_racc);
}

static void test_valid_baseline_and_relaxed(void) {
  TestBuilder tb;
  build_base(&tb);
  CHECK(verify_mod(&tb.m));
  CHECK(opt_fuse(&tb.m));
  CHECK(verify_mod(&tb.m));
  mir_module_free(&tb.m);

  /* Non-adjacent take/push/put with pure ops in between. */
  build_base(&tb);
  const MirValue c2 = emit(&tb.m, tb.f, tb.b_site, MOP_IConst, NULL, 0, mir_imm_int(2), MIR_INT);
  const MirValue mul = emit(&tb.m, tb.f, tb.b_site, MOP_IMul, (MirValue[]){tb.v_bi, c2}, 2,
                            mir_imm_none(), MIR_INT);
  (void)mul;
  /* Move `mul` between take (idx 0) and put (idx 2) by rebuilding site. */
  MirInstList list = {0};
  const MirInst *old = tb.f->blocks.ptr[tb.b_site].insts.ptr;
  mir_inst_list_push(&list, old[0]); /* take */
  mir_inst_list_push(&list, old[4]); /* c2 = iconst 2 */
  mir_inst_list_push(&list, old[5]); /* mul = v_bi * 2 */
  mir_inst_list_push(&list, old[1]); /* list.push */
  mir_inst_list_push(&list, old[2]); /* put */
  mir_inst_list_push(&list, old[3]); /* bnext */
  mir_block_set_insts(&tb.f->blocks.ptr[tb.b_site], &list);
  CHECK(verify_mod(&tb.m));
  CHECK(opt_fuse(&tb.m));
  CHECK(verify_mod(&tb.m));
  mir_module_free(&tb.m);

  /* Conditional preheader `MT_CONDBR` into `b_hdr`. */
  build_base(&tb);
  const MirBlock b_alt = add_blk(tb.f);
  set_ret(tb.f, b_alt, tb.zero);
  const MirValue pos = emit(&tb.m, tb.f, 0, MOP_ICmp, (MirValue[]){tb.limit, tb.zero}, 2,
                            mir_imm_cc(MCC_GT), MIR_BOOL);
  set_condbr(&tb.m, tb.f, 0, pos, tb.b_hdr, &tb.zero, 1, b_alt, NULL, 0);
  CHECK(verify_mod(&tb.m));
  CHECK(opt_fuse(&tb.m));
  CHECK(verify_mod(&tb.m));
  mir_module_free(&tb.m);
}

static void test_rejects_break_and_early_return(void) {
  /* Reader break to fu->exit. */
  TestBuilder tb;
  build_base(&tb);
  const MirBlock b_brk = add_blk(tb.f);
  const MirBlock b_cont = add_blk(tb.f);
  const MirValue cond = emit(&tb.m, tb.f, tb.b_body, MOP_ICmp, (MirValue[]){tb.v_elem, tb.zero}, 2,
                             mir_imm_cc(MCC_EQ), MIR_BOOL);
  tb.f->blocks.ptr[tb.b_body].insts.len -= 0;
  /* Rewire b_body: get, cmp -> b_brk / b_cont; b_cont has add+inc -> rdr; b_brk -> b_exit. */
  MirInst get = tb.f->blocks.ptr[tb.b_body].insts.ptr[0];
  MirInst sum = tb.f->blocks.ptr[tb.b_body].insts.ptr[1];
  MirInst inc = tb.f->blocks.ptr[tb.b_body].insts.ptr[2];
  MirInst cmp_inst = tb.f->blocks.ptr[tb.b_body].insts.ptr[3];
  MirInstList bl = {0};
  mir_inst_list_push(&bl, get);
  mir_inst_list_push(&bl, cmp_inst);
  mir_block_set_insts(&tb.f->blocks.ptr[tb.b_body], &bl);
  set_condbr(&tb.m, tb.f, tb.b_body, cond, b_brk, NULL, 0, b_cont, NULL, 0);
  set_br(&tb.m, tb.f, b_brk, tb.b_exit, NULL, 0);
  MirInstList cl = {0};
  mir_inst_list_push(&cl, sum);
  mir_inst_list_push(&cl, inc);
  mir_block_set_insts(&tb.f->blocks.ptr[b_cont], &cl);
  set_br(&tb.m, tb.f, b_cont, tb.b_rdr, (MirValue[]){tb.v_next, sum.res}, 2);
  CHECK(verify_mod(&tb.m));
  CHECK(!opt_fuse(&tb.m));
  mir_module_free(&tb.m);

  /* Reader early non-fault `return`. */
  build_base(&tb);
  const MirBlock b_early = add_blk(tb.f);
  const MirBlock b_cont2 = add_blk(tb.f);
  const MirValue cond2 = emit(&tb.m, tb.f, tb.b_body, MOP_ICmp, (MirValue[]){tb.v_elem, tb.zero}, 2,
                              mir_imm_cc(MCC_EQ), MIR_BOOL);
  get = tb.f->blocks.ptr[tb.b_body].insts.ptr[0];
  sum = tb.f->blocks.ptr[tb.b_body].insts.ptr[1];
  inc = tb.f->blocks.ptr[tb.b_body].insts.ptr[2];
  cmp_inst = tb.f->blocks.ptr[tb.b_body].insts.ptr[3];
  MirInstList bl2 = {0};
  mir_inst_list_push(&bl2, get);
  mir_inst_list_push(&bl2, cmp_inst);
  mir_block_set_insts(&tb.f->blocks.ptr[tb.b_body], &bl2);
  set_condbr(&tb.m, tb.f, tb.b_body, cond2, b_early, NULL, 0, b_cont2, NULL, 0);
  (void)emit(&tb.m, tb.f, b_early, MOP_Drop, &tb.v_list, 1, mir_imm_none(), MIR_NONE);
  set_ret(tb.f, b_early, tb.v_racc);
  MirInstList cl2 = {0};
  mir_inst_list_push(&cl2, sum);
  mir_inst_list_push(&cl2, inc);
  mir_block_set_insts(&tb.f->blocks.ptr[b_cont2], &cl2);
  set_br(&tb.m, tb.f, b_cont2, tb.b_rdr, (MirValue[]){tb.v_next, sum.res}, 2);
  CHECK(verify_mod(&tb.m));
  CHECK(!opt_fuse(&tb.m));
  mir_module_free(&tb.m);
}

static void test_rejects_aliasing_and_entry_bugs(void) {
  /* Builder writes shared scalar slot `s2`, reader reads `s2`. */
  TestBuilder tb;
  build_base(&tb);
  const MirValue s2 = emit(&tb.m, tb.f, 0, MOP_Slot, NULL, 0, ty_imm(MIR_INT), MIR_PTR);
  (void)emit(&tb.m, tb.f, 0, MOP_Put, (MirValue[]){s2, tb.zero}, 2, mir_imm_none(), MIR_NONE);
  (void)emit(&tb.m, tb.f, tb.b_site, MOP_Put, (MirValue[]){s2, tb.v_bi}, 2, mir_imm_none(), MIR_NONE);
  (void)emit(&tb.m, tb.f, tb.b_body, MOP_Load, &s2, 1, ty_imm(MIR_INT), MIR_INT);
  CHECK(verify_mod(&tb.m));
  CHECK(!opt_fuse(&tb.m));
  mir_module_free(&tb.m);

  /* Entry hoists MOP_Put to slot `s2` read by builder. */
  build_base(&tb);
  const MirValue s2b = emit(&tb.m, tb.f, 0, MOP_Slot, NULL, 0, ty_imm(MIR_INT), MIR_PTR);
  (void)emit(&tb.m, tb.f, 0, MOP_Put, (MirValue[]){s2b, tb.zero}, 2, mir_imm_none(), MIR_NONE);
  (void)emit(&tb.m, tb.f, tb.b_site, MOP_Load, &s2b, 1, ty_imm(MIR_INT), MIR_INT);
  (void)emit(&tb.m, tb.f, tb.b_entry, MOP_Put, (MirValue[]){s2b, tb.one}, 2, mir_imm_none(), MIR_NONE);
  CHECK(verify_mod(&tb.m));
  CHECK(!opt_fuse(&tb.m));
  mir_module_free(&tb.m);

  /* Entry has block parameter. */
  build_base(&tb);
  const MirValue ep = add_param(tb.f, tb.b_entry, MIR_INT, MM_BORROW);
  const MirValue bcmp = tb.f->blocks.ptr[tb.b_hdr].insts.ptr[0].res;
  set_condbr(&tb.m, tb.f, tb.b_hdr, bcmp, tb.b_site, NULL, 0, tb.b_entry, &tb.v_bi, 1);
  set_br(&tb.m, tb.f, tb.b_entry, tb.b_rdr, (MirValue[]){tb.zero, ep}, 2);
  CHECK(verify_mod(&tb.m));
  CHECK(!opt_fuse(&tb.m));
  mir_module_free(&tb.m);

  /* Reader `counter + 1` increment reused in body. */
  build_base(&tb);
  (void)emit(&tb.m, tb.f, tb.b_body, MOP_IAdd, (MirValue[]){tb.v_racc, tb.v_next}, 2, mir_imm_none(), MIR_INT);
  CHECK(verify_mod(&tb.m));
  CHECK(!opt_fuse(&tb.m));
  mir_module_free(&tb.m);
}

static void test_ptr_field_and_owned_hoist(void) {
  /* `entry` creating an owned `some` value must not be hoisted above builder loop. */
  TestBuilder tb;
  build_base(&tb);
  const MirTy opt_str = mir_ty_opt(&tb.m, MIR_STR);
  const MirValue str_lit = emit(&tb.m, tb.f, tb.b_entry, MOP_StrLit, NULL, 0, mir_imm_none(), MIR_STR);
  const MirValue opt_val = emit(&tb.m, tb.f, tb.b_entry, MOP_AltNew, &str_lit, 1, mir_imm_case(mir_ty_data(&tb.m, opt_str)->id, MIR_OPT_SOME), opt_str);
  (void)emit(&tb.m, tb.f, tb.b_entry, MOP_Drop, &opt_val, 1, mir_imm_none(), MIR_NONE);
  CHECK(!opt_fuse(&tb.m));
  mir_module_free(&tb.m);

  /* Disjoint record slot read via `ptr.field` + `load` still fuses cleanly. */
  build_base(&tb);
  const MsName tname = mir_name(&tb.m, ms_span_of_text("Pair"));
  const uint32_t tid = mir_add_type(&tb.m, tname);
  MirField fields[2] = {{.name = mir_name(&tb.m, ms_span_of_text("a")), .ty = MIR_INT},
                        {.name = mir_name(&tb.m, ms_span_of_text("b")), .ty = MIR_INT}};
  tb.m.type_defs.ptr[tid].fields = fields;
  tb.m.type_defs.ptr[tid].nfields = 2;
  const MirTy rec_ty = mir_ty_type(&tb.m, tid);
  const MirValue rec_slot = emit(&tb.m, tb.f, 0, MOP_Slot, NULL, 0, ty_imm(rec_ty), MIR_PTR);
  const MirValue rec_val = emit(&tb.m, tb.f, 0, MOP_TypeNew, (MirValue[]){tb.one, tb.one}, 2,
                                (MirImm){.tag = MI_TYPE, .a = tid}, rec_ty);
  (void)emit(&tb.m, tb.f, 0, MOP_Put, (MirValue[]){rec_slot, rec_val}, 2, mir_imm_none(), MIR_NONE);
  const MirValue fptr = emit(&tb.m, tb.f, tb.b_body, MOP_PtrField, &rec_slot, 1,
                             (MirImm){.tag = MI_FIELD, .a = tid, .b = 0}, MIR_PTR);
  (void)emit(&tb.m, tb.f, tb.b_body, MOP_Load, &fptr, 1, ty_imm(MIR_INT), MIR_INT);
  CHECK(verify_mod(&tb.m));
  CHECK(opt_fuse(&tb.m));
  CHECK(verify_mod(&tb.m));
  mir_module_free(&tb.m);
}

int main(void) {
  test_valid_baseline_and_relaxed();
  test_rejects_break_and_early_return();
  test_rejects_aliasing_and_entry_bugs();
  test_ptr_field_and_owned_hoist();
  return failures == 0 ? 0 : 1;
}
