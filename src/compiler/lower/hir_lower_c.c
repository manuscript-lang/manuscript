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

static bool hl_c_module_type_name(Lower *cx, MirTy ty, MsSpan *name_out) {
  const MsTy src = lower_source_type(cx, ty);
  if (src == MS_TY_NONE) return false;
  const MsTyRow *row = ms_ty_row(&cx->program->types, src);
  if (row->def == 0) return false;
  const MsDef *def = ms_defs_get(&cx->program->defs, row->def);
  if (def->symbol == 0 || def->symbol >= cx->program->symbols.len) return false;
  const MsSymbol *sym = &cx->program->symbols.ptr[def->symbol];
  if (!lower_name_is(cx, cx->program->modules.ptr[sym->module].id, "@std/c.ms")) return false;
  *name_out = ms_names_span(cx->program->names, sym->name);
  return true;
}

bool hl_c_memory_elem(Lower *cx, MirTy ty, MirTy *elem_out) {
  MsSpan tname;
  if (!hl_c_module_type_name(cx, ty, &tname) || !ms_span_is_text(tname, "CMemory")) return false;
  const MsTy src = lower_source_type(cx, ty);
  if (ms_ty_arg_count(&cx->program->types, src) != 1) return false;
  const LowerSubst empty = {0};
  const MirTy elem = lower_type(cx, &empty, ms_ty_args(&cx->program->types, src)[0]);
  if (elem == MIR_NONE) return false;
  if (elem_out != NULL) *elem_out = elem;
  return true;
}

bool hl_c_errno_info(Lower *cx, MirTy ty, MirTy *inner_out, bool *is_last_out) {
  MsSpan tname;
  if (!hl_c_module_type_name(cx, ty, &tname)) return false;
  const bool is_errno = ms_span_is_text(tname, "CErrno"), is_last = ms_span_is_text(tname, "CLastError");
  if (!is_errno && !is_last) return false;
  const MsTy src = lower_source_type(cx, ty);
  if (ms_ty_arg_count(&cx->program->types, src) != 1) return false;
  const LowerSubst empty = {0};
  const MirTy inner = lower_type(cx, &empty, ms_ty_args(&cx->program->types, src)[0]);
  if (inner == MIR_NONE) return false;
  if (inner_out != NULL) *inner_out = inner;
  if (is_last_out != NULL) *is_last_out = is_last;
  return true;
}

MirValue hl_c_memory_at(HirLowerCtx *hl, MirValue mem, MirValue idx, MirTy elem_ty) {
  const MirTy mty = mir_b_ty(hl->b, mem);
  const MirTyData *d = mir_ty_data(hl->cx->module, mty);
  const MirTypeDef *def = &hl->cx->module->type_defs.ptr[d->id];
  MirValue len = mir_b_type_get(hl->b, mem, d->id, 0, def->fields[0].ty);
  if (mir_b_ty(hl->b, len) != MIR_INT) len = mir_b_emit1(hl->b, MOP_Conv, len, mir_imm_none(), MIR_INT);
  const MirValue raw = mir_b_type_get(hl->b, mem, d->id, 1, def->fields[1].ty);
  MirValue iv = idx;
  if (mir_b_ty(hl->b, iv) != MIR_INT) iv = mir_b_emit1(hl->b, MOP_Conv, iv, mir_imm_none(), MIR_INT);
  const MirValue checked = mir_b_emit2(hl->b, MOP_BoundsChk, iv, len, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, checked);
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const uint32_t stride = mir_c_layout(&l, elem_ty, NULL).size;
  mir_layouts_free(&l);
  const MirValue base = mir_b_opt_get(hl->b, raw, MIR_PTR);
  return mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, checked, mir_b_iconst(hl->b, (int64_t)stride)),
                     mir_imm_none(), MIR_PTR);
}

bool hl_c_mem_native_supported(Lower *cx, MirTy rty, MsSpan op, uint32_t argc) {
  MsSpan tname;
  if (!hl_c_module_type_name(cx, rty, &tname)) return false;
  if (ms_span_is_text(tname, "CMemory")) {
    return (ms_span_is_text(op, "get") && argc == 2) ||
           ((ms_span_is_text(op, "set") || ms_span_is_text(op, MS_INDEX_SET)) && argc == 3) ||
           (ms_span_is_text(op, "pointer") && argc == 1);
  }
  return (ms_span_is_text(tname, "CStr") || ms_span_is_text(tname, "CWStr")) && ms_span_is_text(op, "pointer") && argc == 1;
}

MirValue hl_c_emit_mem_native(HirLowerCtx *hl, MirValue recv, MirTy rty, MsSpan op, const MirValue *args, uint32_t argc, MirTy ret) {
  MsSpan tname;
  (void)hl_c_module_type_name(hl->cx, rty, &tname);
  if (ms_span_is_text(tname, "CMemory")) {
    if (ms_span_is_text(op, "get") && argc == 2) {
      const MirValue addr = hl_c_memory_at(hl, recv, args[1], ret);
      return hl_c_load_val(hl, addr, ret);
    }
    if ((ms_span_is_text(op, "set") || ms_span_is_text(op, MS_INDEX_SET)) && argc == 3) {
      const MirTy ety = mir_b_ty(hl->b, args[2]);
      const MirValue addr = hl_c_memory_at(hl, recv, args[1], ety);
      hl_c_store_val(hl, addr, args[2], ety);
      return mir_b_unit(hl->b);
    }
  }
  const bool is_cmem = ms_span_is_text(tname, "CMemory");
  const MirTyData *sd = mir_ty_data(hl->cx->module, rty);
  const MirTypeDef *def = &hl->cx->module->type_defs.ptr[sd->id];
  const uint32_t fidx = is_cmem ? 1u : 0u;
  const MirValue field = mir_b_type_get(hl->b, recv, sd->id, fidx, def->fields[fidx].ty);
  if (!is_cmem) {
    const MirTy fty = mir_b_ty(hl->b, field);
    const MirTyData *fd = mir_ty_data(hl->cx->module, fty);
    const MirValue buf = mir_b_type_get(hl->b, field, fd->id, 0, hl->cx->module->type_defs.ptr[fd->id].fields[0].ty);
    const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
    return mir_b_type_get(hl->b, buf, bd->id, 0, MIR_PTR);
  }
  LowerPick pick = lower_pick_begin(hl->b, mir_b_opt_is_some(hl->b, field), MIR_PTR, MM_BORROW);
  lower_pick_else(hl->b, &pick, mir_b_opt_get(hl->b, field, MIR_PTR));
  return lower_pick_end(
      hl->b, &pick,
      mir_b_emit2(hl->b, MOP_PtrAdd, mir_b_ptr_null(hl->b), mir_b_iconst(hl->b, 16), mir_imm_none(), MIR_PTR));
}

