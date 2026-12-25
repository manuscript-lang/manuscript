/* compiler/lower/hir_lower_c.c: C FFI callback trampolines and C struct view lowering. */
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"
#include "compiler/mir/mir_c_abi.h"

MirValue hl_emit_c_callback_addr(HirLowerCtx *hl, const HirTerm *t) {
  const MsExpr *named = t->expr->u.call.args.ptr[0].value;
  const MsRef *ref = ms_facts_ref(hl->facts, named->id);
  const MsSymbolId id = fn_symbol_at(hl->cx, ref->decl);
  const LowerTarget target = lower_symbol_target(hl->cx, id);
  const uint32_t callee = lower_instance(hl->cx, &target, NULL, 0, hl->subst);
  if (callee == MIR_NONE) return mir_b_ptr_null(hl->b);
  MirModule *m = hl->cx->module;
  const MirFunc cf = m->funcs.ptr[callee];
  const MsSpan cn = ms_names_span(&m->names, cf.name);
  const MsName name = lower_fmt_name(hl->cx, "cfn.%.*s", (int)cn.len, (const char *)cn.ptr);
  uint32_t entry = mir_func_by_name(m, name);
  if (entry == MIR_NONE) {
    MirBuilder b;
    mir_b_init(&b, m, name, cf.params, cf.nparams, cf.ret);
    MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)cf.nparams + 1);
    mir_b_params(&b, args, cf.nparams);
    (void)mir_b_call_rt(
        &b, mir_extern_get(m, ms_span_of_text("msrt_c_callback_enter"), NULL, 0, MIR_VOID, false, MR_NONE), NULL, 0);
    const MirValue res = mir_b_call(&b, callee, args, cf.nparams);
    mir_b_ret(&b, cf.ret == MIR_VOID ? MIR_NONE : res);
    entry = lower_b_finish(&b);
    m->funcs.ptr[entry].linkage = ML_INTERNAL;
    m->funcs.ptr[entry].c_abi = true;
  }
  return mir_b_emit0(hl->b, MOP_StaticAddr, mir_imm_func(entry), MIR_PTR);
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
    const MirLeaf lf = (MirLeaf)leaves.ptr[i];
    const MirTy lty = hl_c_leaf_ty(lf);
    const uint32_t ls = mir_leaf_size(lf);
    const uint32_t unal = (ls > 1 && (mo[i] % ls) != 0) ? 1u : 0u;
    const MirValue ca = hl_c_ptr_add(hl->b, ptr, co[i]);
    const MirValue ma = hl_c_ptr_add(hl->b, ms_slot, mo[i]);
    if (is_load) {
      (void)mir_b_emit2(hl->b, MOP_Store, ma, hl_c_load_val(hl, ca, lty), (MirImm){.b = unal}, MIR_NONE);
    } else {
      const MirValue v = mir_b_emit1(hl->b, MOP_Load, ma, (MirImm){.tag = MI_TY, .a = lty, .b = unal}, lty);
      (void)mir_b_emit2(hl->b, MOP_Store, ca, v, (MirImm){.b = 1}, MIR_NONE);
    }
  }
  ms_free(co);
  ms_free(mo);
  mir_layouts_free(&l);
}

