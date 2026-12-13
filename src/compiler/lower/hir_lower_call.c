/* compiler/lower/hir_lower_call.c: HIR call, method, constructor, native, buf intrinsic, and extern lowering. */
#include "abi/status.h"
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

static bool is_len_or_empty_method(const MsCheckProgram *prog, const MsMethodEntry *entry, bool *is_empty_out) {
  if (entry == NULL || entry->source == NULL) return false;
  const MsSpan nm = ms_names_span(prog->names, entry->source->func.name);
  if (ms_span_is_text(nm, "length")) {
    if (is_empty_out != NULL) *is_empty_out = false;
    return true;
  }
  if (ms_span_is_text(nm, "is_empty")) {
    if (is_empty_out != NULL) *is_empty_out = true;
    return true;
  }
  return false;
}

static const MsExpr *hl_default_expr(Lower *cx, const MsCall *call, uint32_t param_idx) {
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_FN && param_idx < decl->u.fn.params.len) {
      return decl->u.fn.params.ptr[param_idx]->def;
    }
  } else if (call->constructor) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_TYPE && param_idx < decl->u.type.fields.len) {
      return decl->u.type.fields.ptr[param_idx]->def;
    }
  } else if (call->callee.kind == MS_REF_CASE) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_ENUM && call->callee.index < decl->u.enumeration.cases.len &&
        param_idx < decl->u.enumeration.cases.ptr[call->callee.index]->fields.len) {
      return decl->u.enumeration.cases.ptr[call->callee.index]->fields.ptr[param_idx]->def;
    }
  } else if (call->callee.kind == MS_REF_METHOD && param_idx > 0) {
    const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
    if (entry != NULL && entry->source != NULL && param_idx - 1 < entry->source->func.params.len) {
      return entry->source->func.params.ptr[param_idx - 1]->def;
    }
  }
  return NULL;
}

static MirTy hl_default_param_mty(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsCall *call,
                                  const HirTerm *t, uint32_t i) {
  if (call->constructor) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    if (d != NULL && d->kind == MK_TYPE && i < cx->module->type_defs.ptr[d->id].nfields) {
      return cx->module->type_defs.ptr[d->id].fields[i].ty;
    }
    return MIR_NONE;
  }
  if (call->callee.kind == MS_REF_CASE) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    if (d != NULL && d->kind == MK_ALT && !d->is_opt && call->callee.index < cx->module->alts.ptr[d->id].ncases &&
        i < cx->module->alts.ptr[d->id].cases[call->callee.index].nfields) {
      return cx->module->alts.ptr[d->id].cases[call->callee.index].fields[i].ty;
    }
    return MIR_NONE;
  }
  if (call->callee_ty != MS_TY_NONE && i < ms_ty_param_count(&cx->program->types, call->callee_ty)) {
    return lower_type(cx, subst, ms_ty_params(&cx->program->types, call->callee_ty)[i].ty);
  }
  return MIR_NONE;
}

typedef enum HlNativeKind {
  HLN_NONE,
  HLN_LEN,
  HLN_EMPTY,
  HLN_CLONE,
  HLN_INT_CONV,
  HLN_INT_NARROW,
  HLN_INT_TO_FLOAT,
  HLN_F32_WIDEN,
  HLN_INT_COMPARE,
  HLN_INT_ABS,
  HLN_INT_SIGN,
  HLN_INT_RADIX,
  HLN_TO_STRING,
  HLN_FLOAT_NAN,
  HLN_FLOAT_FINITE,
  HLN_FLOAT_ABS,
  HLN_FLOAT_SIGN,
  HLN_FLOAT_COMPARE,
  HLN_FLOAT_TRUNC_INT,
  HLN_STR_STARTS,
  HLN_STR_ENDS,
  HLN_STR_CONTAINS,
  HLN_STR_EQ,
  HLN_STR_CMP,
  HLN_STR_VIEW_BYTES,
  HLN_PTR_READ,
  HLN_PTR_WRITE,
  HLN_PTR_IDENTITY,
  HLN_PTR_ADDR,
  HLN_PTR_EQ
} HlNativeKind;

static bool is_int_conv_name(MsSpan nm) {
  static const char *const NAMES[] = {"to_int",    "to_int8",   "to_int16",  "to_int32",  "to_int64",
                                      "to_uint8",  "to_uint16", "to_uint32", "to_uint64"};
  for (size_t i = 0; i < MS_COUNT_OF(NAMES); i++) {
    if (ms_span_is_text(nm, NAMES[i])) return true;
  }
  return false;
}

