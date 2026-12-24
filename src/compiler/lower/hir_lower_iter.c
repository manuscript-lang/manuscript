/* compiler/lower/hir_lower_iter.c: HIR iterator, cursor, operand load, and place-pointer resolution helpers. */
#include "base/alloc.h"
#include "base/string.h"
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

static MirTy hl_split_iter_ty(Lower *cx) {
  MirModule *m = cx->module;
  const MsName nm = mir_name(m, ms_span_of_text("hir.split_iter"));
  uint32_t id = mir_type_by_name(m, nm);
  if (id == MIR_NONE) {
    id = mir_add_type(m, nm);
    MirField *f = MS_ARENA_NEW_ARRAY(&m->arena, MirField, 5);
    f[0] = (MirField){.name = mir_name(m, ms_span_of_text("text")), .ty = MIR_STR, .borrowed = true};
    f[1] = (MirField){.name = mir_name(m, ms_span_of_text("sep")), .ty = MIR_STR, .borrowed = true};
    f[2] = (MirField){.name = mir_name(m, ms_span_of_text("at")), .ty = MIR_INT};
    f[3] = (MirField){.name = mir_name(m, ms_span_of_text("end")), .ty = MIR_INT};
    f[4] = (MirField){.name = mir_name(m, ms_span_of_text("sep_len")), .ty = MIR_INT};
    m->type_defs.ptr[id].fields = f;
    m->type_defs.ptr[id].nfields = 5;
  }
  return mir_ty_type(m, id);
}

static MirTy hl_chars_iter_ty(Lower *cx) {
  MirModule *m = cx->module;
  const MsName nm = mir_name(m, ms_span_of_text("hir.chars_iter"));
  uint32_t id = mir_type_by_name(m, nm);
  if (id == MIR_NONE) {
    id = mir_add_type(m, nm);
    MirField *f = MS_ARENA_NEW_ARRAY(&m->arena, MirField, 3);
    f[0] = (MirField){.name = mir_name(m, ms_span_of_text("text")), .ty = MIR_STR, .borrowed = true};
    f[1] = (MirField){.name = mir_name(m, ms_span_of_text("len")), .ty = MIR_INT};
    f[2] = (MirField){.name = mir_name(m, ms_span_of_text("at")), .ty = MIR_INT};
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
    lower_emit_list_close_body(cx, &b, mir_b_type_get(&b, cursor, id, 0, list_ty),
                               mir_b_type_get(&b, cursor, id, 1, MIR_INT), false, part_close);
    const uint32_t close_fn = lower_b_finish(&b);
    if (close_fn == MIR_NONE) return MIR_NONE;
    m->type_defs.ptr[id].drop_fn1 = close_fn + 1;
    return cty;
  }
}

typedef enum HirIterKind { HIT_NONE, HIT_RES_LIST, HIT_MAP_SET, HIT_STR_SPLIT, HIT_STR_CHARS, HIT_IFACE, HIT_METHOD } HirIterKind;

typedef struct HirIterPlan {
  HirIterKind kind;
  MirTy t_mty, cur_mty, next_mty, mk, mv;
  uint32_t iter_fn, next_fn;
} HirIterPlan;

static bool hl_iter_unwrap_ret(const MirModule *m, MirTy *ret) {
  uint32_t ralt = 0;
  if (!lower_result_def(m, *ret, &ralt)) return true;
  if (m->alts.ptr[ralt].cases[0].nfields != 1) return false;
  *ret = m->alts.ptr[ralt].cases[0].fields[0].ty;
  return true;
}

static HirIterPlan hl_iter_plan(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsExpr *iter_expr,
                                MsTy elem_ms, uint8_t str_op) {
  HirIterPlan p = {.t_mty = MIR_NONE, .cur_mty = MIR_NONE, .next_mty = MIR_NONE, .mk = MIR_NONE, .mv = MIR_NONE,
                   .iter_fn = MIR_NONE, .next_fn = MIR_NONE};
  if (str_op == 1 || str_op == 2) {
    p.kind = str_op == 1 ? HIT_STR_SPLIT : HIT_STR_CHARS;
    p.t_mty = MIR_STR;
    p.cur_mty = str_op == 1 ? hl_split_iter_ty(cx) : hl_chars_iter_ty(cx);
    p.next_mty = mir_ty_opt(cx->module, MIR_STR);
    return p;
  }
  if (iter_expr == NULL) return p;
  const MsExpr *src_expr = str_op >= 3 ? iter_expr->u.call.callee->u.member.left : iter_expr;
  MsTy raw = ms_facts_type(facts, src_expr->id);
  for (size_t ci = 0; ci < facts->conversions.len; ci++) {
    if (facts->conversions.ptr[ci].node == src_expr->id && facts->conversions.ptr[ci].kind == MS_CONV_NARROW) {
      raw = facts->conversions.ptr[ci].to;
    }
  }
  if (raw == MS_TY_NONE) return p;
  MsTy type = ms_ty_unref(&cx->program->types,
                          ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count));
  p.t_mty = lower_type(cx, subst, type);
  if (p.t_mty == MIR_NONE) return p;
  if (str_op == 0 && ms_facts_use(facts, iter_expr->id) == MS_USE_MOVE &&
      ms_ty_is(&cx->program->types, type, MS_BUILTIN_List) && elem_ms != MS_TY_NONE) {
    const MsTy c_elem = ms_ty_subst(&cx->program->types, elem_ms, subst->vars, subst->args, subst->count);
    MirTy ety = MIR_NONE;
    if (ms_check_holds_resource(cx->program, c_elem) && mir_ty_is_list(cx->module, p.t_mty, &ety) && ety != MIR_NONE) {
      p.cur_mty = hl_list_cursor_ty(cx, p.t_mty, c_elem);
      if (p.cur_mty != MIR_NONE) { p.kind = HIT_RES_LIST; p.next_mty = mir_ty_opt(cx->module, ety); }
      return p;
    }
  }
  const MirTyData *td = mir_ty_data(cx->module, p.t_mty);
  if (td == NULL) return p;
  if (td->kind == MK_TYPE && cx->module->type_defs.ptr[td->id].map_key1 != 0 && elem_ms != MS_TY_NONE) {
    const MirTypeDef *mdef = &cx->module->type_defs.ptr[td->id];
    p.mk = mdef->map_key1 - 1;
    p.mv = mdef->map_val1 != 0 ? mdef->map_val1 - 1 : MIR_VOID;
    const MirTy ety = lower_type(cx, subst, elem_ms);
    if (p.mk != MIR_VOID &&
        (p.mv == MIR_VOID ? ety == p.mk
                          : (ety != MIR_NONE && mir_ty_data(cx->module, ety)->kind == MK_TYPE &&
                             cx->module->type_defs.ptr[mir_ty_data(cx->module, ety)->id].nfields == 2))) {
      p.kind = HIT_MAP_SET;
      p.cur_mty = hl_map_iter_ty(cx);
      p.next_mty = mir_ty_opt(cx->module, ety);
    }
    return p;
  }
  if (td->kind == MK_IFACE) {
    const MirIfaceDef *iface = &cx->module->ifaces.ptr[td->id];
    for (uint32_t i = 0; i < iface->nmethods; i++) {
      if (!ms_span_is_text(ms_names_span(&cx->module->names, iface->methods[i].name), "next")) continue;
      MirTy next_ret = iface->methods[i].ret;
      if (iface->methods[i].nparams == 0 && hl_iter_unwrap_ret(cx->module, &next_ret) &&
          mir_ty_data(cx->module, next_ret) != NULL && mir_ty_data(cx->module, next_ret)->is_opt) {
        p.kind = HIT_IFACE; p.next_fn = i; p.cur_mty = p.t_mty; p.next_mty = next_ret;
      }
      return p;
    }
    return p;
  }
  p.next_fn = lower_named_method(cx, type, MS_HOOK_NEXT);
  if (p.next_fn == MIR_NONE) {
    p.iter_fn = lower_named_method(cx, type, MS_HOOK_ITERATE);
    if (p.iter_fn == MIR_NONE) return p;
    MsMethodMatchList found = {0};
    MsName iname = MS_NAME_EMPTY;
    if (ms_names_find(cx->program->names, ms_span_of_text("iterate"), &iname)) {
      ms_check_find_method(cx->program, type, iname, &found);
    }
    if (found.len != 0) {
      type = ms_ty_unref(&cx->program->types, ms_ty_result(&cx->program->types, found.ptr[0].ty));
      p.next_fn = lower_named_method(cx, type, MS_HOOK_NEXT);
    }
    ms_method_match_list_free(&found);
  }
  if (p.next_fn == MIR_NONE) return p;
  const MirTy cur_mty = lower_type(cx, subst, type);
  const MirFunc *nf = &cx->module->funcs.ptr[p.next_fn];
  if (cur_mty == MIR_NONE || nf->nparams < 1 || nf->nparams > 8) return p;
  for (uint32_t i = 1; i < nf->nparams; i++) {
    if (nf->params[i].ty != MIR_VOID && !mir_ty_data(cx->module, nf->params[i].ty)->is_opt) return p;
  }
  MirTy next_ret = nf->ret;
  if (!hl_iter_unwrap_ret(cx->module, &next_ret)) return p;
  if (next_ret != MIR_PTR && (mir_ty_data(cx->module, next_ret) == NULL || !mir_ty_data(cx->module, next_ret)->is_opt)) {
    return p;
  }
  p.kind = HIT_METHOD;
  p.cur_mty = p.iter_fn == MIR_NONE ? MIR_PTR : cur_mty;
  p.next_mty = next_ret;
  return p;
}

