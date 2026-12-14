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
  const MirBlock ok_bb = mir_b_new_block(hl->b);
  const MirBlock fail_bb = mir_b_new_block(hl->b);
  mir_b_cond(hl->b, mir_b_opt_is_some(hl->b, field), ok_bb, fail_bb);
  mir_b_seal_block(hl->b, fail_bb);
  mir_b_switch_to(hl->b, fail_bb);
  const MirParam pp = {MIR_STR, (uint8_t)MM_BORROW};
  const MirValue msg = mir_b_str_lit(hl->b, ms_span_of_text("CMemory has already been freed"));
  (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_panic", &pp, 1, MIR_VOID, false), &msg, 1);
  mir_b_unreachable(hl->b);
  mir_b_seal_block(hl->b, ok_bb);
  mir_b_switch_to(hl->b, ok_bb);
  return mir_b_opt_get(hl->b, field, MIR_PTR);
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
  if (s->native != MS_NATIVE_EXTERN || s->decl == NULL || s->decl->kind != MS_D_FN || s->decl->u.fn.variadic) {
    return false;
  }
  const MsSpan nm = ms_names_span(cx->program->names, s->name);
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
    const MirMemLayout lo = mir_type_mem(&l, elem);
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