static HlNativeKind classify_native_call(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                                         MirTy recv_mty, const HirTerm *t) {
  if (t->expr == NULL || t->expr->kind != MS_E_CALL || t->expr->u.call.callee == NULL ||
      t->expr->u.call.callee->kind != MS_E_MEMBER || t->nargs < 1) {
    return HLN_NONE;
  }
  const MirTy rty = hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty);
  if (rty == MIR_NONE) return HLN_NONE;
  const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
  if (dst_ty == MIR_NONE) return HLN_NONE;
  const MsSpan nm = ms_names_span(cx->program->names, t->expr->u.call.callee->u.member.name);
  if (t->nargs == 1 && ms_span_is_text(nm, "clone") && dst_ty == rty) return HLN_CLONE;
  if (t->nargs == 1 && ms_span_is_text(nm, "to_string") && dst_ty == MIR_STR &&
      (rty == MIR_STR || rty == MIR_BOOL || hl_ty_is_float(rty) || hl_ty_is_int_or_bool(cx->module, rty))) {
    return HLN_TO_STRING;
  }
  if (hl_ty_is_int_or_bool(cx->module, rty) && rty != MIR_BOOL) {
    if (t->nargs == 2 && ms_span_is_text(nm, "compare") && dst_ty == MIR_INT &&
        hl_place_mty(cx, subst, hfn, t->args[1].place, recv_mty) == rty) {
      return HLN_INT_COMPARE;
    }
    if (t->nargs == 1 && ms_span_is_text(nm, "abs") && dst_ty == rty && rty == MIR_INT) return HLN_INT_ABS;
    if (t->nargs == 1 && ms_span_is_text(nm, "sign") && rty != MIR_UINT64 &&
        hl_ty_is_int_or_bool(cx->module, dst_ty) && dst_ty != MIR_BOOL) {
      return HLN_INT_SIGN;
    }
    if (t->nargs == 1 && dst_ty == MIR_STR && (ms_span_is_text(nm, "to_hex") || ms_span_is_text(nm, "to_binary"))) {
      return HLN_INT_RADIX;
    }
    if (t->nargs == 1 && (ms_span_is_text(nm, "to_float") || ms_span_is_text(nm, "to_float32")) &&
        hl_ty_is_float(dst_ty)) {
      return HLN_INT_TO_FLOAT;
    }
    if (t->nargs == 1 && is_int_conv_name(nm)) {
      const MirTyData *dd = mir_ty_data(cx->module, dst_ty);
      if (dd != NULL && dd->is_opt && hl_ty_is_int_or_bool(cx->module, dd->elem) && dd->elem != MIR_BOOL) {
        return HLN_INT_NARROW;
      }
      if (dd != NULL && !dd->is_opt && hl_ty_is_int_or_bool(cx->module, dst_ty) && dst_ty != MIR_BOOL) {
        return HLN_INT_CONV;
      }
    }
  }
  if (hl_ty_is_float(rty)) {
    if (t->nargs == 1 && rty == MIR_FLOAT32 && dst_ty == MIR_FLOAT &&
        (ms_span_is_text(nm, "to_float") || ms_span_is_text(nm, "to_float64"))) {
      return HLN_F32_WIDEN;
    }
    if (t->nargs == 1 && ms_span_is_text(nm, "is_nan") && dst_ty == MIR_BOOL) return HLN_FLOAT_NAN;
    if (t->nargs == 1 && ms_span_is_text(nm, "is_finite") && dst_ty == MIR_BOOL) return HLN_FLOAT_FINITE;
    if (t->nargs == 1 && ms_span_is_text(nm, "abs") && dst_ty == rty) return HLN_FLOAT_ABS;
    if (t->nargs == 1 && ms_span_is_text(nm, "sign") && dst_ty == rty) return HLN_FLOAT_SIGN;
    const MirTyData *dd = mir_ty_data(cx->module, dst_ty);
    if (t->nargs == 1 && ms_span_is_text(nm, "truncate_to_int") && dd != NULL && dd->is_opt && dd->elem == MIR_INT) {
      return HLN_FLOAT_TRUNC_INT;
    }
    if (t->nargs == 2 && ms_span_is_text(nm, "compare") && dst_ty == MIR_INT &&
        hl_place_mty(cx, subst, hfn, t->args[1].place, recv_mty) == rty) {
      return HLN_FLOAT_COMPARE;
    }
  }
  if (rty == MIR_PTR) {
    if (t->nargs == 1 && ms_span_is_text(nm, "read") && (mir_is_scalar(cx->module, dst_ty) || dst_ty == MIR_PTR)) {
      return HLN_PTR_READ;
    }
    if (t->nargs == 2 && ms_span_is_text(nm, "write") && dst_ty == MIR_VOID) {
      const MirTy vty = hl_place_mty(cx, subst, hfn, t->args[1].place, recv_mty);
      if (mir_is_scalar(cx->module, vty) || vty == MIR_PTR) return HLN_PTR_WRITE;
    }
    if (t->nargs == 1 && (ms_span_is_text(nm, "as_const") || ms_span_is_text(nm, "to_fn")) && dst_ty == MIR_PTR) {
      return HLN_PTR_IDENTITY;
    }
    if (t->nargs == 1 && ms_span_is_text(nm, "address") && dst_ty == MIR_UINT64) return HLN_PTR_ADDR;
    if (t->nargs == 2 && ms_span_is_text(nm, "equals") && dst_ty == MIR_BOOL &&
        hl_place_mty(cx, subst, hfn, t->args[1].place, recv_mty) == MIR_PTR) {
      return HLN_PTR_EQ;
    }
  }
  if (rty == MIR_STR && t->nargs == 1 && ms_span_is_text(nm, "view_bytes")) {
    const MirTyData *dd = mir_ty_data(cx->module, dst_ty);
    if (dd != NULL && dd->kind == MK_TYPE && cx->module->type_defs.ptr[dd->id].bytes) return HLN_STR_VIEW_BYTES;
  }
  if (rty == MIR_STR && t->nargs == 2 && hl_place_mty(cx, subst, hfn, t->args[1].place, recv_mty) == MIR_STR) {
    if (dst_ty == MIR_BOOL) {
      if (ms_span_is_text(nm, "starts_with")) return HLN_STR_STARTS;
      if (ms_span_is_text(nm, "ends_with")) return HLN_STR_ENDS;
      if (ms_span_is_text(nm, "contains")) return HLN_STR_CONTAINS;
      if (ms_span_is_text(nm, "equals")) return HLN_STR_EQ;
    }
    if (dst_ty == MIR_INT && ms_span_is_text(nm, "compare")) return HLN_STR_CMP;
  }
  if (t->nargs != 1) return HLN_NONE;
  const MirTyData *rd = mir_ty_data(cx->module, rty);
  const bool is_seq = (rd != NULL && rd->kind == MK_TYPE && cx->module->type_defs.ptr[rd->id].bytes) ||
                      mir_ty_is_list(cx->module, rty, NULL);
  if (rty != MIR_STR && !is_seq) return HLN_NONE;
  if (ms_span_is_text(nm, "length")) return HLN_LEN;
  if (ms_span_is_text(nm, "is_empty")) return HLN_EMPTY;
  return HLN_NONE;
}

static bool hl_is_raw_buf_fn(const Lower *cx, MsSymbolId sym) {
  if (sym == 0) return false;
  const MsSpan mod = ms_names_span(cx->program->names, cx->program->modules.ptr[cx->program->symbols.ptr[sym].module].id);
  return ms_span_is_text(mod, "@std/internal/runtime/buf.ms");
}

static bool hl_is_c_fn(const Lower *cx, MsSymbolId sym) {
  if (sym == 0) return false;
  const MsSpan mod = ms_names_span(cx->program->names, cx->program->modules.ptr[cx->program->symbols.ptr[sym].module].id);
  return ms_span_is_text(mod, "@std/c.ms");
}

static bool hl_plain_extern_ty(const MirModule *m, MirTy ty, bool allow_void) {
  if (ty == MIR_NONE) return false;
  if (ty == MIR_VOID) return allow_void;
  if (ty == MIR_PTR || ty == MIR_STR || mir_is_scalar(m, ty)) return true;
  const MirTyData *d = mir_ty_data(m, ty);
  return d != NULL && d->is_opt && d->elem == MIR_PTR;
}

static bool hl_plain_extern_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                                      MirTy recv_mty, const HirTerm *t, const MsCall *call, MsSymbolId sym) {
  const MsSymbol *s = &cx->program->symbols.ptr[sym];
  if (s->native != MS_NATIVE_EXTERN || s->decl == NULL || s->decl->kind != MS_D_FN || s->decl->u.fn.variadic) {
    return false;
  }
  if (call->type_arg_count != 0 || call->arg_count != t->nargs || s->decl->u.fn.type_params.len != 0) return false;
  const MsSpan nm = ms_names_span(cx->program->names, s->name);
  if (ms_span_is_text(nm, "msstd_embed_bytes") || ms_own_declared_view_result(cx->program, &call->callee)) return false;
  const MirTy ret = lower_type(cx, subst, ms_facts_type(facts, t->ast));
  if (ret == MIR_NONE) return false;
  const bool bundled = s->module < cx->program->modules.len && !ms_check_is_user_module(cx->program, s->module);
  uint32_t alt = 0;
  const MirTyData *rd = mir_ty_data(cx->module, ret);
  const bool is_status_res = bundled && lower_result_def(cx->module, ret, &alt);
  const bool is_status_opt = bundled && !is_status_res && rd != NULL && rd->is_opt && rd->elem != MIR_PTR;
  if (is_status_res) {
    if (lower_find_std_fn(cx, ms_span_of_text("msstd_status_error"), false) == NULL || call->arg_count + 2 > 14) {
      return false;
    }
  } else if (is_status_opt) {
    if (call->arg_count + 1 > 14) return false;
  } else if (!hl_plain_extern_ty(cx->module, ret, true)) {
    return false;
  }
  for (uint32_t i = 0; i < call->arg_count; i++) {
    if ((call->args[i].flags & MS_PARAM_MOVE) != 0) return false;
    const bool is_var = (call->args[i].flags & MS_PARAM_VAR) != 0;
    const MirTy aty = hl_place_mty(cx, subst, hfn, t->args[i].place, recv_mty);
    if (is_var) {
      if (aty == MIR_NONE || aty == MIR_VOID) return false;
    } else if (!hl_plain_extern_ty(cx->module, aty, false)) {
      return false;
    }
  }
  return true;
}

