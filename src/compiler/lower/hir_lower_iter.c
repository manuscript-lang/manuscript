/* compiler/lower/hir_lower_iter.c: HIR iterator, cursor, operand load, and place-pointer resolution helpers. */
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

static MirTy hl_map_iter_ty(Lower *cx) {
  MirModule *m = cx->module;
  const MsName nm = mir_name(m, ms_span_of_text("hir.map_iter"));
  uint32_t id = mir_type_by_name(m, nm);
  if (id == MIR_NONE) {
    id = mir_add_type(m, nm);
    MirField *f = MS_ARENA_NEW_ARRAY(&m->arena, MirField, 3);
    f[0] = (MirField){.name = mir_name(m, ms_span_of_text("slots")), .ty = MIR_PTR};
    f[1] = (MirField){.name = mir_name(m, ms_span_of_text("used")), .ty = MIR_INT};
    f[2] = (MirField){.name = mir_name(m, ms_span_of_text("idx")), .ty = MIR_INT};
    m->type_defs.ptr[id].fields = f;
    m->type_defs.ptr[id].nfields = 3;
  }
  return mir_ty_type(m, id);
}

/* Builds a cursor struct {list, next} with a custom drop_fn1 that closes/drops unconsumed elements
 * and frees the backing buffer on normal exit, break, return, ?, or unwind. */
MirTy hl_list_cursor_ty(Lower *cx, MirTy list_ty, MsTy elem_ms) {
  MirModule *m = cx->module;
  const uint32_t part_close = lower_part_close(cx, elem_ms);
  const bool closes = part_close != MIR_NONE;
  for (uint32_t n = 0;; n++) {
    const MsName cname = n == 0 ? mir_name(m, ms_span_of_text(closes ? "HirListCursorClosing" : "HirListCursor"))
                                : lower_fmt_name(cx, "%s.%u", closes ? "HirListCursorClosing" : "HirListCursor", n);
    const uint32_t found = mir_type_by_name(m, cname);
    if (found != MIR_NONE) {
      if (m->type_defs.ptr[found].fields[0].ty != list_ty) continue;
      return mir_ty_type(m, found);
    }
    const uint32_t id = mir_add_type(m, cname);
    MirField *fields = MS_ARENA_NEW_ARRAY(&m->arena, MirField, 2);
    fields[0] = (MirField){.name = mir_name(m, ms_span_of_text("list")), .ty = list_ty};
    fields[1] = (MirField){.name = mir_name(m, ms_span_of_text("next")), .ty = MIR_INT};
    m->type_defs.ptr[id].fields = fields;
    m->type_defs.ptr[id].nfields = 2;
    const MirTy cty = mir_ty_type(m, id);
    const MsName fname = n == 0 ? mir_name(m, ms_span_of_text(closes ? "hir_cursor.close.parts" : "hir_cursor.close"))
                                : lower_fmt_name(cx, "%s.%u", closes ? "hir_cursor.close.parts" : "hir_cursor.close", n);
    MirBuilder b;
    const MirValue cursor = lower_b_thunk_begin(cx, &b, fname, cty, MM_MOVE, MIR_VOID);
    const MirValue list = mir_b_type_get(&b, cursor, id, 0, list_ty);
    const MirValue next = mir_b_type_get(&b, cursor, id, 1, MIR_INT);
    const uint32_t lid = mir_ty_data(m, list_ty)->id;
    const MirTypeDef *ldef = &m->type_defs.ptr[lid];
    const MirTy ety = ldef->seq_elem1 - 1;
    const MirValue buf = mir_b_type_get(&b, list, lid, 0, ldef->fields[0].ty);
    const uint32_t bid = mir_ty_data(m, ldef->fields[0].ty)->id;
    const MirTypeDef *bdef = &m->type_defs.ptr[bid];
    const MirValue ptr = mir_b_opt_get(&b, mir_b_type_get(&b, buf, bid, 0, bdef->fields[0].ty), MIR_PTR);
    const MirValue len =
        mir_b_emit1(&b, MOP_Conv, mir_b_type_get(&b, buf, bid, 1, bdef->fields[1].ty), mir_imm_none(), MIR_INT);
    const MirValue cap =
        mir_b_emit1(&b, MOP_Conv, mir_b_type_get(&b, buf, bid, 2, bdef->fields[2].ty), mir_imm_none(), MIR_INT);
    MirLayouts l;
    mir_layouts_init(&l, m);
    const int64_t stride = (int64_t)mir_type_mem(&l, ety).size;
    mir_layouts_free(&l);
    if (closes || mir_needs_drop(m, ety)) {
      const MirVar at = mir_b_declare_var(&b, MIR_INT, MM_BORROW);
      mir_b_def_var(&b, at, next);
      const MirBlock hdr = mir_b_new_block(&b), body = mir_b_new_block(&b), exit_bb = mir_b_new_block(&b);
      mir_b_jmp(&b, hdr);
      mir_b_switch_to(&b, hdr);
      mir_b_cond(&b, mir_b_icmp(&b, MCC_LT, mir_b_use_var(&b, at), len), body, exit_bb);
      mir_b_seal_block(&b, exit_bb);
      mir_b_enter(&b, body);
      const MirValue slot =
          mir_b_emit2(&b, MOP_PtrAdd, ptr, mir_b_binop(&b, MOP_IMul, mir_b_use_var(&b, at), mir_b_iconst(&b, stride)),
                      mir_imm_none(), MIR_PTR);
      const MirValue item = mir_b_take(&b, slot, ety);
      mir_b_def_var(&b, at, mir_b_binop(&b, MOP_IAdd, mir_b_use_var(&b, at), mir_b_iconst(&b, 1)));
      if (closes) lower_close_check(&b, mir_b_call1(&b, part_close, item));
      else mir_b_drop(&b, item);
      mir_b_jmp(&b, hdr);
      mir_b_seal_block(&b, hdr);
      mir_b_switch_to(&b, exit_bb);
    }
    const MirBlock free_bb = mir_b_new_block(&b), done_bb = mir_b_new_block(&b);
    mir_b_cond(&b, mir_b_icmp(&b, MCC_NE, cap, mir_b_iconst(&b, 0)), free_bb, done_bb);
    mir_b_seal_block(&b, done_bb);
    mir_b_enter(&b, free_bb);
    const MirParam fp = {MIR_PTR, (uint8_t)MM_BORROW};
    (void)mir_b_call_rt1(&b, lower_rt_extern(cx, "msrt_free", &fp, 1, MIR_VOID, false), ptr);
    mir_b_jmp(&b, done_bb);
    mir_b_switch_to(&b, done_bb);
    mir_b_forget(&b, list);
    mir_b_ret(&b, mir_b_unit(&b));
    const uint32_t close_fn = lower_b_finish(&b);
    if (close_fn == MIR_NONE) return MIR_NONE;
    m->type_defs.ptr[id].drop_fn1 = close_fn + 1;
    return cty;
  }
}

static uint32_t hl_iface_next_idx(const MirModule *m, const MirIfaceDef *iface) {
  for (uint32_t i = 0; i < iface->nmethods; i++) {
    if (ms_span_is_text(ms_names_span(&m->names, iface->methods[i].name), "next")) return i;
  }
  return UINT32_MAX;
}

static MsTy hl_iter_ms_type(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsExpr *iter_expr) {
  MsTy raw = ms_facts_type(facts, iter_expr->id);
  for (size_t ci = 0; ci < facts->conversions.len; ci++) {
    const MsConversion *c = &facts->conversions.ptr[ci];
    if (c->node == iter_expr->id && c->kind == MS_CONV_NARROW) raw = c->to;
  }
  if (raw == MS_TY_NONE) return MS_TY_NONE;
  return ms_ty_unref(&cx->program->types,
                     ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count));
}

