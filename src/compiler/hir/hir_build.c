/* compiler/hir/hir_build.c: lowers checked AST + MsFacts into polymorphic Place-CFG HIR. */
#include "compiler/hir/hir_internal.h"
#include "base/alloc.h"

typedef struct HirLoop { HirBlock break_bb, continue_bb; uint32_t scope_depth, temp_depth; } HirLoop;
MS_LIST_DEFINE(HirLoopList, hir_loop_list, HirLoop)
typedef struct HirScope { uint32_t first_local; } HirScope;
MS_LIST_DEFINE(HirScopeList, hir_scope_list, HirScope)
MS_LIST_DEFINE(HirLocalIdList, hir_local_id_list, HirLocal)

typedef struct HirBuilder {
  HirProgram *hir; const MsCheckProgram *prog; const MsFacts *facts; HirFunc *fn;
  struct HirBuilder *parent; const MsStmt *bench_sink; HirLocal *local_map;
  uint32_t module, local_map_cap; HirBlock cur; bool terminated; MsPos stmt_pos;
  HirLocalIdList scope_locals, live_temps; HirScopeList scopes; HirLoopList loops;
} HirBuilder;

static HirBlock hb_new_block(HirBuilder *b) {
  const HirBlock id = (HirBlock)b->fn->blocks.len;
  return hir_block_list_push(&b->fn->blocks, (HirBlockData){0}), id;
}
static void hb_switch(HirBuilder *b, HirBlock bb) { b->cur = bb; b->terminated = b->fn->blocks.ptr[bb].term.kind != HT_UNSET; }
static void hb_stmt(HirBuilder *b, HirStmt st) {
  if (b->terminated) return;
  if (b->stmt_pos.line != 0 && st.kind == HS_ASSIGN && st.dst < b->fn->places.len &&
      (b->fn->locals.ptr[b->fn->places.ptr[st.dst].root].flags & HIR_LF_TEMP) != 0)
    st.pos = b->stmt_pos;
  hir_stmt_list_push(&b->fn->blocks.ptr[b->cur].stmts, st);
}
static void hb_term(HirBuilder *b, HirTerm term) {
  if (term.kind == HT_GOTO || term.kind == HT_UNREACHABLE) term.value.place = HIR_NO_PLACE;
  if (!b->terminated) { b->fn->blocks.ptr[b->cur].term = term; b->terminated = true; }
}
static HirLocal hb_add_local(HirBuilder *b, MsName name, MsTy ty, MsPos pos, MsNode ast, uint32_t check_local, uint16_t flags) {
  const HirLocal id = (HirLocal)b->fn->locals.len;
  hir_local_list_push(&b->fn->locals, (HirLocalInfo){.name = name, .ty = ty, .pos = pos, .ast = ast, .check_local = check_local, .flags = flags});
  if ((flags & HIR_LF_TEMP) != 0 && (flags & (HIR_LF_FLAG | HIR_LF_INT)) == 0) hir_local_id_list_push(&b->live_temps, id);
  return id;
}

static HirLocal hb_temp(HirBuilder *b, MsTy ty, MsPos pos, MsNode ast) { return hb_add_local(b, 0, ty, pos, ast, UINT32_MAX, HIR_LF_TEMP); }
static HirPlaceId hb_place_local(HirBuilder *b, HirLocal root, MsTy ty) { return hir_place_intern(b->fn, root, NULL, 0, ty); }
static HirPlaceId hb_place_extend(HirBuilder *b, HirPlaceId base_id, HirProj proj, MsTy ty) { return hir_place_extend(b->fn, base_id, proj, ty); }
static HirLocal hb_ensure_local(HirBuilder *b, uint32_t check_local, MsName name, MsTy ty, MsPos pos, MsNode ast, uint16_t flags) {
  if (check_local >= b->local_map_cap) {
    const uint32_t new_cap = check_local + 16;
    b->local_map = ms_realloc(b->local_map, new_cap * sizeof *b->local_map);
    for (uint32_t i = b->local_map_cap; i < new_cap; i++) b->local_map[i] = HIR_NO_LOCAL;
    b->local_map_cap = new_cap;
  }
  if (b->local_map[check_local] == HIR_NO_LOCAL) {
    const HirLocal id = hb_add_local(b, name, ty, pos, ast, check_local, flags);
    b->local_map[check_local] = id;
    hir_local_id_list_push(&b->scope_locals, id);
    hb_stmt(b, (HirStmt){.kind = HS_STORAGE_LIVE, .ast = ast, .pos = pos, .local = id});
  }
  return b->local_map[check_local];
}

static void hb_scope_push(HirBuilder *b) { hir_scope_list_push(&b->scopes, (HirScope){.first_local = (uint32_t)b->scope_locals.len}); }
static void hb_emit_dead_down_to(HirBuilder *b, uint32_t target_depth, MsPos pos, MsNode ast) {
  if (b->terminated || target_depth >= b->scopes.len) return;
  for (uint32_t i = (uint32_t)b->scope_locals.len, stop = b->scopes.ptr[target_depth].first_local; i > stop; i--)
    hb_stmt(b, (HirStmt){.kind = HS_STORAGE_DEAD, .ast = ast, .pos = pos, .local = b->scope_locals.ptr[i - 1]});
}
static void hb_emit_temps_dead(HirBuilder *b, uint32_t stop, HirLocal keep, MsPos pos, MsNode ast) {
  for (uint32_t i = (uint32_t)b->live_temps.len; !b->terminated && i > stop; i--) {
    const HirLocal loc = b->live_temps.ptr[i - 1];
    if (loc != keep && (b->fn->locals.ptr[loc].flags & HIR_LF_TEMP) != 0)
      hb_stmt(b, (HirStmt){.kind = HS_STORAGE_DEAD, .ast = ast, .pos = pos, .local = loc});
  }
}
static void hb_kill_temps_except(HirBuilder *b, uint32_t t0, HirLocal keep, MsPos pos, MsNode ast) {
  hb_emit_temps_dead(b, t0, keep, pos, ast); if (t0 < b->live_temps.len) b->live_temps.len = t0;
}
static void hb_kill_temps_since(HirBuilder *b, uint32_t t0, MsPos pos, MsNode ast) { hb_kill_temps_except(b, t0, HIR_NO_LOCAL, pos, ast); }
static void hb_promote_temps(HirBuilder *b, uint32_t t0, bool clear_temp) {
  for (uint32_t i = t0; i < b->live_temps.len; i++) {
    const HirLocal loc = b->live_temps.ptr[i];
    if (clear_temp) b->fn->locals.ptr[loc].flags &= (uint16_t)~HIR_LF_TEMP;
    hir_local_id_list_push(&b->scope_locals, loc);
  }
  b->live_temps.len = t0;
}
static void hb_scope_pop(HirBuilder *b, MsPos pos, MsNode ast) {
  if (b->scopes.len == 0) return;
  const uint32_t depth = (uint32_t)(b->scopes.len - 1);
  hb_emit_dead_down_to(b, depth, pos, ast); b->scope_locals.len = b->scopes.ptr[depth].first_local; b->scopes.len = depth;
}
static HirOperand hb_op(HirPlaceId place, MsNode ast) { return (HirOperand){.place = place, .mode = HIR_COPY, .ast = ast}; }
static HirOperand hb_no_op(void) { return (HirOperand){.place = HIR_NO_PLACE, .mode = HIR_COPY, .ast = 0}; }
static HirOperand *hb_copy_ops(HirBuilder *b, const HirOperand *src, uint32_t n) {
  if (n == 0) return NULL;
  HirOperand *dst = MS_ARENA_NEW_ARRAY(&b->hir->arena, HirOperand, n);
  for (uint32_t i = 0; i < n; i++) dst[i] = src[i];
  return dst;
}
static void hb_assign(HirBuilder *b, HirPlaceId dst, HirRvalue rv, MsPos pos, MsNode ast) {
  hir_rvalue_clear_unused(&rv);
  hb_stmt(b, (HirStmt){.kind = HS_ASSIGN, .ast = ast, .pos = pos, .dst = dst, .rvalue = rv});
}
static HirPlaceId hb_assign_new(HirBuilder *b, HirRvalue rv, MsTy ty, uint16_t flags, MsPos pos, MsNode ast) {
  const HirPlaceId p = hb_place_local(b, hb_add_local(b, 0, ty, pos, ast, UINT32_MAX, flags), ty);
  hb_assign(b, p, rv, pos, ast);
  return p;
}
static HirPlaceId hb_assign_temp(HirBuilder *b, HirRvalue rv, MsTy ty, MsPos pos, MsNode ast) { return hb_assign_new(b, rv, ty, HIR_LF_TEMP, pos, ast); }
static HirPlaceId hb_assign_flag(HirBuilder *b, HirRvalue rv, MsPos pos, MsNode ast) { return hb_assign_new(b, rv, MS_TY_NONE, HIR_LF_TEMP | HIR_LF_FLAG, pos, ast); }
static HirPlaceId hb_assign_int(HirBuilder *b, HirRvalue rv, MsPos pos, MsNode ast) { return hb_assign_new(b, rv, MS_TY_NONE, HIR_LF_TEMP | HIR_LF_INT, pos, ast); }

static HirPlaceId hb_expr(HirBuilder *b, const MsExpr *expr);
static void hb_stmts(HirBuilder *b, MsStmts stmts);
static uint32_t hb_build_func(HirProgram *hir, const MsCheckProgram *prog, uint32_t module, MsNode node, MsName name,
                              MsParams params, MsTy ret, MsStmts body, uint8_t method_kind, MsTy fixture_ty,
                              uint8_t test_kind, bool is_lambda, HirBuilder *parent, MsPos pos);

