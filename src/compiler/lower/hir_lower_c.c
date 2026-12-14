/* compiler/lower/hir_lower_c.c: C FFI callback trampolines and C struct view lowering. */
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"
#include "compiler/mir/mir_c_abi.h"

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

/* ---- C struct ABI load, store, and field offset helpers ---- */

static bool hl_c_is_scalar(const MirModule *m, MirTy ty) {
  const MirTyData *d = ty != MIR_NONE ? mir_ty_data(m, ty) : NULL;
  if (d != NULL && d->is_opt && d->elem == MIR_PTR) return true;
  return ty == MIR_PTR || mir_is_scalar(m, ty);
}

static MirTy hl_c_leaf_ty(MirLeaf leaf) {
  static const MirTy T[MIR_LEAF_COUNT] = {
      [MIR_LEAF_I64] = MIR_INT,  [MIR_LEAF_F64] = MIR_FLOAT, [MIR_LEAF_I8] = MIR_BOOL,   [MIR_LEAF_N8] = MIR_INT8,
      [MIR_LEAF_N16] = MIR_INT16, [MIR_LEAF_N32] = MIR_INT32, [MIR_LEAF_U8] = MIR_UINT8,  [MIR_LEAF_U16] = MIR_UINT16,
      [MIR_LEAF_U32] = MIR_UINT32, [MIR_LEAF_F32] = MIR_FLOAT32, [MIR_LEAF_PTR] = MIR_PTR,
  };
  return leaf < MIR_LEAF_COUNT ? T[leaf] : MIR_INT;
}

static MirValue hl_c_ptr_add(MirBuilder *b, MirValue base, uint32_t off) {
  return off == 0 ? base : mir_b_emit2(b, MOP_PtrAdd, base, mir_b_iconst(b, (int64_t)off), mir_imm_none(), MIR_PTR);
}

static void hl_c_struct_xfer(HirLowerCtx *hl, MirValue ptr, MirValue ms_slot, MirTy ty, bool is_load) {
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const MsSpan leaves = mir_leaves(&l, ty);
  uint32_t *co = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  uint32_t *mo = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(&l, ty, co);
  (void)mir_type_layout(&l, ty, mo);
  for (size_t i = 0; i < leaves.len; i++) {
    const MirTy lty = hl_c_leaf_ty((MirLeaf)leaves.ptr[i]);
    const MirValue ca = hl_c_ptr_add(hl->b, ptr, co[i]);
    const MirValue ma = hl_c_ptr_add(hl->b, ms_slot, mo[i]);
    if (is_load) mir_b_store(hl->b, ma, hl_c_load_val(hl, ca, lty));
    else (void)mir_b_emit2(hl->b, MOP_Store, ca, mir_b_load(hl->b, ma, lty), (MirImm){.b = 1}, MIR_NONE);
  }
  ms_free(co);
  ms_free(mo);
  mir_layouts_free(&l);
}

MirValue hl_c_load_val(HirLowerCtx *hl, MirValue ptr, MirTy ty) {
  if (ty == MIR_BOOL) {
    const MirValue byte = mir_b_emit1(hl->b, MOP_Load, ptr, (MirImm){.tag = MI_TY, .a = MIR_UINT8, .b = 1}, MIR_UINT8);
    return mir_b_emit2(hl->b, MOP_ICmp, byte, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT8),
                       mir_imm_cc(MCC_NE), MIR_BOOL);
  }
  if (hl_c_is_scalar(hl->cx->module, ty)) {
    return mir_b_emit1(hl->b, MOP_Load, ptr, (MirImm){.tag = MI_TY, .a = ty, .b = 1}, ty);
  }
  const MirValue ms_slot = mir_b_slot(hl->b, ty);
  hl_c_struct_xfer(hl, ptr, ms_slot, ty, true);
  return mir_b_load(hl->b, ms_slot, ty);
}

void hl_c_store_val(HirLowerCtx *hl, MirValue ptr, MirValue val, MirTy ty) {
  if (hl_c_is_scalar(hl->cx->module, ty)) {
    (void)mir_b_emit2(hl->b, MOP_Store, ptr, val, (MirImm){.b = 1}, MIR_NONE);
    return;
  }
  hl_c_struct_xfer(hl, ptr, mir_b_slot_with(hl->b, ty, val, false), ty, false);
}

uint32_t hl_c_field_offset(const MirModule *m, MirTy ty, uint32_t field_idx) {
  const MirTyData *d = mir_ty_data(m, ty);
  const MirTypeDef *def = &m->type_defs.ptr[d->id];
  MirLayouts l;
  mir_layouts_init(&l, m);
  const MsSpan leaves = mir_leaves(&l, ty);
  uint32_t *co = ms_alloc(sizeof(uint32_t) * (leaves.len + 1));
  (void)mir_c_layout(&l, ty, co);
  size_t leaf = 0;
  for (uint32_t i = 0; i < field_idx; i++) leaf += mir_leaves(&l, def->fields[i].ty).len;
  const uint32_t off = leaf < leaves.len ? co[leaf] : 0;
  ms_free(co);
  mir_layouts_free(&l);
  return off;
}