static bool hl_plain_extern_ty(const MirModule *m, MirTy ty, bool allow_void) {
  if (ty == MIR_NONE) return false;
  if (ty == MIR_VOID) return allow_void;
  if (ty == MIR_PTR || ty == MIR_STR || mir_is_scalar(m, ty)) return true;
  const MirTyData *d = mir_ty_data(m, ty);
  if (d == NULL) return false;
  if (d->kind == MK_REF) return !allow_void && hl_plain_extern_ty(m, d->elem, false);
  if (d->kind == MK_FN) return !allow_void;
  if (d->kind == MK_OBJ && d->obj_class != MIR_OBJ_COLLECTION) return true;
  if (d->is_opt && d->elem == MIR_PTR) return true;
  if (!allow_void && d->is_opt &&
      (d->elem == MIR_STR || d->elem == MIR_INT || d->elem == MIR_UINT64 || hl_is_int_wrapper(m, d->elem) ||
       hl_is_plain_enum_ty(m, d->elem))) {
    return true;
  }
  if (d->kind == MK_TYPE && !m->type_defs.ptr[d->id].c_union) return true;
  return hl_is_int_wrapper(m, ty) || hl_is_plain_enum_ty(m, ty);
}

bool hl_plain_extern_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                               MirTy recv_mty, const HirTerm *t, const MsCall *call, MsSymbolId sym) {
  const MsSymbol *s = &cx->program->symbols.ptr[sym];
  if (s->native != MS_NATIVE_EXTERN || s->decl == NULL || s->decl->kind != MS_D_FN) {
    return false;
  }
  const MsSpan nm = ms_names_span(cx->program->names, s->name);
  if (ms_span_is_text(nm, "msstd_embed_bytes")) {
    return t->expr != NULL && t->expr->u.call.args.len == 1 && t->expr->u.call.args.ptr[0].value->kind == MS_E_TEXT &&
           t->expr->u.call.args.ptr[0].value->u.text.len <= 1;
  }
  const bool is_gen_rt = s->decl->u.fn.type_params.len == 1 && call->type_arg_count == 1 && ms_span_starts_with_text(nm, "msrt_");
  const bool is_gen_std = s->decl->u.fn.type_params.len == 1 && call->type_arg_count == 1 && ms_span_starts_with_text(nm, "msstd_");
  bool is_gen_plain = !is_gen_rt && !is_gen_std && s->decl->u.fn.type_params.len > 0 &&
                      call->type_arg_count == s->decl->u.fn.type_params.len &&
                      ms_ty_variable(&cx->program->types, ms_ty_result(&cx->program->types, s->ty)) == NULL;
  if (is_gen_plain) {
    const MsTyParam *sp = ms_ty_params(&cx->program->types, s->ty);
    const size_t sn = ms_ty_param_count(&cx->program->types, s->ty);
    for (size_t i = 0; i < sn && is_gen_plain; i++) {
      if (ms_ty_variable(&cx->program->types, sp[i].ty) != NULL) is_gen_plain = false;
    }
  }
  if ((!is_gen_rt && !is_gen_std && !is_gen_plain && (call->type_arg_count != 0 || s->decl->u.fn.type_params.len != 0)) ||
      call->arg_count != t->nargs) {
    return false;
  }
  if (ms_span_is_text(nm, "msstd_embed_bytes")) return false;
  const MirTy ret = lower_type(cx, subst, ms_facts_type(facts, t->ast));
  if (ret == MIR_NONE) return false;
  if ((is_gen_rt || is_gen_std) && lower_type(cx, subst, call->type_args[0]) == MIR_NONE) return false;
  if (ms_own_declared_view_result(cx->program, &call->callee) && ret != MIR_STR && !mir_ty_is_list(cx->module, ret, NULL)) return false;
  const bool bundled = s->module < cx->program->modules.len && !ms_check_is_user_module(cx->program, s->module);
  uint32_t alt = 0;
  const MirTyData *rd = mir_ty_data(cx->module, ret);
  const bool is_status_res = bundled && lower_result_def(cx->module, ret, &alt);
  const bool is_status_opt = bundled && !is_status_res && rd != NULL && rd->is_opt &&
                             (rd->elem != MIR_PTR || is_gen_rt);
  if (is_status_res) {
    if (is_gen_rt || lower_find_std_fn(cx, ms_span_of_text("msstd_status_error"), false) == NULL) return false;
  } else if (is_status_opt) {
    /* Status-returning optional externs are always supported regardless of arity. */
  } else if (!hl_plain_extern_ty(cx->module, ret, true)) {
    return false;
  }
  const MsTyParam *dparams = ms_ty_param_count(&cx->program->types, s->ty) == call->arg_count
                                 ? ms_ty_params(&cx->program->types, s->ty)
                                 : NULL;
  for (uint32_t i = 0; i < call->arg_count; i++) {
    const bool by_tvar = (is_gen_rt || is_gen_std) && dparams != NULL && ms_ty_variable(&cx->program->types, dparams[i].ty) != NULL;
    const bool is_var = (call->args[i].flags & MS_PARAM_VAR) != 0;
    MirTy aty = hl_place_mty(cx, subst, hfn, t->args[i].place, recv_mty);
    if (!is_var && !by_tvar && call->args[i].source == MS_ARG_WRITTEN) {
      for (size_t ci = 0; ci < facts->conversions.len; ci++) {
        const MsConversion *c = &facts->conversions.ptr[ci];
        if (c->node == call->args[i].node.node && c->kind == MS_CONV_NARROW) {
          const MirTy to = lower_type(cx, subst, c->to);
          if (to != MIR_NONE) aty = to;
        }
      }
    }
    if (is_var) {
      if (aty == MIR_NONE || aty == MIR_VOID) return false;
    } else if (by_tvar) {
      if (aty == MIR_NONE) return false;
    } else if (!hl_plain_extern_ty(cx->module, aty, false)) {
      return false;
    }
  }
  return true;
}

static HirOperand hl_c_arg_op(const HirTerm *t, const MsCall *call, uint32_t param_idx) {
  const MsNode target = call->args[param_idx].node.node;
  for (uint32_t j = 0; j < t->nargs; j++) {
    if (t->args[j].ast == target) return t->args[j];
  }
  return t->args[param_idx < t->nargs ? param_idx : 0];
}