static bool hl_is_owned_res_list_iter(Lower *cx, const MsFacts *facts, const LowerSubst *subst,
                                      const MsExpr *iter_expr, MsTy type, MsTy elem_ms) {
  return ms_facts_use(facts, iter_expr->id) == MS_USE_MOVE && ms_ty_is(&cx->program->types, type, MS_BUILTIN_List) &&
         elem_ms != MS_TY_NONE &&
         ms_check_holds_resource(cx->program,
                                 ms_ty_subst(&cx->program->types, elem_ms, subst->vars, subst->args, subst->count));
}

static bool hl_ty_is_map_or_set(const MirModule *m, MirTy type, MirTy *key_out, MirTy *val_out) {
  const MirTyData *d = mir_ty_data(m, type);
  if (d == NULL || d->kind != MK_TYPE) return false;
  const MirTypeDef *td = &m->type_defs.ptr[d->id];
  if (td->map_key1 == 0) return false;
  if (key_out != NULL) *key_out = td->map_key1 - 1;
  if (val_out != NULL) *val_out = td->map_val1 != 0 ? td->map_val1 - 1 : MIR_VOID;
  return true;
}

bool hl_iter_resolve(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsExpr *iter_expr, MsTy elem_ms,
                     uint32_t *iter_fn_out, uint32_t *next_fn_out, MirTy *cur_mty_out, MirTy *next_mty_out) {
  if (iter_expr == NULL) return false;
  MsTy type = hl_iter_ms_type(cx, facts, subst, iter_expr);
  if (type == MS_TY_NONE) return false;
  const MirTy t_mty = lower_type(cx, subst, type);
  if (t_mty == MIR_NONE) return false;
  if (hl_is_owned_res_list_iter(cx, facts, subst, iter_expr, type, elem_ms)) {
    MirTy ety = MIR_NONE;
    if (!mir_ty_is_list(cx->module, t_mty, &ety) || ety == MIR_NONE) return false;
    const MsTy c_elem = ms_ty_subst(&cx->program->types, elem_ms, subst->vars, subst->args, subst->count);
    const MirTy cty = hl_list_cursor_ty(cx, t_mty, c_elem);
    if (cty == MIR_NONE) return false;
    if (iter_fn_out != NULL) *iter_fn_out = MIR_NONE;
    if (next_fn_out != NULL) *next_fn_out = MIR_NONE;
    if (cur_mty_out != NULL) *cur_mty_out = cty;
    if (next_mty_out != NULL) *next_mty_out = mir_ty_opt(cx->module, ety);
    return true;
  }
  const MirTyData *td = mir_ty_data(cx->module, t_mty);
  if (td == NULL) return false;
  MirTy mk = MIR_NONE, mv = MIR_NONE;
  if (hl_ty_is_map_or_set(cx->module, t_mty, &mk, &mv) && mk != MIR_VOID && elem_ms != MS_TY_NONE) {
    const MirTy ety = lower_type(cx, subst, elem_ms);
    if (mv == MIR_VOID) {
      if (ety != mk) return false;
    } else {
      const MirTyData *ed = ety != MIR_NONE ? mir_ty_data(cx->module, ety) : NULL;
      if (ed == NULL || ed->kind != MK_TYPE || cx->module->type_defs.ptr[ed->id].nfields != 2) return false;
    }
    if (iter_fn_out != NULL) *iter_fn_out = MIR_NONE;
    if (next_fn_out != NULL) *next_fn_out = MIR_NONE;
    if (cur_mty_out != NULL) *cur_mty_out = hl_map_iter_ty(cx);
    if (next_mty_out != NULL) *next_mty_out = mir_ty_opt(cx->module, ety);
    return true;
  }
  if (td->kind == MK_IFACE) {
    const MirIfaceDef *iface = &cx->module->ifaces.ptr[td->id];
    const uint32_t ni = hl_iface_next_idx(cx->module, iface);
    if (ni == UINT32_MAX || iface->methods[ni].nparams != 0) return false;
    MirTy next_ret = iface->methods[ni].ret;
    uint32_t ralt = 0;
    if (lower_result_def(cx->module, next_ret, &ralt)) {
      if (cx->module->alts.ptr[ralt].cases[0].nfields != 1) return false;
      next_ret = cx->module->alts.ptr[ralt].cases[0].fields[0].ty;
    }
    const MirTyData *nrd = mir_ty_data(cx->module, next_ret);
    if (nrd == NULL || !nrd->is_opt) return false;
    if (iter_fn_out != NULL) *iter_fn_out = MIR_NONE;
    if (next_fn_out != NULL) *next_fn_out = ni;
    if (cur_mty_out != NULL) *cur_mty_out = t_mty;
    if (next_mty_out != NULL) *next_mty_out = next_ret;
    return true;
  }
  uint32_t iter_fn = MIR_NONE;
  uint32_t next_fn = lower_named_method(cx, type, MS_HOOK_NEXT);
  if (next_fn == MIR_NONE) {
    iter_fn = lower_named_method(cx, type, MS_HOOK_ITERATE);
    if (iter_fn == MIR_NONE) return false;
    MsMethodMatchList found = {0};
    MsName iname = MS_NAME_EMPTY;
    if (ms_names_find(cx->program->names, ms_span_of_text("iterate"), &iname)) {
      ms_check_find_method(cx->program, type, iname, &found);
    }
    if (found.len != 0) {
      type = ms_ty_unref(&cx->program->types, ms_ty_result(&cx->program->types, found.ptr[0].ty));
      next_fn = lower_named_method(cx, type, MS_HOOK_NEXT);
    }
    ms_method_match_list_free(&found);
  }
  if (next_fn == MIR_NONE) return false;
  const MirTy cur_mty = lower_type(cx, subst, type);
  if (cur_mty == MIR_NONE) return false;
  const MirFunc *nf = &cx->module->funcs.ptr[next_fn];
  if (nf->nparams < 1 || nf->nparams > 8) return false;
  for (uint32_t i = 1; i < nf->nparams; i++) {
    const MirTy pty = nf->params[i].ty;
    if (pty != MIR_VOID && !mir_ty_data(cx->module, pty)->is_opt) return false;
  }
  MirTy next_ret = nf->ret;
  uint32_t ralt = 0;
  if (lower_result_def(cx->module, next_ret, &ralt)) {
    if (cx->module->alts.ptr[ralt].cases[0].nfields != 1) return false;
    next_ret = cx->module->alts.ptr[ralt].cases[0].fields[0].ty;
  }
  const MirTyData *rd = mir_ty_data(cx->module, next_ret);
  if (next_ret != MIR_PTR && (rd == NULL || !rd->is_opt)) return false;
  if (iter_fn_out != NULL) *iter_fn_out = iter_fn;
  if (next_fn_out != NULL) *next_fn_out = next_fn;
  if (cur_mty_out != NULL) *cur_mty_out = iter_fn == MIR_NONE ? MIR_PTR : cur_mty;
  if (next_mty_out != NULL) *next_mty_out = next_ret;
  return true;
}