static MirValue hl_unwrap_iter_result(HirLowerCtx *hl, MirValue res, MirTy next_mty) {
  uint32_t ralt = 0;
  const MirTy rty = mir_b_ty(hl->b, res);
  if (!lower_result_def(hl->cx->module, rty, &ralt)) return res;
  const MirBlock ok_bb = mir_b_new_block(hl->b), err_bb = mir_b_new_block(hl->b);
  mir_b_cond_seal(hl->b, mir_b_icmp(hl->b, MCC_EQ, mir_b_alt_tag(hl->b, res), mir_b_iconst(hl->b, 0)), ok_bb, err_bb);
  mir_b_switch_to(hl->b, err_bb);
  MirValue ret_err = rty == hl->b->func.ret ? res : hl_convert_result_alt(hl, res, hl->b->func.ret, true);
  hl_emit_cur_ssa_drops(hl);
  hl_emit_live_cleanup(hl, false);
  mir_b_ret(hl->b, hl_emit_return_with_close_err(hl, ret_err, hl->b->func.ret));
  mir_b_switch_to(hl->b, ok_bb);
  const MirValue opt_v = mir_b_alt_take(hl->b, res, ralt, 0, 0, next_mty);
  if (mir_needs_drop(hl->cx->module, rty)) mir_b_alt_release(hl->b, res, ralt, 0, 1u);
  else mir_b_forget(hl->b, res);
  return opt_v;
}

MirValue hl_emit_iter_init(HirLowerCtx *hl, const HirRvalue *rv) {
  const HirIterPlan p = hl_iter_plan(hl->cx, hl->facts, hl->subst, rv->expr, rv->ty, rv->op);
  if (p.kind == HIT_STR_SPLIT) {
    const MirValue text = hl_eval_op(hl, rv->a, MIR_STR, false), sep = hl_eval_op(hl, rv->b, MIR_STR, false);
    const MirValue tlen = mir_b_emit1(hl->b, MOP_Leaf, text, mir_imm_kind(MWD_LEN), MIR_INT);
    const MirValue slen = mir_b_emit1(hl->b, MOP_Leaf, sep, mir_imm_kind(MWD_LEN), MIR_INT);
    const MirValue has_sep = mir_b_icmp(hl->b, MCC_GT, slen, mir_b_iconst(hl->b, 0));
    const MirValue end = mir_b_binop(hl->b, MOP_IAdd, tlen, mir_b_select(hl->b, has_sep, mir_b_iconst(hl->b, 1), mir_b_iconst(hl->b, 0)));
    const MirValue f[5] = {text, sep, mir_b_iconst(hl->b, 0), end, slen};
    return mir_b_emit(hl->b, MOP_TypeNew, f, 5, mir_imm_type(mir_ty_data(hl->cx->module, p.cur_mty)->id), p.cur_mty);
  }
  if (p.kind == HIT_STR_CHARS) {
    const MirValue text = hl_eval_op(hl, rv->a, MIR_STR, false);
    const MirValue len = mir_b_emit1(hl->b, MOP_Leaf, text, mir_imm_kind(MWD_LEN), MIR_INT);
    const MirValue f[3] = {text, len, mir_b_iconst(hl->b, 0)};
    return mir_b_emit(hl->b, MOP_TypeNew, f, 3, mir_imm_type(mir_ty_data(hl->cx->module, p.cur_mty)->id), p.cur_mty);
  }
  if (p.kind == HIT_RES_LIST) {
    const MirValue f[2] = {hl_eval_op(hl, rv->a, p.t_mty, true), mir_b_iconst(hl->b, 0)};
    return mir_b_emit(hl->b, MOP_TypeNew, f, 2, mir_imm_type(mir_ty_data(hl->cx->module, p.cur_mty)->id), p.cur_mty);
  }
  if (p.kind == HIT_MAP_SET) {
    const MirValue map = hl_eval_op(hl, rv->a, p.t_mty, false);
    const uint32_t mid = mir_ty_data(hl->cx->module, p.t_mty)->id;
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
    return mir_b_emit(hl->b, MOP_TypeNew, f, 3, mir_imm_type(mir_ty_data(hl->cx->module, p.cur_mty)->id), p.cur_mty);
  }
  if (p.iter_fn != MIR_NONE) {
    const MirFunc *itf = &hl->cx->module->funcs.ptr[p.iter_fn];
    const MirTy pty = itf->params[0].ty;
    MirValue recv = MIR_NONE;
    if (pty == MIR_PTR && hl_place_mty(hl->cx, hl->subst, hl->hfn, rv->a.place, hl->receiver_mty) != MIR_PTR) {
      recv = hl_var_arg_addr(hl, rv->a.place);
      if (recv == MIR_NONE) {
        const MirValue tmp = hl_eval_op(hl, rv->a, MIR_NONE, false);
        recv = mir_b_slot_with(hl->b, mir_b_ty(hl->b, tmp), tmp, false);
      }
    } else {
      recv = hl_eval_op(hl, rv->a, pty, itf->params[0].mode == MM_MOVE);
    }
    const MirValue cur = mir_b_call1(hl->b, p.iter_fn, recv);
    hl_emit_unwind_check(hl);
    return cur;
  }
  if (p.cur_mty == MIR_PTR) {
    const MirValue addr = hl_var_arg_addr(hl, rv->a.place);
    if (addr != MIR_NONE) return addr;
    const MirValue tmp = hl_eval_op(hl, rv->a, p.t_mty, true);
    return mir_b_slot_with(hl->b, p.t_mty, tmp, mir_needs_drop(hl->cx->module, p.t_mty));
  }
  return hl_eval_op(hl, rv->a, p.cur_mty, true);
}

