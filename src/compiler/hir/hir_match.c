/* compiler/hir/hir_match.c: lowers checked match expressions (including or-patterns and literal ranges) to HIR. */
#include "compiler/hir/hir_internal.h"

static bool arm_pat_has_named_bindings(const MsCheckProgram *prog, const MsFacts *facts, const MsArmPat *pat, const MsRef *pat_ref) {
  const bool bare_case = pat->bare && pat_ref != NULL && pat_ref->kind == MS_REF_CASE &&
                         !ms_ty_is(&prog->types, pat_ref->owner, MS_BUILTIN_Nullable);
  if (bare_case) return false;
  for (uint32_t k = 0; k < pat->bindings.len; k++) {
    const MsRef *ab_ref = ms_facts_ref(facts, pat->bindings.ptr[k].id);
    if (ab_ref != NULL && ab_ref->kind == MS_REF_TYPE) continue;
    const MsName name = pat->bindings.ptr[k].name;
    if (name != 0 && !ms_span_is_text(ms_names_span(prog->names, name), "_")) return true;
  }
  return false;
}

static bool pat_is_opt_some(const MsCheckProgram *prog, const MsArmPat *pat) {
  if (pat->bare) return true;
  if (pat->path == NULL) return false;
  if (pat->path->kind == MS_E_NAME) return ms_span_is_text(ms_names_span(prog->names, pat->path->u.sym), "some");
  if (pat->path->kind == MS_E_MEMBER) return ms_span_is_text(ms_names_span(prog->names, pat->path->u.member.name), "some");
  return false;
}

static void emit_pat_bindings(HirBuilder *b, HirPlaceId scrut, const MsArmPat *pat, bool emit_live_again) {
  const MsRef *pat_ref = ms_facts_ref(b->facts, pat->id);
  const bool opt_some = pat_is_opt_some(b->prog, pat);
  const HirPlaceId base =
      scrut != HIR_NO_PLACE && pat_ref != NULL && pat_ref->kind == MS_REF_CASE
          ? hir_place_extend(b->fn, scrut, (HirProj){.kind = HP_CASE, .idx = pat_ref->index}, MS_TY_NONE)
          : (scrut != HIR_NO_PLACE && opt_some
                 ? hir_place_extend(b->fn, scrut, (HirProj){.kind = HP_CASE, .idx = 1}, MS_TY_NONE)
                 : scrut);
  const bool bare_case = pat->bare && pat_ref != NULL && pat_ref->kind == MS_REF_CASE &&
                         !ms_ty_is(&b->prog->types, pat_ref->owner, MS_BUILTIN_Nullable);
  const bool iface_arm = pat_ref != NULL && pat_ref->kind == MS_REF_TYPE;
  for (uint32_t k = 0; k < (bare_case ? 0u : pat->bindings.len); k++) {
    const MsArmBinding ab = pat->bindings.ptr[k];
    if (ab.name == 0 || ms_span_is_text(ms_names_span(b->prog->names, ab.name), "_")) continue;
    const MsRef *ab_ref = ms_facts_ref(b->facts, ab.id);
    if (ab_ref != NULL && ab_ref->kind == MS_REF_TYPE) continue;
    const MsTy bty = ms_facts_type(b->facts, ab.id);
    const uint32_t cloc = ab_ref != NULL && ab_ref->kind == MS_REF_LOCAL
                              ? ab_ref->local
                              : (pat_ref != NULL ? pat_ref->local + k : UINT32_MAX);
    if (cloc == UINT32_MAX) continue;
    const bool already = cloc < b->local_map_cap && b->local_map[cloc] != HIR_NO_LOCAL;
    const HirLocal loc = hir_b_ensure_local(b, cloc, ab.name, bty, ab.pos, ab.id, iface_arm ? HIR_LF_ALIAS : 0);
    if (already && emit_live_again) {
      hir_b_stmt(b, (HirStmt){.kind = HS_STORAGE_LIVE, .ast = ab.id, .pos = ab.pos, .local = loc});
    }
    if (iface_arm && scrut != HIR_NO_PLACE) {
      HirOperand sop = {.place = scrut, .mode = HIR_BORROW, .ast = pat->id};
      hir_b_assign(b, hir_b_place_local(b, loc, bty),
                   (HirRvalue){.kind = HRV_USE, .ty = bty, .a = sop, .flag = true}, ab.pos, ab.id);
      continue;
    }
    const HirPlaceId field = base != HIR_NO_PLACE
                                 ? hir_place_extend(b->fn, base, (HirProj){.kind = HP_FIELD, .idx = k}, bty)
                                 : HIR_NO_PLACE;
    if (field != HIR_NO_PLACE) {
      hir_b_assign(b, hir_b_place_local(b, loc, bty),
                   (HirRvalue){.kind = HRV_USE, .ty = bty, .a = {.place = field, .mode = HIR_COPY, .ast = ab.id}},
                   ab.pos, ab.id);
    }
  }
}