static MirValue hl_unwrap_iter_result(HirLowerCtx *hl, MirValue res, MirTy next_mty) {
  uint32_t ralt = 0;
  if (!lower_result_def(hl->cx->module, mir_b_ty(hl->b, res), &ralt)) return res;
  const MirBlock ok_bb = mir_b_new_block(hl->b), err_bb = mir_b_new_block(hl->b);
  mir_b_cond(hl->b, mir_b_icmp(hl->b, MCC_EQ, mir_b_alt_tag(hl->b, res), mir_b_iconst(hl->b, 0)), ok_bb, err_bb);
  mir_b_seal_block(hl->b, ok_bb);
  mir_b_seal_block(hl->b, err_bb);
  mir_b_switch_to(hl->b, err_bb);
  MirValue ret_err = mir_b_ty(hl->b, res) == hl->b->func.ret ? res : hl_convert_result_alt(hl, res, hl->b->func.ret);
  mir_b_ret(hl->b, hl_emit_return_with_close_err(hl, ret_err, hl->b->func.ret));
  mir_b_switch_to(hl->b, ok_bb);
  const MirValue opt_v = mir_b_alt_get(hl->b, res, ralt, 0, 0, next_mty);
  mir_b_forget(hl->b, res);
  return opt_v;
}

MirValue hl_emit_iter_init(HirLowerCtx *hl, const HirRvalue *rv) {
  uint32_t iter_fn = MIR_NONE;
  MirTy cur_mty = MIR_NONE;
  (void)hl_iter_resolve(hl->cx, hl->facts, hl->subst, rv->expr, rv->ty, &iter_fn, NULL, &cur_mty, NULL);
  const MsTy type = hl_iter_ms_type(hl->cx, hl->facts, hl->subst, rv->expr);
  const MirTy t_mty = lower_type(hl->cx, hl->subst, type);
  if (hl_is_owned_res_list_iter(hl->cx, hl->facts, hl->subst, rv->expr, type, rv->ty)) {
    const MirValue list =
        hl_coerce_ref(hl, hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, true, NULL), true), t_mty, true);
    const MirValue f[2] = {list, mir_b_iconst(hl->b, 0)};
    return mir_b_emit(hl->b, MOP_TypeNew, f, 2, mir_imm_type(mir_ty_data(hl->cx->module, cur_mty)->id), cur_mty);
  }
  MirTy mk = MIR_NONE, mv = MIR_NONE;
  if (hl_ty_is_map_or_set(hl->cx->module, t_mty, &mk, &mv)) {
    const MirValue map =
        hl_coerce_ref(hl, hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, false, NULL), false), t_mty, false);
    const uint32_t mid = mir_ty_data(hl->cx->module, t_mty)->id;
    const MirTypeDef *mdef = &hl->cx->module->type_defs.ptr[mid];
    const MirValue tbl = mir_b_type_get(hl->b, map, mid, 0, mdef->fields[0].ty);
    const uint32_t tid = mir_ty_data(hl->cx->module, mdef->fields[0].ty)->id;
    const MirTypeDef *tdef = &hl->cx->module->type_defs.ptr[tid];
    const MirValue sopt = mir_b_type_get(hl->b, tbl, tid, 0, tdef->fields[0].ty);
    const MirValue slots =
        mir_b_select(hl->b, mir_b_opt_is_some(hl->b, sopt), mir_b_opt_get(hl->b, sopt, MIR_PTR), mir_b_ptr_null(hl->b));
    const MirValue used =
        mir_b_emit1(hl->b, MOP_Conv, mir_b_type_get(hl->b, tbl, tid, 3, tdef->fields[3].ty), mir_imm_none(), MIR_INT);
    const MirValue f[3] = {slots, used, mir_b_iconst(hl->b, 0)};
    return mir_b_emit(hl->b, MOP_TypeNew, f, 3, mir_imm_type(mir_ty_data(hl->cx->module, cur_mty)->id), cur_mty);
  }
  if (iter_fn != MIR_NONE) {
    const MirFunc *itf = &hl->cx->module->funcs.ptr[iter_fn];
    const MirTy pty = itf->params[0].ty;
    MirValue recv = MIR_NONE;
    if (pty == MIR_PTR && hl_place_mty(hl->cx, hl->subst, hl->hfn, rv->a.place, hl->receiver_mty) != MIR_PTR) {
      recv = hl_var_arg_addr(hl, rv->a.place);
      if (recv == MIR_NONE) {
        const MirValue tmp = hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, false, NULL), false);
        recv = mir_b_slot(hl->b, mir_b_ty(hl->b, tmp));
        mir_b_store(hl->b, recv, tmp);
      }
    } else {
      recv = hl_coerce_ref(hl,
                           hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, itf->params[0].mode == MM_MOVE, NULL),
                                         itf->params[0].mode == MM_MOVE),
                           pty, itf->params[0].mode == MM_MOVE);
    }
    const MirValue cur = mir_b_call1(hl->b, iter_fn, recv);
    hl_emit_unwind_check(hl);
    return cur;
  }
  if (cur_mty == MIR_PTR) {
    const MirValue addr = hl_var_arg_addr(hl, rv->a.place);
    if (addr != MIR_NONE) return addr;
    const MirValue tmp =
        hl_coerce_ref(hl, hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, true, NULL), true), t_mty, true);
    return mir_b_slot_with(hl->b, t_mty, tmp, mir_needs_drop(hl->cx->module, t_mty));
  }
  return hl_coerce_ref(hl, hl_apply_conv(hl, rv->a.ast, hl_load_operand(hl, rv->a, true, NULL), true), cur_mty, true);
}

