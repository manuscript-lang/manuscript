/* compiler/lower/hir_lower_meta_ops.c: @std/meta.ms intrinsic calls, Partial/CasePartial builders, and compile_error. */
#include "compiler/lower/hir_lower_internal.h"
#include <limits.h>

/* ---- compile_error message evaluation ---- */

static void hl_eval_meta_str_piece(HirLowerCtx *hl, const MsExpr *e, MsStrBuild *out) {
  if (e == NULL) return;
  if (e->kind == MS_E_TEXT) {
    for (uint32_t i = 0; i < e->u.text.len; i++) {
      if (e->u.text.ptr[i].expr == NULL) ms_strbuild_append(out, e->u.text.ptr[i].lit);
      else hl_eval_meta_str_piece(hl, e->u.text.ptr[i].expr, out);
    }
    return;
  }
  if (e->kind == MS_E_CALL && e->u.call.callee != NULL && e->u.call.callee->kind == MS_E_MEMBER) {
    const MsExpr *m = e->u.call.callee;
    const MsTy rty = ms_facts_type(hl->facts, m->u.member.left->id);
    const MsTyTable *types = &hl->cx->program->types;
    if (rty != MS_TY_NONE && ms_span_is_text(ms_names_span(hl->cx->program->names, m->u.member.name), "name")) {
      const MsBuiltin rb = ms_ty_builtin(types, rty);
      if ((rb == MS_BUILTIN_TypeInfo || rb == MS_BUILTIN_RecordInfo || rb == MS_BUILTIN_EnumInfo) &&
          ms_ty_arg_count(types, rty) == 1) {
        const MsTy ct = lower_apply_subst(hl->cx, hl->subst, ms_ty_args(types, rty)[0]);
        if (rb == MS_BUILTIN_TypeInfo) ms_ty_show(out, hl->cx->program->names, types, ct);
        else ms_strbuild_append(out, ms_names_span(hl->cx->program->names, ms_ty_row(types, ct)->name));
        return;
      }
      if (rb == MS_BUILTIN_Field && hl->meta_field_len > 0) {
        const HlMetaField mf = hl->meta_fields[hl->meta_field_len - 1];
        const MsDef *def = ms_check_def_of(hl->cx->program, mf.owner_ms);
        if (def != NULL) {
          const MsName fn = mf.is_case ? def->cases.ptr[mf.case_idx].fields.ptr[mf.field_idx].name
                                       : def->fields.ptr[mf.field_idx].name;
          ms_strbuild_append(out, ms_names_span(hl->cx->program->names, fn));
          return;
        }
      }
      if (rb == MS_BUILTIN_Case && hl->meta_case_len > 0) {
        const HlMetaCase mc = hl->meta_cases[hl->meta_case_len - 1];
        const MsDef *def = ms_check_def_of(hl->cx->program, mc.enum_ms);
        if (def != NULL) {
          ms_strbuild_append(out, ms_names_span(hl->cx->program->names, def->cases.ptr[mc.case_idx].name));
          return;
        }
      }
    }
  }
  ms_strbuild_append_text(out, "<value>");
}

/* ---- Error("missing field \"...\"", kind: "EBADMSG") helper ---- */

static MirValue hl_emit_missing_field_err(HirLowerCtx *hl, MirTy res_ty, MsSpan fname) {
  MirBuilder *b = hl->b;
  MirModule *m = hl->cx->module;
  uint32_t ralt = 0;
  (void)lower_result_def(m, res_ty, &ralt);
  const MirTy err_ty = m->alts.ptr[ralt].cases[1].fields[0].ty;
  const uint32_t eid = mir_ty_data(m, err_ty)->id;
  const MirTypeDef *etd = &m->type_defs.ptr[eid];
  MsStrBuild msg = ms_strbuild_new();
  ms_strbuild_append_text(&msg, "missing field \"");
  ms_strbuild_append(&msg, fname);
  ms_strbuild_append_byte(&msg, '"');
  MirValue efields[3];
  efields[0] = mir_b_str_lit(b, ms_strbuild_span(&msg));
  ms_strbuild_free(&msg);
  if (etd->nfields >= 2) {
    efields[1] = mir_b_opt_some(b, mir_b_str_lit(b, ms_span_of_text("EBADMSG")), etd->fields[1].ty);
  }
  if (etd->nfields >= 3) efields[2] = hl_emit_empty_map(hl, etd->fields[2].ty);
  const MirValue err = mir_b_emit(b, MOP_TypeNew, efields, etd->nfields, mir_imm_type(eid), err_ty);
  return mir_b_emit1(b, MOP_AltNew, err, mir_imm_case(ralt, 1), res_ty);
}

/* ---- Partial[T] / CasePartial[T] operations ---- */