static HirLocal hb_capture(HirBuilder *b, uint8_t ref_kind, uint32_t check_local, MsName name, MsTy ty, MsPos pos,
                           MsNode ast) {
  if (b->parent == NULL) return HIR_NO_LOCAL;
  HirLocal outer = HIR_NO_LOCAL;
  HirBuilder *p = b->parent;
  if (ref_kind == MS_REF_PARAM) {
    if (check_local < p->fn->nparams && check_local < p->fn->locals.len) {
      const HirLocalInfo *li = &p->fn->locals.ptr[check_local];
      if (li->name == name || ((li->flags & HIR_LF_SELF) != 0 && ms_span_is_text(ms_names_span(b->prog->names, name), "self"))) {
        outer = check_local;
      }
    }
    if (outer == HIR_NO_LOCAL) outer = hb_capture(p, ref_kind, check_local, name, ty, pos, ast);
  } else if (ref_kind == MS_REF_LOCAL) {
    if (check_local < p->local_map_cap && p->local_map[check_local] != HIR_NO_LOCAL) {
      outer = p->local_map[check_local];
    } else {
      outer = hb_capture(p, ref_kind, check_local, name, ty, pos, ast);
    }
  }
  if (outer == HIR_NO_LOCAL) return HIR_NO_LOCAL;
  for (size_t i = 0; i < b->fn->captures.len; i++) {
    if (b->fn->captures.ptr[i].outer_local == outer) return b->fn->captures.ptr[i].inner_local;
  }
  (void)hb_place_local(p, outer, p->fn->locals.ptr[outer].ty);
  const uint16_t cap_flags = (uint16_t)(p->fn->locals.ptr[outer].flags & HIR_LF_VAR);
  const HirLocal inner = hb_add_local(b, name, ty, pos, ast, UINT32_MAX, cap_flags);
  hir_capture_list_push(&b->fn->captures, (HirCapture){.outer_local = outer, .inner_local = inner, .ty = ty});
  return inner;
}

static HirPlaceId hb_materialize_idx_addr(HirBuilder *b, HirPlaceId p, const MsExpr *e, bool is_var) {
  if (p == HIR_NO_PLACE || e == NULL) return p;
  bool has_idx = false;
  const HirPlace bp = b->fn->places.ptr[p];
  for (uint32_t k = 0; k < bp.proj_len; k++) if (b->fn->projs.ptr[bp.proj_at + k].kind == HP_INDEX) { has_idx = true; break; }
  if (!has_idx) return p;
  const MsTy bty = ms_facts_type(b->facts, e->id);
  const HirLocal ref_loc = hb_temp(b, bty, e->pos, e->id);
  b->fn->locals.ptr[ref_loc].flags |= HIR_LF_ALIAS | HIR_LF_BY_REF;
  const HirPlaceId out = hb_place_local(b, ref_loc, bty);
  hb_assign(b, out, (HirRvalue){.kind = HRV_ADDR_OF, .flag = is_var, .ty = bty, .a = hb_op(p, e->id)}, e->pos, e->id);
  return out;
}

static HirPlaceId hb_place_of_expr(HirBuilder *b, const MsExpr *expr) {
  if (expr == NULL) return HIR_NO_PLACE;
  const MsTy ty = ms_facts_type(b->facts, expr->id);
  if (expr->kind == MS_E_NAME) {
    const MsRef *ref = ms_facts_ref(b->facts, expr->id);
    if (ref != NULL && ref->kind == MS_REF_PARAM) {
      if (ref->local < b->fn->nparams && ref->local < b->fn->locals.len) {
        const HirLocalInfo *li = &b->fn->locals.ptr[ref->local];
        if (!b->fn->is_lambda || li->name == expr->u.sym) return hb_place_local(b, ref->local, ty);
      }
      const HirLocal cap = hb_capture(b, MS_REF_PARAM, ref->local, expr->u.sym, ty, expr->pos, expr->id);
      if (cap != HIR_NO_LOCAL) return hb_place_local(b, cap, ty);
      return hb_assign_temp(b, (HirRvalue){.kind = HRV_REF, .ty = ty, .ref_id = expr->id, .expr = expr, .a = hb_no_op()},
                            ty, expr->pos, expr->id);
    }
    if (ref != NULL && ref->kind == MS_REF_LOCAL) {
      if (b->parent != NULL && (ref->local >= b->local_map_cap || b->local_map[ref->local] == HIR_NO_LOCAL)) {
        const HirLocal cap = hb_capture(b, MS_REF_LOCAL, ref->local, expr->u.sym, ty, expr->pos, expr->id);
        if (cap != HIR_NO_LOCAL) return hb_place_local(b, cap, ty);
      }
      const HirLocal loc = hb_ensure_local(b, ref->local, expr->u.sym, ty, expr->pos, expr->id, 0);
      return hb_place_local(b, loc, ty);
    }
  }
  if (expr->kind == MS_E_MEMBER) {
    const MsRef *ref = ms_facts_ref(b->facts, expr->id);
    if (ref != NULL && ref->kind == MS_REF_FIELD) {
      HirPlaceId base = hb_place_of_expr(b, expr->u.member.left);
      if (base != HIR_NO_PLACE && hir_is_c_read_call(b->prog, b->facts, expr->u.member.left) && b->fn->places.ptr[base].proj_len == 0)
        b->fn->locals.ptr[b->fn->places.ptr[base].root].flags |= HIR_LF_ALIAS | HIR_LF_BY_REF;
      if (base != HIR_NO_PLACE) return hb_place_extend(b, base, (HirProj){.kind = HP_FIELD, .idx = ref->index}, ty);
    } else if ((ref == NULL || ref->kind == MS_REF_NONE) && ty != MS_TY_NONE && !ms_ty_is_invalid(&b->prog->types, ty)) {
      const MsTy lty = ms_facts_type(b->facts, expr->u.member.left->id);
      if (lty != MS_TY_NONE && ms_ty_kind(&b->prog->types, ms_ty_unref(&b->prog->types, lty)) == MS_TY_VARIABLE) {
        const HirPlaceId base = hb_place_of_expr(b, expr->u.member.left);
        if (base != HIR_NO_PLACE) return hb_place_extend(b, base, (HirProj){.kind = HP_SET_FIELD, .idx = expr->u.member.name}, ty);
      }
    }
  }
  MsExpr *idx_left = NULL, *idx_at = NULL;
  if (!hir_is_generic_apply(b->prog, b->facts, expr) && ms_expr_index(expr, &idx_left, &idx_at)) {
    HirPlaceId base = hb_materialize_idx_addr(b, hb_place_of_expr(b, idx_left), idx_left, false);
    const HirPlaceId at = hb_expr(b, idx_at);
    if (base != HIR_NO_PLACE && at != HIR_NO_PLACE) {
      HirLocal idx_loc = b->fn->places.ptr[at].root;
      const MsConversion *narrow = ms_facts_conversion_of(b->facts, idx_at->id, MS_CONV_NARROW);
      if (b->fn->places.ptr[at].proj_len > 0 || narrow != NULL) {
        const MsTy ity = narrow != NULL ? narrow->to : ms_facts_type(b->facts, idx_at->id);
        const HirPlaceId tmp = hb_assign_temp(b, (HirRvalue){.kind = HRV_USE, .ty = ity, .a = hb_op(at, idx_at->id)},
                                              ity, idx_at->pos, 0);
        idx_loc = b->fn->places.ptr[tmp].root;
      }
      return hb_place_extend(b, base, (HirProj){.kind = HP_INDEX, .idx = idx_loc}, ty);
    }
  }
  return hb_expr(b, expr);
}

static void hb_bind_pattern(HirBuilder *b, const MsPattern *pat, HirPlaceId src, bool is_mut, MsNode val_ast) {
  if (pat == NULL) return;
  const MsTy ty = ms_facts_type(b->facts, pat->id);
  if (pat->kind == MS_P_NAME) {
    const MsRef *ref = ms_facts_ref(b->facts, pat->id);
    if (ref == NULL || ref->kind != MS_REF_LOCAL) return;
    const HirLocal loc = hb_ensure_local(b, ref->local, pat->u.name, ty, pat->pos, pat->id, is_mut ? HIR_LF_VAR : 0);
    if (src != HIR_NO_PLACE) {
      hb_assign(b, hb_place_local(b, loc, ty),
                (HirRvalue){.kind = HRV_USE, .ty = ty, .a = hb_op(src, val_ast != 0 ? val_ast : pat->id)}, pat->pos, pat->id);
    }
    return;
  }
  if (pat->kind == MS_P_LIST) {
    for (uint32_t i = 0; i < pat->u.list.len; i++) {
      const MsPattern *elem = pat->u.list.ptr[i];
      const MsTy ety = ms_facts_type(b->facts, elem->id);
      const HirPlaceId ep = src != HIR_NO_PLACE
                                ? hb_place_extend(b, src, (HirProj){.kind = HP_CONST_INDEX, .idx = i}, ety)
                                : HIR_NO_PLACE;
      hb_bind_pattern(b, elem, ep, is_mut, 0);
    }
    return;
  }
  if (pat->kind == MS_P_TYPE) {
    const MsTyRow *row = ty != MS_TY_NONE ? ms_ty_row(&b->prog->types, ty) : NULL;
    const MsDef *def = row != NULL && row->def != 0 ? ms_defs_get(&b->prog->defs, row->def) : NULL;
    for (uint32_t i = 0; i < pat->u.fields.len; i++) {
      const MsPattern *fp = pat->u.fields.ptr[i].pattern;
      const MsTy fty = ms_facts_type(b->facts, fp->id);
      uint32_t fidx = i;
      if (def != NULL) {
        for (uint32_t f = 0; f < def->fields.len; f++) {
          if (def->fields.ptr[f].name == pat->u.fields.ptr[i].name) { fidx = f; break; }
        }
      }
      const HirPlaceId field_place = src != HIR_NO_PLACE
                                         ? hb_place_extend(b, src, (HirProj){.kind = HP_FIELD, .idx = fidx}, fty)
                                         : HIR_NO_PLACE;
      hb_bind_pattern(b, fp, field_place, is_mut, 0);
    }
  }
}