MirValue hl_emit_iter_next(HirLowerCtx *hl, const HirRvalue *rv) {
  uint32_t next_fn = MIR_NONE;
  MirTy cur_mty = MIR_NONE, next_mty = MIR_NONE;
  (void)hl_iter_resolve(hl->cx, hl->facts, hl->subst, rv->expr, rv->ty, NULL, &next_fn, &cur_mty, &next_mty);
  const HirLocal cur_loc = hl->hfn->places.ptr[rv->a.place].root;
  const MsTy type = hl_iter_ms_type(hl->cx, hl->facts, hl->subst, rv->expr);
  const MirTy t_mty = lower_type(hl->cx, hl->subst, type);
  if (hl_is_owned_res_list_iter(hl->cx, hl->facts, hl->subst, rv->expr, type, rv->ty)) {
    const uint32_t cid = mir_ty_data(hl->cx->module, cur_mty)->id;
    const MirValue cur = mir_b_load(hl->b, hl->slots[cur_loc], cur_mty);
    const MirValue list = mir_b_type_get(hl->b, cur, cid, 0, t_mty);
    const MirValue idx = mir_b_type_get(hl->b, cur, cid, 1, MIR_INT);
    const uint32_t lid = mir_ty_data(hl->cx->module, t_mty)->id;
    const MirTypeDef *ldef = &hl->cx->module->type_defs.ptr[lid];
    const MirTy ety = ldef->seq_elem1 - 1;
    const MirValue buf = mir_b_type_get(hl->b, list, lid, 0, ldef->fields[0].ty);
    const uint32_t bid = mir_ty_data(hl->cx->module, ldef->fields[0].ty)->id;
    const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bid];
    const MirValue len =
        mir_b_emit1(hl->b, MOP_Conv, mir_b_type_get(hl->b, buf, bid, 1, bdef->fields[1].ty), mir_imm_none(), MIR_INT);
    const LowerPick pick = lower_pick_begin(hl->b, mir_b_icmp(hl->b, MCC_LT, idx, len), next_mty, MM_MOVE);
    mir_b_store(hl->b, mir_b_ptr_field(hl->b, hl->slots[cur_loc], cid, 1),
                mir_b_binop(hl->b, MOP_IAdd, idx, mir_b_iconst(hl->b, 1)));
    const MirValue ptr = mir_b_opt_get(hl->b, mir_b_type_get(hl->b, buf, bid, 0, bdef->fields[0].ty), MIR_PTR);
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const int64_t stride = (int64_t)mir_type_mem(&l, ety).size;
    mir_layouts_free(&l);
    const MirValue slot =
        mir_b_emit2(hl->b, MOP_PtrAdd, ptr, mir_b_binop(hl->b, MOP_IMul, idx, mir_b_iconst(hl->b, stride)),
                    mir_imm_none(), MIR_PTR);
    const MirValue item = mir_b_take(hl->b, slot, ety);
    lower_pick_else(hl->b, &pick, mir_b_opt_some(hl->b, item, next_mty));
    return lower_pick_end(hl->b, &pick, mir_b_opt_none(hl->b, next_mty));
  }
  MirTy mk = MIR_NONE, mv = MIR_NONE;
  if (hl_ty_is_map_or_set(hl->cx->module, t_mty, &mk, &mv)) {
    const uint32_t cid = mir_ty_data(hl->cx->module, cur_mty)->id;
    const MirValue cur = mir_b_load(hl->b, hl->slots[cur_loc], cur_mty);
    const MirValue slots = mir_b_type_get(hl->b, cur, cid, 0, MIR_PTR);
    const MirValue used = mir_b_type_get(hl->b, cur, cid, 1, MIR_INT);
    const uint32_t mid = mir_ty_data(hl->cx->module, t_mty)->id;
    const MirTy slot_ty = hl->cx->module->type_defs.ptr[mid].map_slot1 - 1;
    const uint32_t sid = mir_ty_data(hl->cx->module, slot_ty)->id;
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const int64_t stride = (int64_t)mir_type_mem(&l, slot_ty).size;
    mir_layouts_free(&l);
    const MirValue idx_ptr = mir_b_ptr_field(hl->b, hl->slots[cur_loc], cid, 2);
    const MirBlock scan = mir_b_new_block(hl->b), chk = mir_b_new_block(hl->b), hit = mir_b_new_block(hl->b);
    const MirBlock done = mir_b_new_block(hl->b);
    const MirValue res = mir_b_add_block_param(hl->b, done, next_mty, MM_MOVE);
    const MirValue start = mir_b_type_get(hl->b, cur, cid, 2, MIR_INT);
    mir_b_br(hl->b, scan, NULL, 0);
    (void)start;
    mir_b_switch_to(hl->b, scan);
    const MirValue idx = mir_b_load(hl->b, idx_ptr, MIR_INT);
    const MirBlock miss = mir_b_new_block(hl->b);
    mir_b_cond(hl->b, mir_b_icmp(hl->b, MCC_LT, idx, used), chk, miss);
    mir_b_enter(hl->b, chk);
    const MirValue next_idx = mir_b_binop(hl->b, MOP_IAdd, idx, mir_b_iconst(hl->b, 1));
    mir_b_store(hl->b, idx_ptr, next_idx);
    const MirValue ep =
        mir_b_emit2(hl->b, MOP_PtrAdd, slots, mir_b_binop(hl->b, MOP_IMul, idx, mir_b_iconst(hl->b, stride)),
                    mir_imm_none(), MIR_PTR);
    const MirValue h = mir_b_load(hl->b, mir_b_ptr_field(hl->b, ep, sid, 0), MIR_UINT64);
    const MirValue live =
        mir_b_emit2(hl->b, MOP_ICmp, mir_b_emit2(hl->b, MOP_And, h, mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)INT64_MIN), MIR_UINT64), mir_imm_none(), MIR_UINT64),
                    mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT64), mir_imm_cc(MCC_NE), MIR_BOOL);
    mir_b_cond(hl->b, live, hit, scan);
    mir_b_seal_block(hl->b, scan);
    mir_b_enter(hl->b, hit);
    MirValue kv = mir_b_load(hl->b, mir_b_ptr_field(hl->b, ep, sid, 1), mk);
    if (mir_needs_drop(hl->cx->module, mk)) kv = mir_b_clone(hl->b, kv, mk);
    MirValue some_v = MIR_NONE;
    if (mv == MIR_VOID) {
      some_v = mir_b_opt_some(hl->b, kv, next_mty);
    } else {
      MirValue vv = mir_b_load(hl->b, mir_b_ptr_field(hl->b, ep, sid, 2), mv);
      if (mir_needs_drop(hl->cx->module, mv)) vv = mir_b_clone(hl->b, vv, mv);
      const MirTy ety = mir_ty_data(hl->cx->module, next_mty)->elem;
      const MirValue ef[2] = {kv, vv};
      const MirValue ent = mir_b_emit(hl->b, MOP_TypeNew, ef, 2, mir_imm_type(mir_ty_data(hl->cx->module, ety)->id), ety);
      some_v = mir_b_opt_some(hl->b, ent, next_mty);
    }
    mir_b_br(hl->b, done, &some_v, 1);
    mir_b_enter(hl->b, miss);
    const MirValue none_v = mir_b_opt_none(hl->b, next_mty);
    mir_b_br(hl->b, done, &none_v, 1);
    mir_b_enter(hl->b, done);
    return res;
  }
  const MirTyData *cd = mir_ty_data(hl->cx->module, cur_mty);
  if (cd != NULL && cd->kind == MK_IFACE) {
    const MirIfaceDef *iface = &hl->cx->module->ifaces.ptr[cd->id];
    const MirMethodSig *sig = &iface->methods[next_fn];
    const MirValue self_arg = mir_b_load(hl->b, hl->slots[cur_loc], cur_mty);
    const MirValue res =
        mir_b_emit(hl->b, MOP_Call, &self_arg, 1, (MirImm){.tag = MI_METHOD, .a = cd->id, .b = next_fn}, sig->ret);
    hl_emit_unwind_check(hl);
    return hl_unwrap_iter_result(hl, res, next_mty);
  }
  const MirFunc *nf = &hl->cx->module->funcs.ptr[next_fn];
  MirValue args[8];
  const MirValue cur_ptr = cur_mty == MIR_PTR ? mir_b_load(hl->b, hl->slots[cur_loc], MIR_PTR) : hl->slots[cur_loc];
  args[0] = nf->params[0].ty == MIR_PTR ? cur_ptr : mir_b_load(hl->b, cur_ptr, t_mty);
  for (uint32_t i = 1; i < nf->nparams; i++) {
    const MirTy pty = nf->params[i].ty;
    args[i] = pty == MIR_VOID ? mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID) : mir_b_opt_none(hl->b, pty);
  }
  const MirValue res = mir_b_call(hl->b, next_fn, args, nf->nparams);
  hl_emit_unwind_check(hl);
  return hl_unwrap_iter_result(hl, res, next_mty);
}