static uint32_t hl_operation_index(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t,
                                   uint32_t index) {
  if (t->expr == NULL || t->expr->kind != MS_E_CALL || t->expr->u.call.callee == NULL ||
      t->expr->u.call.callee->kind != MS_E_MEMBER) {
    return index;
  }
  const MsExpr *callee = t->expr->u.call.callee;
  const MsTy raw = ms_facts_type(facts, callee->u.member.left->id);
  const MsTy recv = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count)
                                      : MS_TY_NONE;
  if (recv == MS_TY_NONE) return index;
  const MsTyRow *row = ms_ty_row(&cx->program->types, recv);
  const MsDef *def = row->def != 0 ? ms_defs_get(&cx->program->defs, row->def) : NULL;
  for (uint32_t at = 0; def != NULL && at < def->operations.len; at++) {
    if (def->operations.ptr[at].name == callee->u.member.name) return at;
  }
  return index;
}

bool hl_call_supported(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn,
                       MirTy recv_mty, const HirTerm *t) {
  if (t->expr == NULL) return false;
  const MsCall *call = ms_facts_call(facts, t->ast);
  if (call == NULL) return false;
  uint32_t written = 0;
  for (uint32_t i = 0; i < call->arg_count; i++) {
    if (call->args[i].source == MS_ARG_WRITTEN) {
      written++;
      if (!hl_conv_supported(cx, facts, subst, call->args[i].node.node)) return false;
    } else if (call->args[i].source == MS_ARG_DEFAULT) {
      const MsExpr *def = hl_default_expr(cx, call, i);
      const MirTy mty = hl_default_param_mty(cx, facts, subst, call, t, i);
      if (mty == MIR_NONE || !hl_literal_expr_supported(cx, def, mty)) return false;
    } else {
      return false;
    }
  }
  if (written != t->nargs) return false;
  if (!hl_conv_supported(cx, facts, subst, t->ast)) return false;
  if (call->callee.kind == MS_REF_CASE) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    return d != NULL && d->kind == MK_ALT;
  }
  if (call->constructor) {
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    const MirTyData *d = dst_ty != MIR_NONE ? mir_ty_data(cx->module, dst_ty) : NULL;
    if (d == NULL || d->kind != MK_TYPE || cx->module->type_defs.ptr[d->id].c_union) return false;
    if (cx->module->type_defs.ptr[d->id].bytes || mir_ty_is_list(cx->module, dst_ty, NULL) ||
        mir_ty_is_map_or_set(cx->module, dst_ty)) {
      return hl_collection_ctor_supported(cx, facts, subst, hfn, recv_mty, t, call, dst_ty);
    }
    return cx->module->type_defs.ptr[d->id].nfields == call->arg_count;
  }
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
    if (sym == 0) return false;
    const MsDecl *decl = cx->program->symbols.ptr[sym].decl;
    if (decl == NULL || decl->kind != MS_D_FN) return false;
    if (decl->u.fn.external) return hl_plain_extern_supported(cx, facts, subst, hfn, recv_mty, t, call, sym);
    if (decl->u.fn.deferred) {
      if (call->arg_count != t->nargs) return false;
      const MsSpan nm = ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name);
      if (hl_is_raw_buf_fn(cx, sym) && call->type_arg_count == 1) {
        return (ms_span_is_text(nm, "buf_elem_size") && t->nargs == 0) ||
               ((ms_span_is_text(nm, "buf_slot_at") || ms_span_is_text(nm, "buf_view_at")) && t->nargs == 3) ||
               ((ms_span_is_text(nm, "buf_take_slot") || ms_span_is_text(nm, "buf_slot_hash") ||
                 ms_span_is_text(nm, "buf_clone_val")) &&
                t->nargs == 1) ||
               (ms_span_is_text(nm, "buf_put_slot") && t->nargs == 2);
      }
      if (hl_is_c_fn(cx, sym)) {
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
      }
      return false;
    }
    return decl->u.fn.body.len > 0;
  }
  if (call->callee.kind == MS_REF_NATIVE) {
    return call->arg_count == t->nargs && classify_native_call(cx, facts, subst, hfn, recv_mty, t) != HLN_NONE;
  }
  if (call->callee.kind == MS_REF_METHOD && t->nargs >= 1) {
    const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
    if (entry == NULL || entry->source == NULL) return false;
    const MirTy rty = hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty);
    const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(cx->module, rty) : NULL;
    const bool is_seq = (rd != NULL && rd->kind == MK_TYPE && cx->module->type_defs.ptr[rd->id].bytes) ||
                        mir_ty_is_list(cx->module, rty, NULL);
    if (entry->source->func.external) {
      if (!entry->source->mutating && t->nargs == 1 && call->arg_count == 1 &&
          is_len_or_empty_method(cx->program, entry, NULL) && (rty == MIR_STR || is_seq)) {
        return true;
      }
      return false;
    }
    return !entry->source->func.deferred && entry->source->func.body.len > 0;
  }
  if (call->callee.kind == MS_REF_OPERATION && t->nargs >= 1 && call->arg_count == t->nargs) {
    const MirTy rty = hl_place_mty(cx, subst, hfn, t->args[0].place, recv_mty);
    const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(cx->module, rty) : NULL;
    if (rd == NULL || rd->kind != MK_IFACE) return false;
    const MirIfaceDef *iface = &cx->module->ifaces.ptr[rd->id];
    const uint32_t idx = hl_operation_index(cx, facts, subst, t, call->callee.index);
    const MirTy dst_ty = lower_type(cx, subst, ms_facts_type(facts, t->ast));
    if (idx >= iface->nmethods || iface->methods[idx].nparams != call->arg_count || iface->methods[idx].ret != dst_ty) {
      return false;
    }
    for (uint32_t i = 0; i < call->arg_count; i++) {
      if ((call->args[i].flags & MS_PARAM_VAR) != 0) return false;
    }
    return true;
  }
  if (t->value.place != HIR_NO_PLACE && call->arg_count == t->nargs) {
    const MirTy cty = hl_place_mty(cx, subst, hfn, t->value.place, recv_mty);
    const MirTyData *cd = cty != MIR_NONE ? mir_ty_data(cx->module, cty) : NULL;
    if (cd != NULL && cd->kind == MK_FN && cd->nargs == call->arg_count) {
      if (!hl_conv_supported(cx, facts, subst, t->value.ast)) return false;
      for (uint32_t i = 0; i < cd->nargs; i++) {
        if (mir_param_is_var(cd->owned, i)) return false;
      }
      return true;
    }
  }
  return false;
}