static bool hl_meta_field_has_explicit_default(const MsCheckProgram *prog, const MsDef *def, bool is_case,
                                               uint32_t case_idx, uint32_t fi, const MsExpr **expr_out) {
  if (expr_out != NULL) *expr_out = NULL;
  if (def == NULL || def->symbol == 0) return false;
  const MsDecl *decl = prog->symbols.ptr[def->symbol].decl;
  if (decl == NULL) return false;
  const MsParam *p = NULL;
  if (is_case && decl->kind == MS_D_ENUM && case_idx < decl->u.enumeration.cases.len &&
      fi < decl->u.enumeration.cases.ptr[case_idx]->fields.len) {
    p = decl->u.enumeration.cases.ptr[case_idx]->fields.ptr[fi];
  } else if (!is_case && decl->kind == MS_D_TYPE && fi < decl->u.type.fields.len) {
    p = decl->u.type.fields.ptr[fi];
  }
  if (p == NULL || p->def == NULL || p->implied_default) return false;
  if (expr_out != NULL) *expr_out = p->def;
  return true;
}

static MirValue hl_emit_partial_init(HirLowerCtx *hl, MirTy pty) {
  MirModule *m = hl->cx->module;
  const uint32_t pid = mir_ty_data(m, pty)->id;
  const MirTypeDef *ptd = &m->type_defs.ptr[pid];
  MirValue *inits = ptd->nfields > 0 ? MS_ARENA_NEW_ARRAY(hl->scratch, MirValue, ptd->nfields) : NULL;
  for (uint32_t i = 0; i < ptd->nfields; i++) inits[i] = mir_b_opt_none(hl->b, ptd->fields[i].ty);
  return mir_b_emit(hl->b, MOP_TypeNew, inits, ptd->nfields, mir_imm_type(pid), pty);
}