bool hl_indexed_at_info(Lower *cx, MirTy cont_ty, MirTy *key_out, MirTy *val_out, uint32_t *fn_or_mid_out,
                        bool *is_iface_out) {
  const MirTyData *d = cont_ty != MIR_NONE ? mir_ty_data(cx->module, cont_ty) : NULL;
  if (d == NULL) return false;
  if (d->kind == MK_IFACE) {
    const MirIfaceDef *iface = &cx->module->ifaces.ptr[d->id];
    for (uint32_t i = 0; i < iface->nmethods; i++) {
      if (ms_span_is_text(ms_names_span(&cx->module->names, iface->methods[i].name), "at") &&
          iface->methods[i].nparams == 1 && iface->methods[i].ret != MIR_PTR && iface->methods[i].ret != MIR_VOID) {
        if (key_out != NULL) *key_out = iface->methods[i].params[0];
        if (val_out != NULL) *val_out = iface->methods[i].ret;
        if (fn_or_mid_out != NULL) *fn_or_mid_out = i;
        if (is_iface_out != NULL) *is_iface_out = true;
        return true;
      }
    }
    return false;
  }
  const MsTy src = lower_source_type(cx, cont_ty);
  if (src == MS_TY_NONE) return false;
  MsName at_name = MS_NAME_EMPTY;
  if (!ms_names_find(cx->program->names, ms_span_of_text("at"), &at_name)) return false;
  const uint32_t m = lower_operation_method(cx, src, at_name, NULL, 0, MS_TY_NONE, false);
  if (m == MIR_NONE || cx->module->funcs.ptr[m].nparams != 2 || cx->module->funcs.ptr[m].ret == MIR_VOID) return false;
  const MirTy rty = cx->module->funcs.ptr[m].ret;
  const MirTyData *rd = mir_ty_data(cx->module, rty);
  const MirTy vty = (rd != NULL && rd->kind == MK_REF) ? rd->elem : rty;
  if (key_out != NULL) *key_out = cx->module->funcs.ptr[m].params[1].ty;
  if (val_out != NULL) *val_out = vty;
  if (fn_or_mid_out != NULL) *fn_or_mid_out = m;
  if (is_iface_out != NULL) *is_iface_out = false;
  return true;
}

MirValue hl_emit_indexed_at(HirLowerCtx *hl, MirValue cont, MirValue cont_addr, MirTy cont_ty, HirLocal key_loc,
                            MirTy *val_out) {
  MirTy kty = MIR_NONE, vty = MIR_NONE;
  uint32_t target = MIR_NONE;
  bool is_iface = false;
  (void)hl_indexed_at_info(hl->cx, cont_ty, &kty, &vty, &target, &is_iface);
  const MirTy raw_kty = hl->local_tys[key_loc];
  MirValue key = hl->slots[key_loc] != MIR_NONE ? mir_b_load(hl->b, hl->slots[key_loc], raw_kty)
                                                : mir_b_use_var(hl->b, hl->vars[key_loc]);
  key = hl_coerce_ref(hl, key, kty, false);
  MirValue res = MIR_NONE;
  if (is_iface) {
    const MirTyData *d = mir_ty_data(hl->cx->module, cont_ty);
    const MirValue cv = cont != MIR_NONE ? cont : mir_b_load(hl->b, cont_addr, cont_ty);
    const MirValue a[2] = {cv, key};
    res = mir_b_emit(hl->b, MOP_Call, a, 2, (MirImm){.tag = MI_METHOD, .a = d->id, .b = target}, vty);
  } else {
    const MirFunc *mf = &hl->cx->module->funcs.ptr[target];
    MirValue recv = MIR_NONE;
    if (mf->params[0].ty == MIR_PTR) {
      recv = cont_addr != MIR_NONE ? cont_addr : mir_b_slot_with(hl->b, cont_ty, cont, false);
    } else {
      recv = cont != MIR_NONE ? cont : mir_b_load(hl->b, cont_addr, cont_ty);
    }
    res = mir_b_call2(hl->b, target, recv, key);
    const MirTyData *rd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, res));
    if (rd != NULL && rd->kind == MK_REF) res = mir_b_load(hl->b, res, vty);
  }
  hl_emit_unwind_check(hl);
  if (val_out != NULL) *val_out = vty;
  return res;
}

MirValue hl_emit_indexed_slot(HirLowerCtx *hl, MirValue cont_addr, MirTy cont_ty, HirLocal key_loc, MirTy *val_out) {
  MsName slot_name = MS_NAME_EMPTY;
  const MsTy src = lower_source_type(hl->cx, cont_ty);
  const uint32_t slot_fn = (src != MS_TY_NONE && ms_names_find(hl->cx->program->names, ms_span_of_text("slot"), &slot_name))
                               ? lower_operation_method(hl->cx, src, slot_name, NULL, 0, MS_TY_NONE, false)
                               : MIR_NONE;
  if (slot_fn != MIR_NONE && hl->cx->module->funcs.ptr[slot_fn].nparams == 2 &&
      hl->cx->module->funcs.ptr[slot_fn].ret == MIR_PTR) {
    const MirFunc *sf = &hl->cx->module->funcs.ptr[slot_fn];
    const MirTy raw_kty = hl->local_tys[key_loc];
    MirValue key = hl->slots[key_loc] != MIR_NONE ? mir_b_load(hl->b, hl->slots[key_loc], raw_kty)
                                                  : mir_b_use_var(hl->b, hl->vars[key_loc]);
    key = hl_coerce_ref(hl, key, sf->params[1].ty, false);
    const MirValue recv = sf->params[0].ty == MIR_PTR ? cont_addr : mir_b_load(hl->b, cont_addr, cont_ty);
    const MirValue addr = mir_b_call2(hl->b, slot_fn, recv, key);
    hl_emit_unwind_check(hl);
    MirTy vty = MIR_NONE;
    (void)hl_indexed_at_info(hl->cx, cont_ty, NULL, &vty, NULL, NULL);
    if (val_out != NULL && vty != MIR_NONE) *val_out = vty;
    return addr;
  }
  MirTy vty = cont_ty;
  const MirValue v = hl_emit_indexed_at(hl, MIR_NONE, cont_addr, cont_ty, key_loc, &vty);
  if (val_out != NULL) *val_out = vty;
  return mir_b_slot_with(hl->b, vty, v, false);
}