static HirOperand hl_call_arg_op(const HirTerm *t, const MsCall *call, uint32_t param_idx) {
  const MsNode target = call->args[param_idx].node.node;
  for (uint32_t j = 0; j < t->nargs; j++) {
    if (t->args[j].ast == target) return t->args[j];
  }
  return t->args[param_idx < t->nargs ? param_idx : 0];
}

static void hl_emit_len_or_empty(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty, bool is_empty) {
  const MirValue recv = hl_apply_conv(hl, t->args[0].ast, hl_load_operand(hl, t->args[0], false, NULL), false);
  const MirTy rty = mir_b_ty(hl->b, recv);
  MirValue len = MIR_NONE;
  if (rty == MIR_STR) {
    len = mir_b_emit1(hl->b, MOP_StrBytes, recv, mir_imm_none(), MIR_INT);
  } else {
    const MirTyData *d = mir_ty_data(hl->cx->module, rty);
    const MirValue buf = mir_b_type_get(hl->b, recv, d->id, 0, hl->cx->module->type_defs.ptr[d->id].fields[0].ty);
    const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
    const MirValue raw = mir_b_type_get(hl->b, buf, bd->id, 1, hl->cx->module->type_defs.ptr[bd->id].fields[1].ty);
    len = mir_b_ty(hl->b, raw) == MIR_INT ? raw : mir_b_emit1(hl->b, MOP_Conv, raw, mir_imm_none(), MIR_INT);
  }
  const MirValue res = is_empty ? mir_b_icmp(hl->b, MCC_EQ, len, mir_b_iconst(hl->b, 0))
                                : (dst_ty == MIR_INT ? len : mir_b_emit1(hl->b, MOP_Conv, len, mir_imm_none(), dst_ty));
  hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, res, true));
}

void hl_emit_unwind_check(HirLowerCtx *hl) {
  if (hl->cx->unwinding == MIR_NONE) {
    hl->cx->unwinding = mir_extern_get(hl->cx->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
  }
  const MirBlock unwind = mir_b_new_block(hl->b);
  const MirBlock cont = mir_b_new_block(hl->b);
  mir_b_cond(hl->b, mir_b_call_rt(hl->b, hl->cx->unwinding, NULL, 0), unwind, cont);
  mir_b_seal_block(hl->b, unwind);
  mir_b_seal_block(hl->b, cont);
  mir_b_switch_to(hl->b, unwind);
  lower_ret_undef(hl->b, false);
  mir_b_switch_to(hl->b, cont);
}

static MirValue hl_as_int(HirLowerCtx *hl, MirValue v) {
  return mir_b_ty(hl->b, v) == MIR_INT ? v : mir_b_emit1(hl->b, MOP_Conv, v, mir_imm_none(), MIR_INT);
}

static MirValue hl_buf_checked_slot(HirLowerCtx *hl, MirValue base_opt, MirValue bound, MirValue idx, MirTy elem) {
  const MirValue checked = mir_b_emit2(hl->b, MOP_BoundsChk, hl_as_int(hl, idx), hl_as_int(hl, bound), mir_imm_none(), MIR_INT);
  hl_emit_unwind_check(hl);
  const MirValue base = mir_b_ty(hl->b, base_opt) == MIR_PTR ? base_opt : mir_b_opt_get(hl->b, base_opt, MIR_PTR);
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const int64_t bytes = (int64_t)mir_type_mem(&l, elem).size;
  mir_layouts_free(&l);
  return mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, checked, mir_b_iconst(hl->b, bytes)),
                     mir_imm_none(), MIR_PTR);
}

static void hl_emit_raw_buf(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty) {
  const MsSpan nm = ms_names_span(hl->cx->program->names, hl->cx->program->symbols.ptr[sym].name);
  const MirTy elem = lower_type(hl->cx, hl->subst, call->type_args[0]);
  MirValue a[3] = {MIR_NONE, MIR_NONE, MIR_NONE};
  const bool put = ms_span_is_text(nm, "buf_put_slot");
  for (uint32_t i = 0; i < t->nargs; i++) {
    const HirOperand op = hl_call_arg_op(t, call, i);
    const bool owned = put && i == 1;
    a[i] = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, owned, NULL), owned);
  }
  MirValue res = MIR_NONE;
  if (ms_span_is_text(nm, "buf_elem_size")) {
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const int64_t bytes = (int64_t)mir_type_mem(&l, elem).size;
    mir_layouts_free(&l);
    res = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(bytes), MIR_UINT64);
  } else if (ms_span_is_text(nm, "buf_slot_at")) {
    res = hl_buf_checked_slot(hl, a[0], a[1], a[2], elem);
  } else if (ms_span_is_text(nm, "buf_view_at")) {
    res = mir_b_load(hl->b, hl_buf_checked_slot(hl, a[0], a[1], a[2], elem), elem);
    if (mir_needs_drop(hl->cx->module, elem)) res = mir_b_clone(hl->b, res, elem);
  } else if (ms_span_is_text(nm, "buf_take_slot")) {
    res = mir_b_take(hl->b, a[0], elem);
  } else if (put) {
    mir_b_store_or_put(hl->b, a[0], a[1], mir_needs_drop(hl->cx->module, elem));
    return;
  } else if (ms_span_is_text(nm, "buf_slot_hash")) {
    res = mir_b_load(hl->b, a[0], MIR_UINT64);
  } else if (ms_span_is_text(nm, "buf_clone_val")) {
    res = mir_needs_drop(hl->cx->module, elem) ? mir_b_clone(hl->b, a[0], elem) : a[0];
  }
  if (dst_ty != MIR_VOID && res != MIR_NONE) hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, res, true));
}

static MirValue hl_order_val(MirBuilder *b, MirValue gt, MirValue lt) {
  return mir_b_select(b, gt, mir_b_iconst(b, 1), mir_b_select(b, lt, mir_b_iconst(b, -1), mir_b_iconst(b, 0)));
}

static MirValue hl_float_const(MirBuilder *b, double v, MirTy ty) {
  MirImm imm = {.tag = MI_FLOAT};
  __builtin_memcpy(&imm.i, &v, sizeof v);
  return mir_b_emit0(b, MOP_Const, imm, ty);
}