bool hl_is_c_fn(const Lower *cx, MsSymbolId sym) {
  if (sym == 0) return false;
  const MsSpan mod = ms_names_span(cx->program->names, cx->program->modules.ptr[cx->program->symbols.ptr[sym].module].id);
  return ms_span_is_text(mod, "@std/c.ms");
}

bool hl_c_fn_supported(Lower *cx, const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, const HirTerm *t,
                       const MsCall *call, MsSymbolId sym) {
  const MsSpan nm = ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name);
  if ((ms_span_is_text(nm, "c_size") || ms_span_is_text(nm, "c_align")) && call->type_arg_count >= 1 && t->nargs == 0) {
    const MirTy elem = lower_type(cx, subst, call->type_args[0]);
    if (elem == MIR_NONE) return false;
    MirLayouts l;
    mir_layouts_init(&l, cx->module);
    const uint32_t sz = mir_type_mem(&l, elem).size;
    mir_layouts_free(&l);
    return sz > 0;
  }
  if ((ms_span_is_text(nm, "bytes_ptr") || ms_span_is_text(nm, "list_ptr")) && t->nargs == 1) {
    const MirTy aty = hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty);
    const MirTyData *ad = aty != MIR_NONE ? mir_ty_data(cx->module, aty) : NULL;
    return (ad != NULL && ad->kind == MK_TYPE && cx->module->type_defs.ptr[ad->id].bytes) ||
           mir_ty_is_list(cx->module, aty, NULL);
  }
  if ((ms_span_is_text(nm, "const_ptr_at") || ms_span_is_text(nm, "ptr_at")) && call->type_arg_count >= 1 &&
      t->nargs == 2) {
    return lower_type(cx, subst, call->type_args[0]) != MIR_NONE;
  }
  if ((ms_span_is_text(nm, "const_pointer_to") || ms_span_is_text(nm, "pointer_to")) && t->nargs == 1) {
    const MirTy aty = hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty);
    return aty != MIR_NONE && aty != MIR_VOID;
  }
  if (ms_span_is_text(nm, "c_fn") && t->nargs == 1) {
    return hl_c_callback_supported(cx, &cx->program->modules.ptr[hfn->module].facts, t);
  }
  return false;
}

void hl_emit_c_fn(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty) {
  const MsSpan nm = ms_names_span(hl->cx->program->names, hl->cx->program->symbols.ptr[sym].name);
  MirValue res = MIR_NONE;
  if (ms_span_is_text(nm, "c_size") || ms_span_is_text(nm, "c_align")) {
    const MirTy elem = lower_type(hl->cx, hl->subst, call->type_args[0]);
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const MirMemLayout lo = mir_c_layout(&l, elem, NULL);
    mir_layouts_free(&l);
    const int64_t v = (int64_t)(ms_span_is_text(nm, "c_size") ? lo.size : lo.align);
    res = dst_ty == MIR_UINT64 ? mir_b_emit0(hl->b, MOP_Const, mir_imm_int(v), MIR_UINT64) : mir_b_iconst(hl->b, v);
  } else if (ms_span_is_text(nm, "bytes_ptr") || ms_span_is_text(nm, "list_ptr")) {
    const HirOperand op = hl_c_arg_op(t, call, 0);
    const MirValue seq = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, NULL), false);
    const MirTyData *d = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, seq));
    const MirValue buf = mir_b_type_get(hl->b, seq, d->id, 0, hl->cx->module->type_defs.ptr[d->id].fields[0].ty);
    const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
    res = mir_b_type_get(hl->b, buf, bd->id, 0, hl->cx->module->type_defs.ptr[bd->id].fields[0].ty);
    if (mir_b_ty(hl->b, res) != dst_ty && dst_ty == MIR_PTR) res = mir_b_opt_get(hl->b, res, MIR_PTR);
  } else if (ms_span_is_text(nm, "const_ptr_at") || ms_span_is_text(nm, "ptr_at")) {
    const HirOperand op0 = hl_c_arg_op(t, call, 0), op1 = hl_c_arg_op(t, call, 1);
    const MirValue base = hl_apply_conv(hl, op0.ast, hl_load_operand(hl, op0, false, NULL), false);
    MirValue idx = hl_apply_conv(hl, op1.ast, hl_load_operand(hl, op1, false, NULL), false);
    if (mir_b_ty(hl->b, idx) != MIR_INT) idx = mir_b_emit1(hl->b, MOP_Conv, idx, mir_imm_none(), MIR_INT);
    const MirTy elem = lower_type(hl->cx, hl->subst, call->type_args[0]);
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const int64_t stride = (int64_t)mir_type_mem(&l, elem).size;
    mir_layouts_free(&l);
    res = mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, idx, mir_b_iconst(hl->b, stride)),
                      mir_imm_none(), MIR_PTR);
  } else if (ms_span_is_text(nm, "pointer_to")) {
    const HirOperand op = hl_c_arg_op(t, call, 0);
    res = hl_var_arg_addr(hl, op.place);
  } else if (ms_span_is_text(nm, "c_fn")) {
    res = hl_emit_c_callback_addr(hl, t);
  } else if (ms_span_is_text(nm, "const_pointer_to")) {
    const HirOperand op = hl_c_arg_op(t, call, 0);
    MirValue v = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, NULL), false);
    const MirTyData *vd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, v));
    if (vd != NULL && vd->is_opt && vd->elem == MIR_PTR) {
      v = mir_b_select(hl->b, mir_b_opt_is_some(hl->b, v), mir_b_opt_get(hl->b, v, MIR_PTR), mir_b_ptr_null(hl->b));
    }
    const MirValue slot = mir_b_slot(hl->b, mir_b_ty(hl->b, v));
    mir_b_store(hl->b, slot, v);
    res = slot;
  }
  if (dst_ty != MIR_VOID && res != MIR_NONE) {
    hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, true) : res);
  }
}

