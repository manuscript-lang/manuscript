/* compiler/lower/hir_lower_c.c: C FFI callback trampolines and C struct view lowering. */
#include "compiler/lower/hir_lower_internal.h"

static MirTy hl_c_entry_word(MirTy ty) {
  return (ty == MIR_BOOL || mir_is_narrow_int(ty)) ? MIR_INT : (ty == MIR_FLOAT32 ? MIR_FLOAT : ty);
}

static MirValue hl_c_entry_low_bits(MirBuilder *b, MirValue w, uint32_t bits, bool is_signed) {
  if (!is_signed) return mir_b_binop(b, MOP_And, w, mir_b_iconst(b, (int64_t)((UINT64_C(1) << bits) - 1)));
  const MirValue sh = mir_b_iconst(b, (int64_t)(64 - bits));
  return mir_b_shift(b, MSH_SSHR, mir_b_shift(b, MSH_SHL, w, sh), sh);
}

static MirValue hl_c_entry_rebuild(MirBuilder *b, MirValue w, MirTy ty) {
  if (ty == MIR_FLOAT32) {
    return mir_b_emit1(b, MOP_Cast, mir_b_emit1(b, MOP_Cast, w, mir_imm_cast(MCA_FBITS, 64), MIR_INT),
                       mir_imm_cast(MCA_BITSF, 32), MIR_FLOAT32);
  }
  if (ty == MIR_BOOL) return mir_b_icmp(b, MCC_NE, hl_c_entry_low_bits(b, w, 8, false), mir_b_iconst(b, 0));
  const uint32_t bits = (ty == MIR_INT8 || ty == MIR_UINT8)     ? 8u
                        : (ty == MIR_INT16 || ty == MIR_UINT16) ? 16u
                        : (ty == MIR_INT32 || ty == MIR_UINT32) ? 32u
                                                                : 0u;
  if (bits == 0) return w;
  return mir_b_emit1(b, MOP_Conv,
                     hl_c_entry_low_bits(b, w, bits, ty == MIR_INT8 || ty == MIR_INT16 || ty == MIR_INT32),
                     mir_imm_none(), ty);
}

static MirValue hl_c_entry_result(MirBuilder *b, MirValue v, MirTy ty) {
  if (ty == MIR_BOOL) return mir_b_emit1(b, MOP_Cast, v, mir_imm_cast(MCA_B2I, 0), MIR_INT);
  if (ty == MIR_FLOAT32) {
    return mir_b_emit1(b, MOP_Cast, mir_b_emit1(b, MOP_Cast, v, mir_imm_cast(MCA_FBITS, 32), MIR_INT),
                       mir_imm_cast(MCA_BITSF, 64), MIR_FLOAT);
  }
  return hl_c_entry_word(ty) == ty ? v : mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_INT);
}

bool hl_c_callback_supported(Lower *cx, const MsFacts *facts, const HirTerm *t) {
  if (t->expr == NULL || t->expr->kind != MS_E_CALL || t->expr->u.call.args.len != 1) return false;
  const MsExpr *named = t->expr->u.call.args.ptr[0].value;
  const MsRef *ref = named != NULL ? ms_facts_ref(facts, named->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_FUNCTION) return false;
  const MsSymbolId id = fn_symbol_at(cx, ref->decl);
  if (id == 0) return false;
  return lower_symbol_target(cx, id).nvariables == 0;
}

MirValue hl_emit_c_callback_addr(HirLowerCtx *hl, const HirTerm *t) {
  const MsExpr *named = t->expr->u.call.args.ptr[0].value;
  const MsRef *ref = ms_facts_ref(hl->facts, named->id);
  const MsSymbolId id = fn_symbol_at(hl->cx, ref->decl);
  const LowerTarget target = lower_symbol_target(hl->cx, id);
  const uint32_t callee = lower_instance(hl->cx, &target, NULL, 0, hl->subst);
  MirModule *m = hl->cx->module;
  const MirFunc cf = m->funcs.ptr[callee];
  const MsSpan cn = ms_names_span(&m->names, cf.name);
  const MsName name = lower_fmt_name(hl->cx, "cfn.%.*s", (int)cn.len, (const char *)cn.ptr);
  uint32_t entry = mir_func_by_name(m, name);
  if (entry == MIR_NONE) {
    MirParam *wide = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, (size_t)cf.nparams + 1);
    for (uint32_t i = 0; i < cf.nparams; i++) {
      wide[i] = cf.params[i];
      wide[i].ty = hl_c_entry_word(cf.params[i].ty);
    }
    MirBuilder b;
    mir_b_init(&b, m, name, wide, cf.nparams, hl_c_entry_word(cf.ret));
    MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)cf.nparams + 1);
    mir_b_params(&b, args, cf.nparams);
    for (uint32_t i = 0; i < cf.nparams; i++) args[i] = hl_c_entry_rebuild(&b, args[i], cf.params[i].ty);
    (void)mir_b_call_rt(
        &b, mir_extern_get(m, ms_span_of_text("msrt_c_callback_enter"), NULL, 0, MIR_VOID, false, MR_NONE), NULL, 0);
    const MirValue res = mir_b_call(&b, callee, args, cf.nparams);
    mir_b_ret(&b, cf.ret == MIR_VOID ? MIR_NONE : hl_c_entry_result(&b, res, cf.ret));
    entry = lower_b_finish(&b);
    m->funcs.ptr[entry].linkage = ML_INTERNAL;
  }
  return mir_b_emit0(hl->b, MOP_FuncAddr, mir_imm_func(entry), MIR_PTR);
}
