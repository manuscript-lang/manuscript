/* Unit tests for LLVM C variadic call emission when sig.any_memory is true. */
#include <stdio.h>
#include <string.h>

#include "base/strbuild.h"
#include "compiler/emit/emit.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_c_abi.h"

static int failures = 0;

#define CHECK(cond)                                                                                          \
  do {                                                                                                       \
    if (!(cond)) {                                                                                           \
      (void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);                         \
      failures++;                                                                                            \
    }                                                                                                        \
  } while (0)

static MirTy add_c_struct(MirModule *m, const char *name, const MirTy *field_tys, uint32_t nfields, bool packed) {
  MirField *fields = ms_arena_alloc(&m->arena, sizeof(MirField) * nfields, _Alignof(MirField));
  for (uint32_t i = 0; i < nfields; i++) {
    char fname[16];
    (void)snprintf(fname, sizeof fname, "f%u", i);
    fields[i] = (MirField){.name = mir_name(m, ms_span_of_text(fname)), .ty = field_tys[i]};
  }
  const uint32_t id = (uint32_t)m->type_defs.len;
  mir_type_def_list_push(&m->type_defs, (MirTypeDef){.name = mir_name(m, ms_span_of_text(name)),
                                                     .fields = fields,
                                                     .nfields = nfields,
                                                     .c_struct = true,
                                                     .c_packed = packed});
  return mir_ty_type(m, id);
}

static uint32_t add_c_var_extern(MirModule *m, const char *name, const MirTy *param_tys, uint32_t nparams,
                                 uint32_t nfixed, MirTy ret) {
  MirParam *params = ms_arena_alloc(&m->arena, sizeof(MirParam) * nparams, _Alignof(MirParam));
  for (uint32_t i = 0; i < nparams; i++) params[i] = (MirParam){.ty = param_tys[i], .mode = (uint8_t)MM_BORROW};
  const uint32_t id = (uint32_t)m->externs.len;
  mir_extern_list_push(&m->externs, (MirExtern){.name = mir_name(m, ms_span_of_text(name)),
                                                .params = params,
                                                .nparams = nparams,
                                                .nfixed = nfixed,
                                                .ret = ret,
                                                .c_abi = true,
                                                .variadic = true});
  return id;
}

static void check_line_has(const char *ir, const char *symbol, const char *needle) {
  const char *p = strstr(ir, symbol);
  while (p != NULL) {
    const char *nl = strchr(p, '\n');
    const size_t len = nl != NULL ? (size_t)(nl - p) : strlen(p);
    const char *ls = p;
    while (ls > ir && ls[-1] != '\n') ls--;
    const size_t line_len = (size_t)(p - ls) + len;
    if (strstr(ls, "call ") != NULL && strstr(ls, "call ") < p) {
      char buf[512];
      const size_t copy = line_len < sizeof buf - 1 ? line_len : sizeof buf - 1;
      __builtin_memcpy(buf, ls, copy);
      buf[copy] = '\0';
      if (strstr(buf, needle) == NULL) {
        (void)fprintf(stderr, "missing '%s' in call line: %s\n", needle, buf);
        failures++;
      }
      return;
    }
    p = strstr(p + 1, symbol);
  }
  (void)fprintf(stderr, "no call line found for %s\n", symbol);
  failures++;
}

static void test_variadic_c_calls(void) {
  MirModule m;
  mir_module_init(&m);

  const MirTy pair_fields[2] = {MIR_INT, MIR_INT};
  const MirTy pair_ty = add_c_struct(&m, "Pair", pair_fields, 2, false);
  const MirTy unaligned_fields[2] = {MIR_UINT8, MIR_UINT32};
  const MirTy unaligned_ty = add_c_struct(&m, "Unaligned", unaligned_fields, 2, true);

  /* 1. Pair (2 GP regs) + 5 i64 varargs (spills -> any_memory=true on SysV) + double vararg. */
  const MirTy p1[7] = {pair_ty, MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_FLOAT};
  const uint32_t ext1 = add_c_var_extern(&m, "var_pair", p1, 7, 1, MIR_FLOAT);

  /* 2. Packed Unaligned (memory=true on SysV) + double vararg. */
  const MirTy p2[2] = {unaligned_ty, MIR_FLOAT};
  const uint32_t ext2 = add_c_var_extern(&m, "var_unaligned", p2, 2, 1, MIR_FLOAT);

  MirParam fp[3] = {
      {pair_ty, (uint8_t)MM_BORROW}, {unaligned_ty, (uint8_t)MM_BORROW}, {MIR_FLOAT, (uint8_t)MM_BORROW}};
  MirBuilder b;
  mir_b_init(&b, &m, mir_name(&m, ms_span_of_text("caller")), fp, 3, MIR_FLOAT);
  b.func.linkage = ML_EXPORT;
  MirValue pv[3];
  mir_b_params(&b, pv, 3);

  MirValue a1[7] = {pv[0], mir_b_iconst(&b, 1), mir_b_iconst(&b, 2), mir_b_iconst(&b, 3),
                    mir_b_iconst(&b, 4), mir_b_iconst(&b, 5), pv[2]};
  const MirValue r1 = mir_b_call_rt(&b, ext1, a1, 7);

  MirValue a2[2] = {pv[1], r1};
  const MirValue r2 = mir_b_call_rt(&b, ext2, a2, 2);
  mir_b_ret(&b, r2);

  MirFunc fn = {0};
  CHECK(mir_b_into_func(&b, &fn));
  mir_func_list_push(&m.funcs, fn);

  MirData data;
  mir_data_build(&m, NULL, &data);
  MsStrBuild ir = ms_strbuild_new();
  MsStrBuild why = ms_strbuild_new();
  const EmitOptions opts = {0};
  CHECK(emit_module(&m, &data, &opts, &ir, &why));
  ms_strbuild_append_byte(&ir, '\0');
  const char *text = (const char *)ms_strbuild_span(&ir).ptr;

  /* Both variadic calls must keep varargs strictly after `...` in the callee type. */
  if (mir_c_abi_host() == MIR_CABI_WIN64) {
    check_line_has(text, "@\"var_pair\"", "double (ptr, ...) @\"var_pair\"");
    check_line_has(text, "@\"var_unaligned\"", "double (ptr, ...) @\"var_unaligned\"");
  } else {
    check_line_has(text, "@\"var_pair\"", "double (i64, i64, ...) @\"var_pair\"");
    if (mir_c_abi_host() == MIR_CABI_SYSV) {
      check_line_has(text, "@\"var_unaligned\"", "double (ptr byval([5 x i8]) align 8, ...) @\"var_unaligned\"");
    } else {
      check_line_has(text, "@\"var_unaligned\"", "double (i64, ...) @\"var_unaligned\"");
    }
  }

  ms_strbuild_free(&ir);
  ms_strbuild_free(&why);
  mir_data_free(&data);
  mir_module_free(&m);
}