MirValue hl_c_load_val(HirLowerCtx *hl, MirValue ptr, MirTy ty) {
  if (ty == MIR_BOOL) {
    const MirValue byte = mir_b_emit1(hl->b, MOP_Load, ptr, (MirImm){.tag = MI_TY, .a = MIR_UINT8, .b = 1}, MIR_UINT8);
    return mir_b_emit2(hl->b, MOP_Cmp, byte, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT8),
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

static bool hl_c_wrapper_arg(Lower *cx, MirTy ty, const char *n1, const char *n2, MirTy *arg_out, bool *is_n2_out) {
  MsSpan tname;
  if (!hl_c_module_type_name(cx, ty, &tname)) return false;
  const bool m1 = ms_span_is_text(tname, n1), m2 = n2 != NULL && ms_span_is_text(tname, n2);
  if (!m1 && !m2) return false;
  const MsTy src = lower_source_type(cx, ty);
  if (ms_ty_arg_count(&cx->program->types, src) != 1) return false;
  const LowerSubst empty = {0};
  const MirTy inner = lower_type(cx, &empty, ms_ty_args(&cx->program->types, src)[0]);
  if (inner == MIR_NONE) return false;
  if (arg_out != NULL) *arg_out = inner;
  if (is_n2_out != NULL) *is_n2_out = m2;
  return true;
}

bool hl_c_memory_elem(Lower *cx, MirTy ty, MirTy *elem_out) {
  return hl_c_wrapper_arg(cx, ty, "CMemory", NULL, elem_out, NULL);
}

bool hl_c_errno_info(Lower *cx, MirTy ty, MirTy *inner_out, bool *is_last_out) {
  return hl_c_wrapper_arg(cx, ty, "CErrno", "CLastError", inner_out, is_last_out);
}

MirValue hl_c_memory_at(HirLowerCtx *hl, MirValue mem, MirValue idx, MirTy elem_ty) {
  const MirTyData *d = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, mem));
  const MirTypeDef *def = &hl->cx->module->type_defs.ptr[d->id];
  const MirValue len = hl_as_int(hl, mir_b_type_get(hl->b, mem, d->id, 0, def->fields[0].ty));
  const MirValue raw = mir_b_type_get(hl->b, mem, d->id, 1, def->fields[1].ty);
  return hl_checked_elem_ptr(hl, mir_b_opt_get(hl->b, raw, MIR_PTR), hl_as_int(hl, idx), len,
                             (int64_t)lower_c_mem(hl->cx->module, elem_ty).size);
}

bool hl_c_emit_mem_native(HirLowerCtx *hl, const HirTerm *t, MirValue recv, MirTy rty, MsSpan op, MirTy ret, MirValue *out) {
  MsSpan tname;
  if (!hl_c_module_type_name(hl->cx, rty, &tname)) return false;
  const bool is_cmem = ms_span_is_text(tname, "CMemory");
  if (is_cmem && ms_span_is_text(op, "get") && t->nargs == 2) {
    *out = hl_c_load_val(hl, hl_c_memory_at(hl, recv, hl_eval_op(hl, t->args[1], MIR_NONE, false), ret), ret);
    return true;
  }
  if (is_cmem && (ms_span_is_text(op, "set") || ms_span_is_text(op, MS_INDEX_SET)) && t->nargs == 3) {
    const MirValue idx = hl_eval_op(hl, t->args[1], MIR_NONE, false);
    const MirValue val = hl_eval_op(hl, t->args[2], MIR_NONE, false);
    const MirTy ety = mir_b_ty(hl->b, val);
    hl_c_store_val(hl, hl_c_memory_at(hl, recv, idx, ety), val, ety);
    *out = mir_b_unit(hl->b);
    return true;
  }
  if (!ms_span_is_text(op, "pointer") || t->nargs != 1 ||
      (!is_cmem && !ms_span_is_text(tname, "CStr") && !ms_span_is_text(tname, "CWStr"))) {
    return false;
  }
  const MirTyData *sd = mir_ty_data(hl->cx->module, rty);
  const MirTypeDef *def = &hl->cx->module->type_defs.ptr[sd->id];
  const uint32_t fidx = is_cmem ? 1u : 0u;
  const MirValue field = mir_b_type_get(hl->b, recv, sd->id, fidx, def->fields[fidx].ty);
  if (!is_cmem) {
    lower_buf_parts(hl->cx->module, hl->b, field, mir_b_ty(hl->b, field), out, NULL, NULL);
    return true;
  }
  LowerPick pick = lower_pick_begin(hl->b, mir_b_opt_is_some(hl->b, field), MIR_PTR, MM_BORROW);
  lower_pick_else(hl->b, &pick, mir_b_opt_get(hl->b, field, MIR_PTR));
  *out = lower_pick_end(
      hl->b, &pick,
      mir_b_emit2(hl->b, MOP_PtrAdd, mir_b_ptr_null(hl->b), mir_b_iconst(hl->b, 16), mir_imm_none(), MIR_PTR));
  return true;
}

bool hl_is_c_fn(const Lower *cx, MsSymbolId sym) {
  if (sym == 0) return false;
  const MsSpan mod = ms_names_span(cx->program->names, cx->program->modules.ptr[cx->program->symbols.ptr[sym].module].id);
  return ms_span_is_text(mod, "@std/c.ms");
}