MirValue hl_emit_iter_next(HirLowerCtx *hl, const HirRvalue *rv) {
  const HirIterPlan p = hl_iter_plan(hl->cx, hl->facts, hl->subst, rv->expr, rv->ty, rv->op);
  const HirLocal cur_loc = hl->hfn->places.ptr[rv->a.place].root;
  if (p.kind == HIT_STR_SPLIT) {
    const uint32_t cid = mir_ty_data(hl->cx->module, p.cur_mty)->id;
    const MirValue slot = hl->slots[cur_loc];
    const MirValue at_ptr = mir_b_ptr_field(hl->b, slot, cid, 2);
    const MirValue at = mir_b_load(hl->b, at_ptr, MIR_INT);
    const MirValue end = mir_b_load(hl->b, mir_b_ptr_field(hl->b, slot, cid, 3), MIR_INT);
    const LowerPick pick = lower_pick_begin(hl->b, mir_b_icmp(hl->b, MCC_LT, at, end), p.next_mty, MM_MOVE);
    const MirValue text = mir_b_load(hl->b, mir_b_ptr_field(hl->b, slot, cid, 0), MIR_STR);
    const MirValue sep = mir_b_load(hl->b, mir_b_ptr_field(hl->b, slot, cid, 1), MIR_STR);
    const MirValue slen = mir_b_load(hl->b, mir_b_ptr_field(hl->b, slot, cid, 4), MIR_INT);
    static const MirParam sp[3] = {{MIR_STR, MM_BORROW}, {MIR_STR, MM_BORROW}, {MIR_INT, MM_BORROW}};
    const MirValue args[3] = {text, sep, at};
    const MirValue piece = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_split_at", sp, 3, MIR_STR, true), args, 3);
    const MirValue plen = mir_b_emit1(hl->b, MOP_Leaf, piece, mir_imm_kind(MWD_LEN), MIR_INT);
    mir_b_store(hl->b, at_ptr, mir_b_binop(hl->b, MOP_IAdd, mir_b_binop(hl->b, MOP_IAdd, at, plen), slen));
    lower_pick_else(hl->b, &pick, mir_b_opt_some(hl->b, piece, p.next_mty));
    return lower_pick_end(hl->b, &pick, mir_b_opt_none(hl->b, p.next_mty));
  }
  if (p.kind == HIT_STR_CHARS) {
    const uint32_t cid = mir_ty_data(hl->cx->module, p.cur_mty)->id;
    const MirValue slot = hl->slots[cur_loc];
    const MirValue at_ptr = mir_b_ptr_field(hl->b, slot, cid, 2);
    const MirValue at = mir_b_load(hl->b, at_ptr, MIR_INT);
    const MirValue len = mir_b_load(hl->b, mir_b_ptr_field(hl->b, slot, cid, 1), MIR_INT);
    const MirBlock body = mir_b_new_block(hl->b), ascii = mir_b_new_block(hl->b), utf8 = mir_b_new_block(hl->b);
    const MirBlock miss = mir_b_new_block(hl->b), done = mir_b_new_block(hl->b);
    const MirValue res = mir_b_add_block_param(hl->b, done, p.next_mty, MM_MOVE);
    mir_b_cond_enter(hl->b, mir_b_icmp(hl->b, MCC_LT, at, len), body, miss);
    const MirValue text_ptr = mir_b_ptr_field(hl->b, slot, cid, 0);
    const MirValue w1 = mir_b_load(hl->b, mir_b_emit2(hl->b, MOP_PtrAdd, text_ptr, mir_b_iconst(hl->b, 8), mir_imm_none(), MIR_PTR), MIR_INT);
    const MirValue is_inl = mir_b_icmp(hl->b, MCC_EQ, mir_b_binary(hl->b, MB_LSHR, w1, mir_b_iconst(hl->b, MS_STRING_TAG_SHIFT)), mir_b_iconst(hl->b, 1));
    const MirValue data = mir_b_select(hl->b, is_inl, text_ptr, mir_b_load(hl->b, text_ptr, MIR_PTR));
    const MirValue bp = mir_b_emit2(hl->b, MOP_PtrAdd, data, at, mir_imm_none(), MIR_PTR);
    const MirValue b8 = mir_b_emit1(hl->b, MOP_Load, bp, (MirImm){.tag = MI_TY, .a = MIR_UINT8, .b = 1}, MIR_UINT8);
    const MirValue bv = mir_b_emit1(hl->b, MOP_Conv, b8, mir_imm_none(), MIR_INT);
    mir_b_cond_enter(hl->b, mir_b_icmp(hl->b, MCC_LT, bv, mir_b_iconst(hl->b, 128)), ascii, utf8);
    mir_b_store(hl->b, at_ptr, mir_b_binop(hl->b, MOP_IAdd, at, mir_b_iconst(hl->b, 1)));
    const MirValue cs = mir_b_slot(hl->b, MIR_STR);
    mir_b_store(hl->b, cs, bv);
    const int64_t tag1 = (int64_t)((UINT64_C(1) << MS_STRING_TAG_SHIFT) | (UINT64_C(1) << MS_STRING_INLINE_SHIFT));
    mir_b_store(hl->b, mir_b_emit2(hl->b, MOP_PtrAdd, cs, mir_b_iconst(hl->b, 8), mir_imm_none(), MIR_PTR), mir_b_iconst(hl->b, tag1));
    const MirValue a_some = mir_b_opt_some(hl->b, mir_b_take(hl->b, cs, MIR_STR), p.next_mty);
    mir_b_br(hl->b, done, &a_some, 1);
    mir_b_enter(hl->b, utf8);
    const MirValue text = mir_b_load(hl->b, text_ptr, MIR_STR);
    static const MirParam cp[2] = {{MIR_STR, MM_BORROW}, {MIR_INT, MM_BORROW}};
    const MirValue cargs[2] = {text, at};
    const MirValue ch = mir_b_call_rt(hl->b, lower_rt_extern(hl->cx, "msrt_string_char_at", cp, 2, MIR_STR, true), cargs, 2);
    const MirValue cw = mir_b_emit1(hl->b, MOP_Leaf, ch, mir_imm_kind(MWD_LEN), MIR_INT);
    mir_b_store(hl->b, at_ptr, mir_b_binop(hl->b, MOP_IAdd, at, cw));
    const MirValue u_some = mir_b_opt_some(hl->b, ch, p.next_mty);
    mir_b_br(hl->b, done, &u_some, 1);
    mir_b_enter(hl->b, miss);
    const MirValue none_v = mir_b_opt_none(hl->b, p.next_mty);
    mir_b_br(hl->b, done, &none_v, 1);
    mir_b_enter(hl->b, done);
    return res;
  }
  if (p.kind == HIT_RES_LIST) {
    const uint32_t cid = mir_ty_data(hl->cx->module, p.cur_mty)->id;
    const MirValue cur = mir_b_load(hl->b, hl->slots[cur_loc], p.cur_mty);
    const MirValue list = mir_b_type_get(hl->b, cur, cid, 0, p.t_mty);
    const MirValue idx = mir_b_type_get(hl->b, cur, cid, 1, MIR_INT);
    const MirTy ety = hl->cx->module->type_defs.ptr[mir_ty_data(hl->cx->module, p.t_mty)->id].seq_elem1 - 1;
    MirValue ptr_opt = MIR_NONE, len = MIR_NONE;
    lower_buf_parts(hl->cx->module, hl->b, list, p.t_mty, &ptr_opt, &len, NULL);
    const LowerPick pick = lower_pick_begin(hl->b, mir_b_icmp(hl->b, MCC_LT, idx, len), p.next_mty, MM_MOVE);
    mir_b_store(hl->b, mir_b_ptr_field(hl->b, hl->slots[cur_loc], cid, 1),
                mir_b_binop(hl->b, MOP_IAdd, idx, mir_b_iconst(hl->b, 1)));
    const MirValue item = mir_b_take(
        hl->b, hl_strided_ptr(hl->b, mir_b_opt_get(hl->b, ptr_opt, MIR_PTR), idx, (int64_t)lower_type_mem(hl->cx->module, ety).size),
        ety);
    lower_pick_else(hl->b, &pick, mir_b_opt_some(hl->b, item, p.next_mty));
    return lower_pick_end(hl->b, &pick, mir_b_opt_none(hl->b, p.next_mty));
  }
  if (p.kind == HIT_MAP_SET) {
    const uint32_t cid = mir_ty_data(hl->cx->module, p.cur_mty)->id;
    const MirValue cur = mir_b_load(hl->b, hl->slots[cur_loc], p.cur_mty);
    const MirValue slots = mir_b_type_get(hl->b, cur, cid, 0, MIR_PTR);
    const MirValue used = mir_b_type_get(hl->b, cur, cid, 1, MIR_INT);
    const MirTy slot_ty = hl->cx->module->type_defs.ptr[mir_ty_data(hl->cx->module, p.t_mty)->id].map_slot1 - 1;
    const uint32_t sid = mir_ty_data(hl->cx->module, slot_ty)->id;
    const int64_t stride = (int64_t)lower_type_mem(hl->cx->module, slot_ty).size;
    const MirValue idx_ptr = mir_b_ptr_field(hl->b, hl->slots[cur_loc], cid, 2);
    const MirBlock scan = mir_b_new_block(hl->b), chk = mir_b_new_block(hl->b), hit = mir_b_new_block(hl->b);
    const MirBlock done = mir_b_new_block(hl->b), miss = mir_b_new_block(hl->b);
    const MirValue res = mir_b_add_block_param(hl->b, done, p.next_mty, MM_MOVE);
    mir_b_br(hl->b, scan, NULL, 0);
    mir_b_switch_to(hl->b, scan);
    const MirValue idx = mir_b_load(hl->b, idx_ptr, MIR_INT);
    mir_b_cond_enter(hl->b, mir_b_icmp(hl->b, MCC_LT, idx, used), chk, miss);
    mir_b_store(hl->b, idx_ptr, mir_b_binop(hl->b, MOP_IAdd, idx, mir_b_iconst(hl->b, 1)));
    const MirValue ep = hl_strided_ptr(hl->b, slots, idx, stride);
    const MirValue h = mir_b_load(hl->b, mir_b_ptr_field(hl->b, ep, sid, 0), MIR_UINT64);
    const MirValue live =
        mir_b_emit2(hl->b, MOP_Cmp, mir_b_emit2(hl->b, MOP_And, h, mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)INT64_MIN), MIR_UINT64), mir_imm_none(), MIR_UINT64),
                    mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT64), mir_imm_cc(MCC_NE), MIR_BOOL);
    mir_b_cond(hl->b, live, hit, scan);
    mir_b_seal_block(hl->b, scan);
    mir_b_enter(hl->b, hit);
    MirValue kv = mir_b_load(hl->b, mir_b_ptr_field(hl->b, ep, sid, 1), p.mk);
    MirValue some_v = MIR_NONE;
    if (p.mv == MIR_VOID) {
      if (mir_needs_clone(hl->cx->module, p.mk)) kv = hl_emit_clone(hl, kv, p.mk);
      some_v = mir_b_opt_some(hl->b, kv, p.next_mty);
    } else {
      MirValue vv = mir_b_load(hl->b, mir_b_ptr_field(hl->b, ep, sid, 2), p.mv);
      const MirTy ety = mir_ty_data(hl->cx->module, p.next_mty)->elem;
      if (mir_ty_opt_boxed(hl->cx->module, ety)) {
        const bool ck = mir_needs_clone(hl->cx->module, p.mk);
        if (ck) kv = hl_emit_clone(hl, kv, p.mk);
        if (mir_needs_clone(hl->cx->module, p.mv)) {
          const MirValue kd = ck ? kv : MIR_NONE;
          vv = hl_emit_clone_dropping(hl, vv, p.mv, &kd, NULL, kd != MIR_NONE ? 1u : 0u);
        }
      }
      const MirValue ef[2] = {kv, vv};
      some_v = mir_b_opt_some(hl->b, mir_b_emit(hl->b, MOP_TypeNew, ef, 2, mir_imm_type(mir_ty_data(hl->cx->module, ety)->id), ety), p.next_mty);
    }
    mir_b_br(hl->b, done, &some_v, 1);
    mir_b_enter(hl->b, miss);
    const MirValue none_v = mir_b_opt_none(hl->b, p.next_mty);
    mir_b_br(hl->b, done, &none_v, 1);
    mir_b_enter(hl->b, done);
    return res;
  }
  if (p.kind == HIT_IFACE) {
    const MirTyData *cd = mir_ty_data(hl->cx->module, p.cur_mty);
    const MirValue self_arg = mir_b_load(hl->b, hl->slots[cur_loc], p.cur_mty);
    const MirValue res = mir_b_emit(hl->b, MOP_Call, &self_arg, 1, (MirImm){.tag = MI_METHOD, .a = cd->id, .b = p.next_fn},
                                    hl->cx->module->ifaces.ptr[cd->id].methods[p.next_fn].ret);
    hl_emit_unwind_check(hl);
    return rv->flag ? res : hl_unwrap_iter_result(hl, res, p.next_mty);
  }
  if (p.next_fn == MIR_NONE) return mir_b_opt_none(hl->b, p.next_mty);
  const MirFunc *nf = &hl->cx->module->funcs.ptr[p.next_fn];
  MirValue args[8];
  const MirValue cur_ptr = p.cur_mty == MIR_PTR ? mir_b_load(hl->b, hl->slots[cur_loc], MIR_PTR) : hl->slots[cur_loc];
  args[0] = nf->params[0].ty == MIR_PTR ? cur_ptr : mir_b_load(hl->b, cur_ptr, p.t_mty);
  for (uint32_t i = 1; i < nf->nparams; i++) {
    const MirTy pty = nf->params[i].ty;
    args[i] = pty == MIR_VOID ? mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID) : mir_b_opt_none(hl->b, pty);
  }
  const MirValue res = mir_b_call(hl->b, p.next_fn, args, nf->nparams);
  hl_emit_unwind_check(hl);
  return rv->flag ? res : hl_unwrap_iter_result(hl, res, p.next_mty);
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