bool hl_emit_embed_bytes(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty) {
  const MsExpr *text = t->expr->u.call.args.ptr[0].value;
  const MsSpan enc = text->u.text.len == 0 ? ms_span_of_text("") : text->u.text.ptr[0].lit;
  MsStrBuild dec = ms_strbuild_new();
  uint32_t bits = 0;
  int held = 0;
  for (size_t i = 0; i < enc.len && enc.ptr[i] != '='; i++) {
    const uint8_t c = enc.ptr[i];
    const int d = (c >= 'A' && c <= 'Z')   ? c - 'A'
                  : (c >= 'a' && c <= 'z') ? c - 'a' + 26
                  : (c >= '0' && c <= '9') ? c - '0' + 52
                  : c == '+'               ? 62
                  : c == '/'               ? 63
                                           : -1;
    if (d < 0) {
      ms_strbuild_free(&dec);
      lower_user_fail(hl->cx, "an embedded file is not base64 text");
      hl->cx->failed = true;
      return false;
    }
    bits = (bits << 6) | (uint32_t)d;
    held += 6;
    if (held >= 8) {
      held -= 8;
      ms_strbuild_append_byte(&dec, (uint8_t)((bits >> held) & 0xffu));
    }
  }
  const MsSpan bytes = ms_strbuild_span(&dec);
  uint8_t *stored = ms_arena_alloc_array(&hl->cx->module->arena, 1, 1, bytes.len + 1);
  if (bytes.len > 0) __builtin_memcpy(stored, bytes.ptr, bytes.len);
  ms_span_list_push(&hl->cx->module->blobs, ms_span_of(stored, bytes.len));
  const MirValue blob = mir_b_emit0(hl->b, MOP_Lit, mir_imm_int((int64_t)hl->cx->module->blobs.len - 1), dst_ty);
  ms_strbuild_free(&dec);
  hl_store_place(hl, t->dst, mir_b_clone(hl->b, blob, dst_ty));
  return true;
}

bool hl_array_call_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                             MirTy recv_mty, const HirTerm *t) {
  if (t->expr == NULL || t->expr->kind != MS_E_CALL || t->expr->u.call.callee == NULL ||
      t->expr->u.call.callee->kind != MS_E_MEMBER || t->nargs < 1) {
    return false;
  }
  const MsSpan nm = ms_names_span(cx->program->names, t->expr->u.call.callee->u.member.name);
  MirTy rty = hl_post_conv_mty(cx, facts, subst, hfn, t->args[0], recv_mty);
  const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(cx->module, rty) : NULL;
  if (rd != NULL && rd->kind == MK_REF) rty = rd->elem;
  uint32_t alen = 0;
  MirTy aelem = MIR_NONE;
  if (!hl_array_info(cx, rty, &alen, &aelem)) return false;
  if (ms_span_is_text(nm, "length") && t->nargs == 1) return true;
  if (ms_span_is_text(nm, MS_INDEX_SET) && t->nargs == 3) {
    return hl_conv_supported(cx, facts, subst, t->args[1].ast) && hl_conv_supported(cx, facts, subst, t->args[2].ast);
  }
  return false;
}

bool hl_emit_array_call(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty) {
  const MsSpan nm = ms_names_span(hl->cx->program->names, t->expr->u.call.callee->u.member.name);
  MirTy rty = hl_post_conv_mty(hl->cx, hl->facts, hl->subst, hl->hfn, t->args[0], hl->receiver_mty);
  const MirTyData *rd = mir_ty_data(hl->cx->module, rty);
  if (rd != NULL && rd->kind == MK_REF) rty = rd->elem;
  uint32_t alen = 0;
  MirTy aelem = MIR_NONE;
  (void)hl_array_info(hl->cx, rty, &alen, &aelem);
  if (ms_span_is_text(nm, "length")) {
    const MirValue v = dst_ty == MIR_INT ? mir_b_iconst(hl->b, (int64_t)alen)
                                         : mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)alen), dst_ty);
    if (dst_ty != MIR_VOID) hl_store_place(hl, t->dst, v);
    return true;
  }
  MirValue iv = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], false, NULL), false);
  if (mir_b_ty(hl->b, iv) != MIR_INT) iv = mir_b_emit1(hl->b, MOP_Conv, iv, mir_imm_none(), MIR_INT);
  const MirValue ok = mir_b_emit2(hl->b, MOP_BoundsChk, iv, mir_b_iconst(hl->b, (int64_t)alen), mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, ok);
  MirValue val = hl_coerce_ref(hl, hl_apply_conv(hl, t->args[2].ast, hl_load_operand(hl, t->args[2], true, NULL), true),
                               aelem, true);
  if (mir_ty_data(hl->cx->module, rty)->kind == MK_ARRAY &&
      (t->args[0].place >= hl->hfn->places.len || !hl_place_is_c_view(hl, t->args[0].place))) {
    MirValue arr = hl_load_operand(hl, t->args[0], false, NULL);
    const MirTyData *ad = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, arr));
    if (ad != NULL && ad->kind == MK_REF) arr = mir_b_load(hl->b, arr, ad->elem);
    mir_b_array_set(hl->b, arr, ok, val, aelem);
    return true;
  }
  MirTy addr_ty = MIR_VOID;
  MirValue base = hl_place_addr(hl, t->args[0].place, &addr_ty);
  const MirTyData *ad = addr_ty != MIR_NONE ? mir_ty_data(hl->cx->module, addr_ty) : NULL;
  if (ad != NULL && ad->kind == MK_REF) {
    base = base != MIR_NONE ? mir_b_load(hl->b, base, addr_ty)
                            : mir_b_use_var(hl->b, hl->vars[hl->hfn->places.ptr[t->args[0].place].root]);
  }
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const int64_t stride = (int64_t)mir_c_layout(&l, aelem, NULL).size;
  mir_layouts_free(&l);
  const MirValue ep = mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, ok, mir_b_iconst(hl->b, stride)),
                                  mir_imm_none(), MIR_PTR);
  if (mir_needs_drop(hl->cx->module, aelem)) {
    const MirValue old = mir_b_load(hl->b, ep, aelem);
    mir_b_drop(hl->b, old);
    mir_b_put(hl->b, ep, val);
  } else {
    mir_b_store(hl->b, ep, val);
  }
  return true;
}