void hl_emit_c_fn(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty) {
  const MsSpan nm = ms_names_span(hl->cx->program->names, hl->cx->program->symbols.ptr[sym].name);
  MirValue res = MIR_NONE;
  if (ms_span_is_text(nm, "c_size") || ms_span_is_text(nm, "c_align")) {
    const MirMemLayout lo = lower_c_mem(hl->cx->module, lower_type(hl->cx, hl->subst, call->type_args[0]));
    const int64_t v = (int64_t)(ms_span_is_text(nm, "c_size") ? lo.size : lo.align);
    res = dst_ty == MIR_UINT64 ? mir_b_emit0(hl->b, MOP_Const, mir_imm_int(v), MIR_UINT64) : mir_b_iconst(hl->b, v);
  } else if (ms_span_is_text(nm, "bytes_ptr") || ms_span_is_text(nm, "list_ptr")) {
    const MirValue seq = hl_eval_op(hl, hl_call_arg_op(t, call, 0), MIR_NONE, false);
    lower_buf_parts(hl->cx->module, hl->b, seq, mir_b_ty(hl->b, seq), &res, NULL, NULL);
    if (mir_b_ty(hl->b, res) != dst_ty && dst_ty == MIR_PTR) res = mir_b_opt_get(hl->b, res, MIR_PTR);
  } else if (ms_span_is_text(nm, "const_ptr_at") || ms_span_is_text(nm, "ptr_at")) {
    const MirValue base = hl_eval_op(hl, hl_call_arg_op(t, call, 0), MIR_NONE, false);
    const MirValue idx = hl_as_int(hl, hl_eval_op(hl, hl_call_arg_op(t, call, 1), MIR_NONE, false));
    const int64_t stride = (int64_t)lower_c_mem(hl->cx->module, lower_type(hl->cx, hl->subst, call->type_args[0])).size;
    res = hl_strided_ptr(hl->b, base, idx, stride);
  } else if (ms_span_is_text(nm, "pointer_to")) {
    res = hl_var_arg_addr(hl, hl_call_arg_op(t, call, 0).place);
  } else if (ms_span_is_text(nm, "c_fn")) {
    res = hl_emit_c_callback_addr(hl, t);
  } else if (ms_span_is_text(nm, "const_pointer_to")) {
    MirValue v = hl_eval_op(hl, hl_call_arg_op(t, call, 0), MIR_NONE, false);
    const MirTyData *vd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, v));
    if (vd != NULL && vd->is_opt && vd->elem == MIR_PTR) {
      v = mir_b_select(hl->b, mir_b_opt_is_some(hl->b, v), mir_b_opt_get(hl->b, v, MIR_PTR), mir_b_ptr_null(hl->b));
    }
    const MirValue slot = mir_b_slot(hl->b, mir_b_ty(hl->b, v));
    mir_b_store(hl->b, slot, v);
    res = slot;
  }
  hl_store_call_result(hl, t, res, dst_ty, true);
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
  const MirValue blob = mir_b_emit0(hl->b, MOP_Const, (MirImm){.tag = MI_INT, .a = 1, .i = (int64_t)hl->cx->module->blobs.len - 1}, dst_ty);
  ms_strbuild_free(&dec);
  hl_store_place(hl, t->dst, mir_b_clone(hl->b, blob, dst_ty));
  return true;
}