static MirValue hl_load_key(HirLowerCtx *hl, HirLocal key_loc, MirTy want_ty) {
  return hl_coerce_ref(hl, hl_read_local(hl, key_loc), want_ty, false);
}

MirValue hl_emit_indexed_at(HirLowerCtx *hl, MirValue cont, MirValue cont_addr, MirTy cont_ty, HirLocal key_loc,
                            MirTy *val_out) {
  MirTy kty = MIR_NONE, vty = MIR_NONE;
  uint32_t target = MIR_NONE;
  bool is_iface = false;
  (void)hl_indexed_at_info(hl->cx, cont_ty, &kty, &vty, &target, &is_iface);
  const MirValue key = hl_load_key(hl, key_loc, kty);
  MirValue res = MIR_NONE;
  if (is_iface) {
    const MirTyData *d = mir_ty_data(hl->cx->module, cont_ty);
    const MirValue cv = cont != MIR_NONE ? cont : mir_b_load(hl->b, cont_addr, cont_ty);
    const MirValue a[2] = {cv, key};
    res = mir_b_emit(hl->b, MOP_Call, a, 2, (MirImm){.tag = MI_METHOD, .a = d->id, .b = target}, vty);
  } else {
    const MirFunc *mf = &hl->cx->module->funcs.ptr[target];
    const MirValue recv = mf->params[0].ty == MIR_PTR
                              ? (cont_addr != MIR_NONE ? cont_addr : mir_b_slot_with(hl->b, cont_ty, cont, false))
                              : (cont != MIR_NONE ? cont : mir_b_load(hl->b, cont_addr, cont_ty));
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
    const MirValue key = hl_load_key(hl, key_loc, sf->params[1].ty);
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

uint32_t hl_member_op_index(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const MsExpr *mem,
                            uint32_t fallback) {
  if (mem == NULL || mem->kind != MS_E_MEMBER) return fallback;
  const MsTy raw = ms_facts_type(facts, mem->u.member.left->id);
  const MsTy recv = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count)
                                      : MS_TY_NONE;
  if (recv == MS_TY_NONE) return fallback;
  const MsTyRow *row = ms_ty_row(&cx->program->types, recv);
  const MsDef *def = row->def != 0 ? ms_defs_get(&cx->program->defs, row->def) : NULL;
  for (uint32_t at = 0; def != NULL && at < def->operations.len; at++) {
    if (def->operations.ptr[at].name == mem->u.member.name) return at;
  }
  return fallback;
}

uint32_t hl_operation_index(Lower *cx, const MsFacts *facts, const LowerSubst *subst, const HirTerm *t,
                            uint32_t index) {
  if (t->expr == NULL || t->expr->kind != MS_E_CALL) return index;
  return hl_member_op_index(cx, facts, subst, t->expr->u.call.callee, index);
}

MirValue hl_load_operand(HirLowerCtx *hl, HirOperand op, bool want_owned, MirTy *out_ty) {
  if (op.ast != 0) {
    const MsConversion *rc = ms_facts_conversion_of(hl->facts, op.ast, MS_CONV_REF);
    if (rc != NULL) {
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
          addr = mir_b_emit1(hl->b, MOP_PtrField, addr, mir_imm_altfield(mir_b_opt_alt(hl->b, pty), MIR_OPT_SOME, 0),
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
  bool proj_borrowed = false;
  for (uint32_t k = 0; k < p.proj_len && !proj_borrowed; k++) {
    const HirProjKind pk = hl->hfn->projs.ptr[p.proj_at + k].kind;
    proj_borrowed = pk == HP_INDEX || pk == HP_CONST_INDEX || pk == HP_DEREF ||
                    (pk == HP_SET_FIELD && !(op.mode == HIR_MOVE && (rfl & HIR_LF_VAR) != 0));
  }
  const bool is_borrowed = proj_borrowed || (hl->borrowed_local != NULL && hl->borrowed_local[p.root] != 0 &&
                                             !(p.proj_len > 0 && op.mode == HIR_MOVE && (rfl & HIR_LF_VAR) != 0));
  MirTy ty = MIR_VOID;
  MirValue v = MIR_NONE;
  const bool iface_view_local = hl->borrowed_local != NULL && hl->borrowed_local[p.root] == 4;
  bool whole_case = want_owned && (!is_borrowed || iface_view_local) && op.mode == HIR_MOVE && p.proj_len >= 2 &&
                    (p.proj_len % 2u) == 0 && hl->local_tys[p.root] != MIR_NONE && hl->local_tys[p.root] != MIR_PTR;
  MirTy step_ty = whole_case ? hl->local_tys[p.root] : MIR_NONE;
  for (uint32_t k = 0; whole_case && k < p.proj_len; k += 2) {
    const HirProj cp = hl->hfn->projs.ptr[p.proj_at + k], fp = hl->hfn->projs.ptr[p.proj_at + k + 1];
    const MirTyData *sd = step_ty != MIR_NONE ? mir_ty_data(hl->cx->module, step_ty) : NULL;
    if (cp.kind != HP_CASE || fp.kind != HP_FIELD || sd == NULL || sd->kind != MK_ALTERNATIVE) {
      whole_case = false;
    } else if (sd->is_opt) {
      step_ty = sd->elem;
    } else if (cp.idx < hl->cx->module->alts.ptr[sd->id].ncases &&
               !mir_owns(hl->cx->module->alts.ptr[sd->id].borrowed, cp.idx) &&
               hl->cx->module->alts.ptr[sd->id].cases[cp.idx].nfields == 1 && fp.idx == 0) {
      step_ty = hl->cx->module->alts.ptr[sd->id].cases[cp.idx].fields[0].ty;
    } else {
      whole_case = false;
    }
  }
  if (whole_case) {
    v = hl_read_local(hl, p.root);
    ty = hl->local_tys[p.root];
    for (uint32_t k = 0; k < p.proj_len; k += 2) {
      const HirProj cp = hl->hfn->projs.ptr[p.proj_at + k];
      const MirTyData *sd = mir_ty_data(hl->cx->module, ty);
      if (sd->is_opt) {
        ty = sd->elem;
        v = mir_b_opt_unbox(hl->b, v, ty);
      } else {
        ty = hl->cx->module->alts.ptr[sd->id].cases[cp.idx].fields[0].ty;
        const MirValue taken = mir_b_alt_take(hl->b, v, sd->id, cp.idx, 0, ty);
        mir_b_alt_release(hl->b, v, sd->id, cp.idx, 1u);
        v = taken;
      }
    }
  } else if (want_owned && op.mode == HIR_MOVE && p.proj_len == 0 && (rfl & HIR_LF_PARAM) != 0 &&
             (rfl & HIR_LF_VAR) != 0 && hl->slots[p.root] != MIR_NONE &&
             mir_needs_drop(hl->cx->module, hl->local_tys[p.root])) {
    ty = hl->local_tys[p.root];
    v = mir_b_take(hl->b, hl->slots[p.root], ty);
    mir_b_put(hl->b, hl->slots[p.root], mir_b_take(hl->b, mir_b_slot(hl->b, ty), ty));
  } else {
    v = hl_load_place(hl, op.place, &ty);
  }
  if (out_ty != NULL) *out_ty = ty;
  const bool needs_cl = mir_needs_clone(hl->cx->module, ty);
  const bool drop_view = iface_view_local && op.mode == HIR_MOVE && (p.proj_len == 0 || whole_case) && needs_cl;
  if (want_owned && (!is_borrowed || drop_view) && hl->res_live != NULL && hl->res_live[p.root] != MIR_NONE && op.mode == HIR_MOVE) {
    if (p.proj_len == 0 || whole_case) {
      mir_b_store(hl->b, hl->res_live[p.root], mir_b_bconst(hl->b, false));
      if (hl->res_field_mask != NULL && hl->res_field_mask[p.root] != MIR_NONE)
        mir_b_store(hl->b, hl->res_field_mask[p.root], mir_b_emit0(hl->b, MOP_Const, mir_imm_int(0), MIR_UINT64));
    } else if (hl->res_field_mask != NULL && hl->res_field_mask[p.root] != MIR_NONE) hl_res_field_mask_update(hl, op.place, false);
  }
  if (want_owned && !is_borrowed && p.proj_len == 0 && op.mode != HIR_MOVE) {
    const MsTy ct = p.ty != MS_TY_NONE ? ms_ty_subst(&hl->cx->program->types, p.ty, hl->subst->vars, hl->subst->args, hl->subst->count) : MS_TY_NONE;
    if (ct != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, ct)) {
      if (hl->borrowed_local != NULL) hl->borrowed_local[p.root] = 1;
      if (hl->res_live != NULL && hl->res_live[p.root] != MIR_NONE) mir_b_store(hl->b, hl->res_live[p.root], mir_b_bconst(hl->b, false));
      return v;
    }
  }
  if (want_owned && (op.mode != HIR_MOVE || is_borrowed) && needs_cl)
    return drop_view ? hl_clone_drop_view(hl, v, ty, NULL, 0) : hl_emit_clone(hl, v, ty);
  return v;
}

HirPlaceId hl_place_ret_src(const MsFacts *facts, const HirFunc *hfn, const HirBlockData *bb, HirPlaceId pid,
                            bool *is_null_out) {
  if (is_null_out != NULL) *is_null_out = false;
  for (int hop = 0; hop < 4 && pid < hfn->places.len && hfn->places.ptr[pid].proj_len == 0; hop++) {
    bool found = false;
    for (size_t si = bb->stmts.len; si > 0; si--) {
      const HirStmt s = bb->stmts.ptr[si - 1];
      if (s.kind != HS_ASSIGN || s.dst != pid) continue;
      if (s.rvalue.kind == HRV_CONST_VOID) {
        if (is_null_out != NULL) *is_null_out = true;
        return pid;
      }
      if (s.rvalue.kind == HRV_REF) {
        const MsRef *rr = facts != NULL ? ms_facts_ref(facts, s.rvalue.ref_id) : NULL;
        if (is_null_out != NULL && rr != NULL && rr->kind == MS_REF_CASE) *is_null_out = true;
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

static void hl_mark_ref_op(const HirFunc *hfn, const MsFacts *facts, HirOperand op, uint8_t *lfl, uint8_t bit) {
  if (op.place < hfn->places.len && op.ast != 0 && ms_facts_conversion_of(facts, op.ast, MS_CONV_REF) != NULL) {
    lfl[hfn->places.ptr[op.place].root] |= bit;
  }
}

static bool hl_is_plain_val_ty(const MirModule *m, MirTy ty) {
  return ty != MIR_PTR && ty != MIR_VOID &&
         !(ty != MIR_NONE && (mir_ty_data(m, ty)->is_opt || mir_ty_data(m, ty)->kind == MK_REF));
}

static void hl_mark_ptr_local(MirTy *local_tys, uint8_t *needs_slot, uint8_t *borrowed_local, HirLocal loc) {
  local_tys[loc] = MIR_PTR;
  needs_slot[loc] = 0;
  if (borrowed_local != NULL) borrowed_local[loc] = 1;
}

enum {
  PL_RET_FLOW = 1u << 0,
  PL_REF_FLOW = 1u << 1,
  PL_VAR_PLACE_CALL = 1u << 2,
  PL_ANY_PLACE_CALL = 1u << 3,
  PL_USED_AS_VAR = 1u << 4,
  PL_HAS_CALL_PLACE = 1u << 5,
};

enum { PS_DEF = 1u << 0, PS_ADDR = 1u << 1, PS_VIEW = 1u << 2, PS_BAD = 1u << 3 };

void hl_resolve_iter_locals(Lower *cx, MsArena *scratch, const LowerInstance *inst, const MirFunc *stub,
                            const MsFacts *facts, const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty,
                            MirTy *local_tys, uint8_t *needs_slot, uint8_t *borrowed_local) {
  const bool is_place = inst != NULL && inst->target.place;
  const size_t nloc = hfn->locals.len;
  uint8_t *lfl = MS_ARENA_NEW_ARRAY(scratch, uint8_t, nloc + 1);
  uint8_t *pst = MS_ARENA_NEW_ARRAY(scratch, uint8_t, nloc + 1);
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN) continue;
      hl_mark_ref_op(hfn, facts, s.rvalue.a, lfl, PL_REF_FLOW);
      for (uint32_t ai = 0; ai < s.rvalue.nargs; ai++) hl_mark_ref_op(hfn, facts, s.rvalue.args[ai], lfl, PL_REF_FLOW);
      if (s.dst >= hfn->places.len) continue;
      const HirPlace dp = hfn->places.ptr[s.dst];
      if (s.rvalue.kind == HRV_ITER_INIT || s.rvalue.kind == HRV_ITER_NEXT) {
        const HirIterPlan p = hl_iter_plan(cx, facts, subst, s.rvalue.expr, s.rvalue.ty, s.rvalue.op);
        if (p.kind != HIT_NONE) {
          if (s.rvalue.kind == HRV_ITER_INIT) {
            local_tys[dp.root] = p.cur_mty;
            needs_slot[dp.root] = 1;
          } else if (s.rvalue.flag) {
            const MirTyData *cd = mir_ty_data(cx->module, p.cur_mty);
            if (p.kind == HIT_IFACE && cd != NULL) local_tys[dp.root] = cx->module->ifaces.ptr[cd->id].methods[p.next_fn].ret;
            else if (p.next_fn != MIR_NONE && p.next_fn < cx->module->funcs.len) local_tys[dp.root] = cx->module->funcs.ptr[p.next_fn].ret;
          } else {
            local_tys[dp.root] = p.next_mty;
            const MirTyData *cd = mir_ty_data(cx->module, p.cur_mty);
            const bool is_iface = cd != NULL && cd->kind == MK_IFACE;
            const bool opt_boxed = mir_ty_data(cx->module, p.next_mty)->is_opt &&
                                   mir_ty_opt_boxed(cx->module, mir_opt_elem(cx->module, p.next_mty));
            const bool br = p.next_mty == MIR_PTR || (p.kind == HIT_MAP_SET && p.mv != MIR_VOID && !opt_boxed) ||
                            (is_iface && p.next_fn != MIR_NONE && cx->module->ifaces.ptr[cd->id].methods[p.next_fn].ret_borrowed) ||
                            (!is_iface && p.next_fn != MIR_NONE && p.next_fn < cx->module->funcs.len &&
                             (cx->module->funcs.ptr[p.next_fn].ret_borrowed || cx->module->funcs.ptr[p.next_fn].ret_view));
            if (br) borrowed_local[dp.root] = 1;
          }
        }
      }
      if (pst != NULL && dp.root >= hfn->nparams) {
        if (dp.proj_len != 0) {
          pst[dp.root] |= PS_BAD;
        } else {
          pst[dp.root] |= PS_DEF;
          if (s.rvalue.kind == HRV_REF) {
            const MsRef *rr = ms_facts_ref(facts, s.rvalue.ref_id);
            pst[dp.root] |= (rr != NULL && rr->kind == MS_REF_CASE) ? PS_ADDR : PS_BAD;
          } else if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < hfn->places.len) {
            const HirPlace sp = hfn->places.ptr[s.rvalue.a.place];
            const MirTy sty = hl_place_mty(cx, subst, hfn, s.rvalue.a.place, recv_mty);
            const bool direct = sty == MIR_PTR || (hfn->locals.ptr[sp.root].flags & HIR_LF_BY_REF) != 0 ||
                                (sp.root < hfn->nparams && hl_param_by_addr(cx, inst, stub, subst, hfn, recv_mty, sp.root));
            if (direct) pst[dp.root] |= PS_ADDR;
            else if (sp.root < hfn->nparams) pst[dp.root] |= PS_BAD;
          } else if (s.rvalue.kind != HRV_CONST_VOID) {
            pst[dp.root] |= PS_BAD;
          }
        }
      }
    }
    const HirTerm t = bb->term;
    if (is_place && t.kind == HT_RETURN && t.value.place < hfn->places.len) {
      lfl[hfn->places.ptr[t.value.place].root] |= PL_RET_FLOW;
    }
    if (t.kind != HT_CALL) continue;
    const MsCall *c = ms_facts_call(facts, t.ast);
    for (uint32_t ai = 0; ai < t.nargs; ai++) {
      hl_mark_ref_op(hfn, facts, t.args[ai], lfl, PL_REF_FLOW);
      if (c == NULL || t.args[ai].place >= hfn->places.len) continue;
      const HirLocal ar = hfn->places.ptr[t.args[ai].place].root;
      if (ai < c->arg_count && (c->args[ai].flags & MS_PARAM_VAR) != 0) lfl[ar] |= PL_USED_AS_VAR;
      if (ai == 0 && c->callee.kind == MS_REF_METHOD) {
        const MsMethodEntry *me = ms_check_method_at(cx->program, c->callee.decl.module, c->callee.decl.node);
        if (me != NULL && me->source != NULL && me->source->mutating) lfl[ar] |= PL_USED_AS_VAR;
      }
    }
    if (t.dst >= hfn->places.len) continue;
    const HirPlace dp = hfn->places.ptr[t.dst];
    const bool recv_moves = t.nargs > 0 && t.args[0].mode == HIR_MOVE;
    if (dp.proj_len == 0 && dp.root >= hfn->nparams && t.expr != NULL && !recv_moves) {
      if (hir_call_is_place(cx->program, facts, t.expr)) {
        lfl[dp.root] |= PL_ANY_PLACE_CALL;
        if (t.nargs > 0 && t.args[0].place < hfn->places.len &&
            (hfn->locals.ptr[hfn->places.ptr[t.args[0].place].root].flags & HIR_LF_VAR) != 0) {
          lfl[dp.root] |= PL_VAR_PLACE_CALL;
        }
      }
      if (hir_call_place(cx->program, facts, t.expr) != HIR_PLACE_NONE) lfl[dp.root] |= PL_HAS_CALL_PLACE;
    }
    if (pst != NULL && dp.root >= hfn->nparams) {
      if (dp.proj_len != 0 || c == NULL) {
        pst[dp.root] |= PS_BAD;
      } else {
        pst[dp.root] |= PS_DEF;
        bool is_view = is_place && !recv_moves &&
                       (c->callee.kind == MS_REF_FUNCTION || c->callee.kind == MS_REF_METHOD ||
                        c->callee.kind == MS_REF_OPERATION) &&
                       hir_declared_view_result(cx->program, &c->callee);
        if (!is_view && !recv_moves && c->callee.kind == MS_REF_FUNCTION) {
          const MsSymbolId sym = fn_symbol_at(cx, c->callee.decl);
          const MsSpan fnm = ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name);
          is_view = hl_is_raw_buf_fn(cx, sym) &&
                    (ms_span_is_text(fnm, "buf_view_at") || ms_span_is_text(fnm, "ptr_ref"));
        }
        pst[dp.root] |= is_view ? (PS_ADDR | PS_VIEW) : PS_BAD;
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
            st.rvalue.a.place >= hfn->places.len) continue;
        const HirPlace dp = hfn->places.ptr[st.dst], sp = hfn->places.ptr[st.rvalue.a.place];
        const HirLocal dr = dp.root, sr = sp.root;
        if (is_place && (lfl[dr] & PL_RET_FLOW) != 0 && sr >= hfn->nparams && (lfl[sr] & PL_RET_FLOW) == 0) {
          lfl[sr] |= PL_RET_FLOW;
          changed = true;
        }
        if (pst != NULL && dp.proj_len == 0 && dr >= hfn->nparams && sr >= hfn->nparams && (pst[dr] & PS_BAD) == 0) {
          if ((pst[sr] & PS_BAD) != 0) {
            pst[dr] |= PS_BAD;
            changed = true;
          } else {
            const uint8_t add = (uint8_t)(pst[sr] & (PS_ADDR | PS_VIEW));
            if ((pst[dr] & add) != add) { pst[dr] |= add; changed = true; }
          }
        }
        const bool is_var_place = (hfn->locals.ptr[dr].flags & HIR_LF_VAR) != 0 &&
                                  (hfn->locals.ptr[sr].flags & (HIR_LF_ALIAS | HIR_LF_TEMP)) == (HIR_LF_ALIAS | HIR_LF_TEMP);
        if (is_var_place && (lfl[dr] & PL_REF_FLOW) == 0) { lfl[dr] |= PL_REF_FLOW; changed = true; }
        const bool is_borrow = (hfn->locals.ptr[dr].flags & HIR_LF_VAR) == 0 &&
                               (sp.proj_len > 0 || (hfn->locals.ptr[sr].flags & HIR_LF_TEMP) == 0);
        if ((lfl[dr] & PL_REF_FLOW) != 0 && ((hfn->locals.ptr[dr].flags & HIR_LF_ALIAS) != 0 || is_borrow || is_var_place) &&
            sr >= hfn->nparams && (lfl[sr] & PL_REF_FLOW) == 0) {
          lfl[sr] |= PL_REF_FLOW;
          changed = true;
        }
      }
    }
  }
  for (HirLocal root = hfn->nparams; root < nloc; root++) {
    if (pst != NULL && (pst[root] & (PS_DEF | PS_ADDR | PS_BAD)) == (PS_DEF | PS_ADDR) &&
        ((is_place && (lfl[root] & PL_RET_FLOW) != 0) ||
         ((pst[root] & PS_VIEW) != 0 &&
          (is_place || ((hfn->locals.ptr[root].flags & HIR_LF_VAR) == 0 && local_tys[root] != MIR_NONE &&
                        mir_needs_drop(cx->module, local_tys[root])))))) {
      local_tys[root] = MIR_PTR;
      borrowed_local[root] = 1;
    }
    const bool is_temp = (hfn->locals.ptr[root].flags & HIR_LF_TEMP) != 0;
    if (is_temp && (lfl[root] & (PL_ANY_PLACE_CALL | PL_USED_AS_VAR)) == (PL_ANY_PLACE_CALL | PL_USED_AS_VAR) &&
        hl_is_plain_val_ty(cx->module, local_tys[root])) {
      hl_mark_ptr_local(local_tys, needs_slot, borrowed_local, root);
    }
    if (is_temp && (lfl[root] & (PL_REF_FLOW | PL_HAS_CALL_PLACE)) == (PL_REF_FLOW | PL_HAS_CALL_PLACE) &&
        local_tys[root] != MIR_PTR) {
      hl_mark_ptr_local(local_tys, needs_slot, NULL, root);
    }
  }
  for (bool pchanged = true; pchanged;) {
    pchanged = false;
    for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
      const HirBlockData *bb = &hfn->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt st = bb->stmts.ptr[si];
        if (st.kind != HS_ASSIGN || st.rvalue.kind != HRV_USE || st.dst >= hfn->places.len ||
            hfn->places.ptr[st.dst].proj_len != 0 || st.rvalue.a.place >= hfn->places.len) continue;
        const HirLocal dr = hfn->places.ptr[st.dst].root;
        const HirPlace sp = hfn->places.ptr[st.rvalue.a.place];
        if (dr < hfn->nparams) continue;
        if (sp.proj_len == 0 && sp.root >= hfn->nparams && (lfl[sp.root] & PL_VAR_PLACE_CALL) != 0 &&
            (hfn->locals.ptr[dr].flags & HIR_LF_ALIAS) != 0 && (hfn->locals.ptr[sp.root].flags & HIR_LF_TEMP) != 0 &&
            hl_is_plain_val_ty(cx->module, local_tys[dr])) {
          hl_mark_ptr_local(local_tys, needs_slot, borrowed_local, sp.root);
          hl_mark_ptr_local(local_tys, needs_slot, borrowed_local, dr);
          pchanged = true;
          continue;
        }
        const bool src_is_ref = (hfn->locals.ptr[dr].flags & HIR_LF_ALIAS) != 0 ||
                                (sp.proj_len > 0 && st.rvalue.a.mode != HIR_MOVE) || local_tys[sp.root] == MIR_PTR;
        const bool var_place_borrow = (hfn->locals.ptr[dr].flags & HIR_LF_VAR) != 0 &&
                                      local_tys[sp.root] == MIR_PTR && (hfn->locals.ptr[sp.root].flags & HIR_LF_ALIAS) != 0;
        if ((!var_place_borrow && ((lfl[dr] & PL_REF_FLOW) == 0 || (hfn->locals.ptr[dr].flags & HIR_LF_VAR) != 0)) ||
            !src_is_ref || local_tys[dr] == MIR_PTR) continue;
        const MirTy dty = local_tys[dr];
        if (dty == MIR_VOID || (dty != MIR_NONE && mir_ty_data(cx->module, dty)->kind == MK_REF)) continue;
        hl_mark_ptr_local(local_tys, needs_slot, NULL, dr);
        if (sp.proj_len > 0 || local_tys[sp.root] != MIR_PTR) needs_slot[sp.root] = 1;
        pchanged = true;
      }
    }
  }
}

