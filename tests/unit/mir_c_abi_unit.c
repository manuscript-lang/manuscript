/* Unit tests for mir_c_abi: C struct layout and classification across SysV x86-64, AAPCS64, Apple arm64 and Win64. */
/* Windows SDK headers define this keyboard modifier before MIR headers in some translation units. */
#define MK_ALT (0x20)
#include <stdio.h>

#include "base/alloc.h"
#include "compiler/mir/mir_c_abi.h"

_Static_assert(MK_ALT == 0x20, "MIR headers must preserve external SDK macros");

static int failures = 0;

#define CHECK(cond)                                                                                          \
  do {                                                                                                       \
    if (!(cond)) {                                                                                           \
      (void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond);                         \
      failures++;                                                                                            \
    }                                                                                                        \
  } while (0)

static MirTy add_c_struct(MirModule *m, const char *name, const MirTy *field_tys, uint32_t nfields) {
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
                                                     .c_struct = true});
  return mir_ty_type(m, id);
}

static MirExtern make_extern(MirModule *m, const MirTy *param_tys, uint32_t nparams, MirTy ret) {
  MirParam *params = nparams == 0 ? NULL : ms_arena_alloc(&m->arena, sizeof(MirParam) * nparams, _Alignof(MirParam));
  for (uint32_t i = 0; i < nparams; i++) {
    params[i] = (MirParam){.ty = param_tys[i], .mode = (uint8_t)MM_BORROW};
  }
  return (MirExtern){
      .name = mir_name(m, ms_span_of_text("c_fn")), .params = params, .nparams = nparams, .ret = ret, .c_abi = true};
}

static void check_classify(MirLayouts *layouts, const MirExtern *def, MirCAbi abi, MirCSig *sig) {
  sig->params = ms_alloc(sizeof(MirCArg) * (def->nparams + 1u));
  CHECK(mir_c_classify(layouts, def, abi, false, sig));
}

static MirTy add_c_union(MirModule *m, MirLayouts *layouts, const char *name, const MirTy *member_tys, uint32_t nmembers) {
  MirField *members = ms_arena_alloc(&m->arena, sizeof(MirField) * nmembers, _Alignof(MirField));
  uint32_t max_size = 1, max_align = 1;
  for (uint32_t i = 0; i < nmembers; i++) {
    char fname[16];
    (void)snprintf(fname, sizeof fname, "m%u", i);
    members[i] = (MirField){.name = mir_name(m, ms_span_of_text(fname)), .ty = member_tys[i]};
    const MirMemLayout fl = mir_c_layout(layouts, member_tys[i], NULL);
    if (fl.size > max_size) max_size = fl.size;
    if (fl.align > max_align) max_align = fl.align;
  }
  const uint32_t ws = max_align >= 8 ? 8 : max_align >= 4 ? 4 : max_align >= 2 ? 2 : 1;
  const MirTy wty = ws == 8 ? MIR_UINT64 : ws == 4 ? MIR_UINT32 : ws == 2 ? MIR_UINT16 : MIR_UINT8;
  const uint32_t nw = (max_size + ws - 1) / ws;
  MirField *words = ms_arena_alloc(&m->arena, sizeof(MirField) * nw, _Alignof(MirField));
  for (uint32_t i = 0; i < nw; i++) words[i] = (MirField){.name = mir_name(m, ms_span_of_text("w")), .ty = wty};
  const uint32_t id = (uint32_t)m->type_defs.len;
  mir_type_def_list_push(&m->type_defs, (MirTypeDef){.name = mir_name(m, ms_span_of_text(name)),
                                                     .fields = words,
                                                     .nfields = nw,
                                                     .union_members = members,
                                                     .nunion_members = nmembers,
                                                     .c_struct = true,
                                                     .c_union = true});
  return mir_ty_type(m, id);
}