static bool hl_emit_partial_method(HirLowerCtx *hl, const HirTerm *t, MsSpan op, MsTy owner_ms, bool is_case,
                                   uint32_t case_idx, MirTy dst_ty) {
  MirBuilder *b = hl->b;
  MirModule *m = hl->cx->module;
  const MsCheckProgram *prog = hl->cx->program;
  const MsDef *def = ms_check_def_of(prog, owner_ms);
  const MirTy pty = is_case ? lower_meta_case_partial_type(hl->cx, owner_ms, case_idx)
                            : lower_meta_partial_type(hl->cx, owner_ms);
  const uint32_t pid = mir_ty_data(m, pty)->id;
  const MirTypeDef *ptd = &m->type_defs.ptr[pid];
  const uint32_t nf = ptd->nfields;

  if (ms_span_is_text(op, "has")) {
    const HlMetaField *mf = hl_find_meta_field(hl, t->args[1].place);
    const MirValue pval = hl_deref_val(hl, hl_load_operand(hl, t->args[0], false, NULL), NULL);
    const uint32_t fi = mf != NULL ? mf->field_idx : 0;
    const MirValue fv = mir_b_type_get(b, pval, pid, fi, ptd->fields[fi].ty);
    hl_store_call_result(hl, t, mir_b_opt_is_some(b, fv), dst_ty, true);
    return true;
  }
  if (ms_span_is_text(op, "set")) {
    const HlMetaField *mf = hl_find_meta_field(hl, t->args[1].place);
    const uint32_t fi = mf != NULL ? mf->field_idx : 0;
    const MirTy opt_ty = ptd->fields[fi].ty;
    const MirTy elem_ty = mir_ty_data(m, opt_ty)->elem;
    const MirValue paddr = hl_var_arg_addr(hl, t->args[0].place);
    const MirValue val = hl_eval_op(hl, t->args[2], elem_ty, true);
    const MirValue wrapped = mir_b_opt_some(b, val, opt_ty);
    const MirValue fptr = mir_b_ptr_field(b, paddr, pid, fi);
    if (mir_needs_drop(m, opt_ty)) {
      const MirValue old = mir_b_take(b, fptr, opt_ty);
      mir_b_put(b, fptr, wrapped);
      mir_b_drop(b, old);
      hl_emit_unwind_check(hl);
    } else {
      mir_b_store(b, fptr, wrapped);
    }
    return true;
  }
  if (ms_span_is_text(op, "needs_defaults")) {
    const MirValue pval = hl_deref_val(hl, hl_load_operand(hl, t->args[0], false, NULL), NULL);
    MirValue acc = mir_b_bconst(b, false);
    for (uint32_t i = 0; i < nf; i++) {
      if (!hl_meta_field_has_explicit_default(prog, def, is_case, case_idx, i, NULL)) continue;
      const MirValue fv = mir_b_type_get(b, pval, pid, i, ptd->fields[i].ty);
      const MirValue absent = mir_b_emit1(b, MOP_Unary, mir_b_opt_is_some(b, fv), mir_imm_kind(MU_NOT), MIR_BOOL);
      acc = mir_b_emit2(b, MOP_Or, acc, absent, mir_imm_none(), MIR_BOOL);
    }
    hl_store_call_result(hl, t, acc, dst_ty, true);
    return true;
  }
  if (ms_span_is_text(op, "validate")) {
    const MirValue pval = hl_deref_val(hl, hl_load_operand(hl, t->args[0], false, NULL), NULL);
    uint32_t ralt = 0;
    (void)lower_result_def(m, dst_ty, &ralt);
    const MirBlock done = mir_b_new_block(b);
    const MirValue res_p = mir_b_add_block_param(b, done, dst_ty, MM_MOVE);
    for (uint32_t i = 0; i < nf; i++) {
      const MsTy raw_ft = is_case ? def->cases.ptr[case_idx].fields.ptr[i].ty : def->fields.ptr[i].ty;
      const MsTy cft = ms_check_part_type(hl->cx->program, owner_ms, def, raw_ft);
      const bool is_opt = ms_ty_unwrap_nullable(&prog->types, cft) != MS_TY_NONE;
      const bool has_def = hl_meta_field_has_explicit_default(prog, def, is_case, case_idx, i, NULL);
      if (is_opt || has_def) continue;
      const MirValue fv = mir_b_type_get(b, pval, pid, i, ptd->fields[i].ty);
      const MirBlock ok_bb = mir_b_new_block(b), err_bb = mir_b_new_block(b);
      mir_b_cond(b, mir_b_opt_is_some(b, fv), ok_bb, err_bb);
      mir_b_seal_block(b, err_bb);
      mir_b_switch_to(b, err_bb);
      const MsName fn = is_case ? def->cases.ptr[case_idx].fields.ptr[i].name : def->fields.ptr[i].name;
      const MirValue ev = hl_emit_missing_field_err(hl, dst_ty, ms_names_span(prog->names, fn));
      mir_b_br(b, done, &ev, 1);
      mir_b_seal_block(b, ok_bb);
      mir_b_switch_to(b, ok_bb);
    }
    const MirCaseDef *okc = &m->alts.ptr[ralt].cases[0];
    const MirValue u = mir_b_unit(b);
    const MirValue okv = mir_b_emit(b, MOP_AltNew, okc->nfields > 0 ? &u : NULL, okc->nfields, mir_imm_case(ralt, 0), dst_ty);
    mir_b_br(b, done, &okv, 1);
    mir_b_seal_block(b, done);
    mir_b_switch_to(b, done);
    hl_store_call_result(hl, t, res_p, dst_ty, true);
    return true;
  }
  if (ms_span_is_text(op, "build")) {
    const MirValue pval = hl_load_operand(hl, t->args[0], true, NULL);
    if (t->args[0].place < hl->hfn->places.len) {
      const HirLocal proot = hl->hfn->places.ptr[t->args[0].place].root;
      if (hl->res_live != NULL && hl->res_live[proot] != MIR_NONE) {
        mir_b_store(b, hl->res_live[proot], mir_b_bconst(b, false));
      }
    }
    const MirValue pslot = mir_b_slot_with(b, pty, pval, false);
    uint32_t ralt = 0;
    (void)lower_result_def(m, dst_ty, &ralt);
    const MirBlock done = mir_b_new_block(b);
    const MirValue res_p = mir_b_add_block_param(b, done, dst_ty, MM_MOVE);

    /* Phase 1: validate required fields before moving anything out of pslot. */
    for (uint32_t i = 0; i < nf; i++) {
      const MsTy raw_ft = is_case ? def->cases.ptr[case_idx].fields.ptr[i].ty : def->fields.ptr[i].ty;
      const MsTy cft = ms_check_part_type(hl->cx->program, owner_ms, def, raw_ft);
      const bool is_opt = ms_ty_unwrap_nullable(&prog->types, cft) != MS_TY_NONE;
      const bool has_def = hl_meta_field_has_explicit_default(prog, def, is_case, case_idx, i, NULL);
      if (is_opt || has_def) continue;
      const MirValue fv = mir_b_load(b, mir_b_ptr_field(b, pslot, pid, i), ptd->fields[i].ty);
      const MirBlock ok_bb = mir_b_new_block(b), err_bb = mir_b_new_block(b);
      mir_b_cond(b, mir_b_opt_is_some(b, fv), ok_bb, err_bb);
      mir_b_seal_block(b, err_bb);
      mir_b_switch_to(b, err_bb);
      if (mir_needs_drop(m, pty)) mir_b_drop(b, mir_b_take(b, pslot, pty));
      const MsName fn = is_case ? def->cases.ptr[case_idx].fields.ptr[i].name : def->fields.ptr[i].name;
      const MirValue ev = hl_emit_missing_field_err(hl, dst_ty, ms_names_span(prog->names, fn));
      mir_b_br(b, done, &ev, 1);
      mir_b_seal_block(b, ok_bb);
      mir_b_switch_to(b, ok_bb);
    }

    /* Phase 2: move fields in declaration order and run defaults for absent fields. */
    const MirTy target_mty = lower_type(hl->cx, NULL, owner_ms);
    if (!is_case) {
      const uint32_t rid = mir_ty_data(m, target_mty)->id;
      const MirTypeDef *rtd = &m->type_defs.ptr[rid];
      const MirValue rslot = mir_b_slot(b, target_mty);
      for (uint32_t i = 0; i < nf; i++) {
        const MirTy opt_ty = ptd->fields[i].ty;
        const MirTy fty = rtd->fields[i].ty;
        const MirValue pfptr = mir_b_ptr_field(b, pslot, pid, i);
        const MirValue rfptr = mir_b_ptr_field(b, rslot, rid, i);
        const MirValue opt_v = mir_b_load_or_take(b, pfptr, opt_ty, mir_needs_drop(m, opt_ty));
        mir_b_store(b, pfptr, mir_b_opt_none(b, opt_ty));
        const bool has_def = rtd->fields[i].default_fn1 != 0 &&
                             hl_meta_field_has_explicit_default(prog, def, false, 0, i, NULL);
        const MsTy cft = ms_check_part_type(hl->cx->program, owner_ms, def, def->fields.ptr[i].ty);
        const bool is_opt = ms_ty_unwrap_nullable(&prog->types, cft) != MS_TY_NONE;
        if (!has_def && !is_opt) {
          mir_b_store_or_put(b, rfptr, mir_b_opt_unbox(b, opt_v, fty), mir_needs_drop(m, fty));
        } else {
          const MirBlock has_bb = mir_b_new_block(b), abs_bb = mir_b_new_block(b), next_bb = mir_b_new_block(b);
          mir_b_cond(b, mir_b_opt_is_some(b, opt_v), has_bb, abs_bb);
          mir_b_seal_block(b, has_bb);
          mir_b_switch_to(b, has_bb);
          mir_b_store_or_put(b, rfptr, mir_b_opt_unbox(b, opt_v, fty), mir_needs_drop(m, fty));
          mir_b_jmp(b, next_bb);
          mir_b_seal_block(b, abs_bb);
          mir_b_switch_to(b, abs_bb);
          if (has_def) {
            const MirValue dargs[2] = {rfptr, rslot};
            (void)mir_b_call(b, rtd->fields[i].default_fn1 - 1, dargs, 2);
            hl_emit_unwind_check(hl);
          } else {
            mir_b_store(b, rfptr, mir_b_opt_none(b, fty));
          }
          mir_b_jmp(b, next_bb);
          mir_b_seal_block(b, next_bb);
          mir_b_switch_to(b, next_bb);
        }
      }
      const MirValue built = mir_b_load_or_take(b, rslot, target_mty, mir_needs_drop(m, target_mty));
      const MirValue okv = mir_b_emit1(b, MOP_AltNew, built, mir_imm_case(ralt, 0), dst_ty);
      mir_b_br(b, done, &okv, 1);
    } else {
      const uint32_t aid = mir_ty_data(m, target_mty)->id;
      const MirCaseDef *cd = &m->alts.ptr[aid].cases[case_idx];
      MirValue *vals = nf > 0 ? MS_ARENA_NEW_ARRAY(hl->scratch, MirValue, nf) : NULL;
      const MsDecl *decl = def != NULL && def->symbol != 0 ? prog->symbols.ptr[def->symbol].decl : NULL;
      const uint32_t def_mod = def != NULL && def->symbol != 0 ? prog->symbols.ptr[def->symbol].module : hl->hfn->module;
      const LowerSubst dsubst = def != NULL && def->variables.len == ms_ty_arg_count(&prog->types, owner_ms)
                                    ? (LowerSubst){def->variables.ptr, ms_ty_args(&prog->types, owner_ms), def->variables.len}
                                    : (LowerSubst){0};
      for (uint32_t i = 0; i < nf; i++) {
        const MirTy opt_ty = ptd->fields[i].ty;
        const MirTy fty = cd->fields[i].ty;
        const MirValue pfptr = mir_b_ptr_field(b, pslot, pid, i);
        const MirValue opt_v = mir_b_load_or_take(b, pfptr, opt_ty, mir_needs_drop(m, opt_ty));
        mir_b_store(b, pfptr, mir_b_opt_none(b, opt_ty));
        const MsExpr *def_expr = NULL;
        const bool has_def = hl_meta_field_has_explicit_default(prog, def, true, case_idx, i, &def_expr);
        const MsTy cft = ms_check_part_type(hl->cx->program, owner_ms, def, def->cases.ptr[case_idx].fields.ptr[i].ty);
        const bool is_opt = ms_ty_unwrap_nullable(&prog->types, cft) != MS_TY_NONE;
        if (!has_def && !is_opt) {
          vals[i] = mir_b_opt_unbox(b, opt_v, fty);
        } else {
          const LowerPick pk = lower_pick_begin(b, mir_b_opt_is_some(b, opt_v), fty, MM_MOVE);
          lower_pick_else(b, &pk, mir_b_opt_unbox(b, opt_v, fty));
          MirValue dv = MIR_NONE;
          if (has_def && def_expr != NULL) {
            dv = hl_emit_literal_expr(hl, def_mod, def_expr, fty);
            if (dv == MIR_NONE) {
              const MsParams prev = decl != NULL && decl->kind == MS_D_ENUM && case_idx < decl->u.enumeration.cases.len && i > 0
                                        ? (MsParams){.ptr = decl->u.enumeration.cases.ptr[case_idx]->fields.ptr, .len = i}
                                        : (MsParams){0};
              uint32_t np = 0;
              MirParam *mp = NULL;
              const uint32_t hslot = hl_build_default_thunk(hl->cx, def_mod, def_expr, prev, NULL, MS_TY_NONE, &dsubst,
                                                            MIR_VOID, fty, MS_NAME_EMPTY, NULL, NULL, NULL, &np, &mp);
              if (hslot == MIR_NONE) return lower_fail(hl->cx, "case field default could not be lowered");
              MirValue *cargs = np > 0 ? MS_ARENA_NEW_ARRAY(hl->scratch, MirValue, np) : NULL;
              for (uint32_t k = 0; k < np && k < i; k++) {
                cargs[k] = mp[k].ty == MIR_PTR ? mir_b_slot_with(b, cd->fields[k].ty, vals[k], false) : vals[k];
              }
              dv = mir_b_call(b, hslot, cargs, np);
              hl_emit_unwind_check(hl);
            }
          } else {
            dv = mir_b_opt_none(b, fty);
          }
          vals[i] = lower_pick_end(b, &pk, dv);
        }
      }
      const MirValue built = mir_b_emit(b, MOP_AltNew, vals, nf, mir_imm_case(aid, case_idx), target_mty);
      const MirValue okv = mir_b_emit1(b, MOP_AltNew, built, mir_imm_case(ralt, 0), dst_ty);
      mir_b_br(b, done, &okv, 1);
    }
    mir_b_seal_block(b, done);
    mir_b_switch_to(b, done);
    hl_store_call_result(hl, t, res_p, dst_ty, true);
    return true;
  }
  return false;
}