static void hl_emit_native(HirLowerCtx *hl, const HirTerm *t, MirTy dst_ty, HlNativeKind nk) {
  if (nk == HLN_LEN || nk == HLN_EMPTY) {
    hl_emit_len_or_empty(hl, t, dst_ty, nk == HLN_EMPTY);
    return;
  }
  const MirValue recv = hl_apply_conv(hl, t->args[0].ast, hl_load_operand(hl, t->args[0], false, NULL), false);
  const MirTy rty = mir_b_ty(hl->b, recv);
  MirValue res = MIR_NONE;
  if (nk == HLN_CLONE) {
    res = mir_needs_drop(hl->cx->module, rty) ? mir_b_clone(hl->b, recv, rty) : recv;
  } else if (nk == HLN_TO_STRING) {
    if (rty == MIR_STR) {
      res = mir_b_clone(hl->b, recv, MIR_STR);
    } else {
      const char *rt = rty == MIR_BOOL ? "msrt_bool_to_string"
                       : rty == MIR_FLOAT ? "msrt_float_to_string"
                       : rty == MIR_FLOAT32 ? "msrt_float32_to_string"
                       : rty == MIR_UINT64 ? "msrt_uint_to_string" : "msrt_int_to_string";
      const MirTy pty = (rty == MIR_BOOL || rty == MIR_FLOAT || rty == MIR_FLOAT32 || rty == MIR_UINT64) ? rty : MIR_INT;
      const MirValue arg = rty == pty ? recv : mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), pty);
      const MirParam p = {pty, (uint8_t)MM_BORROW};
      res = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, rt, &p, 1, MIR_STR, false), &arg, 1);
    }
  } else if (nk == HLN_INT_CONV || nk == HLN_F32_WIDEN) {
    res = rty == dst_ty ? recv : mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), dst_ty);
  } else if (nk == HLN_INT_NARROW) {
    res = mir_b_emit1(hl->b, MOP_Cast, recv, mir_imm_cast(MCA_NARROW_OPT, 0), dst_ty);
  } else if (nk == HLN_INT_TO_FLOAT) {
    res = mir_b_emit1(hl->b, MOP_Cast, recv, mir_imm_cast(rty == MIR_UINT64 ? MCA_U2F : MCA_I2F, 0), dst_ty);
  } else if (nk == HLN_INT_COMPARE) {
    const MirValue arg = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], false, NULL), false);
    const bool uns = hl_ty_is_unsigned(hl->cx->module, rty);
    res = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_ICmp, recv, arg, mir_imm_cc(uns ? MCC_UGT : MCC_GT), MIR_BOOL),
                       mir_b_emit2(hl->b, MOP_ICmp, recv, arg, mir_imm_cc(uns ? MCC_ULT : MCC_LT), MIR_BOOL));
  } else if (nk == HLN_INT_ABS) {
    const MirValue z = mir_b_iconst(hl->b, 0);
    res = mir_b_select(hl->b, mir_b_icmp(hl->b, MCC_LT, recv, z),
                       mir_b_emit2(hl->b, MOP_ISubChk, z, recv, mir_imm_none(), MIR_INT), recv);
  } else if (nk == HLN_INT_SIGN) {
    const MirValue z = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), rty);
    const bool uns = hl_ty_is_unsigned(hl->cx->module, rty);
    const MirValue ord = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_ICmp, recv, z, mir_imm_cc(uns ? MCC_UGT : MCC_GT), MIR_BOOL),
                                      mir_b_emit2(hl->b, MOP_ICmp, recv, z, mir_imm_cc(uns ? MCC_ULT : MCC_LT), MIR_BOOL));
    res = dst_ty == MIR_INT ? ord : mir_b_emit1(hl->b, MOP_Conv, ord, mir_imm_none(), dst_ty);
  } else if (nk == HLN_INT_RADIX) {
    const MsSpan nm = ms_names_span(hl->cx->program->names, t->expr->u.call.callee->u.member.name);
    const int64_t radix = ms_span_is_text(nm, "to_hex") ? 16 : 2;
    const MirTy ity = rty == MIR_UINT64 ? MIR_UINT64 : MIR_INT;
    const MirValue val = rty == ity ? recv : mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), ity);
    const MirValue slot = mir_b_slot(hl->b, MIR_STR);
    const MirParam p[3] = {{ity, (uint8_t)MM_BORROW}, {MIR_INT, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue a[3] = {val, mir_b_iconst(hl->b, radix), slot};
    (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, ity == MIR_UINT64 ? "msrt_uint_to_string_radix" : "msrt_int_to_string_radix",
                                               p, 3, MIR_UINT8, false),
                        a, 3);
    res = mir_b_take(hl->b, slot, MIR_STR);
  } else if (nk == HLN_FLOAT_NAN) {
    res = mir_b_emit2(hl->b, MOP_FCmp, recv, recv, mir_imm_cc(MCC_NE), MIR_BOOL);
  } else if (nk == HLN_FLOAT_FINITE) {
    const MirValue diff = mir_b_emit2(hl->b, MOP_FBin, recv, recv, mir_imm_kind(MFB_SUB), rty);
    res = mir_b_emit2(hl->b, MOP_FCmp, diff, hl_float_const(hl->b, 0.0, rty), mir_imm_cc(MCC_EQ), MIR_BOOL);
  } else if (nk == HLN_FLOAT_ABS) {
    res = mir_b_emit1(hl->b, MOP_FUn, recv, mir_imm_kind(MFU_ABS), rty);
  } else if (nk == HLN_FLOAT_SIGN) {
    const MirValue z = hl_float_const(hl->b, 0.0, rty);
    res = mir_b_select(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, z, mir_imm_cc(MCC_GT), MIR_BOOL),
                       hl_float_const(hl->b, 1.0, rty),
                       mir_b_select(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, z, mir_imm_cc(MCC_LT), MIR_BOOL),
                                    hl_float_const(hl->b, -1.0, rty), recv));
  } else if (nk == HLN_FLOAT_COMPARE) {
    const MirValue arg = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], false, NULL), false);
    const MirValue a = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, arg, mir_imm_cc(MCC_GT), MIR_BOOL),
                                    mir_b_emit2(hl->b, MOP_FCmp, recv, arg, mir_imm_cc(MCC_LT), MIR_BOOL));
    const MirValue b = hl_order_val(hl->b, mir_b_emit2(hl->b, MOP_FCmp, recv, recv, mir_imm_cc(MCC_NE), MIR_BOOL),
                                    mir_b_emit2(hl->b, MOP_FCmp, arg, arg, mir_imm_cc(MCC_NE), MIR_BOOL));
    res = mir_b_binop(hl->b, MOP_IAdd, a, b);
  } else if (nk == HLN_FLOAT_TRUNC_INT) {
    res = mir_b_emit1(hl->b, MOP_Cast, recv, mir_imm_cast(MCA_F2I_OPT, 0), dst_ty);
  } else if (nk == HLN_STR_VIEW_BYTES) {
    const MirValue str_slot = mir_b_slot(hl->b, MIR_STR);
    mir_b_store(hl->b, str_slot, recv);
    const MirValue slot = mir_b_slot(hl->b, dst_ty);
    static const MirParam p[] = {{MIR_PTR, (uint8_t)MM_BORROW}, {MIR_PTR, (uint8_t)MM_BORROW}};
    const MirValue a[2] = {str_slot, slot};
    (void)mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_view_bytes", p, 2, MIR_VOID, false), a, 2);
    res = mir_b_load(hl->b, slot, dst_ty);
  } else if (nk == HLN_PTR_READ) {
    res = mir_b_load(hl->b, recv, dst_ty);
  } else if (nk == HLN_PTR_WRITE) {
    const MirValue v = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], false, NULL), false);
    mir_b_store(hl->b, recv, v);
    return;
  } else if (nk == HLN_PTR_IDENTITY) {
    res = recv;
  } else if (nk == HLN_PTR_ADDR) {
    res = mir_b_emit1(hl->b, MOP_Conv, recv, mir_imm_none(), MIR_UINT64);
  } else if (nk == HLN_PTR_EQ) {
    const MirValue arg = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], false, NULL), false);
    res = mir_b_icmp(hl->b, MCC_EQ, recv, arg);
  } else {
    const MirValue arg = hl_apply_conv(hl, t->args[1].ast, hl_load_operand(hl, t->args[1], false, NULL), false);
    static const MirParam str2[] = {{MIR_STR, (uint8_t)MM_BORROW}, {MIR_STR, (uint8_t)MM_BORROW}};
    const MirValue a[2] = {recv, arg};
    if (nk == HLN_STR_CMP) {
      res = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_compare", str2, 2, MIR_INT, true), a, 2);
    } else {
      const char *rt = nk == HLN_STR_STARTS ? "msrt_string_starts_with"
                       : nk == HLN_STR_ENDS ? "msrt_string_ends_with"
                       : nk == HLN_STR_EQ ? "msrt_string_eq" : "msrt_string_contains";
      res = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, rt, str2, 2, MIR_BOOL, false), a, 2);
    }
  }
  hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, res, true));
}