MirValue hl_emit_array_equal(HirLowerCtx *hl, MirValue left, MirValue right, MirTy array_ty) {
  MirBuilder *b = hl->b;
  const MirTyData *d = mir_ty_data(hl->cx->module, array_ty);
  const MirTy elem = d->elem;
  const MirBlock head = mir_b_new_block(b), body = mir_b_new_block(b), step = mir_b_new_block(b);
  const MirBlock yes = mir_b_new_block(b), no = mir_b_new_block(b), done = mir_b_new_block(b);
  const MirValue idx = mir_b_add_block_param(b, head, MIR_INT, MM_BORROW);
  const MirValue res = mir_b_add_block_param(b, done, MIR_BOOL, MM_BORROW);
  const MirValue z = mir_b_iconst(b, 0);
  mir_b_br(b, head, &z, 1);
  mir_b_switch_to(b, head);
  mir_b_cond(b, mir_b_icmp(b, MCC_LT, idx, mir_b_iconst(b, (int64_t)d->id)), body, yes);
  mir_b_seal_block(b, yes);
  mir_b_enter(b, body);
  const MirValue le = mir_b_array_get(b, left, idx, elem), re = mir_b_array_get(b, right, idx, elem);
  MirValue same = MIR_NONE;
  if (elem == MIR_STR) {
    static const MirParam sp[] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
    const MirValue sa[2] = {le, re};
    same = mir_b_call_rt(b, lower_rt_extern(hl->cx, "msrt_string_eq", sp, 2, MIR_BOOL, true), sa, 2);
  } else if (hl_ty_is_int_or_bool(hl->cx->module, elem) || elem == MIR_PTR) {
    same = mir_b_icmp(b, MCC_EQ, le, re);
  } else if (hl_ty_is_float(elem)) {
    same = mir_b_emit2(b, MOP_FCmp, le, re, mir_imm_cc(MCC_EQ), MIR_BOOL);
  } else if (mir_ty_data(hl->cx->module, elem)->kind == MK_ARRAY) {
    same = hl_emit_array_equal(hl, le, re, elem);
  } else {
    const MirValue desc = mir_b_type_desc(b, elem);
    const MirValue ls = mir_b_slot(b, elem), rs = mir_b_slot(b, elem);
    mir_b_store(b, ls, le);
    mir_b_store(b, rs, re);
    static const MirParam ep[] = {{MIR_PTR, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW},
                                  {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue ea[3] = {desc, ls, rs};
    same = mir_b_call_rt(b, lower_rt_extern(hl->cx, "msrt_slot_eq", ep, 3, MIR_BOOL, false), ea, 3);
  }
  mir_b_cond_seal(b, same, step, no);
  mir_b_switch_to(b, step);
  const MirValue next = mir_b_binop(b, MOP_IAdd, idx, mir_b_iconst(b, 1));
  mir_b_br(b, head, &next, 1);
  mir_b_seal_block(b, head);
  mir_b_switch_to(b, yes);
  const MirValue t = mir_b_bconst(b, true);
  mir_b_br(b, done, &t, 1);
  mir_b_switch_to(b, no);
  const MirValue f = mir_b_bconst(b, false);
  mir_b_br(b, done, &f, 1);
  mir_b_enter(b, done);
  return res;
}

bool hl_cfn_call_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t) {
  if (t->value.place == HIR_NO_PLACE) return false;
  MsTyTable *types = &cx->program->types;
  const MsTy cty = ms_ty_subst(types, ms_facts_type(facts, t->value.ast), subst->vars, subst->args, subst->count);
  if (!ms_ty_is(types, cty, MS_BUILTIN_CFn) || ms_ty_arg_count(types, cty) != 1) return false;
  const MsTy sig = ms_ty_args(types, cty)[0];
  return ms_ty_kind(types, sig) == MS_TY_FUNCTION && ms_ty_param_count(types, sig) == t->nargs;
}

bool hl_emit_cfn_call(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty) {
  MsTyTable *types = &hl->cx->program->types;
  const MsTy cty =
      ms_ty_subst(types, ms_facts_type(hl->facts, t->value.ast), hl->subst->vars, hl->subst->args, hl->subst->count);
  const MsTy sig = ms_ty_args(types, cty)[0];
  const uint32_t n = t->nargs;
  MirParam *params = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirParam, (size_t)n + 1);
  MirValue *args = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirValue, (size_t)n + 1);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  args[0] = hl_apply_conv(hl, t->value.ast, hl_load_operand(hl, t->value, false, NULL), false);
  for (uint32_t i = 0; i < n; i++) {
    const MirTy pty = lower_type(hl->cx, hl->subst, ms_ty_params(types, sig)[i].ty);
    params[i + 1] = (MirParam){pty, (uint8_t)MM_BORROW};
    args[i + 1] = hl_apply_conv(hl, t->args[i].ast, hl_load_operand(hl, t->args[i], false, NULL), false);
  }
  const MsTy res_ms = ms_ty_result(types, sig);
  const MirTy ret_ty = res_ms == MS_TY_NONE ? MIR_VOID : lower_type(hl->cx, hl->subst, res_ms);
  const MirExtern def = {.name = mir_name(hl->cx->module, ms_span_of_text("cfn.call")),
                         .params = params,
                         .nparams = n + 1,
                         .ret = ret_ty,
                         .c_abi = true,
                         .indirect = true};
  const MirValue res = mir_b_call_rt(hl->b, mir_extern_intern(hl->cx->module, &def), args, n + 1);
  if (t->dst != HIR_NO_PLACE && dst_ty != MIR_VOID) {
    hl_store_place(hl, t->dst, mir_b_ty(hl->b, res) != dst_ty ? hl_apply_conv(hl, t->ast, res, true) : res);
  }
  return true;
}

MirValue hl_emit_c_union_ctor(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty) {
  const MirValue slot = mir_b_slot(hl->b, dst_ty);
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const uint32_t sz = mir_type_mem(&l, dst_ty).size;
  mir_layouts_free(&l);
  if (sz > 0) {
    static const MirParam zp[3] = {{MIR_PTR, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}};
    const MirValue za[3] = {slot, mir_b_iconst(hl->b, 0), mir_b_iconst(hl->b, (int64_t)sz)};
    (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "memset", zp, 3, MIR_PTR, false), za, 3);
  }
  for (uint32_t i = 0; i < call->arg_count; i++) {
    if (call->args[i].source != MS_ARG_WRITTEN) continue;
    const HirOperand op = t->args[0];
    const MirValue v = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, true, NULL), true);
    hl_c_store_val(hl, slot, v, mir_b_ty(hl->b, v));
    break;
  }
  return mir_b_load(hl->b, slot, dst_ty);
}