/* ---- IntInfo[T] / FloatInfo[T] lowering ---- */

static MirValue hl_emit_int_from_signed(HirLowerCtx *hl, MirValue v, MirTy target_mty, MirTy dst_ty) {
  MirBuilder *b = hl->b;
  if (target_mty == MIR_INT) return mir_b_opt_some(b, v, dst_ty);
  MirValue in_range = MIR_NONE;
  if (target_mty == MIR_UINT64) {
    in_range = mir_b_icmp(b, MCC_GE, v, mir_b_iconst(b, 0));
  } else {
    int64_t lo = 0, hi = 0;
    if (target_mty == MIR_INT8) { lo = INT8_MIN; hi = INT8_MAX; }
    else if (target_mty == MIR_INT16) { lo = INT16_MIN; hi = INT16_MAX; }
    else if (target_mty == MIR_INT32) { lo = INT32_MIN; hi = INT32_MAX; }
    else if (target_mty == MIR_UINT8) { lo = 0; hi = UINT8_MAX; }
    else if (target_mty == MIR_UINT16) { lo = 0; hi = UINT16_MAX; }
    else { lo = 0; hi = UINT32_MAX; }
    const MirValue ge = mir_b_icmp(b, MCC_GE, v, mir_b_iconst(b, lo));
    const MirValue le = mir_b_icmp(b, MCC_LE, v, mir_b_iconst(b, hi));
    in_range = mir_b_emit2(b, MOP_And, ge, le, mir_imm_none(), MIR_BOOL);
  }
  const LowerPick pk = lower_pick_begin(b, in_range, dst_ty, MM_BORROW);
  const MirValue narrowed = mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), target_mty);
  lower_pick_else(b, &pk, mir_b_opt_some(b, narrowed, dst_ty));
  return lower_pick_end(b, &pk, mir_b_opt_none(b, dst_ty));
}