HirPlaceId hir_build_match(HirBuilder *b, const MsExpr *expr, MsTy ty) {
  HirPlaceId scrut = hir_b_place_of_expr(b, expr->u.match.scrutinee);
  const MsConversion *narrow = ms_facts_conversion_of(b->facts, expr->u.match.scrutinee->id, MS_CONV_NARROW);
  if (narrow != NULL && scrut != HIR_NO_PLACE) {
    scrut = hir_b_assign_temp(b,
                              (HirRvalue){.kind = HRV_USE, .ty = narrow->to,
                                          .a = {.place = scrut, .mode = HIR_COPY, .ast = expr->u.match.scrutinee->id}},
                              narrow->to, expr->u.match.scrutinee->pos, expr->u.match.scrutinee->id);
  }
  const HirPlaceId res = hir_b_place_local(b, hir_b_temp(b, ty, expr->pos, expr->id), ty);
  const uint32_t narms = expr->u.match.arms.len, arm_t0 = (uint32_t)b->live_temps.len;
  const HirBlock join_bb = hir_b_new_block(b);

  bool *split_alts = narms > 0 ? MS_ARENA_NEW_ARRAY(&b->hir->arena, bool, narms) : NULL;
  uint32_t *arm_first = narms > 0 ? MS_ARENA_NEW_ARRAY(&b->hir->arena, uint32_t, narms) : NULL;
  uint32_t total_sw = 0;
  for (uint32_t i = 0; i < narms; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    const uint32_t npats = ms_arm_pat_count(arm);
    const MsArmPat p0 = ms_arm_pat_at(arm, 0);
    split_alts[i] = npats > 1 && arm_pat_has_named_bindings(b->prog, b->facts, &p0, ms_facts_ref(b->facts, p0.id));
    arm_first[i] = total_sw;
    total_sw += split_alts[i] ? npats : 1u;
  }

  HirSwitchArm *sw_arms = total_sw > 0 ? MS_ARENA_NEW_ARRAY(&b->hir->arena, HirSwitchArm, total_sw) : NULL;
  uint32_t sw_i = 0;
  for (uint32_t i = 0; i < narms; i++) {
    if (split_alts[i]) {
      const uint32_t npats = ms_arm_pat_count(expr->u.match.arms.ptr[i]);
      for (uint32_t p = 0; p < npats; p++) {
        sw_arms[sw_i++] = (HirSwitchArm){.arm_index = i, .alt_index = p, .target = hir_b_new_block(b)};
      }
    } else {
      sw_arms[sw_i++] = (HirSwitchArm){.arm_index = i, .alt_index = UINT32_MAX, .target = hir_b_new_block(b)};
    }
  }
  const HirBlock def_bb = total_sw > 0 ? sw_arms[total_sw - 1].target : join_bb;
  hir_b_term(b, (HirTerm){.kind = HT_SWITCH, .ast = expr->id, .pos = expr->pos, .expr = expr,
                          .target = def_bb,
                          .value = {.place = scrut, .mode = HIR_COPY, .ast = narrow != NULL ? 0 : expr->u.match.scrutinee->id},
                          .arms = sw_arms, .narms = total_sw});

  for (uint32_t i = 0; i < narms; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    if (split_alts[i]) {
      const uint32_t npats = ms_arm_pat_count(arm);
      const HirBlock body_bb = hir_b_new_block(b);
      hir_b_scope_push(b);
      for (uint32_t p = 0; p < npats; p++) {
        const MsArmPat pat = ms_arm_pat_at(arm, p);
        hir_b_switch(b, sw_arms[arm_first[i] + p].target);
        emit_pat_bindings(b, scrut, &pat, p > 0);
        if (!b->terminated) hir_b_term(b, (HirTerm){.kind = HT_GOTO, .ast = pat.id, .pos = pat.pos, .target = body_bb});
      }
      hir_b_switch(b, body_bb);
    } else {
      const MsArmPat p0 = ms_arm_pat_at(arm, 0);
      hir_b_switch(b, sw_arms[arm_first[i]].target);
      hir_b_scope_push(b);
      emit_pat_bindings(b, scrut, &p0, false);
    }
    hir_b_stmts(b, arm->body);
    if (!b->terminated && arm->value != NULL) {
      const HirPlaceId v = hir_b_expr(b, arm->value);
      if (!b->terminated && v != HIR_NO_PLACE) {
        hir_b_assign(b, res, (HirRvalue){.kind = HRV_USE, .ty = ty, .a = {.place = v, .mode = HIR_COPY, .ast = arm->value->id}}, arm->pos, arm->id);
      }
      hir_b_kill_temps_since(b, arm_t0, arm->pos, arm->id);
    }
    hir_b_scope_pop(b, arm->pos, arm->id);
    b->live_temps.len = arm_t0;
    if (!b->terminated) hir_b_term(b, (HirTerm){.kind = HT_GOTO, .ast = arm->id, .pos = arm->pos, .target = join_bb});
  }
  hir_b_switch(b, join_bb);
  return res;
}