static HirPlaceId hb_short_circuit(HirBuilder *b, const MsExpr *expr, MsTy ty) {
  const bool is_and = expr->op == MS_B_AND;
  const HirPlaceId lhs = hb_expr(b, expr->u.bin.left);
  const MsTy lhs_ty = ms_facts_type(b->facts, expr->u.bin.left->id);
  const bool coalesce = !is_and && !ms_ty_is(&b->prog->types, lhs_ty, MS_BUILTIN_Bool);
  const HirPlaceId res = hb_place_local(b, hb_temp(b, ty, expr->pos, expr->id), ty);
  const HirBlock rhs_bb = hb_new_block(b), short_bb = hb_new_block(b), join_bb = hb_new_block(b);
  const HirPlaceId cond = coalesce ? hb_assign_flag(b, (HirRvalue){.kind = HRV_TAG, .ty = MS_TY_NONE, .a = hb_op(lhs, expr->u.bin.left->id)},
                                                    expr->pos, 0)
                                   : lhs;
  hb_term(b, (HirTerm){.kind = HT_BRANCH, .ast = expr->id, .pos = expr->pos,
                       .target = is_and ? rhs_bb : short_bb, .alt = is_and ? short_bb : rhs_bb,
                       .value = hb_op(cond, coalesce ? 0 : expr->u.bin.left->id)});
  hb_switch(b, short_bb);
  const bool unwrap_lhs = coalesce && !(ms_ty_is(&b->prog->types, lhs_ty, MS_BUILTIN_Nullable) &&
                                        ms_ty_is(&b->prog->types, ty, MS_BUILTIN_Nullable));
  const HirPlaceId val = unwrap_lhs ? hir_unwrap_place(b->prog, b->fn, lhs, lhs_ty, ty) : lhs;
  const bool rhs_is_never = ms_ty_is(&b->prog->types, ms_facts_type(b->facts, expr->u.bin.right->id), MS_BUILTIN_Never);
  const bool move_lhs = coalesce && rhs_is_never && ms_facts_use(b->facts, expr->u.bin.left->id) == MS_USE_MOVE;
  const bool alias_lhs =
      coalesce && rhs_is_never && !move_lhs && hir_if_var_is_place_call(b->prog, b->facts, expr->u.bin.left);
  HirOperand lop = hb_op(val, coalesce ? 0 : expr->u.bin.left->id);
  lop.mode = alias_lhs ? HIR_BORROW : (move_lhs ? HIR_MOVE : lop.mode);
  hb_assign(b, res, (HirRvalue){.kind = HRV_USE, .flag = alias_lhs, .ty = ty, .a = lop}, expr->pos, 0);
  hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = expr->id, .pos = expr->pos, .target = join_bb});
  hb_switch(b, rhs_bb);
  const uint32_t rhs_t0 = (uint32_t)b->live_temps.len;
  const HirPlaceId rhs = hb_expr(b, expr->u.bin.right);
  const bool rhs_never = b->terminated || rhs_is_never;
  if (!rhs_never) {
    hb_assign(b, res, (HirRvalue){.kind = HRV_USE, .ty = ty, .a = hb_op(rhs, expr->u.bin.right->id)}, expr->pos, 0);
    hb_kill_temps_since(b, rhs_t0, expr->pos, expr->id);
    hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = expr->id, .pos = expr->pos, .target = join_bb});
  } else if (!b->terminated) {
    hb_term(b, (HirTerm){.kind = HT_UNREACHABLE, .ast = expr->id, .pos = expr->pos});
  }
  b->live_temps.len = rhs_t0;
  if (alias_lhs) b->fn->locals.ptr[b->fn->places.ptr[res].root].flags |= HIR_LF_ALIAS;
  hb_switch(b, join_bb);
  return res;
}

static HirPlaceId hb_try_branch(HirBuilder *b, HirPlaceId inner, MsTy inner_ty, MsTy ok_ty, MsNode inner_ast,
                                MsPos pos, MsNode ast) {
  const HirPlaceId ok_flag = hb_assign_flag(b, (HirRvalue){.kind = HRV_TAG, .ty = MS_TY_NONE, .a = hb_op(inner, inner_ast)}, pos, 0);
  const HirBlock ok_bb = hb_new_block(b), err_bb = hb_new_block(b);
  hb_term(b, (HirTerm){.kind = HT_BRANCH, .ast = ast, .pos = pos, .target = ok_bb, .alt = err_bb, .value = hb_op(ok_flag, 0)});
  hb_switch(b, err_bb);
  b->fn->blocks.ptr[err_bb].cold = true;
  const uint32_t try_t0 = (uint32_t)b->live_temps.len;
  HirPlaceId err_ret = inner;
  if (inner != HIR_NO_PLACE && ((b->fn->locals.ptr[b->fn->places.ptr[inner].root].flags & HIR_LF_TEMP) == 0 || b->fn->places.ptr[inner].proj_len > 0))
    err_ret = hb_assign_temp(b, (HirRvalue){.kind = HRV_USE, .ty = inner_ty, .a = hb_op(inner, 0)}, inner_ty, pos, 0);
  const HirLocal keep_err = err_ret != HIR_NO_PLACE ? b->fn->places.ptr[err_ret].root : HIR_NO_LOCAL;
  hb_emit_temps_dead(b, 0, keep_err, pos, ast);
  hb_emit_dead_down_to(b, 0, pos, ast);
  hb_term(b, (HirTerm){.kind = HT_RETURN, .ast = ast, .pos = pos, .value = hb_op(err_ret, 0)});
  b->live_temps.len = try_t0;
  hb_switch(b, ok_bb);
  if (ms_ty_is(&b->prog->types, ok_ty, MS_BUILTIN_Void))
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_CONST_VOID, .ty = ok_ty}, ok_ty, pos, ast);
  return hir_unwrap_place(b->prog, b->fn, inner, inner_ty, ok_ty);
}

static HirPlaceId hb_try_expr(HirBuilder *b, const MsExpr *expr, MsTy ty) {
  return hb_try_branch(b, hb_expr(b, expr->u.bin.left), ms_facts_type(b->facts, expr->u.bin.left->id), ty, expr->u.bin.left->id, expr->pos, expr->id);
}

static HirPlaceId hb_match_expr(HirBuilder *b, const MsExpr *expr, MsTy ty) {
  HirPlaceId scrut = hb_place_of_expr(b, expr->u.match.scrutinee);
  const MsConversion *narrow = ms_facts_conversion_of(b->facts, expr->u.match.scrutinee->id, MS_CONV_NARROW);
  if (narrow != NULL && scrut != HIR_NO_PLACE)
    scrut = hb_assign_temp(b, (HirRvalue){.kind = HRV_USE, .ty = narrow->to, .a = hb_op(scrut, expr->u.match.scrutinee->id)},
                           narrow->to, expr->u.match.scrutinee->pos, expr->u.match.scrutinee->id);
  const HirPlaceId res = hb_place_local(b, hb_temp(b, ty, expr->pos, expr->id), ty);
  const uint32_t narms = expr->u.match.arms.len, arm_t0 = (uint32_t)b->live_temps.len;
  const HirBlock join_bb = hb_new_block(b);
  HirSwitchArm *arms = narms > 0 ? MS_ARENA_NEW_ARRAY(&b->hir->arena, HirSwitchArm, narms) : NULL;
  for (uint32_t i = 0; i < narms; i++) arms[i] = (HirSwitchArm){.arm_index = i, .target = hb_new_block(b)};
  const HirBlock def_bb = narms > 0 ? arms[narms - 1].target : join_bb;
  hb_term(b, (HirTerm){.kind = HT_SWITCH, .ast = expr->id, .pos = expr->pos, .expr = expr,
                       .target = def_bb, .value = hb_op(scrut, narrow != NULL ? 0 : expr->u.match.scrutinee->id),
                       .arms = arms, .narms = narms});
  for (uint32_t i = 0; i < narms; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    hb_switch(b, arms[i].target);
    hb_scope_push(b);
    const MsRef *arm_ref = ms_facts_ref(b->facts, arm->id);
    const bool opt_some = hir_arm_is_opt_some(b->prog, arm);
    const HirPlaceId base =
        scrut != HIR_NO_PLACE && arm_ref != NULL && arm_ref->kind == MS_REF_CASE
            ? hb_place_extend(b, scrut, (HirProj){.kind = HP_CASE, .idx = arm_ref->index}, MS_TY_NONE)
            : (scrut != HIR_NO_PLACE && opt_some
                   ? hb_place_extend(b, scrut, (HirProj){.kind = HP_CASE, .idx = 1}, MS_TY_NONE)
                   : scrut);
    const bool bare_case = arm->bare && arm_ref != NULL && arm_ref->kind == MS_REF_CASE &&
                           !ms_ty_is(&b->prog->types, arm_ref->owner, MS_BUILTIN_Nullable);
    const bool iface_arm = arm_ref != NULL && arm_ref->kind == MS_REF_TYPE;
    for (uint32_t k = 0; k < (bare_case ? 0u : arm->bindings.len); k++) {
      const MsArmBinding ab = arm->bindings.ptr[k];
      if (ab.name == 0 || ms_span_is_text(ms_names_span(b->prog->names, ab.name), "_")) continue;
      const MsTy bty = ms_facts_type(b->facts, ab.id);
      const uint32_t cloc = arm_ref != NULL ? arm_ref->local + k : UINT32_MAX;
      if (cloc != UINT32_MAX) {
        const HirLocal loc = hb_ensure_local(b, cloc, ab.name, bty, ab.pos, ab.id, iface_arm ? HIR_LF_ALIAS : 0);
        if (iface_arm && scrut != HIR_NO_PLACE) {
          HirOperand sop = hb_op(scrut, arm->id);
          sop.mode = HIR_BORROW;
          hb_assign(b, hb_place_local(b, loc, bty),
                    (HirRvalue){.kind = HRV_USE, .ty = bty, .a = sop, .flag = true}, ab.pos, ab.id);
          continue;
        }
        const HirPlaceId field = base != HIR_NO_PLACE
                                     ? hb_place_extend(b, base, (HirProj){.kind = HP_FIELD, .idx = k}, bty)
                                     : HIR_NO_PLACE;
        if (field != HIR_NO_PLACE) {
          hb_assign(b, hb_place_local(b, loc, bty),
                    (HirRvalue){.kind = HRV_USE, .ty = bty, .a = hb_op(field, ab.id)}, ab.pos, ab.id);
        }
      }
    }
    hb_stmts(b, arm->body);
    if (!b->terminated && arm->value != NULL) {
      const HirPlaceId v = hb_expr(b, arm->value);
      if (!b->terminated && v != HIR_NO_PLACE) {
        hb_assign(b, res, (HirRvalue){.kind = HRV_USE, .ty = ty, .a = hb_op(v, arm->value->id)}, arm->pos, arm->id);
      }
      hb_kill_temps_since(b, arm_t0, arm->pos, arm->id);
    }
    hb_scope_pop(b, arm->pos, arm->id);
    b->live_temps.len = arm_t0;
    if (!b->terminated) hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = arm->id, .pos = arm->pos, .target = join_bb});
  }
  hb_switch(b, join_bb);
  return res;
}