MirValue hl_emit_array_fill_ctor(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty) {
  (void)call;
  uint32_t alen = 0;
  MirTy aelem = MIR_NONE;
  (void)hl_array_info(hl->cx, dst_ty, &alen, &aelem);
  const HirOperand op = t->args[0];
  const MirValue orig = hl_coerce_ref(hl, hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, true, NULL), true), aelem, true);
  const bool drops = mir_needs_drop(hl->cx->module, aelem);
  const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
  if (d->kind != MK_ARRAY) {
    MirValue sbuf[16];
    MirValue *elems = alen <= 16 ? sbuf : ms_alloc(alen * sizeof *elems);
    for (uint32_t i = 0; i < alen; i++) {
      elems[i] = (drops && i + 1 < alen) ? mir_b_clone(hl->b, orig, aelem) : orig;
    }
    const MirValue made = mir_b_emit(hl->b, MOP_TypeNew, elems, alen, mir_imm_type(d->id), dst_ty);
    if (elems != sbuf) ms_free(elems);
    return made;
  }
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const int64_t stride = (int64_t)mir_type_mem(&l, aelem).size;
  mir_layouts_free(&l);
  const MirValue slot = mir_b_emit0(hl->b, MOP_Slot, mir_imm_int(stride * (int64_t)alen), dst_ty);
  for (uint32_t i = 0; i < alen; i++) {
    const MirValue ev = (drops && i + 1 < alen) ? mir_b_clone(hl->b, orig, aelem) : orig;
    const MirValue p = mir_b_emit2(hl->b, MOP_PtrAdd, slot, mir_b_iconst(hl->b, (int64_t)i * stride), mir_imm_none(), MIR_PTR);
    mir_b_store_or_put(hl->b, p, ev, drops);
  }
  return slot;
}

/* Resolve a member field by name on a concrete record type (used in type-set methods like `fn Length.double()`). */
uint32_t hl_member_field_index(const Lower *cx, MirTy base_ty, MsName field_name) {
  const MirTyData *d = base_ty != MIR_NONE ? mir_ty_data(cx->module, base_ty) : NULL;
  if (d != NULL && d->kind == MK_REF) d = mir_ty_data(cx->module, d->elem);
  if (d != NULL && d->is_opt) d = mir_ty_data(cx->module, d->elem);
  if (d == NULL || d->kind != MK_TYPE) return UINT32_MAX;
  const MirTypeDef *td = &cx->module->type_defs.ptr[d->id];
  if (td->c_union) return UINT32_MAX;
  const MsSpan want = ms_names_span(cx->program->names, field_name);
  for (uint32_t i = 0; i < td->nfields; i++) {
    if (ms_span_equal(ms_names_span(&cx->module->names, td->fields[i].name), want)) return i;
  }
  return UINT32_MAX;
}

MirValue hl_emit_map_from_entries(HirLowerCtx *hl, MirValue entries_list, MirTy map_ty) {
  MirValue map_v = hl_emit_empty_map(hl, map_ty);
  const MirTy lty = mir_b_ty(hl->b, entries_list);
  const uint32_t lid = mir_ty_data(hl->cx->module, lty)->id;
  const MirTy buf_ty = hl->cx->module->type_defs.ptr[lid].fields[0].ty;
  const uint32_t bid = mir_ty_data(hl->cx->module, buf_ty)->id;
  const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bid];
  const MirValue buf = mir_b_type_get(hl->b, entries_list, lid, 0, buf_ty);
  const MirValue len = mir_b_emit1(hl->b, MOP_Conv, mir_b_type_get(hl->b, buf, bid, 1, bdef->fields[1].ty),
                                   mir_imm_none(), MIR_INT);
  const MsTy src = lower_source_type(hl->cx, map_ty);
  MsName add = MS_NAME_EMPTY;
  (void)ms_names_find(hl->cx->program->names, ms_span_of_text("add"), &add);
  const uint32_t add_fn = lower_operation_method(hl->cx, src, add, NULL, 0, MS_TY_NONE, false);
  const MirFunc *af = &hl->cx->module->funcs.ptr[add_fn];
  const MirValue slot = mir_b_slot(hl->b, map_ty);
  mir_b_store(hl->b, slot, map_v);
  const MirBlock head = mir_b_new_block(hl->b), body = mir_b_new_block(hl->b), done = mir_b_new_block(hl->b);
  const MirValue idx = mir_b_add_block_param(hl->b, head, MIR_INT, MM_BORROW);
  const MirValue z = mir_b_iconst(hl->b, 0);
  mir_b_br(hl->b, head, &z, 1);
  mir_b_switch_to(hl->b, head);
  mir_b_cond(hl->b, mir_b_icmp(hl->b, MCC_LT, idx, len), body, done);
  mir_b_seal_block(hl->b, done);
  mir_b_enter(hl->b, body);
  MirTy ety = MIR_NONE;
  const MirValue ep = hl_buf_slot(hl, entries_list, lty, idx, &ety);
  const MirValue entry = mir_b_load(hl->b, ep, ety);
  const uint32_t eid = mir_ty_data(hl->cx->module, ety)->id;
  const MirTypeDef *edef = &hl->cx->module->type_defs.ptr[eid];
  MirValue k = mir_b_type_get(hl->b, entry, eid, 0, edef->fields[0].ty);
  MirValue v = mir_b_type_get(hl->b, entry, eid, 1, edef->fields[1].ty);
  if (af->params[1].mode == MM_MOVE && mir_needs_drop(hl->cx->module, edef->fields[0].ty)) {
    k = mir_b_clone(hl->b, k, edef->fields[0].ty);
  }
  if (af->params[2].mode == MM_MOVE && mir_needs_drop(hl->cx->module, edef->fields[1].ty)) {
    v = mir_b_clone(hl->b, v, edef->fields[1].ty);
  }
  const MirValue args[3] = {slot, k, v};
  (void)mir_b_call(hl->b, add_fn, args, 3);
  hl_emit_unwind_check(hl);
  const MirValue next = mir_b_binop(hl->b, MOP_IAdd, idx, mir_b_iconst(hl->b, 1));
  mir_b_br(hl->b, head, &next, 1);
  mir_b_seal_block(hl->b, head);
  mir_b_switch_to(hl->b, done);
  return mir_b_load(hl->b, slot, map_ty);
}