uint32_t hl_operation_index(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t,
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

MirValue hl_load_operand(HirLowerCtx *hl, HirOperand op, bool want_owned, MirTy *out_ty) {
  if (op.ast != 0) {
    const MsConversion *rc = ms_facts_conversion_of(hl->facts, op.ast, MS_CONV_REF);
    if (rc != NULL && ms_facts_conversion_of(hl->facts, op.ast, MS_CONV_SHARED_BORROW) == NULL) {
      const MirTy to = lower_type(hl->cx, hl->subst, rc->to);
      if (to != MIR_NONE && mir_ty_data(hl->cx->module, to)->kind == MK_REF) {
        const HirPlace rp = hl->hfn->places.ptr[op.place];
        MirTy pty = MIR_VOID;
        MirValue addr = MIR_NONE;
        if (rp.proj_len == 0 && hl->local_tys[rp.root] == MIR_PTR) {
          addr = hl_load_place(hl, op.place, NULL);
          pty = hl_local_mty(hl->cx, hl->subst, &hl->hfn->locals.ptr[rp.root], hl->receiver_mty);
        } else {
          addr = hl_place_addr(hl, op.place, &pty);
          if (addr == MIR_NONE) {
            const MirValue val = hl_load_place(hl, op.place, &pty);
            addr = mir_b_slot_with(hl->b, pty, val, false);
          }
        }
        const MirTyData *pd = pty != MIR_NONE ? mir_ty_data(hl->cx->module, pty) : NULL;
        if (pd != NULL && pd->kind == MK_REF) {
          addr = mir_b_load(hl->b, addr, pty);
          pty = pd->elem;
          pd = mir_ty_data(hl->cx->module, pty);
        }
        if (pd != NULL && pd->is_opt && ms_facts_conversion_of(hl->facts, op.ast, MS_CONV_NARROW) != NULL) {
          addr = mir_b_emit1(hl->b, MOP_PtrAlt, addr, mir_imm_altfield(mir_b_opt_alt(hl->b, pty), MIR_OPT_SOME, 0),
                             MIR_PTR);
        }
        if (out_ty != NULL) *out_ty = to;
        return mir_b_ty(hl->b, addr) == to ? addr : mir_b_emit1(hl->b, MOP_Conv, addr, mir_imm_none(), to);
      }
    }
    if (rc != NULL) want_owned = false;
  }
  const HirPlace p = hl->hfn->places.ptr[op.place];
  const uint16_t rfl = hl->hfn->locals.ptr[p.root].flags;
  MirTy ty = MIR_VOID;
  MirValue v = MIR_NONE;
  if (want_owned && op.mode == HIR_MOVE && p.proj_len == 0 && (rfl & HIR_LF_PARAM) != 0 && (rfl & HIR_LF_VAR) != 0 &&
      hl->slots[p.root] != MIR_NONE && mir_needs_drop(hl->cx->module, hl->local_tys[p.root])) {
    ty = hl->local_tys[p.root];
    v = mir_b_take(hl->b, hl->slots[p.root], ty);
    mir_b_put(hl->b, hl->slots[p.root], mir_b_take(hl->b, mir_b_slot(hl->b, ty), ty));
  } else {
    v = hl_load_place(hl, op.place, &ty);
  }
  if (out_ty != NULL) *out_ty = ty;
  const bool is_borrowed = hl->borrowed_local != NULL && hl->borrowed_local[p.root] != 0;
  if (want_owned && !is_borrowed && hl->res_live != NULL && hl->res_live[p.root] != MIR_NONE &&
      op.mode == HIR_MOVE) {
    if (hl->res_field_mask != NULL && hl->res_field_mask[p.root] != MIR_NONE) {
      hl_res_field_mask_update(hl, op.place, false);
    } else {
      mir_b_store(hl->b, hl->res_live[p.root], mir_b_bconst(hl->b, false));
    }
  }
  if (want_owned && !is_borrowed && p.proj_len == 0 && op.mode != HIR_MOVE) {
    const MsTy raw = p.ty;
    const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&hl->cx->program->types, raw, hl->subst->vars, hl->subst->args, hl->subst->count) : MS_TY_NONE;
    if (ct != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, ct)) {
      if (hl->borrowed_local != NULL) hl->borrowed_local[p.root] = 1;
      if (hl->res_live != NULL && hl->res_live[p.root] != MIR_NONE) {
        mir_b_store(hl->b, hl->res_live[p.root], mir_b_bconst(hl->b, false));
      }
      return v;
    }
  }
  if (want_owned && (op.mode != HIR_MOVE || is_borrowed) && mir_needs_drop(hl->cx->module, ty)) {
    return mir_b_clone(hl->b, v, ty);
  }
  return v;
}

static bool hl_local_is_place_ptr(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                                  const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, HirLocal root,
                                  int depth, bool *from_view_call_out) {
  if (from_view_call_out != NULL) *from_view_call_out = false;
  if (depth > 4 || root < hfn->nparams || root >= hfn->locals.len) return false;
  const bool is_place = inst != NULL && inst->target.place;
  if (!is_place && (hfn->locals.ptr[root].flags & HIR_LF_TEMP) == 0) return false;
  uint32_t ndefs = 0;
  bool has_addr_def = false, has_view_call = false;
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= hfn->places.len || hfn->places.ptr[s.dst].root != root) continue;
      if (hfn->places.ptr[s.dst].proj_len != 0) return false;
      ndefs++;
      if (s.rvalue.kind == HRV_CONST_VOID) continue;
      if (s.rvalue.kind == HRV_REF) { has_addr_def = true; continue; }
      if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < hfn->places.len) {
        const HirPlace sp = hfn->places.ptr[s.rvalue.a.place];
        const MirTy sty = hl_place_mty(cx, subst, hfn, s.rvalue.a.place, recv_mty);
        const bool from_param = sp.root < hfn->nparams && hl_param_by_addr(cx, inst, stub, subst, hfn, recv_mty, sp.root);
        const bool from_ref = (hfn->locals.ptr[sp.root].flags & HIR_LF_BY_REF) != 0;
        bool sub_view = false;
        const bool from_ptr = sp.root != root &&
                              hl_local_is_place_ptr(cx, inst, stub, facts, subst, hfn, recv_mty, sp.root, depth + 1, &sub_view);
        if (sub_view) has_view_call = true;
        if (sty == MIR_PTR || from_param || from_ref || from_ptr) { has_addr_def = true; continue; }
      }
      return false;
    }
    const HirTerm t = bb->term;
    if (t.kind != HT_CALL || t.dst >= hfn->places.len || hfn->places.ptr[t.dst].root != root) continue;
    if (hfn->places.ptr[t.dst].proj_len != 0) return false;
    ndefs++;
    const MsCall *c = ms_facts_call(facts, t.ast);
    if (c == NULL) return false;
    if (c->callee.kind == MS_REF_FUNCTION) {
      const MsSymbolId sym = fn_symbol_at(cx, c->callee.decl);
      if (hl_is_raw_buf_fn(cx, sym) &&
          ms_span_is_text(ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name), "buf_view_at")) {
        has_addr_def = true;
        has_view_call = true;
        continue;
      }
      if (ms_own_declared_view_result(cx->program, &c->callee)) { has_addr_def = true; has_view_call = true; continue; }
      return false;
    }
    if ((c->callee.kind == MS_REF_METHOD || c->callee.kind == MS_REF_OPERATION) &&
        ms_own_declared_view_result(cx->program, &c->callee)) {
      has_addr_def = true;
      has_view_call = true;
      continue;
    }
    return false;
  }
  if (from_view_call_out != NULL) *from_view_call_out = has_view_call;
  return ndefs > 0 && has_addr_def;
}

bool hl_is_place_ptr_temp(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                          const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, HirPlaceId pid) {
  if (pid >= hfn->places.len) return false;
  return hl_local_is_place_ptr(cx, inst, stub, facts, subst, hfn, recv_mty, hfn->places.ptr[pid].root, 0, NULL);
}

HirPlaceId hl_place_ret_src(const HirFunc *hfn, const HirBlockData *bb, HirPlaceId pid, bool *is_null_out) {
  if (is_null_out != NULL) *is_null_out = false;
  for (int hop = 0; hop < 4 && pid < hfn->places.len && hfn->places.ptr[pid].proj_len == 0; hop++) {
    bool found = false;
    for (size_t si = bb->stmts.len; si > 0; si--) {
      const HirStmt s = bb->stmts.ptr[si - 1];
      if (s.kind != HS_ASSIGN || s.dst != pid) continue;
      if (s.rvalue.kind == HRV_CONST_VOID || s.rvalue.kind == HRV_REF) {
        if (is_null_out != NULL) *is_null_out = true;
        return pid;
      }
      if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < hfn->places.len) {
        pid = s.rvalue.a.place;
        found = true;
      }
      break;
    }
    if (!found) break;
  }
  return pid;
}