static void check_union_abi(MirModule *m, MirLayouts *layouts) {
  const MirTy t_pair_f32 = add_c_struct(m, "PairF32", (MirTy[]){MIR_FLOAT32, MIR_FLOAT32}, 2);
  const MirTy u_f32_f64 = add_c_union(m, layouts, "UFloatDouble", (MirTy[]){MIR_FLOAT32, MIR_FLOAT}, 2);
  const MirTy u_f32_f32 = add_c_union(m, layouts, "UPairF32", (MirTy[]){MIR_FLOAT32, MIR_FLOAT32}, 2);
  const MirTy u_f32_arr = add_c_union(m, layouts, "UF32OrPair", (MirTy[]){MIR_FLOAT32, t_pair_f32}, 2);
  const MirTy u_i64_f64 = add_c_union(m, layouts, "UIntDouble", (MirTy[]){MIR_INT, MIR_FLOAT}, 2);
  const MirTy u_f64_f64 = add_c_union(m, layouts, "UDoubleDouble", (MirTy[]){MIR_FLOAT, MIR_FLOAT}, 2);
  const MirTy s_nested_u = add_c_struct(m, "NestedU", (MirTy[]){u_f32_f64, MIR_INT}, 2);
  const MirTy params[] = {u_f32_f64, u_f32_f32, u_f32_arr, u_i64_f64, u_f64_f64, s_nested_u};
  const MirExtern def = make_extern(m, params, 6, u_f32_f64);
  MirCSig sysv_sig, arm_sig;
  check_classify(layouts, &def, MIR_CABI_SYSV, &sysv_sig);
  check_classify(layouts, &def, MIR_CABI_AAPCS64, &arm_sig);
  /* SysV AMD64: pure-FP unions classify as SSE (f32 if <= 4 bytes, f64 if <= 8); mixed int+fp classifies as INTEGER. */
  CHECK(sysv_sig.params[0].nparts == 1 && sysv_sig.params[0].parts[0].kind == MIR_CPART_F64);
  CHECK(sysv_sig.params[1].nparts == 1 && sysv_sig.params[1].parts[0].kind == MIR_CPART_F32);
  CHECK(sysv_sig.params[2].nparts == 1 && sysv_sig.params[2].parts[0].kind == MIR_CPART_F64);
  CHECK(sysv_sig.params[3].nparts == 1 && sysv_sig.params[3].parts[0].kind == MIR_CPART_I64);
  CHECK(sysv_sig.params[4].nparts == 1 && sysv_sig.params[4].parts[0].kind == MIR_CPART_F64);
  CHECK(sysv_sig.params[5].nparts == 2 && sysv_sig.params[5].parts[0].kind == MIR_CPART_F64 &&
        sysv_sig.params[5].parts[1].kind == MIR_CPART_I64);
  CHECK(sysv_sig.ret.nparts == 1 && sysv_sig.ret.parts[0].kind == MIR_CPART_F64);
  /* AAPCS64: homogeneous FP unions are HFAs; mixed f32/f64 or int/f64 unions pass in integer registers. */
  CHECK(arm_sig.params[0].nparts == 1 && arm_sig.params[0].parts[0].kind == MIR_CPART_I64);
  CHECK(arm_sig.params[1].nparts == 1 && arm_sig.params[1].parts[0].kind == MIR_CPART_F32);
  CHECK(arm_sig.params[2].nparts == 2 && arm_sig.params[2].parts[0].kind == MIR_CPART_F32 &&
        arm_sig.params[2].parts[1].kind == MIR_CPART_F32 && arm_sig.params[2].parts[1].offset == 4);
  CHECK(arm_sig.params[3].nparts == 1 && arm_sig.params[3].parts[0].kind == MIR_CPART_I64);
  CHECK(arm_sig.params[4].nparts == 1 && arm_sig.params[4].parts[0].kind == MIR_CPART_F64);
  CHECK(arm_sig.params[5].nparts == 2 && arm_sig.params[5].parts[0].kind == MIR_CPART_I64 &&
        arm_sig.params[5].parts[1].kind == MIR_CPART_I64);
  CHECK(arm_sig.ret.nparts == 1 && arm_sig.ret.parts[0].kind == MIR_CPART_I64);
  mir_c_sig_free(&sysv_sig);
  mir_c_sig_free(&arm_sig);
}