bool lower_hir_default_body(Lower *cx, const LowerDefault *item) {
  const MirFunc reserved = cx->module->funcs.ptr[item->func];
  MirBuilder b;
  mir_b_init(&b, cx->module, reserved.name, reserved.params, reserved.nparams, reserved.ret);
  b.func.loc.file = lower_file(cx, item->module);
  MirValue params[2];
  mir_b_params(&b, params, 2);
  MirValue val = MIR_NONE;
  if (hl_literal_expr_supported(cx, item->module, item->expr, item->ty)) {
    HirLowerCtx mini = {.cx = cx, .facts = &cx->program->modules.ptr[item->module].facts,
                        .subst = &item->subst, .b = &b, .unwind_bb = MIR_NONE};
    val = hl_emit_literal_expr(&mini, item->module, item->expr, item->ty);
  } else {
    const MsTy rec_ms = item->record != MIR_NONE ? lower_source_type(cx, item->record) : MS_TY_NONE;
    const MsDef *def = rec_ms != MS_TY_NONE ? ms_check_def_of(cx->program, rec_ms) : NULL;
    const MsDecl *decl = def != NULL && def->symbol != 0 ? cx->program->symbols.ptr[def->symbol].decl : NULL;
    uint32_t fi = 0;
    for (uint32_t k = 0; decl != NULL && decl->kind == MS_D_TYPE && k < decl->u.type.fields.len; k++) {
      if (decl->u.type.fields.ptr[k]->def == item->expr) { fi = k; break; }
    }
    const MsParams prev = decl != NULL && decl->kind == MS_D_TYPE && fi > 0
                              ? (MsParams){.ptr = decl->u.type.fields.ptr, .len = fi}
                              : (MsParams){0};
    HirProgram *hir = ms_hir_attach(cx->program);
    const uint32_t hid = ms_hir_build_default_func(hir, cx->program, item->module, prev, def, MS_TY_NONE, item->expr);
    if (hid == HIR_NO_FUNC || hid >= hir->funcs.len) {
      (void)lower_install_built(cx, item->func, &b, false, MFK_NORMAL, ML_INTERNAL);
      return lower_fail(cx, "a field default could not be built");
    }
    const HirFunc *hfn = &hir->funcs.ptr[hid];
    MirParam *mp = hfn->nparams > 0 ? MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, hfn->nparams) : NULL;
    for (uint32_t k = 0; k < hfn->nparams; k++) {
      const HirLocalInfo *li = &hfn->locals.ptr[k];
      mp[k] = (MirParam){(li->flags & HIR_LF_VAR) != 0 ? MIR_PTR : hl_local_mty(cx, &item->subst, li, MIR_VOID), (uint8_t)MM_BORROW};
    }
    const MsName hnm = lower_fmt_name(cx, "json_def.%u.%u.%zu", item->module, item->expr->id, (size_t)cx->module->funcs.len);
    const uint32_t hslot = (uint32_t)cx->module->funcs.len;
    mir_func_list_push(&cx->module->funcs,
                       (MirFunc){.name = hnm, .display = hnm, .loc = {.file = lower_file(cx, item->module)},
                                 .params = mp, .nparams = hfn->nparams, .ret = item->ty, .linkage = ML_INTERNAL});
    const MirFunc hstub = cx->module->funcs.ptr[hslot];
    if (!hl_lower_body_into(cx, NULL, &hstub, hslot, &item->subst, hfn, MIR_VOID, false)) {
      (void)lower_install_built(cx, item->func, &b, false, MFK_NORMAL, ML_INTERNAL);
      return lower_fail(cx, "a field default could not be built");
    }
    MirValue *cargs = hfn->nparams > 0 ? MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, hfn->nparams) : NULL;
    const uint32_t rec_id = item->record != MIR_NONE ? mir_ty_data(cx->module, item->record)->id : 0;
    for (uint32_t k = 0; k < hfn->nparams; k++) {
      const MirValue fp = mir_b_ptr_field(&b, params[1], rec_id, k);
      cargs[k] = mp[k].ty == MIR_PTR ? fp : mir_b_load(&b, fp, mp[k].ty);
    }
    val = mir_b_call(&b, hslot, cargs, hfn->nparams);
  }
  mir_b_store_or_put(&b, params[0], val, mir_needs_drop(cx->module, item->ty));
  mir_b_ret(&b, MIR_NONE);
  return lower_install_built(cx, item->func, &b, true, MFK_NORMAL, ML_INTERNAL) ||
         lower_fail(cx, "a field default could not be built");
}

MirValue lower_hir_vtable_native(Lower *cx, MirBuilder *b, MsTy recv, MsName op_name, const MirMethodSig *sig,
                                 MirTy data_ty, const MirValue *args, MirValue recv_slot) {
  const uint32_t nargs = sig->nparams + 1u;
  if (nargs > 16) return MIR_NONE;
  if (sig->ret == MIR_PTR) {
    if (nargs != 2) return MIR_NONE;
    MirTy elem = MIR_NONE;
    if (!mir_ty_is_list(cx->module, data_ty, &elem) &&
        !(mir_ty_data(cx->module, data_ty)->kind == MK_TYPE && cx->module->type_defs.ptr[mir_ty_data(cx->module, data_ty)->id].bytes)) {
      return MIR_NONE;
    }
    const LowerSubst empty = {0};
    HirLowerCtx mini = {.cx = cx, .subst = &empty, .b = b, .unwind_bb = MIR_NONE};
    const MirValue idx = mir_b_ty(b, args[1]) == MIR_INT ? args[1] : mir_b_emit1(b, MOP_Conv, args[1], mir_imm_none(), MIR_INT);
    return hl_buf_slot(&mini, args[0], data_ty, idx, NULL);
  }
  HirLocalInfo locals[17];
  HirPlace places[17];
  HirOperand hops[16];
  MsCallArg cargs[16];
  MirValue slots[17];
  MirVar vars[17];
  MirTy local_tys[17];
  uint8_t borrowed[17] = {0};
  for (uint32_t i = 0; i <= nargs; i++) {
    slots[i] = i == 0 ? recv_slot : MIR_NONE;
    vars[i] = MIR_NONE;
    const MirTy mty = i == 0 ? data_ty : (i < nargs ? mir_b_ty(b, args[i]) : sig->ret);
    local_tys[i] = mty;
    MsTy sty = i == 0 ? recv : lower_source_type(cx, mty);
    if (sty == MS_TY_NONE && mty == data_ty) sty = recv;
    if (sty == MS_TY_NONE && mty == MIR_INT) sty = ms_ty_builtin(&cx->program->types, MS_BUILTIN_Int);
    if (sty == MS_TY_NONE && mty == MIR_STR) sty = ms_ty_builtin(&cx->program->types, MS_BUILTIN_String);
    if (sty == MS_TY_NONE && mty == MIR_BOOL) sty = ms_ty_builtin(&cx->program->types, MS_BUILTIN_Bool);
    if (sty == MS_TY_NONE && mty == MIR_FLOAT) sty = ms_ty_builtin(&cx->program->types, MS_BUILTIN_Float);
    locals[i] = (HirLocalInfo){.ty = sty, .flags = i == 0 ? HIR_LF_SELF : 0};
    places[i] = (HirPlace){.root = i, .ty = locals[i].ty};
    if (i < nargs) {
      hops[i] = (HirOperand){.place = i, .mode = HIR_BORROW, .ast = 0};
      cargs[i] = (MsCallArg){.source = MS_ARG_WRITTEN};
    }
    if (mty != MIR_VOID && slots[i] == MIR_NONE) {
      vars[i] = mir_b_declare_var(b, mty, MM_BORROW);
      if (i < nargs) { mir_b_def_var(b, vars[i], args[i]); borrowed[i] = 1; }
    } else if (i == 0 && slots[0] != MIR_NONE) {
      borrowed[0] = 1;
    }
  }
  MsExpr fake_mem = {.kind = MS_E_MEMBER, .u.member.name = op_name};
  MsExpr fake_call_expr = {.kind = MS_E_CALL, .u.call.callee = &fake_mem};
  MsCall fake_call = {.callee = {.kind = MS_REF_NATIVE, .owner = recv}, .arg_count = nargs, .args = cargs};
  HirFunc fake_hfn = {.locals = {.ptr = locals, .len = nargs + 1u},
                      .places = {.ptr = places, .len = nargs + 1u},
                      .nparams = nargs};
  HirTerm fake_term = {.kind = HT_CALL, .expr = &fake_call_expr, .dst = nargs, .args = hops, .nargs = nargs};
  const LowerSubst empty = {0};
  HirLowerCtx mini = {.cx = cx,
                      .facts = &cx->program->modules.ptr[0].facts,
                      .subst = &empty,
                      .hfn = &fake_hfn,
                      .b = b,
                      .slots = slots,
                      .vars = vars,
                      .local_tys = local_tys,
                      .borrowed_local = borrowed,
                      .receiver_mty = data_ty,
                      .unwind_bb = MIR_NONE};
  hl_emit_native_call(&mini, &fake_term, &fake_call, sig->ret);
  return sig->ret == MIR_VOID ? mir_b_unit(b) : mir_b_use_var(b, vars[nargs]);
}