static MirValue hl_emit_int_from_unsigned(HirLowerCtx *hl, MirValue v, MirTy target_mty, MirTy dst_ty) {
  MirBuilder *b = hl->b;
  if (target_mty == MIR_UINT64) return mir_b_opt_some(b, v, dst_ty);
  uint64_t hi = 0;
  if (target_mty == MIR_UINT8) hi = UINT8_MAX;
  else if (target_mty == MIR_UINT16) hi = UINT16_MAX;
  else if (target_mty == MIR_UINT32) hi = UINT32_MAX;
  else if (target_mty == MIR_INT8) hi = INT8_MAX;
  else if (target_mty == MIR_INT16) hi = INT16_MAX;
  else if (target_mty == MIR_INT32) hi = INT32_MAX;
  else hi = (uint64_t)INT64_MAX;
  const MirValue bound = mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)hi), MIR_UINT64);
  const MirValue in_range = mir_b_emit2(b, MOP_Cmp, v, bound, mir_imm_cc(MCC_ULE), MIR_BOOL);
  const LowerPick pk = lower_pick_begin(b, in_range, dst_ty, MM_BORROW);
  const MirValue narrowed = mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), target_mty);
  lower_pick_else(b, &pk, mir_b_opt_some(b, narrowed, dst_ty));
  return lower_pick_end(b, &pk, mir_b_opt_none(b, dst_ty));
}

/* ---- main @std/meta.ms call dispatcher ---- */