static void hl_close_array_elem(HirLowerCtx *hl, MirValue ep, MirValue val, MirTy aelem, uint32_t cl) {
  const bool owns = mir_needs_drop(hl->cx->module, aelem);
  const MirValue old = mir_b_load_or_take(hl->b, ep, aelem, owns);
  mir_b_store_or_put(hl->b, ep, val, owns);
  const MirValue slot = mir_b_slot_with(hl->b, aelem, old, owns);
  const MirFunc *cf = &hl->cx->module->funcs.ptr[cl];
  if (cf->has_slot_result) {
    const MirValue res = hl_emit_shielded_close_result(hl, cf->slot_result, slot);
    lower_close_check(hl->b, res);
    hl_emit_unwind_check(hl);
  } else {
    hl_call_void_rt(hl, "msrt_shield_enter");
    (void)mir_b_call1(hl->b, cl, slot);
    hl_call_void_rt(hl, "msrt_shield_exit");
    hl_emit_unwind_check(hl);
  }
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
  const MirValue ok = mir_b_emit2(hl->b, MOP_BoundsChk, hl_as_int(hl, hl_eval_op(hl, t->args[1], MIR_NONE, false)),
                                  mir_b_iconst(hl->b, (int64_t)alen), mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, ok);
  MirValue val = hl_eval_op(hl, t->args[2], aelem, true);
  MsTy arr_ms = t->args[0].place < hl->hfn->places.len ? hl->hfn->places.ptr[t->args[0].place].ty : MS_TY_NONE;
  if (arr_ms != MS_TY_NONE && hl->subst->count > 0) {
    arr_ms = ms_ty_subst(&hl->cx->program->types, arr_ms, hl->subst->vars, hl->subst->args, hl->subst->count);
  }
  if (arr_ms != MS_TY_NONE) arr_ms = ms_ty_unref(&hl->cx->program->types, arr_ms);
  const MsTy elem_ms = (arr_ms != MS_TY_NONE && ms_ty_is(&hl->cx->program->types, arr_ms, MS_BUILTIN_Array) &&
                        ms_ty_arg_count(&hl->cx->program->types, arr_ms) > 0)
                           ? ms_ty_args(&hl->cx->program->types, arr_ms)[0]
                           : MS_TY_NONE;
  const uint32_t elem_closer = elem_ms != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, elem_ms)
                                   ? lower_resource_closer(hl->cx, elem_ms, aelem)
                                   : MIR_NONE;
  const bool is_c_view = t->args[0].place < hl->hfn->places.len && hl_place_is_c_view(hl, t->args[0].place);
  if (mir_ty_data(hl->cx->module, rty)->kind == MK_ARRAY && !is_c_view) {
    MirValue arr = hl_deref_val(hl, hl_load_operand(hl, t->args[0], false, NULL), NULL);
    if (elem_closer != MIR_NONE) {
      const int64_t elem_stride = (int64_t)lower_type_mem(hl->cx->module, aelem).size;
      hl_close_array_elem(hl, hl_strided_ptr(hl->b, arr, ok, elem_stride), val, aelem, elem_closer);
    } else {
      mir_b_array_set(hl->b, arr, ok, val, aelem);
      if (mir_needs_drop(hl->cx->module, aelem)) hl_emit_unwind_check(hl);
    }
    return true;
  }
  MirTy addr_ty = MIR_VOID;
  MirValue base = hl_place_addr(hl, t->args[0].place, &addr_ty);
  const MirTyData *ad = addr_ty != MIR_NONE ? mir_ty_data(hl->cx->module, addr_ty) : NULL;
  if (ad != NULL && ad->kind == MK_REF) {
    base = base != MIR_NONE ? mir_b_load(hl->b, base, addr_ty)
                            : mir_b_use_var(hl->b, hl->vars[hl->hfn->places.ptr[t->args[0].place].root]);
  }
  const int64_t stride = (int64_t)(is_c_view || mir_is_c_struct(hl->cx->module, aelem)
                                       ? lower_c_mem(hl->cx->module, aelem).size
                                       : lower_type_mem(hl->cx->module, aelem).size);
  const MirValue ep = hl_strided_ptr(hl->b, base, ok, stride);
  if (elem_closer != MIR_NONE) {
    hl_close_array_elem(hl, ep, val, aelem, elem_closer);
  } else if (mir_needs_drop(hl->cx->module, aelem)) {
    const MirValue old = mir_b_take(hl->b, ep, aelem);
    mir_b_put(hl->b, ep, val);
    mir_b_drop(hl->b, old);
    hl_emit_unwind_check(hl);
  } else if (is_c_view || mir_is_c_struct(hl->cx->module, aelem)) {
    hl_c_store_val(hl, ep, val, aelem);
  } else {
    mir_b_store(hl->b, ep, val);
  }
  return true;
}

bool hl_emit_cfn_call(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty) {
  if (t->value.place == HIR_NO_PLACE) return false;
  MsTyTable *types = &hl->cx->program->types;
  const MsTy cty =
      ms_ty_subst(types, ms_facts_type(hl->facts, t->value.ast), hl->subst->vars, hl->subst->args, hl->subst->count);
  if (!ms_ty_is(types, cty, MS_BUILTIN_CFn) || ms_ty_arg_count(types, cty) != 1) return false;
  const MsTy sig = ms_ty_args(types, cty)[0];
  if (ms_ty_kind(types, sig) != MS_TY_FUNCTION || ms_ty_param_count(types, sig) != t->nargs) return false;
  const uint32_t n = t->nargs;
  MirParam *params = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirParam, (size_t)n + 1);
  MirValue *args = MS_ARENA_NEW_ARRAY(&hl->cx->module->arena, MirValue, (size_t)n + 1);
  params[0] = (MirParam){MIR_PTR, (uint8_t)MM_BORROW};
  args[0] = hl_eval_op(hl, t->value, MIR_NONE, false);
  for (uint32_t i = 0; i < n; i++) {
    const MirTy pty = lower_type(hl->cx, hl->subst, ms_ty_params(types, sig)[i].ty);
    params[i + 1] = (MirParam){pty, (uint8_t)MM_BORROW};
    args[i + 1] = hl_eval_op(hl, t->args[i], MIR_NONE, false);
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
  hl_emit_unwind_check(hl);
  if (t->dst != HIR_NO_PLACE) hl_store_call_result(hl, t, res, dst_ty, true);
  return true;
}