static void hl_emit_plain_extern(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty) {
  const MsSymbol *s = &hl->cx->program->symbols.ptr[sym];
  const MsSpan nm = ms_names_span(hl->cx->program->names, s->name);
  const uint32_t n = call->arg_count;
  MirValue svals[18], *vals = n + 2 <= 18 ? svals : ms_alloc((n + 2) * sizeof *vals);
  MirTy stys[18], *tys = n + 2 <= 18 ? stys : ms_alloc((n + 2) * sizeof *tys);
  for (uint32_t i = 0; i < n; i++) {
    const HirOperand op = hl_call_arg_op(t, call, i);
    if ((call->args[i].flags & MS_PARAM_VAR) != 0) {
      vals[i] = hl_place_addr(hl, op.place, NULL);
      tys[i] = MIR_PTR;
    } else {
      vals[i] = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, NULL), false);
      tys[i] = mir_b_ty(hl->b, vals[i]);
    }
  }
  const MirTy ret_ty = lower_type(hl->cx, hl->subst, ms_facts_type(hl->facts, t->ast));
  const bool bundled = s->module < hl->cx->program->modules.len && !ms_check_is_user_module(hl->cx->program, s->module);
  uint32_t alt = 0;
  const MirTyData *rd = mir_ty_data(hl->cx->module, ret_ty);
  MirValue res = MIR_NONE;
  if (n == 1 && hl_ty_is_float(ret_ty) &&
      (ms_span_is_text(nm, "msstd_math_ceil") || ms_span_is_text(nm, "msstd_math_floor") ||
       ms_span_is_text(nm, "msstd_math_sqrt") || ms_span_is_text(nm, "msstd_math_truncate"))) {
    const MirFUn fk = ms_span_is_text(nm, "msstd_math_ceil") ? MFU_CEIL
                      : ms_span_is_text(nm, "msstd_math_floor") ? MFU_FLOOR
                      : ms_span_is_text(nm, "msstd_math_sqrt") ? MFU_SQRT : MFU_TRUNC;
    res = mir_b_emit1(hl->b, MOP_FUn, vals[0], mir_imm_kind(fk), ret_ty);
  } else if (bundled && lower_result_def(hl->cx->module, ret_ty, &alt)) {
    const MirCaseDef *okc = &hl->cx->module->alts.ptr[alt].cases[0];
    MirTy payload_ty = okc->nfields > 0 ? okc->fields[0].ty : MIR_VOID;
    const MirTy ok_ty = payload_ty;
    const bool ends = mir_ty_data(hl->cx->module, ok_ty)->is_opt;
    if (ends) payload_ty = mir_ty_data(hl->cx->module, ok_ty)->elem;
    const bool has_out = payload_ty != MIR_VOID;
    uint32_t cnt = n;
    const MirValue out_slot = has_out ? mir_b_slot(hl->b, payload_ty) : MIR_NONE;
    if (has_out) { vals[cnt] = out_slot; tys[cnt++] = MIR_PTR; }
    const MirValue err_slot = mir_b_slot(hl->b, MIR_STR);
    vals[cnt] = err_slot;
    tys[cnt++] = MIR_PTR;
    const uint32_t ext = mir_extern_get(hl->cx->module, nm, tys, cnt, MIR_UINT8, false, MR_NONE);
    const MirValue st = mir_b_call_rt(hl->b, ext, vals, cnt);
    const MirValue zero = mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT8);
    MirValue failed = mir_b_icmp(hl->b, MCC_NE, st, zero);
    if (ends) {
      failed = mir_b_emit2(hl->b, MOP_And, failed,
                           mir_b_icmp(hl->b, MCC_NE, st, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(MS_STATUS_NONE), MIR_UINT8)),
                           mir_imm_none(), MIR_BOOL);
    }
    const MsSymbol *esym = lower_find_std_fn(hl->cx, ms_span_of_text("msstd_status_error"), false);
    const LowerTarget etgt = lower_symbol_target(hl->cx, (MsSymbolId)(esym - hl->cx->program->symbols.ptr));
    const uint32_t error_fn = lower_instance(hl->cx, &etgt, NULL, 0, hl->subst);
    const LowerPick outer = lower_pick_begin(hl->b, failed, ret_ty, MM_MOVE);
    const MirValue eargs[2] = {st, err_slot};
    const MirValue err = mir_b_call(hl->b, error_fn, eargs, 2);
    hl_emit_unwind_check(hl);
    lower_pick_else(hl->b, &outer, mir_b_emit1(hl->b, MOP_AltNew, err, mir_imm_case(alt, 1), ret_ty));
    const bool takes = mir_needs_drop(hl->cx->module, payload_ty);
    MirValue succ = MIR_NONE;
    if (ends) {
      const LowerPick inner = lower_pick_begin(hl->b, mir_b_icmp(hl->b, MCC_EQ, st, zero), ret_ty, MM_MOVE);
      const MirValue pv = has_out ? mir_b_load_or_take(hl->b, out_slot, payload_ty, takes) : mir_b_unit(hl->b);
      lower_pick_else(hl->b, &inner, mir_b_emit1(hl->b, MOP_AltNew, mir_b_opt_some(hl->b, pv, ok_ty), mir_imm_case(alt, 0), ret_ty));
      succ = lower_pick_end(hl->b, &inner, mir_b_emit1(hl->b, MOP_AltNew, mir_b_opt_none(hl->b, ok_ty), mir_imm_case(alt, 0), ret_ty));
    } else {
      const MirValue pv = has_out ? mir_b_load_or_take(hl->b, out_slot, payload_ty, takes) : mir_b_unit(hl->b);
      succ = mir_b_emit1(hl->b, MOP_AltNew, pv, mir_imm_case(alt, 0), ret_ty);
    }
    res = lower_pick_end(hl->b, &outer, succ);
  } else if (bundled && rd != NULL && rd->is_opt && rd->elem != MIR_PTR) {
    const MirValue out_slot = mir_b_slot(hl->b, rd->elem);
    vals[n] = out_slot;
    tys[n] = MIR_PTR;
    const uint32_t ext = mir_extern_get(hl->cx->module, nm, tys, n + 1, MIR_UINT8, false, MR_NONE);
    const MirValue st = mir_b_call_rt(hl->b, ext, vals, n + 1);
    const LowerPick pk = lower_pick_begin(hl->b, mir_b_icmp(hl->b, MCC_EQ, st, mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT8)),
                                          ret_ty, MM_MOVE);
    const MirValue pv = mir_b_load_or_take(hl->b, out_slot, rd->elem, mir_needs_drop(hl->cx->module, rd->elem));
    lower_pick_else(hl->b, &pk, mir_b_opt_some(hl->b, pv, ret_ty));
    res = lower_pick_end(hl->b, &pk, mir_b_opt_none(hl->b, ret_ty));
  } else {
    const MirRole role = fn_native_role(nm);
    const uint32_t ext = mir_extern_get(hl->cx->module, nm, tys, n, ret_ty, false, role);
    res = mir_b_call_rt(hl->b, ext, vals, n);
    if (role == MR_POSTS_FAULT) hl_emit_unwind_check(hl);
  }
  if (ret_ty != MIR_VOID && dst_ty != MIR_VOID) hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, res, true));
  if (vals != svals) ms_free(vals);
  if (tys != stys) ms_free(tys);
}