static void add_loop_fn(MirModule *m, const char *name, MirTy second_ty) {
  const MirParam ps[2] = {{MIR_PTR, (uint8_t)MM_VAR}, {second_ty, (uint8_t)MM_BORROW}};
  MirBuilder b;
  MirValue pv[2];
  mir_b_init(&b, m, mir_name(m, ms_span_of_text(name)), ps, 2, MIR_INT);
  mir_b_params(&b, pv, 2);
  const MirBlock loop = mir_b_new_block(&b), done = mir_b_new_block(&b);
  const MirValue iv = mir_b_add_block_param(&b, loop, MIR_INT, MM_BORROW);
  const MirValue z = mir_b_iconst(&b, 0);
  mir_b_br(&b, loop, &z, 1);
  mir_b_switch_to(&b, loop);
  const MirValue keep = mir_b_icmp(&b, MCC_LT, iv, mir_b_iconst(&b, 4));
  mir_b_br_if(&b, keep, loop, &iv, 1, done, NULL, 0);
  mir_b_switch_to(&b, done);
  mir_b_ret(&b, mir_b_load(&b, pv[0], MIR_INT));
  MirFunc fn = {0};
  CHECK(mir_b_into_func(&b, &fn));
  mir_func_list_push(&m->funcs, fn);
}

static void test_var_noalias_pointer_params(void) {
  MirModule m;
  mir_module_init(&m);
  const MirTy opt_ptr = mir_ty_opt(&m, MIR_PTR);
  const MirTy wrap_fields[1] = {MIR_PTR};
  const MirTy wrap_ptr = add_c_struct(&m, "PtrWrap", wrap_fields, 1, false);
  add_loop_fn(&m, "loop_plain_int", MIR_INT);
  add_loop_fn(&m, "loop_opt_ptr", opt_ptr);
  add_loop_fn(&m, "loop_wrap_ptr", wrap_ptr);

  MirData data;
  mir_data_build(&m, NULL, &data);
  MsStrBuild ir = ms_strbuild_new();
  MsStrBuild why = ms_strbuild_new();
  const EmitOptions opts = {0};
  CHECK(emit_module(&m, &data, &opts, &ir, &why));
  ms_strbuild_append_byte(&ir, '\0');
  const char *text = (const char *)ms_strbuild_span(&ir).ptr;

  const char *plain_line = strstr(text, "define internal i64 @\"loop_plain_int\"");
  CHECK(plain_line != NULL);
  if (plain_line != NULL) {
    const char *nl = strchr(plain_line, '\n');
    const char *na = strstr(plain_line, "ptr noalias nonnull");
    CHECK(na != NULL && (nl == NULL || na < nl));
  }
  const char *opt_line = strstr(text, "define internal i64 @\"loop_opt_ptr\"");
  CHECK(opt_line != NULL);
  if (opt_line != NULL) {
    const char *nl = strchr(opt_line, '\n');
    const char *na = strstr(opt_line, "noalias");
    CHECK(na == NULL || (nl != NULL && na > nl));
  }
  const char *wrap_line = strstr(text, "define internal i64 @\"loop_wrap_ptr\"");
  CHECK(wrap_line != NULL);
  if (wrap_line != NULL) {
    const char *nl = strchr(wrap_line, '\n');
    const char *na = strstr(wrap_line, "noalias");
    CHECK(na == NULL || (nl != NULL && na > nl));
  }

  ms_strbuild_free(&ir);
  ms_strbuild_free(&why);
  mir_data_free(&data);
  mir_module_free(&m);
}

int main(void) {
  test_variadic_c_calls();
  test_var_noalias_pointer_params();
  return failures == 0 ? 0 : 1;
}
