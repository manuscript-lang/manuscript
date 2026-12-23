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

int main(void) {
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
  return failures == 0 ? 0 : 1;
}