static void hl_emit_c_fn(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MsSymbolId sym, MirTy dst_ty) {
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
    MirTy aty = MIR_VOID;
    const HirOperand op = hl_call_arg_op(t, call, 0);
    const MirValue seq = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, false, &aty), false);
    aty = mir_b_ty(hl->b, seq);
    const MirTyData *d = mir_ty_data(hl->cx->module, aty);
    const MirValue buf = mir_b_type_get(hl->b, seq, d->id, 0, hl->cx->module->type_defs.ptr[d->id].fields[0].ty);
    const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
    res = mir_b_type_get(hl->b, buf, bd->id, 0, hl->cx->module->type_defs.ptr[bd->id].fields[0].ty);
    if (mir_b_ty(hl->b, res) != dst_ty && dst_ty == MIR_PTR) res = mir_b_opt_get(hl->b, res, MIR_PTR);
  } else if (ms_span_is_text(nm, "const_ptr_at") || ms_span_is_text(nm, "ptr_at")) {
    const HirOperand op0 = hl_call_arg_op(t, call, 0), op1 = hl_call_arg_op(t, call, 1);
    const MirValue base = hl_apply_conv(hl, op0.ast, hl_load_operand(hl, op0, false, NULL), false);
    const MirValue idx = hl_as_int(hl, hl_apply_conv(hl, op1.ast, hl_load_operand(hl, op1, false, NULL), false));
    const MirTy elem = lower_type(hl->cx, hl->subst, call->type_args[0]);
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const int64_t stride = (int64_t)mir_type_mem(&l, elem).size;
    mir_layouts_free(&l);
    res = mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, idx, mir_b_iconst(hl->b, stride)),
                      mir_imm_none(), MIR_PTR);
  }
  if (dst_ty != MIR_VOID && res != MIR_NONE) hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, res, true));
}