MirValue hl_emit_c_union_ctor(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty) {
  const MirValue slot = mir_b_slot(hl->b, dst_ty);
  for (uint32_t i = 0; i < call->arg_count; i++) {
    if (call->args[i].source != MS_ARG_WRITTEN) continue;
    const MirValue v = hl_eval_op(hl, t->args[0], MIR_NONE, true);
    hl_c_store_val(hl, slot, v, mir_b_ty(hl->b, v));
    break;
  }
  return mir_b_load(hl->b, slot, dst_ty);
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

static void hl_emit_unwind_check_slot(HirLowerCtx *hl, MirValue slot, MirTy slot_ty, MirValue extra) {
  if (hl->is_drop && !hl->stub->closer) return;
  if (hl->cx->unwinding == MIR_NONE) {
    hl->cx->unwinding =
        mir_extern_get(hl->cx->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  }
  const MirValue unw = mir_b_call_rt(hl->b, hl->cx->unwinding, NULL, 0);
  const MirBlock ok_bb = lower_branch_fail(hl->b, unw, true, true);
  if (extra != MIR_NONE && mir_needs_drop(hl->cx->module, mir_b_ty(hl->b, extra))) mir_b_drop(hl->b, extra);
  if (mir_needs_drop(hl->cx->module, slot_ty)) mir_b_drop(hl->b, mir_b_load(hl->b, slot, slot_ty));
  hl_emit_unwind_exit(hl);
  mir_b_switch_to(hl->b, ok_bb);
}

MirValue hl_emit_map_from_entries(HirLowerCtx *hl, MirValue entries_list, MirTy map_ty, bool unpack_pair) {
  MirValue map_v = hl_emit_empty_map(hl, map_ty);
  const MirTy lty = mir_b_ty(hl->b, entries_list);
  MirValue len = MIR_NONE;
  lower_buf_parts(hl->cx->module, hl->b, entries_list, lty, NULL, &len, NULL);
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
  const MirValue entry = mir_b_load(hl->b, hl_buf_slot(hl, entries_list, lty, idx, &ety), ety);
  if (unpack_pair) {
    const uint32_t eid = mir_ty_data(hl->cx->module, ety)->id;
    const MirTypeDef *edef = &hl->cx->module->type_defs.ptr[eid];
    MirValue k = mir_b_type_get(hl->b, entry, eid, 0, edef->fields[0].ty);
    MirValue v = mir_b_type_get(hl->b, entry, eid, 1, edef->fields[1].ty);
    const bool clone_k = af->params[1].mode == MM_MOVE && mir_needs_clone(hl->cx->module, edef->fields[0].ty);
    const bool clone_v = af->params[2].mode == MM_MOVE && mir_needs_clone(hl->cx->module, edef->fields[1].ty);
    if (clone_k) {
      k = mir_b_clone(hl->b, k, edef->fields[0].ty);
      if (mir_clone_can_unwind(hl->cx->module, edef->fields[0].ty)) {
        hl_emit_unwind_check_slot(hl, slot, map_ty, MIR_NONE);
      }
    }
    if (clone_v) {
      v = mir_b_clone(hl->b, v, edef->fields[1].ty);
      if (mir_clone_can_unwind(hl->cx->module, edef->fields[1].ty)) {
        hl_emit_unwind_check_slot(hl, slot, map_ty, clone_k ? k : MIR_NONE);
      }
    }
    const MirValue args[3] = {slot, k, v};
    (void)mir_b_call(hl->b, add_fn, args, 3);
  } else {
    MirValue ev = entry;
    if (af->params[1].mode == MM_MOVE && mir_needs_clone(hl->cx->module, ety)) {
      ev = mir_b_clone(hl->b, entry, ety);
      if (mir_clone_can_unwind(hl->cx->module, ety)) hl_emit_unwind_check_slot(hl, slot, map_ty, MIR_NONE);
    }
    (void)mir_b_call2(hl->b, add_fn, slot, ev);
  }
  hl_emit_unwind_check_slot(hl, slot, map_ty, MIR_NONE);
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
  HirLowerCtx mini = {.cx = cx, .facts = &cx->program->modules.ptr[item->module].facts,
                      .subst = &item->subst, .b = &b, .unwind_bb = MIR_NONE};
  MirValue val = hl_emit_literal_expr(&mini, item->module, item->expr, item->ty);
  if (val == MIR_NONE) {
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
    uint32_t nparams = 0;
    MirParam *mp = NULL;
    const uint32_t hslot = hl_build_default_thunk(cx, item->module, item->expr, prev, def, MS_TY_NONE, &item->subst,
                                                  MIR_VOID, item->ty, MS_NAME_EMPTY, NULL, NULL, NULL, &nparams, &mp);
    if (hslot == MIR_NONE) {
      (void)lower_install_built(cx, item->func, &b, false, MFK_NORMAL, ML_INTERNAL);
      return lower_fail(cx, "a field default could not be built");
    }
    MirValue *cargs = nparams > 0 ? MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, nparams) : NULL;
    const uint32_t rec_id = item->record != MIR_NONE ? mir_ty_data(cx->module, item->record)->id : 0;
    for (uint32_t k = 0; k < nparams; k++) {
      const MirValue fp = mir_b_ptr_field(&b, params[1], rec_id, k);
      cargs[k] = mp[k].ty == MIR_PTR ? fp : mir_b_load(&b, fp, mp[k].ty);
    }
    val = mir_b_call(&b, hslot, cargs, nparams);
    if (cx->unwinding == MIR_NONE) cx->unwinding = lower_rt_extern(cx, "msrt_unwinding", NULL, 0, MIR_BOOL, false);
    const MirBlock ok_bb = lower_branch_fail(&b, mir_b_call_rt(&b, cx->unwinding, NULL, 0), true, true);
    mir_b_ret(&b, MIR_NONE);
    mir_b_switch_to(&b, ok_bb);
  }
  mir_b_store_or_put(&b, params[0], val, mir_needs_drop(cx->module, item->ty));
  mir_b_ret(&b, MIR_NONE);
  return lower_install_built(cx, item->func, &b, true, MFK_NORMAL, ML_INTERNAL) ||
         lower_fail(cx, "a field default could not be built");
}

static MsTy hl_prim_ty(Lower *cx, MsBuiltin b, const char *text) {
  const MsName n = ms_names_intern(cx->program->names, ms_span_of_text(text));
  return ms_ty_intern(&cx->program->types, &(MsTyDesc){.name = n, .id = n, .kind = MS_TY_PRIMITIVE, .builtin = (uint8_t)b});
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
  MsCallArg cargs[16];
  MirTy local_tys[17];
  for (uint32_t i = 0; i <= nargs; i++) {
    const MirTy mty = i == 0 ? data_ty : (i < nargs ? mir_b_ty(b, args[i]) : sig->ret);
    local_tys[i] = mty;
    MsTy sty = i == 0 ? recv : lower_source_type(cx, mty);
    if (sty == MS_TY_NONE && mty == data_ty) sty = recv;
    if (sty == MS_TY_NONE && mty == MIR_INT) sty = hl_prim_ty(cx, MS_BUILTIN_Int, "Int");
    if (sty == MS_TY_NONE && mty == MIR_STR) sty = hl_prim_ty(cx, MS_BUILTIN_String, "String");
    if (sty == MS_TY_NONE && mty == MIR_BOOL) sty = hl_prim_ty(cx, MS_BUILTIN_Bool, "Bool");
    if (sty == MS_TY_NONE && mty == MIR_FLOAT) sty = hl_prim_ty(cx, MS_BUILTIN_Float, "Float");
    locals[i] = (HirLocalInfo){.ty = sty, .flags = i == 0 ? HIR_LF_SELF : 0};
    if (i < nargs) cargs[i] = (MsCallArg){.source = MS_ARG_WRITTEN};
  }
  const MsExpr fake_mem = {.kind = MS_E_MEMBER, .u.member.name = op_name};
  const MsRef fake_ref = {.kind = MS_REF_NATIVE, .owner = recv};
  const LowerSubst empty = {0};
  return hl_run_synthetic_native(cx, &cx->program->modules.ptr[0].facts, &empty, b, &fake_mem, &fake_ref, MS_TY_NONE,
                                 recv_slot, locals, cargs, local_tys, args, nargs, sig->ret, true);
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

MsTy hl_fn_param_ms(const Lower *cx, MsTy fn_ms, uint32_t idx) {
  if (fn_ms == MS_TY_NONE || ms_ty_kind(&cx->program->types, fn_ms) != MS_TY_FUNCTION) return MS_TY_NONE;
  return idx < ms_ty_param_count(&cx->program->types, fn_ms) ? ms_ty_params(&cx->program->types, fn_ms)[idx].ty : MS_TY_NONE;
}

MsTy hl_call_arg_ms(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t, const MsCall *call,
                    uint32_t fi) {
  if (call == NULL) return MS_TY_NONE;
  const bool is_mem = call->callee.kind == MS_REF_METHOD || call->callee.kind == MS_REF_OPERATION;
  if (is_mem && fi == 0 && facts != NULL && t != NULL && t->nargs > 0 && t->args[0].ast != 0) {
    MsTy raw = ms_facts_type(facts, t->args[0].ast);
    for (size_t ci = 0; ci < facts->conversions.len; ci++) {
      const MsConversion *c = &facts->conversions.ptr[ci];
      if (c->node == t->args[0].ast && (c->kind == MS_CONV_NARROW || c->kind == MS_CONV_DEREF)) raw = c->to;
    }
    return raw != MS_TY_NONE ? ms_ty_unref(&cx->program->types, lower_apply_subst(cx, subst, raw)) : MS_TY_NONE;
  }
  if (call->callee.kind == MS_REF_CASE && facts != NULL && t != NULL) {
    const MsTy raw_dst = ms_facts_type(facts, t->ast);
    const MsTy dst_ms = raw_dst != MS_TY_NONE ? lower_apply_subst(cx, subst, raw_dst) : MS_TY_NONE;
    const MsDef *def = dst_ms != MS_TY_NONE ? ms_check_def_of(cx->program, dst_ms) : NULL;
    if (def != NULL && call->callee.index < def->cases.len && fi < def->cases.ptr[call->callee.index].fields.len) {
      return ms_check_part_type(cx->program, dst_ms, def, def->cases.ptr[call->callee.index].fields.ptr[fi].ty);
    }
  }
  if (call->callee_ty != MS_TY_NONE) {
    const MsTy callee_ms = lower_apply_subst(cx, subst, call->callee_ty);
    const uint32_t pidx = is_mem ? fi - 1u : fi;
    const MsTy pms = hl_fn_param_ms(cx, callee_ms, pidx);
    if (pms != MS_TY_NONE) return pms;
  }
  if (fi < call->arg_count && call->args[fi].source == MS_ARG_WRITTEN && facts != NULL) {
    const MsNode node = call->args[fi].node.node;
    MsTy raw = node != 0 ? ms_facts_type(facts, node) : MS_TY_NONE;
    for (size_t ci = 0; node != 0 && ci < facts->conversions.len; ci++) {
      if (facts->conversions.ptr[ci].node == node) raw = facts->conversions.ptr[ci].to;
    }
    if (raw != MS_TY_NONE) return lower_apply_subst(cx, subst, raw);
  }
  return MS_TY_NONE;
}

static bool hl_is_lifted_opt(Lower *cx, MirTy ty, MsTy src_ms, MirTy *elem_out) {
  const MirTyData *d = mir_ty_data(cx->module, ty);
  if (d == NULL || !d->is_opt) return false;
  if (src_ms != MS_TY_NONE && lower_type(cx, NULL, src_ms) == d->elem) {
    *elem_out = d->elem;
    return true;
  }
  return false;
}

bool hl_type_has_closer(Lower *cx, MirTy ty, MsTy src_ms) {
  MirTy elem = MIR_NONE;
  if (hl_is_lifted_opt(cx, ty, src_ms, &elem)) return hl_type_has_closer(cx, elem, src_ms);
  if (src_ms != MS_TY_NONE && lower_type(cx, NULL, src_ms) != ty) src_ms = MS_TY_NONE;
  if (src_ms != MS_TY_NONE) return lower_resource_closer(cx, src_ms, ty) != MIR_NONE;
  const MsTy src = lower_source_type(cx, ty);
  if (src != MS_TY_NONE && lower_resource_closer(cx, src, ty) != MIR_NONE) return true;
  const MirTyData *d = mir_ty_data(cx->module, ty);
  if (d != NULL && d->is_opt) {
    const MsTy esrc = lower_source_type(cx, d->elem);
    if (esrc != MS_TY_NONE && lower_resource_closer(cx, esrc, d->elem) != MIR_NONE) return true;
  }
  return false;
}

bool hl_type_needs_release(Lower *cx, MirTy ty, MsTy src_ms) {
  return mir_needs_drop(cx->module, ty) || hl_type_has_closer(cx, ty, src_ms);
}

void hl_release_moved_param(Lower *cx, MirBuilder *b, MirValue val, MirTy ty, MsTy src_ms) {
  MirTy elem = MIR_NONE;
  if (hl_is_lifted_opt(cx, ty, src_ms, &elem)) {
    if (hl_type_has_closer(cx, elem, src_ms)) {
      const MirBlock some_bb = mir_b_new_block(b), done_bb = mir_b_new_block(b);
      mir_b_br_if(b, mir_b_opt_is_some(b, val), some_bb, NULL, 0, done_bb, NULL, 0);
      mir_b_seal_block(b, some_bb);
      mir_b_switch_to(b, some_bb);
      hl_release_moved_param(cx, b, mir_b_opt_unbox(b, val, elem), elem, src_ms);
      mir_b_jmp(b, done_bb);
      mir_b_seal_block(b, done_bb);
      mir_b_switch_to(b, done_bb);
      return;
    }
    if (mir_needs_drop(cx->module, ty)) mir_b_drop(b, val);
    return;
  }
  if (src_ms != MS_TY_NONE && lower_type(cx, NULL, src_ms) != ty) src_ms = MS_TY_NONE;
  const MsTy src = src_ms != MS_TY_NONE ? src_ms : lower_source_type(cx, ty);
  const uint32_t closer = src != MS_TY_NONE ? lower_resource_closer(cx, src, ty) : MIR_NONE;
  if (closer != MIR_NONE) {
    const MirValue slot = mir_b_slot_with(b, ty, val, mir_needs_drop(cx->module, ty));
    (void)mir_b_call_rt(b, lower_rt_extern(cx, "msrt_shield_enter", NULL, 0, MIR_VOID, false), NULL, 0);
    (void)mir_b_call1(b, closer, slot);
    (void)mir_b_call_rt(b, lower_rt_extern(cx, "msrt_shield_exit", NULL, 0, MIR_VOID, false), NULL, 0);
    return;
  }
  const MirTyData *d = mir_ty_data(cx->module, ty);
  if (src_ms == MS_TY_NONE && d != NULL && d->is_opt) {
    const MsTy esrc = lower_source_type(cx, d->elem);
    if (esrc != MS_TY_NONE && lower_resource_closer(cx, esrc, d->elem) != MIR_NONE) {
      const MirBlock some_bb = mir_b_new_block(b), done_bb = mir_b_new_block(b);
      mir_b_br_if(b, mir_b_opt_is_some(b, val), some_bb, NULL, 0, done_bb, NULL, 0);
      mir_b_seal_block(b, some_bb);
      mir_b_switch_to(b, some_bb);
      hl_release_moved_param(cx, b, mir_b_opt_unbox(b, val, d->elem), d->elem, esrc);
      mir_b_jmp(b, done_bb);
      mir_b_seal_block(b, done_bb);
      mir_b_switch_to(b, done_bb);
      return;
    }
  }
  if (mir_needs_drop(cx->module, ty)) mir_b_drop(b, val);
}

MirValue hl_ensure_fresh_iface_box(HirLowerCtx *hl, MirValue v, MirTy ty) {
  const MirInstList *il = &hl->b->func.blocks.ptr[hl->b->cur].insts;
  const MirInst *last = il->len > 0 && il->ptr[il->len - 1].res == v ? &il->ptr[il->len - 1] : NULL;
  const bool fresh = last != NULL && last->op == MOP_IfaceNew && !mir_iface_is_is(last) && !mir_iface_is_view(last);
  return fresh ? v : mir_b_emit1(hl->b, MOP_IfaceNew, v, mir_imm_none(), ty);
}