void hl_resolve_iter_locals(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const MsFacts *facts,
                            const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, MirTy *local_tys,
                            uint8_t *needs_slot, uint8_t *borrowed_local) {
  const bool is_place = inst != NULL && inst->target.place;
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= hfn->places.len) continue;
      if (s.rvalue.kind != HRV_ITER_INIT && s.rvalue.kind != HRV_ITER_NEXT) continue;
      uint32_t next_fn = MIR_NONE;
      MirTy cur_mty = MIR_NONE, next_mty = MIR_NONE;
      if (!hl_iter_resolve(cx, facts, subst, s.rvalue.expr, s.rvalue.ty, NULL, &next_fn, &cur_mty, &next_mty)) continue;
      const HirLocal root = hfn->places.ptr[s.dst].root;
      if (s.rvalue.kind == HRV_ITER_INIT) {
        local_tys[root] = cur_mty;
        needs_slot[root] = 1;
      } else {
        local_tys[root] = next_mty;
        const MirTyData *cd = mir_ty_data(cx->module, cur_mty);
        const bool is_iface_cur = cd != NULL && cd->kind == MK_IFACE;
        const bool iface_borrowed = is_iface_cur && next_fn != MIR_NONE &&
                                    cx->module->ifaces.ptr[cd->id].methods[next_fn].ret_borrowed;
        const bool fn_borrowed = next_fn != MIR_NONE && !is_iface_cur && next_fn < cx->module->funcs.len &&
                                 (cx->module->funcs.ptr[next_fn].ret_borrowed ||
                                  cx->module->funcs.ptr[next_fn].ret_view);
        if (next_mty == MIR_PTR || iface_borrowed || fn_borrowed) borrowed_local[root] = 1;
      }
    }
  }
  if (is_place) {
    uint8_t *ret_flow = ms_alloc_zeroed(hfn->locals.len + 1);
    for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
      const HirTerm t = hfn->blocks.ptr[bi].term;
      if (t.kind == HT_RETURN && t.value.place < hfn->places.len) {
        ret_flow[hfn->places.ptr[t.value.place].root] = 1;
      }
    }
    for (bool changed = true; changed;) {
      changed = false;
      for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
        const HirBlockData *bb = &hfn->blocks.ptr[bi];
        for (size_t si = 0; si < bb->stmts.len; si++) {
          const HirStmt s = bb->stmts.ptr[si];
          if (s.kind == HS_ASSIGN && s.dst < hfn->places.len && s.rvalue.kind == HRV_USE &&
              s.rvalue.a.place < hfn->places.len && ret_flow[hfn->places.ptr[s.dst].root] != 0) {
            const HirLocal sr = hfn->places.ptr[s.rvalue.a.place].root;
            if (sr >= hfn->nparams && ret_flow[sr] == 0) { ret_flow[sr] = 1; changed = true; }
          }
        }
      }
    }
    for (HirLocal root = hfn->nparams; root < hfn->locals.len; root++) {
      bool from_view_call = false;
      if (hl_local_is_place_ptr(cx, inst, stub, facts, subst, hfn, recv_mty, root, 0, &from_view_call) &&
          (from_view_call || ret_flow[root] != 0)) {
        local_tys[root] = MIR_PTR;
      }
    }
    ms_free(ret_flow);
  }
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.rvalue.kind != HRV_USE || s.dst >= hfn->places.len || s.rvalue.a.place >= hfn->places.len) continue;
      const HirPlace dp = hfn->places.ptr[s.dst], sp = hfn->places.ptr[s.rvalue.a.place];
      if (dp.proj_len != 0 || sp.proj_len != 0 || dp.root < hfn->nparams || sp.root < hfn->nparams) continue;
      if ((hfn->locals.ptr[dp.root].flags & HIR_LF_ALIAS) == 0 || (hfn->locals.ptr[sp.root].flags & HIR_LF_TEMP) == 0) continue;
      const MirTy dty = local_tys[dp.root];
      if (dty == MIR_PTR || dty == MIR_VOID ||
          (dty != MIR_NONE && (mir_ty_data(cx->module, dty)->is_opt || mir_ty_data(cx->module, dty)->kind == MK_REF))) continue;
      bool is_view_call = false;
      for (size_t bj = 0; bj < hfn->blocks.len && !is_view_call; bj++) {
        const HirTerm t = hfn->blocks.ptr[bj].term;
        if (t.kind != HT_CALL || t.dst >= hfn->places.len || hfn->places.ptr[t.dst].root != sp.root) continue;
        if (t.expr != NULL && ms_own_call_is_place(cx->program, facts, t.expr) && t.nargs > 0 &&
            t.args[0].place < hfn->places.len && (hfn->locals.ptr[hfn->places.ptr[t.args[0].place].root].flags & HIR_LF_VAR) != 0) {
          is_view_call = true;
        }
      }
      if (is_view_call) {
        local_tys[sp.root] = MIR_PTR;
        local_tys[dp.root] = MIR_PTR;
        needs_slot[sp.root] = 0;
        needs_slot[dp.root] = 0;
      }
    }
  }
  for (size_t bj = 0; bj < hfn->blocks.len; bj++) {
    const HirTerm t = hfn->blocks.ptr[bj].term;
    if (t.kind != HT_CALL || t.dst >= hfn->places.len || t.expr == NULL) continue;
    const HirPlace dp = hfn->places.ptr[t.dst];
    if (dp.proj_len != 0 || dp.root < hfn->nparams || (hfn->locals.ptr[dp.root].flags & HIR_LF_TEMP) == 0) continue;
    const MirTy dty = local_tys[dp.root];
    if (dty == MIR_PTR || dty == MIR_VOID ||
        (dty != MIR_NONE && (mir_ty_data(cx->module, dty)->is_opt || mir_ty_data(cx->module, dty)->kind == MK_REF))) continue;
    if (!ms_own_call_is_place(cx->program, facts, t.expr)) continue;
    bool used_as_var = false;
    for (size_t bk = 0; bk < hfn->blocks.len && !used_as_var; bk++) {
      const HirTerm ct = hfn->blocks.ptr[bk].term;
      if (ct.kind != HT_CALL || ct.expr == NULL) continue;
      const MsCall *cc = ms_facts_call(facts, ct.ast);
      if (cc == NULL) continue;
      for (uint32_t ai = 0; ai < ct.nargs; ai++) {
        if (ct.args[ai].place >= hfn->places.len || hfn->places.ptr[ct.args[ai].place].root != dp.root) continue;
        if (ai < cc->arg_count && (cc->args[ai].flags & MS_PARAM_VAR) != 0) { used_as_var = true; break; }
        if (ai == 0 && cc->callee.kind == MS_REF_METHOD) {
          const MsMethodEntry *me = ms_check_method_at(cx->program, cc->callee.decl.module, cc->callee.decl.node);
          if (me != NULL && me->source != NULL && me->source->mutating) { used_as_var = true; break; }
        }
      }
    }
    if (used_as_var) {
      local_tys[dp.root] = MIR_PTR;
      needs_slot[dp.root] = 0;
    }
  }
  uint8_t *ref_flow = ms_alloc_zeroed(hfn->locals.len + 1);
  for (size_t bj = 0; bj < hfn->blocks.len; bj++) {
    const HirBlockData *bbj = &hfn->blocks.ptr[bj];
    for (size_t sj = 0; sj < bbj->stmts.len; sj++) {
      const HirStmt st = bbj->stmts.ptr[sj];
      if (st.kind != HS_ASSIGN) continue;
      if (st.rvalue.a.place < hfn->places.len && st.rvalue.a.ast != 0 &&
          ms_facts_conversion_of(facts, st.rvalue.a.ast, MS_CONV_REF) != NULL) {
        ref_flow[hfn->places.ptr[st.rvalue.a.place].root] = 1;
      }
      for (uint32_t ai = 0; ai < st.rvalue.nargs; ai++) {
        const HirOperand op = st.rvalue.args[ai];
        if (op.place < hfn->places.len && op.ast != 0 &&
            ms_facts_conversion_of(facts, op.ast, MS_CONV_REF) != NULL) {
          ref_flow[hfn->places.ptr[op.place].root] = 1;
        }
      }
    }
    if (bbj->term.kind == HT_CALL) {
      for (uint32_t ai = 0; ai < bbj->term.nargs; ai++) {
        const HirOperand op = bbj->term.args[ai];
        if (op.place < hfn->places.len && op.ast != 0 &&
            ms_facts_conversion_of(facts, op.ast, MS_CONV_REF) != NULL) {
          ref_flow[hfn->places.ptr[op.place].root] = 1;
        }
      }
    }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
      const HirBlockData *bb = &hfn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt st = bb->stmts.ptr[si];
        if (st.kind != HS_ASSIGN || st.rvalue.kind != HRV_USE || st.dst >= hfn->places.len ||
            st.rvalue.a.place >= hfn->places.len) {
          continue;
        }
        const HirLocal dr = hfn->places.ptr[st.dst].root;
        const HirLocal sr = hfn->places.ptr[st.rvalue.a.place].root;
        const bool is_var_place_bind =
            (hfn->locals.ptr[dr].flags & HIR_LF_VAR) != 0 && (hfn->locals.ptr[sr].flags & HIR_LF_ALIAS) != 0 &&
            (hfn->locals.ptr[sr].flags & HIR_LF_TEMP) != 0;
        if (is_var_place_bind && ref_flow[dr] == 0) {
          ref_flow[dr] = 1;
          changed = true;
        }
        const bool is_borrow_bind =
            (hfn->locals.ptr[dr].flags & HIR_LF_VAR) == 0 &&
            (hfn->places.ptr[st.rvalue.a.place].proj_len > 0 || (hfn->locals.ptr[sr].flags & HIR_LF_TEMP) == 0);
        if (ref_flow[dr] != 0 && ((hfn->locals.ptr[dr].flags & HIR_LF_ALIAS) != 0 || is_borrow_bind || is_var_place_bind) &&
            sr >= hfn->nparams && ref_flow[sr] == 0) {
          ref_flow[sr] = 1;
          changed = true;
        }
      }
    }
  }
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirTerm t = hfn->blocks.ptr[bi].term;
    if (t.kind != HT_CALL || t.dst >= hfn->places.len || hfn->places.ptr[t.dst].proj_len != 0) continue;
    const HirLocal root = hfn->places.ptr[t.dst].root;
    if (root < hfn->nparams || ref_flow[root] == 0 || (hfn->locals.ptr[root].flags & HIR_LF_TEMP) == 0 ||
        local_tys[root] == MIR_PTR) {
      continue;
    }
    if (t.expr != NULL && ms_own_call_place(cx->program, facts, t.expr) != MS_PLACE_NONE) {
      local_tys[root] = MIR_PTR;
      needs_slot[root] = 0;
    }
  }
  for (bool pchanged = true; pchanged;) {
    pchanged = false;
    for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
      const HirBlockData *bb = &hfn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt st = bb->stmts.ptr[si];
        if (st.kind != HS_ASSIGN || st.rvalue.kind != HRV_USE || st.dst >= hfn->places.len ||
            hfn->places.ptr[st.dst].proj_len != 0 || st.rvalue.a.place >= hfn->places.len) {
          continue;
        }
        const HirLocal dr = hfn->places.ptr[st.dst].root;
        const HirPlace sp = hfn->places.ptr[st.rvalue.a.place];
        const bool src_is_ref = (hfn->locals.ptr[dr].flags & HIR_LF_ALIAS) != 0 ||
                                (sp.proj_len > 0 && st.rvalue.a.mode != HIR_MOVE) || local_tys[sp.root] == MIR_PTR;
        const bool var_place_borrow = (hfn->locals.ptr[dr].flags & HIR_LF_VAR) != 0 &&
                                      local_tys[sp.root] == MIR_PTR &&
                                      (hfn->locals.ptr[sp.root].flags & HIR_LF_ALIAS) != 0;
        if (dr < hfn->nparams || (!var_place_borrow && (ref_flow[dr] == 0 || (hfn->locals.ptr[dr].flags & HIR_LF_VAR) != 0)) ||
            !src_is_ref || local_tys[dr] == MIR_PTR) {
          continue;
        }
        const MirTy dty = local_tys[dr];
        if (dty == MIR_VOID || (dty != MIR_NONE && mir_ty_data(cx->module, dty)->kind == MK_REF)) continue;
        local_tys[dr] = MIR_PTR;
        needs_slot[dr] = 0;
        if (sp.proj_len > 0 || local_tys[sp.root] != MIR_PTR) needs_slot[sp.root] = 1;
        pchanged = true;
      }
    }
  }
  ms_free(ref_flow);
}