MsName hl_default_callee_display(Lower *cx, const MsCall *call, MsName fallback) {
  if (call == NULL) return fallback;
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    if (sym != 0) return mir_name(cx->module, ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name));
  } else if (call->callee.kind == MS_REF_METHOD) {
    const MsMethodEntry *e = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
    if (e != NULL && e->source != NULL) return lower_trace_name(cx, e->receiver, e->source->func.name);
  }
  return fallback;
}

void hl_release_moved_param(Lower *cx, MirBuilder *b, MirValue val, MirTy ty) {
  const MsTy src = lower_source_type(cx, ty);
  const uint32_t closer = src != MS_TY_NONE ? lower_resource_closer(cx, src, ty) : MIR_NONE;
  if (closer != MIR_NONE) {
    const MirValue slot = mir_b_slot_with(b, ty, val, mir_needs_drop(cx->module, ty));
    (void)mir_b_call1(b, closer, slot);
  } else if (mir_needs_drop(cx->module, ty)) {
    mir_b_drop(b, val);
  }
}

static const MsExpr *hl_find_default_in_params(MsParams params, uint32_t param_idx, MsNode def_node) {
  if (def_node != 0) {
    for (size_t i = 0; i < params.len; i++) {
      if (params.ptr[i]->def != NULL && params.ptr[i]->def->id == def_node) return params.ptr[i]->def;
    }
  }
  return param_idx < params.len ? params.ptr[param_idx]->def : NULL;
}

const MsExpr *hl_default_expr(Lower *cx, const MsFacts *facts, const HirTerm *t, const MsCall *call, uint32_t param_idx) {
  const MsNode def_node = call->args[param_idx].node.node;
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_FN) return hl_find_default_in_params(decl->u.fn.params, param_idx, def_node);
  } else if (call->constructor && call->callee.kind != MS_REF_CASE) {
    MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    if (sym == 0 && facts != NULL && t != NULL) {
      const MsTy ty = ms_facts_type(facts, t->ast);
      const MsDef *def = ty != MS_TY_NONE ? ms_check_def_of(cx->program, ty) : NULL;
      if (def != NULL) sym = def->symbol;
    }
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_TYPE) return hl_find_default_in_params(decl->u.type.fields, param_idx, def_node);
  } else if (call->callee.kind == MS_REF_CASE) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_ENUM && call->callee.index < decl->u.enumeration.cases.len) {
      return hl_find_default_in_params(decl->u.enumeration.cases.ptr[call->callee.index]->fields, param_idx, def_node);
    }
  } else if (call->callee.kind == MS_REF_METHOD && param_idx > 0) {
    const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
    if (entry != NULL && entry->source != NULL) {
      return hl_find_default_in_params(entry->source->func.params, param_idx - 1, def_node);
    }
  } else if (call->callee.kind == MS_REF_OPERATION && param_idx > 0) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_INTERFACE && call->callee.index < decl->u.iface.methods.len) {
      const MsExpr *found = hl_find_default_in_params(decl->u.iface.methods.ptr[call->callee.index]->func.params,
                                                      param_idx - 1, def_node);
      if (found != NULL) return found;
    }
  }
  const uint32_t mod = call->args[param_idx].node.module;
  if (def_node != 0 && mod < cx->program->modules.len) {
    const MsModuleInfo *info = &cx->program->modules.ptr[mod];
    for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
      const MsDecl *decl = cx->program->symbols.ptr[id].decl;
      if (decl == NULL) continue;
      if (decl->kind == MS_D_FN) {
        for (uint32_t i = 0; i < decl->u.fn.params.len; i++) {
          if (decl->u.fn.params.ptr[i]->def != NULL && decl->u.fn.params.ptr[i]->def->id == def_node) {
            return decl->u.fn.params.ptr[i]->def;
          }
        }
      } else if (decl->kind == MS_D_INTERFACE) {
        for (uint32_t m = 0; m < decl->u.iface.methods.len; m++) {
          const MsParams ps = decl->u.iface.methods.ptr[m]->func.params;
          for (uint32_t i = 0; i < ps.len; i++) {
            if (ps.ptr[i]->def != NULL && ps.ptr[i]->def->id == def_node) return ps.ptr[i]->def;
          }
        }
      }
    }
  }
  return NULL;
}