/* Returns true when an HS_ASSIGN `droot = sp` (HRV_USE) can safely borrow `sp` without cloning
 * or dropping `droot`: either every assignment to `droot` reads from an immutable borrowed local,
 * or `droot` is a single-def projected temp that dies in the immediate join block before `sp.root` changes. */
bool hl_can_borrow_prop(const HirLowerCtx *hl, size_t bi, size_t si, HirLocal droot, HirPlace sp, MirTy dty,
                        uint8_t rv_mode) {
  if (hl->owned_written != NULL && hl->owned_written[droot] != 0) return false;
  const HirFunc *hfn = hl->hfn;
  const HirBlockData *bb = &hfn->blocks.ptr[bi];
  const bool imm_borrow = hl->borrowed_local[sp.root] == 1 && (hfn->locals.ptr[sp.root].flags & HIR_LF_VAR) == 0;
  if (!imm_borrow &&
      ((hfn->locals.ptr[droot].flags & HIR_LF_TEMP) == 0 || rv_mode == HIR_MOVE || sp.proj_len == 0 ||
       !mir_needs_drop(hl->cx->module, dty) || bb->term.kind != HT_GOTO || bb->term.target >= hfn->blocks.len)) {
    return false;
  }
  const MirTyData *dd = dty != MIR_NONE ? mir_ty_data(hl->cx->module, dty) : NULL;
  const bool boxed_opt = dd != NULL && dd->is_opt && mir_ty_opt_boxed(hl->cx->module, dd->elem);
  if (boxed_opt && hl_place_mty(hl->cx, hl->subst, hfn, bb->stmts.ptr[si].rvalue.a.place, hl->receiver_mty) != dty) {
    return false;
  }
  for (size_t b2 = 0; b2 < hfn->blocks.len; b2++) {
    const HirBlockData *bb2 = &hfn->blocks.ptr[b2];
    if (bb2->term.kind == HT_CALL && bb2->term.dst < hfn->places.len && hfn->places.ptr[bb2->term.dst].root == droot) {
      return false;
    }
    for (size_t s2 = 0; s2 < bb2->stmts.len; s2++) {
      const HirStmt st2 = bb2->stmts.ptr[s2];
      if (st2.kind != HS_ASSIGN || st2.dst >= hfn->places.len || hfn->places.ptr[st2.dst].root != droot) continue;
      if (!imm_borrow) {
        if (b2 != bi || s2 != si) return false;
      } else {
        if (!boxed_opt && (st2.rvalue.kind == HRV_CONST_INT || st2.rvalue.kind == HRV_CONST_BOOL ||
                           st2.rvalue.kind == HRV_CONST_VOID || st2.rvalue.kind == HRV_CONST_TEXT) &&
            hl_conv_is_non_allocating(hl->facts, st2.ast)) {
          continue;
        }
        if (st2.rvalue.kind == HRV_REF) {
          const MsRef *ref = ms_facts_ref(hl->facts, st2.rvalue.ref_id);
          if (ref != NULL && ref->kind == MS_REF_CASE && dd != NULL && dd->is_opt &&
              hl_conv_is_non_allocating(hl->facts, st2.ast)) {
            continue;
          }
          const MsExpr *ce = ref != NULL && ref->kind == MS_REF_CONSTANT ? hl_const_expr(hl->cx, ref) : NULL;
          if (ce != NULL && lower_constant_is_view(hl->cx, &hl->cx->program->modules.ptr[ref->decl.module].facts, ce)) {
            continue;
          }
          return false;
        }
        if (st2.rvalue.kind != HRV_USE || st2.rvalue.a.place >= hfn->places.len) return false;
        if (!hl_conv_is_non_allocating(hl->facts, st2.rvalue.a.ast) || !hl_conv_is_non_allocating(hl->facts, st2.ast)) {
          return false;
        }
        if (boxed_opt && hl_place_mty(hl->cx, hl->subst, hfn, st2.rvalue.a.place, hl->receiver_mty) != dty)
          return false;
        const HirLocal sr = hfn->places.ptr[st2.rvalue.a.place].root;
        const bool sr_non_owning = hl->non_owning_local != NULL && hl->non_owning_local[sr] != 0;
        if ((hl->borrowed_local[sr] != 1 && !sr_non_owning) || (hfn->locals.ptr[sr].flags & HIR_LF_VAR) != 0)
          return false;
        if (sr >= hfn->nparams && !sr_non_owning) {
          if (droot < sr) {
            for (HirLocal k = droot + 1; k < sr; k++) {
              if (k >= hfn->nparams && hl->borrowed_local[k] == 0 &&
                  (hl->non_owning_local == NULL || hl->non_owning_local[k] == 0) &&
                  hl->local_tys[k] != MIR_NONE && mir_needs_drop(hl->cx->module, hl->local_tys[k])) {
                return false;
              }
            }
          }
          for (size_t s3 = s2 + 1; s3 < bb2->stmts.len; s3++) {
            const HirStmt st3 = bb2->stmts.ptr[s3];
            if (st3.kind == HS_STORAGE_DEAD && st3.local == droot) break;
            if (st3.kind == HS_DROP && st3.dst < hfn->places.len) {
              const HirLocal dr = hfn->places.ptr[st3.dst].root;
              if (dr <= sr && hl->borrowed_local[dr] == 0) return false;
            }
          }
        }
      }
    }
  }
  if (imm_borrow) return true;
  const HirBlockData *jbb = &hfn->blocks.ptr[bb->term.target];
  for (size_t s2 = 0; s2 < jbb->stmts.len; s2++) {
    const HirStmt st2 = jbb->stmts.ptr[s2];
    if (st2.kind == HS_STORAGE_DEAD && st2.local == droot) return true;
    if (st2.kind == HS_ASSIGN && st2.dst < hfn->places.len && hfn->places.ptr[st2.dst].root == sp.root) return false;
  }
  return false;
}