bool hl_try_emit_meta_call(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty,
                           bool *diverged, bool *handled) {
  *handled = false;
  const MsCheckProgram *prog = hl->cx->program;
  const MsTyTable *types = &prog->types;
  if (call->callee.kind != MS_REF_NATIVE && call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) {
    return false;
  }
  if (call->callee.decl.module >= prog->modules.len) return false;
  const MsName mod_id = prog->modules.ptr[call->callee.decl.module].id;
  if (!ms_span_is_text(ms_names_span(prog->names, mod_id), "@std/meta.ms")) return false;

  *handled = true;
  MirBuilder *b = hl->b;

  if (call->callee.owner == MS_TY_NONE) {
    const MsSymbolId sid = fn_symbol_at(hl->cx, call->callee.decl);
    const MsSpan fn_name = sid != 0 ? ms_names_span(prog->names, prog->symbols.ptr[sid].name) : (MsSpan){0};
    if (ms_span_is_text(fn_name, "type_of")) return true;
    if (ms_span_is_text(fn_name, "compile_error")) {
      MsStrBuild msg = ms_strbuild_new();
      if (t->expr != NULL && t->expr->kind == MS_E_CALL && t->expr->u.call.args.len >= 1) {
        hl_eval_meta_str_piece(hl, t->expr->u.call.args.ptr[0].value, &msg);
      } else {
        ms_strbuild_append_text(&msg, "compile_error reached");
      }
      const MsSpan s = ms_strbuild_span(&msg);
      (void)lower_user_fail(hl->cx, "compile_error: %.*s", (int)s.len, (const char *)s.ptr);
      ms_strbuild_free(&msg);
      *diverged = true;
      return false;
    }
    return lower_fail(hl->cx, "unknown @std/meta.ms function");
  }

  const MsMethodEntry *me = ms_check_method_at(prog, call->callee.decl.module, call->callee.decl.node);
  const MsSpan op = me != NULL && me->source != NULL ? ms_names_span(prog->names, me->source->func.name) : (MsSpan){0};
  const MsTy owner_raw = lower_apply_subst(hl->cx, hl->subst, call->callee.owner);
  const MsBuiltin ob = ms_ty_builtin(types, owner_raw);
  const MsTy arg0 = ms_ty_arg_count(types, owner_raw) >= 1 ? ms_ty_args(types, owner_raw)[0] : MS_TY_NONE;

  if (ob == MS_BUILTIN_TypeInfo) {
    if (ms_span_is_text(op, "name")) {
      MsStrBuild sb = ms_strbuild_new();
      ms_ty_show(&sb, prog->names, types, arg0);
      hl_store_call_result(hl, t, mir_b_str_lit(b, ms_strbuild_span(&sb)), dst_ty, true);
      ms_strbuild_free(&sb);
      return true;
    }
    if (ms_span_is_text(op, "size")) {
      const MirTy mty = lower_type(hl->cx, NULL, arg0);
      const uint32_t sz = mty == MIR_VOID || mty == MIR_NONE ? 0u : lower_type_mem(hl->cx->module, mty).size;
      hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)sz), MIR_UINT64), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "is") && call->type_arg_count >= 1) {
      const MsTy u = lower_apply_subst(hl->cx, hl->subst, call->type_args[call->type_arg_count - 1]);
      hl_store_call_result(hl, t, mir_b_bconst(b, ms_ty_unref(types, arg0) == ms_ty_unref(types, u)), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "implements") && call->type_arg_count >= 1) {
      const MsTy iface = lower_apply_subst(hl->cx, hl->subst, call->type_args[call->type_arg_count - 1]);
      const bool impl = ms_check_implements(hl->cx->program, ms_ty_unref(types, arg0), iface);
      hl_store_call_result(hl, t, mir_b_bconst(b, impl), dst_ty, true);
      return true;
    }
  }

  if (ob == MS_BUILTIN_IntInfo) {
    const MirTy mty = lower_type(hl->cx, NULL, arg0);
    const MsBuiltin ib = ms_ty_builtin(types, arg0);
    const uint32_t bits = (ib == MS_BUILTIN_Int8 || ib == MS_BUILTIN_UInt8) ? 8u
                        : (ib == MS_BUILTIN_Int16 || ib == MS_BUILTIN_UInt16) ? 16u
                        : (ib == MS_BUILTIN_Int32 || ib == MS_BUILTIN_UInt32) ? 32u : 64u;
    const bool is_signed = ib >= MS_BUILTIN_Int && ib <= MS_BUILTIN_Int64;
    if (ms_span_is_text(op, "bits")) {
      hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)bits), MIR_UINT64), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "signed")) {
      hl_store_call_result(hl, t, mir_b_bconst(b, is_signed), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "to_int")) {
      const MirValue v = hl_eval_op(hl, t->args[1], mty, false);
      hl_store_call_result(hl, t, mty == MIR_INT ? v : mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_INT), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "to_uint")) {
      const MirValue v = hl_eval_op(hl, t->args[1], mty, false);
      hl_store_call_result(hl, t, mty == MIR_UINT64 ? v : mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_UINT64), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "from_int")) {
      const MirValue v = hl_eval_op(hl, t->args[1], MIR_INT, false);
      hl_store_call_result(hl, t, hl_emit_int_from_signed(hl, v, mty, dst_ty), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "from_uint")) {
      const MirValue v = hl_eval_op(hl, t->args[1], MIR_UINT64, false);
      hl_store_call_result(hl, t, hl_emit_int_from_unsigned(hl, v, mty, dst_ty), dst_ty, true);
      return true;
    }
  }

  if (ob == MS_BUILTIN_FloatInfo) {
    const MirTy mty = lower_type(hl->cx, NULL, arg0);
    const bool is_f32 = mty == MIR_FLOAT32;
    if (ms_span_is_text(op, "bits")) {
      hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int(is_f32 ? 32 : 64), MIR_UINT64), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "to_float")) {
      const MirValue v = hl_eval_op(hl, t->args[1], mty, false);
      hl_store_call_result(hl, t, is_f32 ? mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_FLOAT) : v, dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "from_float")) {
      const MirValue v = hl_eval_op(hl, t->args[1], MIR_FLOAT, false);
      hl_store_call_result(hl, t, is_f32 ? mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_FLOAT32) : v, dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "from_float32")) {
      const MirValue v = hl_eval_op(hl, t->args[1], MIR_FLOAT32, false);
      hl_store_call_result(hl, t, is_f32 ? v : mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_FLOAT), dst_ty, true);
      return true;
    }
  }

  if (ob == MS_BUILTIN_RecordInfo) {
    const MsDef *def = ms_check_def_of(prog, arg0);
    if (ms_span_is_text(op, "name")) {
      hl_store_call_result(hl, t, mir_b_str_lit(b, ms_names_span(prog->names, ms_ty_row(types, arg0)->name)), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "field_count")) {
      const uint32_t nf = def != NULL ? (uint32_t)def->fields.len : 0;
      hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)nf), MIR_UINT64), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "fields")) return true;
    if (ms_span_is_text(op, "partial")) {
      const MirTy pty = lower_meta_partial_type(hl->cx, arg0);
      hl_store_call_result(hl, t, hl_emit_partial_init(hl, pty), dst_ty, true);
      return true;
    }
  }

  if (ob == MS_BUILTIN_Fields) {
    uint32_t nf = 0;
    if (ms_ty_is(types, arg0, MS_BUILTIN_CasePayload) && ms_ty_arg_count(types, arg0) == 1) {
      const MsTy ems = ms_ty_args(types, arg0)[0];
      const HlMetaCase *mc = hl_active_case_for(hl, ems);
      const MsDef *def = ms_check_def_of(prog, ems);
      if (mc != NULL && def != NULL && mc->case_idx < def->cases.len) nf = (uint32_t)def->cases.ptr[mc->case_idx].fields.len;
    } else {
      const MsDef *def = ms_check_def_of(prog, arg0);
      if (def != NULL) nf = (uint32_t)def->fields.len;
    }
    if (ms_span_is_text(op, "length")) {
      hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)nf), MIR_UINT64), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "is_empty")) {
      hl_store_call_result(hl, t, mir_b_bconst(b, nf == 0), dst_ty, true);
      return true;
    }
  }

  if (ob == MS_BUILTIN_Field) {
    const HlMetaField *mf = hl_find_meta_field(hl, t->args[0].place);
    if (mf == NULL) return lower_fail(hl->cx, "Field descriptor used outside fields() loop");
    const MsDef *def = ms_check_def_of(prog, mf->owner_ms);
    if (ms_span_is_text(op, "name")) {
      const MsName fn = mf->is_case ? def->cases.ptr[mf->case_idx].fields.ptr[mf->field_idx].name
                                    : def->fields.ptr[mf->field_idx].name;
      hl_store_call_result(hl, t, mir_b_str_lit(b, ms_names_span(prog->names, fn)), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "index")) {
      hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)mf->field_idx), MIR_UINT64), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "has_default")) {
      const bool hd = hl_meta_field_has_explicit_default(prog, def, mf->is_case, mf->case_idx, mf->field_idx, NULL);
      hl_store_call_result(hl, t, mir_b_bconst(b, hd), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "is_optional")) {
      hl_store_call_result(hl, t, mir_b_bconst(b, ms_ty_unwrap_nullable(types, mf->field_ms) != MS_TY_NONE), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "get")) {
      if (dst_ty == MIR_VOID) return true;
      const MirTy fmty = lower_type(hl->cx, NULL, mf->field_ms);
      const bool dst_ref = mir_ty_data(hl->cx->module, dst_ty)->kind == MK_REF;
      MirValue res = MIR_NONE;
      if (!mf->is_case) {
        const MirTy rec_mty = lower_type(hl->cx, NULL, mf->owner_ms);
        const uint32_t rid = mir_ty_data(hl->cx->module, rec_mty)->id;
        if (dst_ref) {
          MirTy aty = MIR_VOID;
          MirValue raddr = hl_place_addr(hl, t->args[1].place, &aty);
          if (raddr == MIR_NONE) raddr = mir_b_slot_with(b, rec_mty, hl_deref_val(hl, hl_load_operand(hl, t->args[1], false, NULL), NULL), false);
          res = mir_b_emit1(b, MOP_PtrField, raddr, mir_imm_field(rid, mf->field_idx), dst_ty);
        } else {
          const MirValue rval = hl_deref_val(hl, hl_load_operand(hl, t->args[1], false, NULL), NULL);
          res = mir_b_type_get(b, rval, rid, mf->field_idx, fmty);
        }
      } else {
        const MirTy enum_mty = lower_type(hl->cx, NULL, mf->owner_ms);
        const uint32_t aid = mir_ty_data(hl->cx->module, enum_mty)->id;
        const MirValue ptr = hl_eval_op(hl, t->args[1], MIR_PTR, false);
        if (dst_ref) {
          res = mir_b_emit1(b, MOP_PtrField, ptr, mir_imm_altfield(aid, mf->case_idx, mf->field_idx), dst_ty);
        } else {
          const MirValue ev = mir_b_load(b, ptr, enum_mty);
          res = mir_b_alt_get(b, ev, aid, mf->case_idx, mf->field_idx, fmty);
        }
      }
      hl_store_call_result(hl, t, res, dst_ty, false);
      if (!dst_ref && t->dst < hl->hfn->places.len && hl->hfn->places.ptr[t->dst].proj_len == 0 && hl->borrowed_local != NULL) {
        const HirLocal droot = hl->hfn->places.ptr[t->dst].root;
        hl->borrowed_local[droot] = 1;
        if (hl->res_live != NULL && hl->res_live[droot] != MIR_NONE) mir_b_store(b, hl->res_live[droot], mir_b_bconst(b, false));
      }
      return true;
    }
  }

  if (ob == MS_BUILTIN_Partial) return hl_emit_partial_method(hl, t, op, arg0, false, 0, dst_ty);
  if (ob == MS_BUILTIN_CasePartial) {
    const HlMetaCase *mc = hl_active_case_for(hl, arg0);
    if (mc == NULL) return lower_fail(hl->cx, "CasePartial used outside cases() loop");
    return hl_emit_partial_method(hl, t, op, mc->enum_ms, true, mc->case_idx, dst_ty);
  }

  if (ob == MS_BUILTIN_EnumInfo) {
    const MsDef *def = ms_check_def_of(prog, arg0);
    if (ms_span_is_text(op, "name")) {
      hl_store_call_result(hl, t, mir_b_str_lit(b, ms_names_span(prog->names, ms_ty_row(types, arg0)->name)), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "case_count")) {
      const uint32_t nc = def != NULL ? (uint32_t)def->cases.len : 0;
      hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)nc), MIR_UINT64), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "cases")) return true;
  }

  if (ob == MS_BUILTIN_Cases) {
    const MsDef *def = ms_check_def_of(prog, arg0);
    const uint32_t nc = def != NULL ? (uint32_t)def->cases.len : 0;
    if (ms_span_is_text(op, "length")) {
      hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)nc), MIR_UINT64), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "is_empty")) {
      hl_store_call_result(hl, t, mir_b_bconst(b, nc == 0), dst_ty, true);
      return true;
    }
  }

  if (ob == MS_BUILTIN_Case) {
    const HlMetaCase *mc = hl_find_meta_case(hl, t->args[0].place);
    if (mc == NULL) return lower_fail(hl->cx, "Case descriptor used outside cases() loop");
    const MsDef *def = ms_check_def_of(prog, mc->enum_ms);
    if (ms_span_is_text(op, "name")) {
      hl_store_call_result(hl, t, mir_b_str_lit(b, ms_names_span(prog->names, def->cases.ptr[mc->case_idx].name)), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "index")) {
      hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)mc->case_idx), MIR_UINT64), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "field_count")) {
      const uint32_t nf = (uint32_t)def->cases.ptr[mc->case_idx].fields.len;
      hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)nf), MIR_UINT64), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "fields")) return true;
    if (ms_span_is_text(op, "unwrap")) {
      const MirTy enum_mty = lower_type(hl->cx, NULL, mc->enum_ms);
      MirTy aty = MIR_VOID;
      MirValue eaddr = hl_place_addr(hl, t->args[1].place, &aty);
      MirValue ev = MIR_NONE;
      if (eaddr == MIR_NONE) {
        ev = hl_deref_val(hl, hl_load_operand(hl, t->args[1], false, NULL), NULL);
        eaddr = mir_b_slot_with(b, enum_mty, ev, false);
      } else {
        const MirTyData *ad = aty != MIR_NONE ? mir_ty_data(hl->cx->module, aty) : NULL;
        if (ad != NULL && ad->kind == MK_REF) eaddr = mir_b_load(b, eaddr, aty);
        ev = mir_b_load(b, eaddr, enum_mty);
      }
      const MirValue eq = mir_b_icmp(b, MCC_EQ, mir_b_alt_tag(b, ev), mir_b_iconst(b, (int64_t)mc->case_idx));
      const LowerPick pk = lower_pick_begin(b, eq, dst_ty, MM_BORROW);
      lower_pick_else(b, &pk, mir_b_opt_some(b, eaddr, dst_ty));
      hl_store_call_result(hl, t, lower_pick_end(b, &pk, mir_b_opt_none(b, dst_ty)), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "build")) {
      const uint32_t nf = (uint32_t)def->cases.ptr[mc->case_idx].fields.len;
      if (nf != 0) {
        const MsSpan en = ms_names_span(prog->names, ms_ty_row(types, mc->enum_ms)->name);
        const MsSpan cn = ms_names_span(prog->names, def->cases.ptr[mc->case_idx].name);
        return lower_user_fail(hl->cx, "Case.build() requires a bare case, but %.*s.%.*s has %u payload fields; check c.field_count() == 0 or use c.partial()",
                               (int)en.len, (const char *)en.ptr, (int)cn.len, (const char *)cn.ptr, nf);
      }
      const MirTy enum_mty = lower_type(hl->cx, NULL, mc->enum_ms);
      const uint32_t aid = mir_ty_data(hl->cx->module, enum_mty)->id;
      const MirValue built = mir_b_emit(b, MOP_AltNew, NULL, 0, mir_imm_case(aid, mc->case_idx), enum_mty);
      hl_store_call_result(hl, t, built, dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "partial")) {
      const MirTy cpty = lower_meta_case_partial_type(hl->cx, mc->enum_ms, mc->case_idx);
      hl_store_call_result(hl, t, hl_emit_partial_init(hl, cpty), dst_ty, true);
      return true;
    }
  }

  return lower_fail(hl->cx, "unhandled @std/meta.ms method");
}