int main(void) {
  MirModule m;
  mir_module_init(&m);

  const MirTy t_pair32 = add_c_struct(&m, "Pair32", (MirTy[]){MIR_INT32, MIR_INT32}, 2);
  const MirTy t_pair64 = add_c_struct(&m, "Pair64", (MirTy[]){MIR_INT, MIR_INT}, 2);
  const MirTy t_point = add_c_struct(&m, "Point", (MirTy[]){MIR_FLOAT, MIR_FLOAT}, 2);
  const MirTy t_vec3 = add_c_struct(&m, "Vec3", (MirTy[]){MIR_FLOAT32, MIR_FLOAT32, MIR_FLOAT32}, 3);
  const MirTy t_vec4 = add_c_struct(&m, "Vec4", (MirTy[]){MIR_FLOAT32, MIR_FLOAT32, MIR_FLOAT32, MIR_FLOAT32}, 4);
  const MirTy t_float_double = add_c_struct(&m, "FloatDouble", (MirTy[]){MIR_FLOAT32, MIR_FLOAT}, 2);
  const MirTy t_one_float = add_c_struct(&m, "OneFloat", (MirTy[]){MIR_FLOAT32}, 1);
  const MirTy t_tiny3 = add_c_struct(&m, "Tiny3", (MirTy[]){MIR_INT8, MIR_INT8, MIR_INT8}, 3);
  const MirTy t_three_short = add_c_struct(&m, "ThreeShort", (MirTy[]){MIR_INT16, MIR_INT16, MIR_INT16}, 3);
  const MirTy t_triple = add_c_struct(&m, "Triple", (MirTy[]){MIR_INT32, MIR_INT32, MIR_INT32}, 3);
  const MirTy t_inner = add_c_struct(&m, "Inner", (MirTy[]){MIR_INT32, MIR_INT8}, 2);
  const MirTy t_nested = add_c_struct(&m, "Nested", (MirTy[]){t_inner, MIR_INT8}, 2);
  MirTy bytes16_fields[16];
  for (uint32_t i = 0; i < 16; i++) {
    bytes16_fields[i] = MIR_INT8;
  }
  const MirTy t_bytes16 = add_c_struct(&m, "Bytes16", bytes16_fields, 16);

  MirLayouts layouts;
  mir_layouts_init(&layouts, &m);

  /* Layout checks. */
  uint32_t offs[16];
  MirMemLayout lay = mir_c_layout(&layouts, t_nested, offs);
  CHECK(lay.size == 12 && lay.align == 4);
  CHECK(offs[0] == 0 && offs[1] == 4 && offs[2] == 8);

  lay = mir_c_layout(&layouts, t_float_double, offs);
  CHECK(lay.size == 16 && lay.align == 8);
  CHECK(offs[0] == 0 && offs[1] == 8);

  lay = mir_c_layout(&layouts, t_bytes16, offs);
  CHECK(lay.size == 16 && lay.align == 1);
  for (uint32_t i = 0; i < 16; i++) {
    CHECK(offs[i] == i);
  }

  /* System V x86-64: mixed eightbytes, float aggregates, register squeeze. */
  {
    const MirTy params[] = {t_float_double, t_vec4, t_tiny3, t_bytes16};
    const MirExtern def = make_extern(&m, params, 4, t_one_float);
    MirCSig sig;
    check_classify(&layouts, &def, MIR_CABI_SYSV, &sig);
    CHECK(sig.params[0].nparts == 2 && sig.params[0].parts[0].kind == MIR_CPART_F32 &&
          sig.params[0].parts[1].kind == MIR_CPART_F64);
    CHECK(sig.params[1].nparts == 2 && sig.params[1].parts[0].kind == MIR_CPART_F64 &&
          sig.params[1].parts[1].kind == MIR_CPART_F64);
    CHECK(sig.params[2].nparts == 1 && sig.params[2].parts[0].kind == MIR_CPART_I32);
    CHECK(sig.params[3].nparts == 2 && sig.params[3].parts[0].kind == MIR_CPART_I64 &&
          sig.params[3].parts[1].kind == MIR_CPART_I64);
    CHECK(sig.ret.nparts == 1 && sig.ret.parts[0].kind == MIR_CPART_F32);
    mir_c_sig_free(&sig);
  }

  /* AAPCS64: FloatDouble is NOT an HFA (f32 != f64); Vec4 IS an HFA of 4 floats. */
  {
    const MirTy params[] = {t_float_double, t_vec4};
    const MirExtern def = make_extern(&m, params, 2, t_vec3);
    MirCSig sig;
    check_classify(&layouts, &def, MIR_CABI_AAPCS64, &sig);
    CHECK(sig.params[0].nparts == 2 && sig.params[0].parts[0].kind == MIR_CPART_I64 &&
          sig.params[0].parts[1].kind == MIR_CPART_I64);
    CHECK(sig.params[1].nparts == 4);
    for (uint32_t i = 0; i < 4; i++) {
      CHECK(sig.params[1].parts[i].kind == MIR_CPART_F32 && sig.params[1].parts[i].offset == i * 4);
    }
    CHECK(sig.ret.nparts == 3 && sig.ret.parts[2].kind == MIR_CPART_F32 && sig.ret.parts[2].offset == 8);
    mir_c_sig_free(&sig);
  }

  /* Apple arm64 vs Linux AAPCS64: spilled non-HFA structs take 8-byte slots on both (Apple packs scalars & HFAs). */
  {
    const MirTy params[] = {MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_INT,
                            t_tiny3, t_three_short, t_triple, t_bytes16, t_pair64};
    const MirExtern def = make_extern(&m, params, 13, MIR_VOID);
    MirCSig apple, linux_sig;
    check_classify(&layouts, &def, MIR_CABI_APPLE_ARM64, &apple);
    check_classify(&layouts, &def, MIR_CABI_AAPCS64, &linux_sig);

    CHECK(apple.params[8].memory && apple.params[8].nparts == 1 && apple.params[8].parts[0].kind == MIR_CPART_I64);
    CHECK(apple.params[9].memory && apple.params[9].nparts == 1 && apple.params[9].parts[0].kind == MIR_CPART_I64);
    CHECK(apple.params[10].memory && apple.params[10].nparts == 2 && apple.params[10].parts[0].kind == MIR_CPART_I64 &&
          apple.params[10].parts[1].offset == 8);
    CHECK(apple.params[11].memory && apple.params[11].nparts == 2 && apple.params[11].parts[0].kind == MIR_CPART_I64 &&
          apple.params[11].parts[1].offset == 8);
    CHECK(apple.params[12].memory && apple.params[12].nparts == 2 && apple.params[12].parts[0].kind == MIR_CPART_I64 &&
          apple.params[12].parts[1].offset == 8);

    CHECK(linux_sig.params[8].memory && linux_sig.params[8].nparts == 1 &&
          linux_sig.params[8].parts[0].kind == MIR_CPART_I64);
    CHECK(linux_sig.params[10].memory && linux_sig.params[10].nparts == 2 &&
          linux_sig.params[10].parts[0].kind == MIR_CPART_I64);
    CHECK(linux_sig.params[11].memory && linux_sig.params[11].nparts == 2 &&
          linux_sig.params[11].parts[0].kind == MIR_CPART_I64);

    mir_c_sig_free(&apple);
    mir_c_sig_free(&linux_sig);
  }

  /* Win64: 1/2/4/8-byte structs pass as integers (including float structs); 3/6/12/16 pass by address / sret. */
  {
    const MirTy params[] = {t_one_float, t_pair32, t_tiny3, t_point, t_bytes16};
    const MirExtern def = make_extern(&m, params, 5, t_triple);
    MirCSig sig;
    check_classify(&layouts, &def, MIR_CABI_WIN64, &sig);
    CHECK(sig.params[0].pass == MIR_CPASS_PARTS && sig.params[0].parts[0].kind == MIR_CPART_I32);
    CHECK(sig.params[1].pass == MIR_CPASS_PARTS && sig.params[1].parts[0].kind == MIR_CPART_I64);
    CHECK(sig.params[2].pass == MIR_CPASS_ADDRESS);
    CHECK(sig.params[3].pass == MIR_CPASS_ADDRESS);
    CHECK(sig.params[4].pass == MIR_CPASS_ADDRESS);
    CHECK(sig.ret.pass == MIR_CPASS_SRET);
    mir_c_sig_free(&sig);
  }

  /* A variadic call (fixed int, then an int and a double): Apple arm64 puts the extras on the stack and leaves the
   * seven other integer and eight float registers for fillers; AAPCS64 and SysV keep them in registers. */
  {
    const MirTy params[] = {MIR_INT, MIR_INT, MIR_FLOAT};
    MirExtern def = make_extern(&m, params, 3, MIR_INT32);
    def.variadic = true;
    def.nfixed = 1;
    MirCSig apple, linux_sig;
    apple.params = ms_alloc(sizeof(MirCArg) * 4u);
    linux_sig.params = ms_alloc(sizeof(MirCArg) * 4u);
    CHECK(mir_c_classify(&layouts, &def, MIR_CABI_APPLE_ARM64, true, &apple));
    CHECK(mir_c_classify(&layouts, &def, MIR_CABI_AAPCS64, true, &linux_sig));
    CHECK(!apple.params[0].memory && apple.params[1].memory && apple.params[2].memory && apple.any_memory);
    CHECK(apple.free_ints == 7 && apple.free_floats == 8);
    CHECK(!linux_sig.any_memory);
    mir_c_sig_free(&apple);
    mir_c_sig_free(&linux_sig);
    /* Without placement the call is not classified: the back end's own `...` call does it. */
    apple.params = ms_alloc(sizeof(MirCArg) * 4u);
    CHECK(!mir_c_classify(&layouts, &def, MIR_CABI_APPLE_ARM64, false, &apple));
    ms_free(apple.params);
  }

  /* Indirect CFn calls carry the callee pointer at params[0]; classification and operand order must skip it. */
  {
    const MirTy params[] = {MIR_PTR, MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_INT, t_pair64};
    MirExtern def = make_extern(&m, params, 8, t_pair64);
    def.indirect = true;
    MirCSig sysv_sig, arm_sig;
    check_classify(&layouts, &def, MIR_CABI_SYSV, &sysv_sig);
    check_classify(&layouts, &def, MIR_CABI_AAPCS64, &arm_sig);
    CHECK(sysv_sig.indirect && !sysv_sig.params[6].memory && sysv_sig.params[7].memory);
    CHECK(arm_sig.indirect && !arm_sig.params[6].memory && !arm_sig.params[7].memory);
    uint32_t order[10];
    const uint32_t n_sysv = mir_c_operand_order(&sysv_sig, def.nparams, order);
    CHECK(n_sysv == 8 && order[0] == 1 && order[5] == 6 && order[6] == MIR_C_FILLERS && order[7] == 7);
    const uint32_t n_arm = mir_c_operand_order(&arm_sig, def.nparams, order);
    CHECK(n_arm == 7 && order[0] == 1 && order[6] == 7);
    mir_c_sig_free(&sysv_sig);
    mir_c_sig_free(&arm_sig);
  }

  check_union_abi(&m, &layouts);

  /* Oversized C structs (> 32 bytes, > MIR_C_MAX_PARTS eightbytes) must not overflow parts[4]. */
  {
    const MirTy five_ints[] = {MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_INT};
    const MirTy t_big40 = add_c_struct(&m, "Big40", five_ints, 5);
    const MirTy params[] = {t_big40};
    const MirExtern def = make_extern(&m, params, 1, t_big40);
    MirCSig sysv_sig, arm_sig;
    check_classify(&layouts, &def, MIR_CABI_SYSV, &sysv_sig);
    check_classify(&layouts, &def, MIR_CABI_AAPCS64, &arm_sig);
    CHECK(sysv_sig.ret.pass == MIR_CPASS_SRET && sysv_sig.ret.nparts == 0);
    CHECK(sysv_sig.params[0].pass == MIR_CPASS_ADDRESS && sysv_sig.params[0].nparts == 0);
    CHECK(arm_sig.ret.pass == MIR_CPASS_SRET && arm_sig.ret.nparts == 0);
    CHECK(arm_sig.params[0].pass == MIR_CPASS_ADDRESS && arm_sig.params[0].nparts == 0);
    mir_c_sig_free(&sysv_sig);
    mir_c_sig_free(&arm_sig);
  }

  /* 17-32 byte non-HFA C structs must pass via memory (SysV) / address (AAPCS64) and return via sret on both,
   * and AAPCS64 ADDRESS parameters must consume an integer register (or spill to memory when x0..x7 are full). */
  {
    const MirTy three_ints[] = {MIR_INT, MIR_INT, MIR_INT};
    const MirTy four_ints[] = {MIR_INT, MIR_INT, MIR_INT, MIR_INT};
    const MirTy t_big24 = add_c_struct(&m, "Big24", three_ints, 3);
    const MirTy t_big32 = add_c_struct(&m, "Big32", four_ints, 4);
    const MirTy params[] = {t_big24, t_big32};
    const MirExtern def = make_extern(&m, params, 2, t_big24);
    MirCSig sysv_sig, arm_sig;
    check_classify(&layouts, &def, MIR_CABI_SYSV, &sysv_sig);
    check_classify(&layouts, &def, MIR_CABI_AAPCS64, &arm_sig);
    CHECK(sysv_sig.ret.pass == MIR_CPASS_SRET && sysv_sig.params[0].memory && sysv_sig.params[1].memory);
    CHECK(arm_sig.ret.pass == MIR_CPASS_SRET && arm_sig.params[0].pass == MIR_CPASS_ADDRESS && !arm_sig.params[0].memory);
    CHECK(arm_sig.params[1].pass == MIR_CPASS_ADDRESS && !arm_sig.params[1].memory && arm_sig.free_ints == 6);
    mir_c_sig_free(&sysv_sig);
    mir_c_sig_free(&arm_sig);

    const MirTy full_params[] = {t_big24, MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_INT, MIR_INT, t_big24};
    const MirExtern full_def = make_extern(&m, full_params, 9, MIR_VOID);
    MirCSig arm_full;
    check_classify(&layouts, &full_def, MIR_CABI_AAPCS64, &arm_full);
    CHECK(arm_full.params[0].pass == MIR_CPASS_ADDRESS && !arm_full.params[0].memory);
    CHECK(arm_full.params[8].pass == MIR_CPASS_ADDRESS && arm_full.params[8].memory && arm_full.free_ints == 0);
    mir_c_sig_free(&arm_full);
  }

  mir_layouts_free(&layouts);
  mir_module_free(&m);
  return failures == 0 ? 0 : 1;
}