static HirPlaceId hb_call_expr(HirBuilder *b, const MsExpr *expr, MsTy ty) {
  const MsExpr *callee_expr = expr->u.call.callee;
  const MsExpr *base_callee = callee_expr->kind == MS_E_APPLY ? callee_expr->u.apply.left : callee_expr;
  const MsCall *call = ms_facts_call(b->facts, expr->id);
  HirPlaceId callee_place = HIR_NO_PLACE;
  HirOperand stack_args[16];
  uint32_t nargs = expr->u.call.args.len;
  const MsRef *callee_ref = ms_facts_ref(b->facts, base_callee->id);
  if (callee_ref == NULL) callee_ref = ms_facts_ref(b->facts, callee_expr->id);
  const MsRef *left_ref = base_callee->kind == MS_E_MEMBER ? ms_facts_ref(b->facts, base_callee->u.member.left->id) : NULL;
  const bool is_array_call = base_callee->kind == MS_E_MEMBER && (call == NULL || (call->callee.kind == MS_REF_NONE && !call->constructor && (callee_ref == NULL || callee_ref->kind == MS_REF_NONE)));
  const bool has_recv = is_array_call ||
                        (base_callee->kind == MS_E_MEMBER && callee_ref != NULL &&
                         (left_ref == NULL || left_ref->kind != MS_REF_MODULE) &&
                         callee_ref->kind != MS_REF_MODULE && callee_ref->kind != MS_REF_CASE &&
                         callee_ref->kind != MS_REF_TYPE && callee_ref->kind != MS_REF_FUNCTION &&
                         callee_ref->kind != MS_REF_FIELD);
  const bool is_self_ctor = call == NULL && base_callee->kind == MS_E_NAME &&
                            ms_span_is_text(ms_names_span(b->prog->names, base_callee->u.sym), "Self");
  const bool static_callee =
      is_self_ctor || is_array_call ||
      (call != NULL && (call->constructor || call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_TYPE ||
                        call->callee.kind == MS_REF_CASE || call->callee.kind == MS_REF_NATIVE ||
                        call->callee.kind == MS_REF_METHOD || call->callee.kind == MS_REF_OPERATION));
  const uint32_t total = nargs + (has_recv ? 1u : 0u);
  HirOperand *args = total <= 16 ? stack_args : ms_alloc(total * sizeof *args);
  uint32_t at = 0;
  const bool call_ret_ref = ms_ty_is(&b->prog->types, ty, MS_BUILTIN_Ref);
  if (has_recv) {
    HirPlaceId recv = hb_place_of_expr(b, base_callee->u.member.left);
    if (nargs > 0) recv = hb_materialize_idx_addr(b, recv, base_callee->u.member.left, hir_call_arg_is_var(call, base_callee->u.member.left->id, call_ret_ref));
    HirOperand rop = hb_op(recv, base_callee->u.member.left->id);
    rop.mode = hir_call_arg_mode(b->prog, b->facts, call, base_callee->u.member.left->id);
    args[at++] = rop;
  }
  if (!static_callee) callee_place = hb_expr(b, callee_expr);
  for (uint32_t i = 0; i < nargs; i++) {
    const MsExpr *av = expr->u.call.args.ptr[i].value;
    HirPlaceId ap = hb_place_of_expr(b, av);
    const MsTy aty = ms_facts_type(b->facts, av->id);
    const bool is_var = hir_call_arg_is_var(call, av->id, call_ret_ref);
    if (i + 1 < nargs && ap != HIR_NO_PLACE && is_var) {
      ap = hb_materialize_idx_addr(b, ap, av, true);
    } else if (i + 1 < nargs && ap != HIR_NO_PLACE && !is_var &&
               hir_ty_is_scalar_copy(b->prog, aty) &&
               (b->fn->places.ptr[ap].proj_len > 0 || (b->fn->locals.ptr[b->fn->places.ptr[ap].root].flags & HIR_LF_TEMP) == 0)) {
      ap = hb_assign_temp(b, (HirRvalue){.kind = HRV_USE, .ty = aty, .a = hb_op(ap, av->id)}, aty, av->pos, av->id);
    }
    HirOperand aop = hb_op(ap, av->id);
    aop.mode = hir_call_arg_mode(b->prog, b->facts, call, av->id);
    args[at++] = aop;
  }
  const HirLocal dst_loc = hb_temp(b, ty, expr->pos, expr->id);
  if (is_self_ctor) b->fn->locals.ptr[dst_loc].flags |= HIR_LF_SELF;
  const HirPlaceId dst = hb_place_local(b, dst_loc, ty);
  const HirBlock next_bb = hb_new_block(b);
  hb_term(b, (HirTerm){.kind = HT_CALL, .ast = expr->id, .pos = expr->pos, .expr = expr,
                       .target = next_bb, .alt = HIR_NO_BLOCK, .dst = dst,
                       .value = hb_op(callee_place, callee_expr->id),
                       .args = hb_copy_ops(b, args, at), .nargs = at});
  if (args != stack_args) ms_free(args);
  hb_switch(b, next_bb);
  return dst;
}

static HirPlaceId hb_snapshot_mutable(HirBuilder *b, HirPlaceId p, const MsExpr *e) {
  const MsTy t = ms_facts_type(b->facts, e->id);
  if (p == HIR_NO_PLACE || t == MS_TY_NONE || ms_ty_is(&b->prog->types, t, MS_BUILTIN_Ref) ||
      ms_check_holds_resource((MsCheckProgram *)(uintptr_t)b->prog, t) ||
      (b->fn->places.ptr[p].proj_len == 0 && (b->fn->locals.ptr[b->fn->places.ptr[p].root].flags & HIR_LF_VAR) == 0)) return p;
  return hb_assign_temp(b, (HirRvalue){.kind = HRV_USE, .ty = t, .a = hb_op(p, 0)}, t, e->pos, 0);
}