/* Returns true when an HS_ASSIGN `droot = sp` (HRV_USE) can safely borrow `sp` without cloning
 * or dropping `droot`: either every assignment to `droot` reads from an immutable borrowed local,
 * or `droot` is a single-def projected temp that dies in the immediate join block before `sp.root` changes. */
bool hl_can_borrow_prop(const HirLowerCtx *hl, size_t bi, size_t si, HirLocal droot, HirPlace sp, MirTy dty,
                        uint8_t rv_mode) {
  const HirFunc *hfn = hl->hfn;
  const HirBlockData *bb = &hfn->blocks.ptr[bi];
  if (hl->borrowed_local[sp.root] == 1 && (hfn->locals.ptr[sp.root].flags & HIR_LF_VAR) == 0) {
    for (size_t b2 = 0; b2 < hfn->blocks.len; b2++) {
      const HirBlockData *bb2 = &hfn->blocks.ptr[b2];
      for (size_t s2 = 0; s2 < bb2->stmts.len; s2++) {
        const HirStmt st2 = bb2->stmts.ptr[s2];
        if (st2.kind != HS_ASSIGN || st2.dst >= hfn->places.len || hfn->places.ptr[st2.dst].root != droot) continue;
        if (st2.rvalue.kind != HRV_USE || st2.rvalue.a.place >= hfn->places.len) return false;
        const HirLocal sr = hfn->places.ptr[st2.rvalue.a.place].root;
        if (hl->borrowed_local[sr] != 1 || (hfn->locals.ptr[sr].flags & HIR_LF_VAR) != 0) return false;
      }
      if (bb2->term.kind == HT_CALL && bb2->term.dst < hfn->places.len &&
          hfn->places.ptr[bb2->term.dst].root == droot) {
        return false;
      }
    }
    return true;
  }
  if ((hfn->locals.ptr[droot].flags & HIR_LF_TEMP) == 0 || rv_mode == HIR_MOVE || sp.proj_len == 0 ||
      !mir_needs_drop(hl->cx->module, dty) || bb->term.kind != HT_GOTO || bb->term.target >= hfn->blocks.len) {
    return false;
  }
  for (size_t b2 = 0; b2 < hfn->blocks.len; b2++) {
    const HirBlockData *bb2 = &hfn->blocks.ptr[b2];
    for (size_t s2 = 0; s2 < bb2->stmts.len; s2++) {
      if (b2 == bi && s2 == si) continue;
      const HirStmt st2 = bb2->stmts.ptr[s2];
      if (st2.kind == HS_ASSIGN && st2.dst < hfn->places.len && hfn->places.ptr[st2.dst].root == droot) return false;
    }
    if (bb2->term.kind == HT_CALL && bb2->term.dst < hfn->places.len && hfn->places.ptr[bb2->term.dst].root == droot) {
      return false;
    }
  }
  const HirBlockData *jbb = &hfn->blocks.ptr[bb->term.target];
  for (size_t s2 = 0; s2 < jbb->stmts.len; s2++) {
    const HirStmt st2 = jbb->stmts.ptr[s2];
    if (st2.kind == HS_STORAGE_DEAD && st2.local == droot) return true;
    if (st2.kind == HS_ASSIGN && st2.dst < hfn->places.len && hfn->places.ptr[st2.dst].root == sp.root) return false;
  }
  return false;
}