bool hl_emit_call(HirLowerCtx *hl, const HirTerm *t) {
  const MsCall *call = ms_facts_call(hl->facts, t->ast);
  const MirTy dst_ty = hl_place_mty(hl->cx, hl->subst, hl->hfn, t->dst, hl->receiver_mty);
  const uint32_t total = call->arg_count;
  MirValue stack_args[16];
  MirValue *args = total <= 16 ? stack_args : ms_alloc(total * sizeof *args);
  if (call->callee.kind == MS_REF_CASE) {
    const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
    for (uint32_t i = 0; i < total; i++) {
      if (call->args[i].source == MS_ARG_DEFAULT) {
        const MirTy fty = hl->cx->module->alts.ptr[d->id].cases[call->callee.index].fields[i].ty;
        args[i] = hl_emit_literal_expr(hl, hl_default_expr(hl->cx, call, i), fty);
        continue;
      }
      const HirOperand op = hl_call_arg_op(t, call, i);
      args[i] = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, true, NULL), true);
    }
    const MirValue made = mir_b_emit(hl->b, MOP_AltNew, args, total, mir_imm_case(d->id, call->callee.index), dst_ty);
    hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, made, true));
    if (args != stack_args) ms_free(args);
    return true;
  }
  if (call->constructor) {
    const MirTyData *d = mir_ty_data(hl->cx->module, dst_ty);
    MirValue made = MIR_NONE;
    if (hl->cx->module->type_defs.ptr[d->id].bytes || mir_ty_is_list(hl->cx->module, dst_ty, NULL) ||
        mir_ty_is_map_or_set(hl->cx->module, dst_ty)) {
      made = hl_emit_collection_ctor(hl, t, call, dst_ty);
    } else {
      for (uint32_t i = 0; i < total; i++) {
        if (call->args[i].source == MS_ARG_DEFAULT) {
          const MirTy fty = hl->cx->module->type_defs.ptr[d->id].fields[i].ty;
          args[i] = hl_emit_literal_expr(hl, hl_default_expr(hl->cx, call, i), fty);
          continue;
        }
        const HirOperand op = hl_call_arg_op(t, call, i);
        args[i] = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, true, NULL), true);
      }
      made = mir_b_emit(hl->b, MOP_TypeNew, args, total, mir_imm_type(d->id), dst_ty);
    }
    hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, made, true));
    if (args != stack_args) ms_free(args);
    return true;
  }
  if (call->callee.kind == MS_REF_NATIVE) {
    const HlNativeKind nk = classify_native_call(hl->cx, hl->facts, hl->subst, hl->hfn, hl->receiver_mty, t);
    hl_emit_native(hl, t, dst_ty, nk);
    if (args != stack_args) ms_free(args);
    return true;
  }
  if (call->callee.kind == MS_REF_OPERATION) {
    const MirValue recv = hl_apply_conv(hl, t->args[0].ast, hl_load_operand(hl, t->args[0], false, NULL), false);
    const MirTy rty = mir_b_ty(hl->b, recv);
    const MirTyData *rd = mir_ty_data(hl->cx->module, rty);
    const MirIfaceDef *iface = &hl->cx->module->ifaces.ptr[rd->id];
    const uint32_t idx = hl_operation_index(hl->cx, hl->facts, hl->subst, t, call->callee.index);
    const MirTy ret_ty = iface->methods[idx].ret;
    args[0] = recv;
    for (uint32_t i = 1; i < total; i++) {
      const HirOperand op = hl_call_arg_op(t, call, i);
      const bool owned = (call->args[i].flags & MS_PARAM_MOVE) != 0;
      args[i] = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, owned, NULL), owned);
    }
    const MirValue res = mir_b_emit(hl->b, MOP_Call, args, total, (MirImm){.tag = MI_METHOD, .a = rd->id, .b = idx}, ret_ty);
    hl_emit_unwind_check(hl);
    if (ret_ty != MIR_VOID && dst_ty != MIR_VOID) hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, res, true));
    if (args != stack_args) ms_free(args);
    return true;
  }
  if (t->value.place != HIR_NO_PLACE &&
      mir_ty_data(hl->cx->module, hl_place_mty(hl->cx, hl->subst, hl->hfn, t->value.place, hl->receiver_mty))->kind == MK_FN) {
    const MirValue fn_val = hl_apply_conv(hl, t->value.ast, hl_load_operand(hl, t->value, false, NULL), false);
    const MirTyData *fd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, fn_val));
    MirValue fstack[17], *fargs = total + 1 <= 17 ? fstack : ms_alloc((total + 1) * sizeof *fargs);
    fargs[0] = fn_val;
    for (uint32_t i = 0; i < total; i++) {
      const HirOperand op = hl_call_arg_op(t, call, i);
      const bool owned = mir_owns(fd->owned, i);
      fargs[i + 1] = hl_apply_conv(hl, op.ast, hl_load_operand(hl, op, owned, NULL), owned);
    }
    const MirValue res = mir_b_emit(hl->b, MOP_Call, fargs, total + 1, (MirImm){0}, fd->elem);
    hl_emit_unwind_check(hl);
    if (fd->elem != MIR_VOID && dst_ty != MIR_VOID) hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, res, true));
    if (fargs != fstack) ms_free(fargs);
    if (args != stack_args) ms_free(args);
    return true;
  }
  uint32_t callee = MIR_NONE;
  bool mutating_recv = false;
  if (call->callee.kind == MS_REF_METHOD) {
    const MsMethodEntry *entry = ms_check_method_at(hl->cx->program, call->callee.decl.module, call->callee.decl.node);
    mutating_recv = entry->source->mutating;
    bool is_empty = false;
    if (entry->source->func.external && is_len_or_empty_method(hl->cx->program, entry, &is_empty)) {
      hl_emit_len_or_empty(hl, t, dst_ty, is_empty);
      if (args != stack_args) ms_free(args);
      return true;
    }
    const MsTy raw_recv = ms_facts_type(hl->facts, t->args[0].ast);
    const MsTy recv_ms = ms_ty_subst(&hl->cx->program->types, raw_recv, hl->subst->vars, hl->subst->args, hl->subst->count);
    const MsTy inst_ty = ms_ty_subst(&hl->cx->program->types, call->callee_ty, hl->subst->vars, hl->subst->args, hl->subst->count);
    callee = lower_method_function(hl->cx, entry, recv_ms, call->type_args, call->type_arg_count, inst_ty, false);
  } else {
    const MsSymbolId sym = fn_symbol_at(hl->cx, call->callee.decl);
    const MsDecl *decl = sym != 0 ? hl->cx->program->symbols.ptr[sym].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_FN && decl->u.fn.external) {
      hl_emit_plain_extern(hl, t, call, sym, dst_ty);
      if (args != stack_args) ms_free(args);
      return true;
    }
    if (decl != NULL && decl->kind == MS_D_FN && decl->u.fn.deferred && hl_is_raw_buf_fn(hl->cx, sym)) {
      hl_emit_raw_buf(hl, t, call, sym, dst_ty);
      if (args != stack_args) ms_free(args);
      return true;
    }
    if (decl != NULL && decl->kind == MS_D_FN && decl->u.fn.deferred && hl_is_c_fn(hl->cx, sym)) {
      hl_emit_c_fn(hl, t, call, sym, dst_ty);
      if (args != stack_args) ms_free(args);
      return true;
    }
    const LowerTarget target = lower_symbol_target(hl->cx, sym);
    callee = lower_instance(hl->cx, &target, call->type_args, call->type_arg_count, hl->subst);
  }
  if (callee == MIR_NONE) {
    if (args != stack_args) ms_free(args);
    return false;
  }
  const MirFunc *cf = &hl->cx->module->funcs.ptr[callee];
  if (cf->nparams != total) {
    if (args != stack_args) ms_free(args);
    return false;
  }
  for (uint32_t i = 0; i < total; i++) {
    if (call->args[i].source == MS_ARG_DEFAULT) {
      args[i] = hl_emit_literal_expr(hl, hl_default_expr(hl->cx, call, i), cf->params[i].ty);
      continue;
    }
    const HirOperand op = hl_call_arg_op(t, call, i);
    const bool is_var = (call->args[i].flags & MS_PARAM_VAR) != 0 || (i == 0 && mutating_recv);
    if (is_var) {
      if (op.place >= hl->hfn->places.len || hl->slots[hl->hfn->places.ptr[op.place].root] == MIR_NONE) {
        if (args != stack_args) ms_free(args);
        return false;
      }
      args[i] = hl_place_addr(hl, op.place, NULL);
      continue;
    }
    const bool want_owned = cf->params[i].mode == MM_MOVE;
    MirTy arg_ty = MIR_VOID;
    const MirValue raw = hl_load_operand(hl, op, want_owned, &arg_ty);
    const MirValue val = hl_apply_conv(hl, op.ast, raw, want_owned);
    if (cf->params[i].ty == MIR_PTR && mir_b_ty(hl->b, val) != MIR_PTR) {
      if (op.place < hl->hfn->places.len && hl->slots[hl->hfn->places.ptr[op.place].root] != MIR_NONE) {
        args[i] = hl_place_addr(hl, op.place, NULL);
      } else {
        const MirValue tmp = mir_b_slot(hl->b, mir_b_ty(hl->b, val));
        mir_b_store(hl->b, tmp, val);
        args[i] = tmp;
      }
      continue;
    }
    args[i] = val;
  }
  const MirValue res = mir_b_call(hl->b, callee, args, total);
  hl_emit_unwind_check(hl);
  if (dst_ty != MIR_VOID) hl_store_place(hl, t->dst, hl_apply_conv(hl, t->ast, res, true));
  if (args != stack_args) ms_free(args);
  return true;
}