static HirPlaceId hb_expr(HirBuilder *b, const MsExpr *expr) {
  if (expr == NULL) return HIR_NO_PLACE;
  const MsTy ty = ms_facts_type(b->facts, expr->id);
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER:
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_CONST_INT, .ty = ty, .ref_id = expr->id, .expr = expr}, ty, expr->pos, expr->id);
  case MS_E_BOOL:
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_CONST_BOOL, .flag = expr->u.flag, .ty = ty, .expr = expr}, ty, expr->pos, expr->id);
  case MS_E_VOID:
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_CONST_VOID, .ty = ty, .expr = expr}, ty, expr->pos, expr->id);
  case MS_E_TEXT: {
    uint32_t nexprs = 0;
    for (uint32_t i = 0; i < expr->u.text.len; i++) if (expr->u.text.ptr[i].expr != NULL) nexprs++;
    if (nexprs == 0) {
      return hb_assign_temp(b, (HirRvalue){.kind = HRV_CONST_TEXT, .ty = ty, .ref_id = expr->id, .expr = expr}, ty, expr->pos, expr->id);
    }
    HirOperand *parts = MS_ARENA_NEW_ARRAY(&b->hir->arena, HirOperand, nexprs);
    uint32_t at = 0;
    for (uint32_t i = 0; i < expr->u.text.len; i++) {
      if (expr->u.text.ptr[i].expr != NULL) {
        parts[at++] = hb_op(hb_expr(b, expr->u.text.ptr[i].expr), expr->u.text.ptr[i].expr->id);
      }
    }
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_MAKE_TEXT, .ty = ty, .ref_id = expr->id, .expr = expr, .args = parts, .nargs = at},
                          ty, expr->pos, expr->id);
  }
  case MS_E_NAME: {
    const MsRef *ref = ms_facts_ref(b->facts, expr->id);
    if (ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM)) return hb_place_of_expr(b, expr);
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_REF, .ty = ty, .ref_id = expr->id, .expr = expr, .a = hb_no_op()}, ty, expr->pos, expr->id);
  }
  case MS_E_MEMBER: {
    const MsRef *ref = ms_facts_ref(b->facts, expr->id);
    const MsTy lty = (ref == NULL || ref->kind == MS_REF_NONE) && ty != MS_TY_NONE && !ms_ty_is_invalid(&b->prog->types, ty)
                         ? ms_facts_type(b->facts, expr->u.member.left->id) : MS_TY_NONE;
    if ((ref != NULL && ref->kind == MS_REF_FIELD) ||
        (lty != MS_TY_NONE && ms_ty_kind(&b->prog->types, ms_ty_unref(&b->prog->types, lty)) == MS_TY_VARIABLE))
      return hb_place_of_expr(b, expr);
    const bool stat = ref != NULL && (ref->kind == MS_REF_CASE || ref->kind == MS_REF_CONSTANT ||
                                      ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_TYPE || ref->kind == MS_REF_MODULE);
    const HirPlaceId p = stat ? HIR_NO_PLACE : hb_expr(b, expr->u.member.left);
    HirOperand o = hb_op(p, expr->u.member.left->id);
    if (ref != NULL && ref->kind != MS_REF_NONE && p < b->fn->places.len &&
        ((b->fn->locals.ptr[b->fn->places.ptr[p].root].flags & HIR_LF_TEMP) != 0 || ms_facts_use(b->facts, expr->u.member.left->id) == MS_USE_MOVE)) o.mode = HIR_MOVE;
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_REF, .ty = ty, .ref_id = expr->id, .expr = expr, .a = o}, ty, expr->pos, expr->id);
  }
  case MS_E_APPLY: {
    MsExpr *left = NULL, *idx = NULL;
    if (!hir_is_generic_apply(b->prog, b->facts, expr) && ms_expr_index(expr, &left, &idx)) return hb_place_of_expr(b, expr);
    const MsExpr *src = expr->u.apply.left->kind == MS_E_MEMBER ? expr->u.apply.left->u.member.left : expr->u.apply.left;
    const MsRef *sref = ms_facts_ref(b->facts, expr->u.apply.left->id);
    const bool stat = sref != NULL && (sref->kind == MS_REF_FUNCTION || sref->kind == MS_REF_TYPE || sref->kind == MS_REF_CASE);
    const HirPlaceId p = stat ? HIR_NO_PLACE : hb_expr(b, src);
    HirOperand o = hb_op(p, src->id);
    if (p < b->fn->places.len && ((b->fn->locals.ptr[b->fn->places.ptr[p].root].flags & HIR_LF_TEMP) != 0 ||
                                  ms_facts_use(b->facts, src->id) == MS_USE_MOVE)) o.mode = HIR_MOVE;
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_REF, .ty = ty, .ref_id = expr->id, .expr = expr, .a = o}, ty, expr->pos, expr->id);
  }
  case MS_E_INDEX: return hb_place_of_expr(b, expr);
  case MS_E_PROBE: {
    MsExpr *base_e = expr->u.bin.left, *key_e = NULL;
    if (base_e != NULL) (void)ms_expr_index(base_e, &base_e, &key_e);
    const HirPlaceId left = base_e != NULL ? hb_place_of_expr(b, base_e) : HIR_NO_PLACE;
    const HirPlaceId key = key_e != NULL ? hb_expr(b, key_e) : HIR_NO_PLACE;
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_PROBE, .ty = ty, .expr = expr, .a = hb_op(left, base_e != NULL ? base_e->id : 0),
                                         .b = hb_op(key, key_e != NULL ? key_e->id : 0)}, ty, expr->pos, expr->id);
  }
  case MS_E_LIST: {
    const uint32_t n = expr->u.list.len;
    HirOperand *ops = n > 0 ? MS_ARENA_NEW_ARRAY(&b->hir->arena, HirOperand, n) : NULL;
    uint32_t last_mut = 0;
    for (uint32_t i = 0; i < n; i++) if (hir_expr_may_mutate(b->facts, expr->u.list.ptr[i])) last_mut = i;
    for (uint32_t i = 0; i < n; i++) {
      const MsExpr *el = expr->u.list.ptr[i];
      HirPlaceId p = hb_place_of_expr(b, el);
      if (i < last_mut) p = hb_snapshot_mutable(b, p, el);
      ops[i] = (HirOperand){.place = p, .mode = ms_facts_conversion_of(b->facts, el->id, MS_CONV_REF) != NULL ? HIR_BORROW : HIR_COPY, .ast = el->id};
    }
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_MAKE_LIST, .ty = ty, .args = ops, .nargs = n}, ty, expr->pos, expr->id);
  }
  case MS_E_MAP: {
    const HirPlaceId mp = hb_assign_temp(b, (HirRvalue){.kind = HRV_MAKE_MAP, .ty = ty}, ty, expr->pos, expr->id);
    for (uint32_t i = 0; i < expr->u.map.len; i++) {
      const uint32_t t0 = (uint32_t)b->live_temps.len;
      const MsExpr *ke = expr->u.map.ptr[i].key, *ve = expr->u.map.ptr[i].value;
      const HirPlaceId kp = hir_expr_may_mutate(b->facts, ve) ? hb_snapshot_mutable(b, hb_place_of_expr(b, ke), ke) : hb_place_of_expr(b, ke);
      HirOperand kop = hb_op(kp, ke->id), vop = hb_op(hb_place_of_expr(b, ve), ve->id);
      kop.mode = ms_facts_conversion_of(b->facts, ke->id, MS_CONV_REF) != NULL ? HIR_BORROW : HIR_MOVE; vop.mode = ms_facts_conversion_of(b->facts, ve->id, MS_CONV_REF) != NULL ? HIR_BORROW : HIR_MOVE;
      hb_assign(b, mp, (HirRvalue){.kind = HRV_MAKE_MAP, .flag = true, .ty = ty, .a = kop, .b = vop}, ke->pos, expr->id);
      if (kop.mode == HIR_MOVE && vop.mode == HIR_MOVE) hb_kill_temps_since(b, t0, ke->pos, expr->id);
    }
    return mp;
  }
  case MS_E_UNARY: {
    if (expr->op == MS_U_TRY) return hb_try_expr(b, expr, ty);
    const HirPlaceId inner = hb_expr(b, expr->u.bin.left);
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_UNARY, .op = expr->op, .ty = ty, .expr = expr, .a = hb_op(inner, expr->u.bin.left->id)}, ty, expr->pos, expr->id);
  }
  case MS_E_BINARY: {
    if (expr->op == MS_B_AND || expr->op == MS_B_OR) return hb_short_circuit(b, expr, ty);
    const HirPlaceId l0 = hb_expr(b, expr->u.bin.left);
    const HirPlaceId lhs = hir_expr_may_mutate(b->facts, expr->u.bin.right) ? hb_snapshot_mutable(b, l0, expr->u.bin.left) : l0;
    const HirPlaceId rhs = hb_expr(b, expr->u.bin.right);
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_BINARY, .op = expr->op, .ty = ty, .expr = expr,
                                         .a = hb_op(lhs, expr->u.bin.left->id), .b = hb_op(rhs, expr->u.bin.right->id)}, ty, expr->pos, expr->id);
  }
  case MS_E_LAMBDA: {
    const MsTy ret = ms_ty_kind(&b->prog->types, ty) == MS_TY_FUNCTION ? ms_ty_result(&b->prog->types, ty) : MS_TY_NONE;
    const uint32_t child = hb_build_func(b->hir, b->prog, b->module, expr->id, 0, expr->u.lambda.params, ret,
                                         expr->u.lambda.body, 0, MS_TY_NONE, 0, true, b, expr->pos);
    b->hir->funcs.ptr[child].lambda_result = expr->u.lambda.result;
    return hb_assign_temp(b, (HirRvalue){.kind = HRV_MAKE_CLOSURE, .ty = ty, .ref_id = child, .expr = expr}, ty, expr->pos, expr->id);
  }
  case MS_E_CALL:
    return hb_call_expr(b, expr, ty);
  case MS_E_MATCH:
    return hb_match_expr(b, expr, ty);
  }
  return HIR_NO_PLACE;
}

static void hb_stmt_node(HirBuilder *b, const MsStmt *stmt) {
  if (b->terminated || stmt == NULL) return;
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_BIND: {
    const uint32_t t0 = (uint32_t)b->live_temps.len;
    HirPlaceId val = hb_place_of_expr(b, stmt->u.bind.value);
    const MsPattern *pat = stmt->u.bind.pattern;
    const bool is_ref = stmt->u.bind.value != NULL &&
                        (ms_facts_conversion_of(b->facts, stmt->u.bind.value->id, MS_CONV_REF) != NULL ||
                         (stmt->u.bind.ty != NULL && stmt->u.bind.ty->is_ref));
    if (pat != NULL && pat->kind == MS_P_NAME && val != HIR_NO_PLACE && stmt->u.bind.value != NULL) {
      const MsTy pty = ms_facts_type(b->facts, pat->id);
      const HirPlace vp = b->fn->places.ptr[val];
      if (vp.proj_len == 0 && (b->fn->locals.ptr[vp.root].flags & HIR_LF_TEMP) != 0 && pty != MS_TY_NONE &&
          pty != b->fn->locals.ptr[vp.root].ty && ms_ty_kind(&b->prog->types, pty) == MS_TY_FUNCTION) {
        b->fn->locals.ptr[vp.root].ty = pty;
        b->fn->places.ptr[val].ty = pty;
      }
      const MsRef *pat_ref = ms_facts_ref(b->facts, pat->id);
      if (stmt->u.bind.is_mutable && pat_ref != NULL && pat_ref->kind == MS_REF_LOCAL && vp.proj_len > 0 &&
          (b->fn->locals.ptr[vp.root].flags & (HIR_LF_VAR | HIR_LF_BY_REF)) != 0 && !hir_ty_is_scalar_copy(b->prog, pty) &&
          !ms_ty_has_variable(&b->prog->types, pty) && !ms_check_holds_resource((MsCheckProgram *)(uintptr_t)b->prog, pty)) {
        bool all_places = true;
        for (uint32_t k = 0; k < vp.proj_len && all_places; k++) {
          const uint8_t pk = b->fn->projs.ptr[vp.proj_at + k].kind;
          all_places = pk == HP_FIELD || pk == HP_SET_FIELD || pk == HP_INDEX;
        }
        if (all_places) {
          const HirLocal loc = hb_ensure_local(b, pat_ref->local, pat->u.name, pty, pat->pos, pat->id, HIR_LF_VAR | HIR_LF_ALIAS | HIR_LF_BY_REF);
          hb_assign(b, hb_place_local(b, loc, pty), (HirRvalue){.kind = HRV_ADDR_OF, .flag = true, .ty = pty, .a = hb_op(val, stmt->u.bind.value->id)}, stmt->pos, stmt->id);
          hb_kill_temps_since(b, t0, stmt->pos, stmt->id);
          return;
        }
      }
      if (stmt->u.bind.is_mutable && pat_ref != NULL && pat_ref->kind == MS_REF_LOCAL && vp.proj_len == 0 &&
          (b->fn->locals.ptr[vp.root].flags & HIR_LF_TEMP) != 0 &&
          (hir_bind_is_place_call(b->prog, b->facts, stmt->u.bind.value, pty) ||
           hir_is_c_read_call(b->prog, b->facts, stmt->u.bind.value))) {
        b->fn->locals.ptr[vp.root].flags |= HIR_LF_ALIAS | HIR_LF_BY_REF;
        const HirLocal loc = hb_ensure_local(b, pat_ref->local, pat->u.name, pty, pat->pos, pat->id, HIR_LF_VAR | HIR_LF_ALIAS | HIR_LF_BY_REF);
        hb_assign(b, hb_place_local(b, loc, pty), (HirRvalue){.kind = HRV_USE, .flag = true, .ty = pty, .a = hb_op(val, stmt->u.bind.value->id)}, stmt->pos, stmt->id);
        hb_kill_temps_since(b, t0, stmt->pos, stmt->id);
        return;
      }
      if (!stmt->u.bind.is_mutable && !is_ref && pat_ref != NULL && pat_ref->kind == MS_REF_LOCAL &&
          !hir_ty_is_scalar_copy(b->prog, pty) && vp.proj_len == 0 && pty == b->fn->locals.ptr[vp.root].ty &&
          (((b->fn->locals.ptr[vp.root].flags & HIR_LF_PARAM) != 0 && (b->fn->locals.ptr[vp.root].flags & HIR_LF_MOVE) == 0) ||
           (b->fn->locals.ptr[vp.root].flags & HIR_LF_ALIAS) != 0)) {
        const HirLocal loc = hb_ensure_local(b, pat_ref->local, pat->u.name, pty, pat->pos, pat->id, HIR_LF_ALIAS);
        hb_assign(b, hb_place_local(b, loc, pty),
                  (HirRvalue){.kind = HRV_USE, .flag = true, .ty = pty, .a = hb_op(val, stmt->u.bind.value->id)},
                  stmt->pos, stmt->id);
        hb_kill_temps_since(b, t0, stmt->pos, stmt->id);
        return;
      }
    }
    if (is_ref && val != HIR_NO_PLACE) {
      const MsTy pty = ms_facts_type(b->facts, stmt->u.bind.pattern->id);
      val = hb_assign_temp(b, (HirRvalue){.kind = HRV_ADDR_OF, .flag = stmt->u.bind.is_mutable, .ty = pty,
                                          .a = hb_op(val, stmt->u.bind.value->id)},
                           pty, stmt->pos, stmt->id);
    }
    hb_bind_pattern(b, stmt->u.bind.pattern, val, stmt->u.bind.is_mutable,
                    stmt->u.bind.value != NULL ? stmt->u.bind.value->id : 0);
    const HirLocal vroot = val != HIR_NO_PLACE ? b->fn->places.ptr[val].root : HIR_NO_LOCAL;
    for (const MsExpr *he = stmt->u.bind.value; he != NULL;) {
      const MsExpr *next_he = NULL;
      MsNode promote[8];
      uint32_t npromote = 0;
      if (he->kind == MS_E_UNARY && he->op == MS_U_TRY) {
        next_he = he->u.bin.left;
        promote[npromote++] = next_he->id;
      } else if (he->kind == MS_E_CALL) {
        const MsCall *vc = ms_facts_call(b->facts, he->id);
        for (uint32_t i = 0; vc != NULL && i < vc->arg_count; i++) {
          if ((vc->args[i].flags & MS_PARAM_HOLD) == 0 || (vc->args[i].flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) != 0) continue;
          const MsNode arg_id = vc->args[i].node.node;
          if (npromote < 8) promote[npromote++] = arg_id;
          if (next_he == NULL && he->u.call.callee->kind == MS_E_MEMBER && he->u.call.callee->u.member.left->id == arg_id)
            next_he = he->u.call.callee->u.member.left;
          for (uint32_t ai = 0; next_he == NULL && ai < he->u.call.args.len; ai++)
            if (he->u.call.args.ptr[ai].value->id == arg_id) next_he = he->u.call.args.ptr[ai].value;
        }
      }
      for (uint32_t pi = 0; pi < npromote; pi++) {
        for (uint32_t ti = t0; ti < b->live_temps.len; ti++) {
          const HirLocal loc = b->live_temps.ptr[ti];
          if (loc != vroot && (b->fn->locals.ptr[loc].flags & HIR_LF_TEMP) != 0 && b->fn->locals.ptr[loc].ast == promote[pi]) {
            b->fn->locals.ptr[loc].flags &= (uint16_t)~HIR_LF_TEMP;
            hir_local_id_list_push(&b->scope_locals, loc);
          }
        }
      }
      he = next_he;
    }
    hb_kill_temps_since(b, t0, stmt->pos, stmt->id);
    return;
  }
  case MS_S_ASSIGN: {
    const uint32_t t0 = (uint32_t)b->live_temps.len;
    const MsTy vty = ms_facts_type(b->facts, stmt->u.assign.value->id);
    HirPlaceId dst = HIR_NO_PLACE;
    if (stmt->u.assign.target != NULL) dst = hb_place_of_expr(b, stmt->u.assign.target);
    else {
      const MsRef *ref = ms_facts_ref(b->facts, stmt->id);
      if (ref != NULL && ref->kind == MS_REF_LOCAL) {
        if (b->parent != NULL && (ref->local >= b->local_map_cap || b->local_map[ref->local] == HIR_NO_LOCAL)) {
          const HirLocal cap = hb_capture(b, MS_REF_LOCAL, ref->local, stmt->u.assign.name, vty, stmt->pos, stmt->id);
          if (cap != HIR_NO_LOCAL) dst = hb_place_local(b, cap, vty);
        }
        if (dst == HIR_NO_PLACE) dst = hb_place_local(b, hb_ensure_local(b, ref->local, stmt->u.assign.name, vty, stmt->pos, stmt->id, HIR_LF_VAR), vty);
      } else if (ref != NULL && ref->kind == MS_REF_PARAM) {
        if (ref->local < b->fn->nparams && ref->local < b->fn->locals.len && (!b->fn->is_lambda || b->fn->locals.ptr[ref->local].name == stmt->u.assign.name)) dst = hb_place_local(b, ref->local, vty);
        else { const HirLocal cap = hb_capture(b, MS_REF_PARAM, ref->local, stmt->u.assign.name, vty, stmt->pos, stmt->id); if (cap != HIR_NO_LOCAL) dst = hb_place_local(b, cap, vty); }
      }
    }
    const HirPlaceId rhs = hb_place_of_expr(b, stmt->u.assign.value);
    if (dst != HIR_NO_PLACE && rhs != HIR_NO_PLACE) {
      hb_assign(b, dst, (HirRvalue){.kind = HRV_USE, .ty = vty, .a = hb_op(rhs, stmt->u.assign.value->id)},
                stmt->pos, stmt->id);
    }
    hb_kill_temps_since(b, t0, stmt->pos, stmt->id);
    return;
  }
  case MS_S_CALL: {
    const uint32_t t0 = (uint32_t)b->live_temps.len;
    const HirPlaceId p = hb_expr(b, stmt->u.expr);
    if (stmt == b->bench_sink && p != HIR_NO_PLACE) {
      const MsTy ety = ms_facts_type(b->facts, stmt->u.expr->id);
      if (ety != MS_TY_NONE && !ms_ty_is(&b->prog->types, ety, MS_BUILTIN_Void)) {
        (void)hb_assign_temp(b, (HirRvalue){.kind = HRV_BENCH_SINK, .ty = ety, .a = hb_op(p, stmt->u.expr->id)}, MS_TY_NONE, stmt->pos, stmt->id);
      }
    }
    hb_kill_temps_since(b, t0, stmt->pos, stmt->id);
    return;
  }
  case MS_S_RETURN: {
    const uint32_t t0 = (uint32_t)b->live_temps.len;
    HirPlaceId val = stmt->u.expr != NULL ? hb_place_of_expr(b, stmt->u.expr) : HIR_NO_PLACE;
    const MsNode vnode = stmt->u.expr != NULL ? stmt->u.expr->id : stmt->id;
    if (val != HIR_NO_PLACE &&
        ((b->fn->locals.ptr[b->fn->places.ptr[val].root].flags & HIR_LF_TEMP) == 0 || b->fn->places.ptr[val].proj_len > 0)) {
      const MsTy vty = ms_facts_type(b->facts, vnode);
      val = hb_assign_temp(b, (HirRvalue){.kind = HRV_USE, .ty = vty, .a = hb_op(val, 0)}, vty, stmt->pos, 0);
    }
    hb_emit_temps_dead(b, 0, val != HIR_NO_PLACE ? b->fn->places.ptr[val].root : HIR_NO_LOCAL, stmt->pos, stmt->id);
    b->live_temps.len = t0;
    hb_emit_dead_down_to(b, 0, stmt->pos, stmt->id);
    hb_term(b, (HirTerm){.kind = HT_RETURN, .ast = stmt->id, .pos = stmt->pos, .value = hb_op(val, vnode)});
    return;
  }
  case MS_S_BREAK:
  case MS_S_CONTINUE: {
    if (b->loops.len == 0) return;
    const HirLoop loop = b->loops.ptr[b->loops.len - 1];
    hb_emit_temps_dead(b, loop.temp_depth, HIR_NO_LOCAL, stmt->pos, stmt->id);
    hb_emit_dead_down_to(b, loop.scope_depth, stmt->pos, stmt->id);
    hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = stmt->id, .pos = stmt->pos,
                         .target = stmt->kind == MS_S_BREAK ? loop.break_bb : loop.continue_bb});
    return;
  }
  case MS_S_IF: {
    const MsExpr *cond_e = stmt->u.branch.cond;
    const MsPattern *pat = stmt->u.branch.binding;
    if (pat != NULL) hb_scope_push(b);
    const uint32_t t0 = (uint32_t)b->live_temps.len;
    const bool is_probe = cond_e->kind == MS_E_PROBE;
    const bool is_place_if =
        pat != NULL && pat->kind == MS_P_NAME &&
        (is_probe || (stmt->u.branch.is_mutable && hir_if_var_is_place_call(b->prog, b->facts, cond_e)));
    const HirPlaceId cond_val = hb_expr(b, cond_e);
    HirPlaceId cond = cond_val;
    if (is_place_if && cond_val < b->fn->places.len) {
      const MsTy pty = ms_facts_type(b->facts, pat->id);
      const HirLocal root = b->fn->places.ptr[cond_val].root;
      b->fn->locals.ptr[root].flags |= HIR_LF_ALIAS | HIR_LF_BY_REF;
      b->fn->locals.ptr[root].ty = pty;
      b->fn->places.ptr[cond_val].ty = pty;
      cond = hb_assign_flag(b, (HirRvalue){.kind = HRV_TAG, .flag = true, .ty = MS_TY_NONE, .a = hb_op(cond_val, cond_e->id)},
                            stmt->pos, 0);
    } else if (pat != NULL) {
      cond = hb_assign_flag(b, (HirRvalue){.kind = HRV_TAG, .ty = MS_TY_NONE, .a = hb_op(cond_val, cond_e->id)}, stmt->pos, 0);
    } else {
      const HirLocal keep = cond < b->fn->places.len ? b->fn->places.ptr[cond].root : HIR_NO_LOCAL;
      hb_kill_temps_except(b, t0, keep, stmt->pos, stmt->id);
    }
    if (pat != NULL) hb_promote_temps(b, t0, false);
    const HirBlock then_bb = hb_new_block(b);
    const HirBlock else_bb = stmt->u.branch.else_body.len > 0 ? hb_new_block(b) : HIR_NO_BLOCK;
    const HirBlock join_bb = hb_new_block(b);
    hb_term(b, (HirTerm){.kind = HT_BRANCH, .ast = stmt->id, .pos = stmt->pos, .target = then_bb,
                         .alt = else_bb != HIR_NO_BLOCK ? else_bb : join_bb,
                         .value = hb_op(cond, pat != NULL ? 0 : cond_e->id)});
    hb_switch(b, then_bb);
    hb_scope_push(b);
    if (is_place_if) {
      const MsRef *pat_ref = ms_facts_ref(b->facts, pat->id);
      const MsTy pty = ms_facts_type(b->facts, pat->id);
      if (pat_ref != NULL && pat_ref->kind == MS_REF_LOCAL) {
        const uint16_t fl = (uint16_t)(HIR_LF_ALIAS | HIR_LF_BY_REF | (stmt->u.branch.is_mutable ? HIR_LF_VAR : 0));
        const HirLocal loc = hb_ensure_local(b, pat_ref->local, pat->u.name, pty, pat->pos, pat->id, fl);
        hb_assign(b, hb_place_local(b, loc, pty),
                  (HirRvalue){.kind = HRV_USE, .flag = true, .ty = pty, .a = hb_op(cond_val, 0)}, stmt->pos, stmt->id);
      }
    } else if (pat != NULL) {
      const MsTy cty = ms_facts_type(b->facts, cond_e->id);
      const HirPlaceId unwrapped = hir_unwrap_place(b->prog, b->fn, cond_val, cty, ms_facts_type(b->facts, pat->id));
      hb_bind_pattern(b, pat, unwrapped, stmt->u.branch.is_mutable, 0);
    }
    hb_stmts(b, stmt->u.branch.body);
    hb_scope_pop(b, stmt->pos, stmt->id);
    if (!b->terminated) hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = stmt->id, .pos = stmt->pos, .target = join_bb});
    if (else_bb != HIR_NO_BLOCK) {
      hb_switch(b, else_bb);
      hb_scope_push(b);
      hb_stmts(b, stmt->u.branch.else_body);
      hb_scope_pop(b, stmt->pos, stmt->id);
      if (!b->terminated) hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = stmt->id, .pos = stmt->pos, .target = join_bb});
    }
    hb_switch(b, join_bb);
    if (pat != NULL) hb_scope_pop(b, stmt->pos, stmt->id);
    return;
  }
  case MS_S_WHILE: {
    const HirBlock head_bb = hb_new_block(b), body_bb = hb_new_block(b), exit_bb = hb_new_block(b);
    hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = stmt->id, .pos = stmt->pos, .target = head_bb});
    hb_switch(b, head_bb);
    const uint32_t t0 = (uint32_t)b->live_temps.len;
    const HirPlaceId cond = hb_expr(b, stmt->u.loop.cond);
    const HirLocal keep = cond < b->fn->places.len ? b->fn->places.ptr[cond].root : HIR_NO_LOCAL;
    hb_kill_temps_except(b, t0, keep, stmt->pos, stmt->id);
    hb_term(b, (HirTerm){.kind = HT_BRANCH, .ast = stmt->id, .pos = stmt->pos,
                         .target = body_bb, .alt = exit_bb, .value = hb_op(cond, stmt->u.loop.cond->id)});
    hb_switch(b, body_bb);
    const uint32_t depth = (uint32_t)b->scopes.len;
    hir_loop_list_push(&b->loops, (HirLoop){.break_bb = exit_bb, .continue_bb = head_bb, .scope_depth = depth, .temp_depth = (uint32_t)b->live_temps.len});
    hb_scope_push(b);
    hb_stmts(b, stmt->u.loop.body);
    hb_scope_pop(b, stmt->pos, stmt->id);
    b->loops.len--;
    if (!b->terminated) hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = stmt->id, .pos = stmt->pos, .target = head_bb});
    hb_switch(b, exit_bb);
    return;
  }
  case MS_S_FOR: {
    const MsExpr *iter_expr = stmt->u.each.iter, *str_text = NULL, *str_sep = NULL;
    const MsTy ety = ms_facts_type(b->facts, stmt->id);
    bool is_range = false, is_seq = false;
    hir_for_iter_classify(b->prog, b->facts, iter_expr, ety, &is_range, &is_seq);
    const uint8_t str_iter =
        is_seq ? hir_str_iter_match(b->prog, b->facts, b->hir, b->fn, iter_expr, stmt->u.each.body, ety, &str_text, &str_sep) : 0;
    if (str_iter != 0) is_seq = false;
    const uint32_t t0 = (uint32_t)b->live_temps.len;
    hb_scope_push(b);
    if (is_range || is_seq) {
      HirPlaceId iter_p = HIR_NO_PLACE, idx_p = HIR_NO_PLACE, end_p = HIR_NO_PLACE;
      MsTy cty = MS_TY_NONE;
      if (is_range) {
        cty = ety;
        const MsExpr *lo_expr = iter_expr->u.call.args.ptr[0].value;
        const MsExpr *hi_expr = iter_expr->u.call.args.ptr[1].value;
        const HirPlaceId start = hb_expr(b, lo_expr);
        const HirPlaceId end_raw = hb_expr(b, hi_expr);
        idx_p = hb_assign_temp(b, (HirRvalue){.kind = HRV_USE, .ty = cty, .a = hb_op(start, lo_expr->id)}, cty, stmt->pos, 0);
        end_p = hb_assign_temp(b, (HirRvalue){.kind = HRV_USE, .ty = cty, .a = hb_op(end_raw, hi_expr->id)}, cty, stmt->pos, 0);
        hb_promote_temps(b, t0, false);
      } else {
        iter_p = hb_place_of_expr(b, iter_expr);
        hb_promote_temps(b, t0, true);
        end_p = hb_assign_int(b, (HirRvalue){.kind = HRV_LEN, .ty = MS_TY_NONE, .a = hb_op(iter_p, iter_expr->id)}, stmt->pos, 0);
        idx_p = hb_assign_int(b, (HirRvalue){.kind = HRV_CONST_INT, .ty = MS_TY_NONE, .ref_id = 0}, stmt->pos, 0);
      }
      const HirBlock head_bb = hb_new_block(b), body_bb = hb_new_block(b), step_bb = hb_new_block(b), exit_bb = hb_new_block(b);
      hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = stmt->id, .pos = stmt->pos, .target = head_bb});
      hb_switch(b, head_bb);
      const HirPlaceId cond = hb_assign_flag(b, (HirRvalue){.kind = HRV_BINARY, .op = MS_B_LT, .ty = MS_TY_NONE, .a = hb_op(idx_p, 0), .b = hb_op(end_p, 0)}, stmt->pos, 0);
      hb_term(b, (HirTerm){.kind = HT_BRANCH, .ast = stmt->id, .pos = stmt->pos, .target = body_bb, .alt = exit_bb, .value = hb_op(cond, 0)});
      hb_switch(b, body_bb);
      const uint32_t depth = (uint32_t)b->scopes.len;
      hir_loop_list_push(&b->loops, (HirLoop){.break_bb = exit_bb, .continue_bb = step_bb, .scope_depth = depth, .temp_depth = (uint32_t)b->live_temps.len});
      hb_scope_push(b);
      const MsRef *ref = ms_facts_ref(b->facts, stmt->id);
      if (ref != NULL && ref->kind == MS_REF_LOCAL) {
        const bool by_ref = is_seq && !hir_ty_is_scalar_copy(b->prog, ety) && !ms_ty_is(&b->prog->types, ety, MS_BUILTIN_Ref);
        const HirLocal loc = hb_ensure_local(b, ref->local, stmt->u.each.name, ety, stmt->u.each.name_pos, stmt->id, by_ref ? (HIR_LF_ALIAS | HIR_LF_BY_REF) : 0);
        const HirPlaceId elem = is_range ? idx_p : hb_place_extend(b, iter_p, (HirProj){.kind = HP_INDEX, .idx = b->fn->places.ptr[idx_p].root}, ety);
        hb_assign(b, hb_place_local(b, loc, ety), (HirRvalue){.kind = by_ref ? HRV_ADDR_OF : HRV_USE, .flag = false, .ty = ety, .a = hb_op(elem, 0)}, stmt->u.each.name_pos, 0);
      }
      hb_stmts(b, stmt->u.each.body);
      hb_scope_pop(b, stmt->pos, stmt->id);
      b->loops.len--;
      if (!b->terminated) hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = stmt->id, .pos = stmt->pos, .target = step_bb});
      hb_switch(b, step_bb);
      const HirPlaceId one = is_range ? hb_assign_temp(b, (HirRvalue){.kind = HRV_CONST_INT, .ty = cty, .ref_id = 1}, cty, stmt->pos, 0) : hb_assign_int(b, (HirRvalue){.kind = HRV_CONST_INT, .ty = MS_TY_NONE, .ref_id = 1}, stmt->pos, 0);
      const HirPlaceId next = is_range ? hb_assign_temp(b, (HirRvalue){.kind = HRV_BINARY, .op = MS_B_ADD, .ty = cty, .a = hb_op(idx_p, 0), .b = hb_op(one, 0)}, cty, stmt->pos, 0) : hb_assign_int(b, (HirRvalue){.kind = HRV_BINARY, .op = MS_B_ADD, .ty = MS_TY_NONE, .a = hb_op(idx_p, 0), .b = hb_op(one, 0)}, stmt->pos, 0);
      hb_assign(b, idx_p, (HirRvalue){.kind = HRV_USE, .ty = cty, .a = hb_op(next, 0)}, stmt->pos, 0);
      b->live_temps.len = t0;
      hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = stmt->id, .pos = stmt->pos, .target = head_bb});
      hb_switch(b, exit_bb);
      hb_scope_pop(b, stmt->pos, stmt->id);
      return;
    }
    const HirPlaceId iter = hb_place_of_expr(b, str_iter != 0 ? str_text : iter_expr);
    const HirPlaceId sep_p = str_iter == 1 ? hb_place_of_expr(b, str_sep) : HIR_NO_PLACE;
    hb_promote_temps(b, t0, true);
    const bool move_res_iter = str_iter == 0 && ms_facts_use(b->facts, iter_expr->id) == MS_USE_MOVE && ms_check_holds_resource((MsCheckProgram *)(uintptr_t)b->prog, ety);
    HirOperand iop = hb_op(iter, str_iter != 0 ? str_text->id : iter_expr->id);
    if (move_res_iter) iop.mode = HIR_MOVE;
    MsTy cur_ty = MS_TY_NONE, stream_res = MS_TY_NONE;
    if (str_iter == 0) hir_for_iter_types(b->prog, b->facts, iter_expr, &cur_ty, &stream_res);
    const HirOperand sop = sep_p != HIR_NO_PLACE ? hb_op(sep_p, str_sep->id) : (HirOperand){.place = HIR_NO_PLACE};
    const HirPlaceId cur = hb_assign_temp(b, (HirRvalue){.kind = HRV_ITER_INIT, .op = str_iter, .ty = ety, .a = iop, .b = sop, .expr = iter_expr}, cur_ty, stmt->pos, stmt->id);
    const HirLocal cur_loc = b->fn->places.ptr[cur].root;
    b->fn->locals.ptr[cur_loc].flags = (uint16_t)((b->fn->locals.ptr[cur_loc].flags & ~HIR_LF_TEMP) | HIR_LF_VAR);
    hir_local_id_list_push(&b->scope_locals, cur_loc);
    b->live_temps.len = t0;
    const HirBlock head_bb = hb_new_block(b), body_bb = hb_new_block(b), exit_bb = hb_new_block(b);
    hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = stmt->id, .pos = stmt->pos, .target = head_bb});
    hb_switch(b, head_bb);
    HirPlaceId next_val = hb_assign_temp(b, (HirRvalue){.kind = HRV_ITER_NEXT, .op = str_iter, .flag = stream_res != MS_TY_NONE, .ty = ety, .a = hb_op(cur, iter_expr->id), .expr = iter_expr}, stream_res != MS_TY_NONE ? stream_res : ety, stmt->pos, stmt->id);
    const HirLocal next_loc = b->fn->places.ptr[next_val].root;
    b->fn->locals.ptr[next_loc].flags &= (uint16_t)~HIR_LF_TEMP;
    b->live_temps.len = t0;
    if (stream_res != MS_TY_NONE) next_val = hb_try_branch(b, next_val, stream_res, ms_ty_unwrap_result(&b->prog->types, stream_res), 0, stmt->pos, stmt->id);
    const HirPlaceId has_next = hb_assign_flag(b, (HirRvalue){.kind = HRV_TAG, .ty = MS_TY_NONE, .a = hb_op(next_val, 0)}, stmt->pos, 0);
    hb_term(b, (HirTerm){.kind = HT_BRANCH, .ast = stmt->id, .pos = stmt->pos, .target = body_bb, .alt = exit_bb, .value = hb_op(has_next, 0)});
    hb_switch(b, body_bb);
    hir_loop_list_push(&b->loops, (HirLoop){.break_bb = exit_bb, .continue_bb = head_bb, .scope_depth = (uint32_t)b->scopes.len, .temp_depth = (uint32_t)b->live_temps.len});
    hb_scope_push(b);
    hir_local_id_list_push(&b->scope_locals, next_loc);
    const MsRef *ref = ms_facts_ref(b->facts, stmt->id);
    if (ref != NULL && ref->kind == MS_REF_LOCAL) {
      const MsTy st = ms_facts_type(b->facts, iter_expr->id);
      const bool owned_res = move_res_iter || (st != MS_TY_NONE && !is_seq && ms_ty_kind(&b->prog->types, st) == MS_TY_TYPE && !ms_ty_is(&b->prog->types, st, MS_BUILTIN_Map) && !ms_ty_is(&b->prog->types, st, MS_BUILTIN_Set) && ms_check_holds_resource((MsCheckProgram *)(uintptr_t)b->prog, ety));
      const bool by_ref = !hir_ty_is_scalar_copy(b->prog, ety) && !ms_ty_is(&b->prog->types, ety, MS_BUILTIN_Ref) && !owned_res;
      const HirLocal loc = hb_ensure_local(b, ref->local, stmt->u.each.name, ety, stmt->u.each.name_pos, stmt->id, by_ref ? (HIR_LF_ALIAS | HIR_LF_BY_REF) : 0);
      hb_assign(b, hb_place_local(b, loc, ety), (HirRvalue){.kind = HRV_USE, .flag = by_ref, .ty = ety, .a = (HirOperand){.place = next_val, .mode = by_ref ? HIR_BORROW : HIR_MOVE, .ast = 0}}, stmt->u.each.name_pos, 0);
    }
    hb_stmts(b, stmt->u.each.body);
    hb_scope_pop(b, stmt->pos, stmt->id);
    b->loops.len--;
    if (!b->terminated) hb_term(b, (HirTerm){.kind = HT_GOTO, .ast = stmt->id, .pos = stmt->pos, .target = head_bb});
    hb_switch(b, exit_bb);
    hb_scope_pop(b, stmt->pos, stmt->id);
    return;
  }
  }
}

static void hb_stmts(HirBuilder *b, MsStmts stmts) {
  const MsPos prev = b->stmt_pos;
  for (uint32_t i = 0; i < stmts.len && !b->terminated; i++) {
    b->stmt_pos = stmts.ptr[i]->pos;
    hb_stmt_node(b, stmts.ptr[i]);
  }
  b->stmt_pos = prev;
}

static uint32_t hb_build_func(HirProgram *hir, const MsCheckProgram *prog, uint32_t module, MsNode node, MsName name,
                              MsParams params, MsTy ret, MsStmts body, uint8_t method_kind, MsTy fixture_ty,
                              uint8_t test_kind, bool is_lambda, HirBuilder *parent, MsPos pos) {
  const uint32_t id = (uint32_t)hir->funcs.len;
  hir_func_list_push(&hir->funcs, (HirFunc){
      .id = id, .module = module, .node = node, .name = name, .ret = ret,
      .parent_func = parent != NULL ? parent->fn->id : HIR_NO_FUNC,
      .is_method = method_kind != 0, .is_test = test_kind != 0, .is_lambda = is_lambda});
  /* Nested lambdas may grow hir->funcs, so build into a local HirFunc copy and store back at the end. */
  HirFunc fn = hir->funcs.ptr[id];
  HirBuilder b = {.hir = hir, .prog = prog, .facts = &prog->modules.ptr[module].facts, .module = module, .fn = &fn,
                  .parent = parent, .bench_sink = test_kind == 2 && body.len > 0 ? body.ptr[body.len - 1] : NULL};
  hb_switch(&b, hb_new_block(&b));
  hir_build_init_params(&fn, prog, module, node, params, method_kind, fixture_ty, test_kind, is_lambda, pos);
  hb_scope_push(&b);
  for (uint32_t i = 0; i < fn.nparams; i++)
    if ((fn.locals.ptr[i].flags & HIR_LF_MOVE) != 0) hir_local_id_list_push(&b.scope_locals, i);
  for (uint32_t i = 0; is_lambda && i < params.len; i++) {
    const MsParam *p = params.ptr[i];
    if (p->def == NULL || b.terminated) continue;
    const MsTy pty = fn.locals.ptr[i].ty;
    const HirBlock def_bb = hb_new_block(&b), cont_bb = hb_new_block(&b);
    hb_term(&b, (HirTerm){.kind = HT_BRANCH, .ast = p->id, .pos = p->pos, .expr = p->def,
                          .value = hb_op(hb_place_local(&b, i, pty), p->id), .target = cont_bb, .alt = def_bb});
    hb_switch(&b, def_bb);
    const uint32_t dt0 = (uint32_t)b.live_temps.len;
    const HirPlaceId dv = hb_expr(&b, p->def);
    if (!b.terminated && dv != HIR_NO_PLACE)
      hb_assign(&b, hb_place_local(&b, i, pty), (HirRvalue){.kind = HRV_USE, .ty = pty, .a = hb_op(dv, p->def->id)}, p->pos, p->id);
    hb_kill_temps_since(&b, dt0, p->pos, p->id);
    if (!b.terminated) hb_term(&b, (HirTerm){.kind = HT_GOTO, .ast = p->id, .pos = p->pos, .target = cont_bb});
    hb_switch(&b, cont_bb);
  }
  hb_stmts(&b, body);
  hb_scope_pop(&b, pos, node);
  if (!b.terminated) hb_term(&b, (HirTerm){.kind = HT_RETURN, .ast = node, .pos = pos, .value = hb_op(HIR_NO_PLACE, node)});
  ms_free(b.local_map); hir_local_id_list_free(&b.scope_locals); hir_local_id_list_free(&b.live_temps);
  hir_scope_list_free(&b.scopes); hir_loop_list_free(&b.loops);
  return hir->funcs.ptr[id] = fn, id;
}

uint32_t hir_build_top_func(HirProgram *hir, const MsCheckProgram *prog, uint32_t module, MsNode node, MsName name,
                            MsParams params, MsTy ret, MsStmts body, uint8_t method_kind, MsTy fixture_ty,
                            uint8_t test_kind, MsPos pos) {
  return hb_build_func(hir, prog, module, node, name, params, ret, body, method_kind, fixture_ty, test_kind, false, NULL, pos);
}
