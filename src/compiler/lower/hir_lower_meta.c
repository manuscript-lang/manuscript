/* compiler/lower/hir_lower_meta.c: compile-time specialization, loop unrolling, and primitives for @std/meta.ms. */
#include "compiler/lower/hir_lower_internal.h"

/* ---- constant MIR evaluation for compile-time HT_BRANCH folding ---- */

static const MirInst *hl_def_inst(const MirFunc *f, MirValue v) {
  if (v == MIR_NONE) return NULL;
  for (size_t bi = 0; bi < f->blocks.len; bi++) {
    const MirInstList *il = &f->blocks.ptr[bi].insts;
    for (size_t ii = 0; ii < il->len; ii++) if (il->ptr[ii].res == v) return &il->ptr[ii];
  }
  return NULL;
}

static MirValue hl_single_store(const MirFunc *f, MirValue slot) {
  const MirInst *def = hl_def_inst(f, slot);
  if (def == NULL || def->op != MOP_Slot) return MIR_NONE;
  MirValue stored = MIR_NONE;
  for (size_t bi = 0; bi < f->blocks.len; bi++) {
    const MirInstList *il = &f->blocks.ptr[bi].insts;
    for (size_t ii = 0; ii < il->len; ii++) {
      const MirInst *in = &il->ptr[ii];
      for (uint32_t a = 0; a < in->nargs; a++) {
        if (in->args[a] != slot) continue;
        if (in->op == MOP_Load && a == 0) continue;
        if (in->op == MOP_Store && a == 0 && in->nargs == 2 && stored == MIR_NONE) { stored = in->args[1]; continue; }
        return MIR_NONE;
      }
    }
  }
  return stored;
}

static bool hl_const_int(const MirFunc *f, MirValue v, int64_t *out, size_t d) {
  const MirInst *in = d <= f->values.len ? hl_def_inst(f, v) : NULL;
  if (in == NULL) return false;
  if (in->op == MOP_Const && in->imm.tag == MI_INT) { *out = in->imm.i; return true; }
  if (in->op == MOP_Conv && in->nargs == 1) return hl_const_int(f, in->args[0], out, d + 1);
  if (in->op == MOP_Load && in->nargs == 1) {
    const MirValue sv = hl_single_store(f, in->args[0]);
    return sv != MIR_NONE && hl_const_int(f, sv, out, d + 1);
  }
  return false;
}

static bool hl_const_bool(const MirFunc *f, MirValue v, bool *out, size_t d) {
  const MirInst *in = d <= f->values.len ? hl_def_inst(f, v) : NULL;
  if (in == NULL) return false;
  if (mir_const_bool(in)) { *out = in->imm.a != 0; return true; }
  if (in->op == MOP_Load && in->nargs == 1) {
    const MirValue sv = hl_single_store(f, in->args[0]);
    return sv != MIR_NONE && hl_const_bool(f, sv, out, d + 1);
  }
  if (in->op == MOP_Unary && in->imm.tag == MI_KIND && in->imm.a == MU_NOT && in->nargs == 1) {
    bool sub = false;
    return hl_const_bool(f, in->args[0], &sub, d + 1) && (*out = !sub, true);
  }
  if ((in->op == MOP_And || in->op == MOP_Or) && in->nargs == 2) {
    bool a = false, b = false;
    if (!hl_const_bool(f, in->args[0], &a, d + 1) || !hl_const_bool(f, in->args[1], &b, d + 1)) return false;
    *out = in->op == MOP_And ? (a && b) : (a || b);
    return true;
  }
  if (in->op == MOP_Cmp && in->imm.tag == MI_CC && in->nargs == 2) {
    int64_t a = 0, b = 0;
    if (!hl_const_int(f, in->args[0], &a, d + 1) || !hl_const_int(f, in->args[1], &b, d + 1)) return false;
    const uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    switch ((MirCc)in->imm.a) {
    case MCC_EQ: *out = a == b; return true; case MCC_NE: *out = a != b; return true;
    case MCC_LT: *out = a < b; return true;  case MCC_LE: *out = a <= b; return true;
    case MCC_GT: *out = a > b; return true;  case MCC_GE: *out = a >= b; return true;
    case MCC_ULT: *out = ua < ub; return true; case MCC_ULE: *out = ua <= ub; return true;
    case MCC_UGT: *out = ua > ub; return true; case MCC_UGE: *out = ua >= ub; return true;
    }
  }
  return false;
}

bool hl_eval_const_bool(const HirLowerCtx *hl, MirValue v, bool *out) { return hl_const_bool(mir_b_func(hl->b), v, out, 0); }

/* ---- meta context & lazy local materialization ---- */

static const LowerSubst *hl_extend_subst(HirLowerCtx *hl, const MsTy *vars, const MsTy *args, size_t nadd) {
  if (nadd == 0) return hl->subst;
  const size_t old_n = hl->subst != NULL ? hl->subst->count : 0;
  MsTy *nv = MS_ARENA_NEW_ARRAY(hl->scratch, MsTy, old_n + nadd);
  MsTy *na = MS_ARENA_NEW_ARRAY(hl->scratch, MsTy, old_n + nadd);
  if (old_n > 0) {
    __builtin_memcpy(nv, hl->subst->vars, old_n * sizeof *nv);
    __builtin_memcpy(na, hl->subst->args, old_n * sizeof *na);
  }
  for (size_t i = 0; i < nadd; i++) { nv[old_n + i] = vars[i]; na[old_n + i] = args[i]; }
  LowerSubst *ns = MS_ARENA_NEW(hl->scratch, LowerSubst);
  *ns = (LowerSubst){nv, na, old_n + nadd};
  return ns;
}

static const HlMetaField *hl_find_meta_field(const HirLowerCtx *hl, HirPlaceId pid) {
  if (pid < hl->hfn->places.len) {
    const HirLocal root = hl->hfn->places.ptr[pid].root;
    for (uint32_t i = hl->meta_field_len; i > 0; i--)
      if (hl->meta_fields[i - 1].loop_var == root) return &hl->meta_fields[i - 1];
  }
  return hl->meta_field_len > 0 ? &hl->meta_fields[hl->meta_field_len - 1] : NULL;
}

static const HlMetaCase *hl_find_meta_case(const HirLowerCtx *hl, HirPlaceId pid) {
  if (pid < hl->hfn->places.len) {
    const HirLocal root = hl->hfn->places.ptr[pid].root;
    for (uint32_t i = hl->meta_case_len; i > 0; i--)
      if (hl->meta_cases[i - 1].loop_var == root) return &hl->meta_cases[i - 1];
  }
  return hl->meta_case_len > 0 ? &hl->meta_cases[hl->meta_case_len - 1] : NULL;
}

static const HlMetaCase *hl_active_case_for(const HirLowerCtx *hl, MsTy enum_ms) {
  for (uint32_t i = hl->meta_case_len; i > 0; i--)
    if (hl->meta_cases[i - 1].enum_ms == enum_ms) return &hl->meta_cases[i - 1];
  return hl->meta_case_len > 0 ? &hl->meta_cases[hl->meta_case_len - 1] : NULL;
}

static MirTy hl_meta_resolve_local_mty(HirLowerCtx *hl, HirLocal loc) {
  const HirLocalInfo *li = &hl->hfn->locals.ptr[loc];
  if ((li->flags & HIR_LF_SELF) != 0) return hl->receiver_mty;
  if ((li->flags & HIR_LF_FLAG) != 0) return MIR_BOOL;
  if ((li->flags & HIR_LF_INT) != 0) return MIR_INT;
  if (li->ty == MS_TY_NONE) return MIR_VOID;
  const MsTyTable *t = &hl->cx->program->types;
  const MsTy ct = lower_apply_subst(hl->cx, hl->subst, li->ty);
  if (ms_ty_has_variable(t, ct)) return MIR_NONE;
  if (ms_ty_is(t, ct, MS_BUILTIN_CasePartial) && ms_ty_arg_count(t, ct) == 1) {
    const HlMetaCase *mc = hl_active_case_for(hl, ms_ty_args(t, ct)[0]);
    return mc != NULL ? lower_meta_case_partial_type(hl->cx, mc->enum_ms, mc->case_idx) : MIR_NONE;
  }
  const MirTy mty = lower_type(hl->cx, hl->subst, li->ty);
  return mty == MIR_NONE ? MIR_NONE : ((li->flags & HIR_LF_BY_REF) != 0 ? mir_ty_ref(hl->cx->module, mty) : mty);
}

static void hl_meta_alloc_local(HirLowerCtx *hl, HirLocal loc, MirTy mty) {
  hl->local_tys[loc] = mty;
  hl->slots[loc] = MIR_NONE;
  hl->vars[loc] = MIR_NONE;
  if (hl->single_def_ok != NULL) { hl->single_def_ok[loc] = 0; hl->single_def_val[loc] = MIR_NONE; }
  if (mty == MIR_VOID || mty == MIR_NONE) return;
  const HirLocalInfo *li = &hl->hfn->locals.ptr[loc];
  const MsTy ct = li->ty != MS_TY_NONE ? lower_apply_subst(hl->cx, hl->subst, li->ty) : MS_TY_NONE;
  const bool use_slot = (ct != MS_TY_NONE && ms_builtin_is_meta_partial(ms_ty_builtin(&hl->cx->program->types, ct))) ||
                        (li->flags & HIR_LF_VAR) != 0 || (hl->needs_slot != NULL && hl->needs_slot[loc] != 0);
  if (use_slot) {
    hl->slots[loc] = mir_b_slot(hl->b, mty);
    if ((li->flags & HIR_LF_FLAG) != 0) mir_b_store(hl->b, hl->slots[loc], mir_b_bconst(hl->b, false));
  } else {
    hl->vars[loc] = mir_b_declare_var(hl->b, mty, mir_needs_drop(hl->cx->module, mty) ? MM_MOVE : MM_BORROW);
    if ((li->flags & HIR_LF_FLAG) != 0) mir_b_def_var(hl->b, hl->vars[loc], mir_b_bconst(hl->b, false));
  }
}

static void hl_mark_place(const HirFunc *hfn, HirPlaceId pid, uint8_t *out) {
  if (pid < hfn->places.len) out[hfn->places.ptr[pid].root] = 1;
}

static void hl_collect_block_locals(const HirFunc *hfn, HirBlock bi, uint8_t *touched, uint8_t *defined) {
  const HirBlockData *bb = &hfn->blocks.ptr[bi];
  for (size_t si = 0; si < bb->stmts.len; si++) {
    const HirStmt s = bb->stmts.ptr[si];
    if (s.kind == HS_STORAGE_LIVE && s.local < hfn->locals.len) { touched[s.local] = 1; if (defined) defined[s.local] = 1; }
    else if (s.kind == HS_ASSIGN) {
      hl_mark_place(hfn, s.dst, touched);
      if (defined && s.dst < hfn->places.len && hfn->places.ptr[s.dst].proj_len == 0) defined[hfn->places.ptr[s.dst].root] = 1;
      hl_mark_place(hfn, s.rvalue.a.place, touched);
      hl_mark_place(hfn, s.rvalue.b.place, touched);
      for (uint32_t k = 0; k < s.rvalue.nargs; k++) hl_mark_place(hfn, s.rvalue.args[k].place, touched);
    } else if (s.kind == HS_DROP || s.kind == HS_RELEASE_BOX || s.kind == HS_SET_FLAG) {
      hl_mark_place(hfn, s.dst, touched);
      if (s.local < hfn->locals.len) touched[s.local] = 1;
    }
  }
  const HirTerm t = bb->term;
  hl_mark_place(hfn, t.dst, touched);
  if (defined && t.dst < hfn->places.len && hfn->places.ptr[t.dst].proj_len == 0) defined[hfn->places.ptr[t.dst].root] = 1;
  hl_mark_place(hfn, t.value.place, touched);
  for (uint32_t k = 0; k < t.nargs; k++) hl_mark_place(hfn, t.args[k].place, touched);
}

static void hl_meta_materialize(HirLowerCtx *hl, const HirBlock *blocks, uint32_t nblocks, const uint8_t *only) {
  const size_t nloc = hl->hfn->locals.len;
  uint8_t *touched = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
  for (uint32_t i = 0; i < nblocks; i++) hl_collect_block_locals(hl->hfn, blocks[i], touched, NULL);
  for (size_t loc = 0; loc < nloc; loc++) {
    if (!touched[loc] || (only ? !only[loc] : hl->local_tys[loc] != MIR_NONE)) continue;
    const MirTy mty = hl_meta_resolve_local_mty(hl, (HirLocal)loc);
    if (mty != MIR_NONE) hl_meta_alloc_local(hl, (HirLocal)loc, mty);
  }
  for (uint32_t i = 0; i < nblocks; i++) {
    const HirBlockData *bb = &hl->hfn->blocks.ptr[blocks[i]];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && (s.rvalue.kind == HRV_ITER_INIT || s.rvalue.kind == HRV_ITER_NEXT) && s.dst < hl->hfn->places.len) {
        const HirLocal root = hl->hfn->places.ptr[s.dst].root;
        if ((!only || only[root]) && (hl->local_tys[root] == MIR_NONE || hl->local_tys[root] == MIR_VOID || only)) {
          hl_resolve_iter_stmt(hl, s);
        }
      }
    }
  }
}

/* ---- TypeInfo[T] classification & HT_SWITCH specialization ---- */

typedef struct HlTypeInfoClass { const char *name; MsTy args[2]; uint32_t nargs, array_len; } HlTypeInfoClass;

static HlTypeInfoClass hl_classify_type(Lower *cx, MsTy ty) {
  const MsTyTable *t = &cx->program->types;
  ty = ms_ty_unref(t, ty);
  const MsBuiltin b = ms_ty_builtin(t, ty);
  const MsTyKind k = ms_ty_kind(t, ty);
  if (b == MS_BUILTIN_Void) return (HlTypeInfoClass){.name = "Void"};
  if (b == MS_BUILTIN_Bool) return (HlTypeInfoClass){.name = "Bool"};
  if (ms_builtin_is_int(b)) return (HlTypeInfoClass){.name = "Int"};
  if (ms_builtin_is_float(b)) return (HlTypeInfoClass){.name = "Float"};
  if (b == MS_BUILTIN_String) return (HlTypeInfoClass){.name = "String"};
  if (b == MS_BUILTIN_Bytes) return (HlTypeInfoClass){.name = "Bytes"};
  const size_t ac = ms_ty_arg_count(t, ty);
  const MsTy *a = ms_ty_args(t, ty);
  if (b == MS_BUILTIN_Nullable && ac == 1) return (HlTypeInfoClass){"Optional", {a[0]}, 1, 0};
  if (b == MS_BUILTIN_List && ac == 1) return (HlTypeInfoClass){"List", {a[0]}, 1, 0};
  if (b == MS_BUILTIN_Map && ac == 2) return (HlTypeInfoClass){"Map", {a[0], a[1]}, 2, 0};
  if (b == MS_BUILTIN_Set && ac == 1) return (HlTypeInfoClass){"Set", {a[0]}, 1, 0};
  if (b == MS_BUILTIN_Shared && ac == 1) return (HlTypeInfoClass){"Shared", {a[0]}, 1, 0};
  uint32_t alen = 0; MsTy aelem = MS_TY_NONE;
  if (ms_ty_array(t, ty, &alen, &aelem)) return (HlTypeInfoClass){"Array", {aelem}, 1, alen};
  if (k == MS_TY_FUNCTION) return (HlTypeInfoClass){.name = "Function"};
  if (k == MS_TY_CONTRACT) return (HlTypeInfoClass){.name = "Interface"};
  const MsDef *def = ms_check_def_of(cx->program, ty);
  if (k == MS_TY_NATIVE || (def != NULL && ms_check_def_opaque(cx->program, def))) return (HlTypeInfoClass){.name = "Opaque"};
  if (k == MS_TY_TYPE) {
    const MsDecl *d = def != NULL && def->symbol != 0 ? cx->program->symbols.ptr[def->symbol].decl : NULL;
    return (HlTypeInfoClass){.name = (b == MS_BUILTIN_Simd || (d != NULL && d->kind == MS_D_TYPE && d->u.type.is_union)) ? "Opaque" : "Record"};
  }
  return (HlTypeInfoClass){.name = k == MS_TY_ALTERNATIVE ? "Enum" : "Opaque"};
}

bool hl_is_meta_switch(const HirLowerCtx *hl, const HirTerm *t) {
  if (t->expr == NULL || t->expr->kind != MS_E_MATCH || t->expr->u.match.scrutinee == NULL) return false;
  const MsTy scrut = ms_facts_type(hl->facts, t->expr->u.match.scrutinee->id);
  return scrut != MS_TY_NONE && ms_ty_is(&hl->cx->program->types, scrut, MS_BUILTIN_TypeInfo) && ms_ty_arg_count(&hl->cx->program->types, scrut) == 1;
}

bool hl_emit_meta_switch(HirLowerCtx *hl, const HirTerm *t) {
  const MsTyTable *types = &hl->cx->program->types;
  const MsTy raw_scrut = ms_facts_type(hl->facts, t->expr->u.match.scrutinee->id);
  const MsTy target = lower_apply_subst(hl->cx, hl->subst, ms_ty_args(types, raw_scrut)[0]);
  const HlTypeInfoClass cls = hl_classify_type(hl->cx, target);
  HirBlock chosen = t->target;
  MsArmPat pat_copy = {0};
  bool matched = false;
  for (uint32_t i = 0; i < t->narms && !matched; i++) {
    const HirSwitchArm sw = t->arms[i];
    const MsArm *arm = t->expr->u.match.arms.ptr[sw.arm_index];
    const uint32_t p0 = sw.alt_index != UINT32_MAX ? sw.alt_index : 0u;
    const uint32_t p1 = sw.alt_index != UINT32_MAX ? sw.alt_index + 1u : ms_arm_pat_count(arm);
    for (uint32_t p = p0; p < p1; p++) {
      const MsArmPat pat = ms_arm_pat_at(arm, p);
      const MsName cname = pat.path == NULL ? MS_NAME_EMPTY : pat.path->kind == MS_E_NAME ? pat.path->u.sym : pat.path->kind == MS_E_MEMBER ? pat.path->u.member.name : MS_NAME_EMPTY;
      const MsSpan cs = ms_names_span(hl->cx->program->names, cname);
      if (ms_span_is_text(cs, "_") || ms_span_is_text(cs, cls.name)) { chosen = sw.target; pat_copy = pat; matched = true; break; }
    }
  }
  if (matched && cls.nargs > 0) {
    MsTy bv[2], ba[2];
    uint32_t nb = 0, ti = 0;
    for (uint32_t k = 0; k < pat_copy.bindings.len && ti < cls.nargs; k++) {
      const MsArmBinding ab = pat_copy.bindings.ptr[k];
      const MsRef *abr = ms_facts_ref(hl->facts, ab.id);
      if (abr != NULL && abr->kind == MS_REF_TYPE) {
        const MsTy bvar = ms_facts_type(hl->facts, ab.id);
        if (bvar != MS_TY_NONE && ms_ty_kind(types, bvar) == MS_TY_VARIABLE && nb < 2) { bv[nb] = bvar; ba[nb++] = cls.args[ti]; }
        ti++;
      }
    }
    if (nb > 0) hl->subst = hl_extend_subst(hl, bv, ba, nb);
  }
  if (t->value.place < hl->hfn->places.len) {
    HlMetaSwitchVal *arr = MS_ARENA_NEW_ARRAY(hl->scratch, HlMetaSwitchVal, hl->meta_switch_len + 1);
    if (hl->meta_switch_len > 0) __builtin_memcpy(arr, hl->meta_switches, hl->meta_switch_len * sizeof *arr);
    arr[hl->meta_switch_len++] = (HlMetaSwitchVal){hl->hfn->places.ptr[t->value.place].root, target, cls.array_len};
    hl->meta_switches = arr;
  }
  if (chosen < hl->hfn->blocks.len) {
    const size_t nblk = hl->hfn->blocks.len;
    uint8_t *vis = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nblk);
    HirBlock *q = MS_ARENA_NEW_ARRAY(hl->scratch, HirBlock, nblk);
    uint32_t qh = 0, qt = 0;
    vis[chosen] = 1; q[qt++] = chosen;
    while (qh < qt) {
      const HirTerm *ct = &hl->hfn->blocks.ptr[q[qh++]].term;
      for (uint32_t s = 0; s < hir_term_succ_count(ct); s++) {
        const HirBlock sb = hir_term_succ_at(ct, s);
        if (sb < nblk && !vis[sb]) { vis[sb] = 1; q[qt++] = sb; }
      }
    }
    hl_meta_materialize(hl, q, qt, NULL);
    hl->mir_reachable[chosen] = 1;
  }
  mir_b_jmp(hl->b, hl->mblocks[chosen]);
  return true;
}

bool hl_load_meta_place(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty, MirValue *out_val) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  for (uint32_t i = p.proj_len > 0 ? hl->meta_switch_len : 0; i > 0; i--) {
    const HlMetaSwitchVal ms = hl->meta_switches[i - 1];
    if (ms.scrut_root != p.root || p.ty == MS_TY_NONE) continue;
    if (ms_ty_is(&hl->cx->program->types, p.ty, MS_BUILTIN_UInt64)) {
      if (out_ty) *out_ty = MIR_UINT64;
      *out_val = mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)ms.array_len), MIR_UINT64);
      return true;
    }
    if (ms_ty_is(&hl->cx->program->types, p.ty, MS_BUILTIN_String)) {
      if (out_ty) *out_ty = MIR_STR;
      *out_val = mir_b_str_lit(hl->b, ms_names_span(hl->cx->program->names, ms_ty_row(&hl->cx->program->types, ms.target_ms)->name));
      return true;
    }
  }
  return false;
}

/* ---- HirMetaLoop unrolling ---- */

const HirMetaLoop *hl_find_meta_loop_head(const HirFunc *hfn, HirBlock bb) {
  for (size_t i = 0; i < hfn->meta_loops.len; i++) if (hfn->meta_loops.ptr[i].head_bb == bb) return &hfn->meta_loops.ptr[i];
  return NULL;
}

static uint32_t hl_collect_loop_blocks(MsArena *scratch, const HirFunc *hfn, const HirMetaLoop *loop, uint8_t *in_loop, HirBlock *order) {
  const size_t nblk = hfn->blocks.len;
  uint8_t *vis = MS_ARENA_NEW_ARRAY(scratch, uint8_t, nblk);
  HirBlock *q = MS_ARENA_NEW_ARRAY(scratch, HirBlock, nblk);
  uint32_t qh = 0, qt = 0;
  vis[loop->body_bb] = 1; q[qt++] = loop->body_bb;
  while (qh < qt) {
    const HirBlock cur = q[qh++];
    in_loop[cur] = 1;
    const HirTerm *t = &hfn->blocks.ptr[cur].term;
    for (uint32_t s = 0; s < hir_term_succ_count(t); s++) {
      const HirBlock sb = hir_term_succ_at(t, s);
      if (sb < nblk && sb != loop->step_bb && sb != loop->exit_bb && sb != loop->head_bb && !vis[sb]) { vis[sb] = 1; q[qt++] = sb; }
    }
  }
  HirBlock *rpo = MS_ARENA_NEW_ARRAY(scratch, HirBlock, nblk);
  const uint32_t nrpo = hir_compute_rpo(hfn, rpo);
  uint32_t count = 0;
  for (uint32_t ri = 0; ri < nrpo; ri++) if (in_loop[rpo[ri]]) order[count++] = rpo[ri];
  return count;
}

bool hl_unroll_meta_loop(HirLowerCtx *hl, const HirMetaLoop *loop) {
  const HirFunc *hfn = hl->hfn;
  const size_t nblk = hfn->blocks.len, nloc = hfn->locals.len;
  const MsTyTable *types = &hl->cx->program->types;
  uint8_t *in_loop = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nblk);
  HirBlock *body = MS_ARENA_NEW_ARRAY(hl->scratch, HirBlock, nblk);
  const uint32_t nbody = hl_collect_loop_blocks(hl->scratch, hfn, loop, in_loop, body);
  if (hl->meta_handled_bb) {
    hl->meta_handled_bb[loop->head_bb] = hl->meta_handled_bb[loop->step_bb] = 1;
    for (uint32_t i = 0; i < nbody; i++) hl->meta_handled_bb[body[i]] = 1;
  }

  const MsTy iter_ms = lower_apply_subst(hl->cx, hl->subst, loop->iter_ty);
  const MsTy arg0 = ms_ty_arg_count(types, iter_ms) >= 1 ? ms_ty_args(types, iter_ms)[0] : MS_TY_NONE;
  const bool is_case_fields = !loop->is_cases && ms_ty_is(types, arg0, MS_BUILTIN_CasePayload) && ms_ty_arg_count(types, arg0) == 1;
  const MsTy owner_ms = is_case_fields ? ms_ty_args(types, arg0)[0] : arg0;
  const MsDef *def = ms_check_def_of(hl->cx->program, owner_ms);
  uint32_t case_idx = 0, count = 0;
  if (loop->is_cases) count = def != NULL ? (uint32_t)def->cases.len : 0;
  else if (is_case_fields) {
    const HlMetaCase *mc = hl_active_case_for(hl, owner_ms);
    if (mc != NULL && def != NULL && mc->case_idx < def->cases.len) { case_idx = mc->case_idx; count = (uint32_t)def->cases.ptr[case_idx].fields.len; }
  } else count = def != NULL ? (uint32_t)def->fields.len : 0;

  if (count == 0) { mir_b_jmp(hl->b, hl->mblocks[loop->exit_bb]); hl->mir_reachable[loop->exit_bb] = 1; return true; }

  uint8_t *in_t = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
  uint8_t *in_d = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
  uint8_t *out_t = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
  uint8_t *loop_only = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
  for (uint32_t i = 0; i < nbody; i++) hl_collect_block_locals(hfn, body[i], in_t, in_d);
  for (size_t bi = 0; bi < nblk; bi++) if (bi != loop->head_bb && bi != loop->step_bb && !in_loop[bi]) hl_collect_block_locals(hfn, (HirBlock)bi, out_t, NULL);
  for (size_t loc = hfn->nparams; loc < nloc; loc++) {
    if (in_d[loc] && !out_t[loc]) loop_only[loc] = 1;
    else if (in_d[loc] && hl->single_def_ok) { hl->single_def_ok[loc] = 0; hl->single_def_val[loc] = MIR_NONE; }
  }

  const MsTy fvar = (!loop->is_cases && ms_ty_arg_count(types, loop->elem_ty) == 2) ? ms_ty_args(types, loop->elem_ty)[1] : MS_TY_NONE;
  const HirLowerCtx saved = *hl;
  const MirBlock outer_exit = saved.mblocks[loop->exit_bb];
  bool exit_reached = false, ok = true;

  for (uint32_t it = 0; it < count && ok; it++) {
    const MirBlock entry = mir_b_new_block(hl->b);
    const MirBlock step = (it + 1 < count) ? mir_b_new_block(hl->b) : outer_exit;
    mir_b_jmp(hl->b, entry); mir_b_seal_block(hl->b, entry); mir_b_switch_to(hl->b, entry);

    MirBlock *it_mb = MS_ARENA_NEW_ARRAY(hl->scratch, MirBlock, nblk);
    uint8_t *it_r = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nblk);
    uint8_t *it_h = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nblk);
    __builtin_memcpy(it_mb, saved.mblocks, nblk * sizeof *it_mb);
    for (uint32_t i = 0; i < nbody; i++) it_mb[body[i]] = mir_b_new_block(hl->b);
    it_mb[loop->step_bb] = step; it_mb[loop->exit_bb] = outer_exit; it_r[loop->body_bb] = 1;

    MirValue *it_slots = MS_ARENA_NEW_ARRAY(hl->scratch, MirValue, nloc + 1);
    MirVar *it_vars = MS_ARENA_NEW_ARRAY(hl->scratch, MirVar, nloc + 1);
    MirTy *it_ltys = MS_ARENA_NEW_ARRAY(hl->scratch, MirTy, nloc + 1);
    uint8_t *it_bor = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
    uint8_t *it_non = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
    uint8_t *it_ow = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
    __builtin_memcpy(it_slots, saved.slots, (nloc + 1) * sizeof *it_slots);
    __builtin_memcpy(it_vars, saved.vars, (nloc + 1) * sizeof *it_vars);
    __builtin_memcpy(it_ltys, saved.local_tys, (nloc + 1) * sizeof *it_ltys);
    __builtin_memcpy(it_bor, saved.borrowed_local, (nloc + 1) * sizeof *it_bor);
    __builtin_memcpy(it_non, saved.non_owning_local, (nloc + 1) * sizeof *it_non);
    __builtin_memcpy(it_ow, saved.owned_written, (nloc + 1) * sizeof *it_ow);

    hl->mblocks = it_mb; hl->mir_reachable = it_r; hl->meta_handled_bb = it_h;
    hl->slots = it_slots; hl->vars = it_vars; hl->local_tys = it_ltys;
    hl->borrowed_local = it_bor; hl->non_owning_local = it_non; hl->owned_written = it_ow;
    hl->subst = saved.subst; hl->meta_field_len = saved.meta_field_len; hl->meta_case_len = saved.meta_case_len; hl->meta_switch_len = saved.meta_switch_len;

    if (loop->is_cases) {
      HlMetaCase *carr = MS_ARENA_NEW_ARRAY(hl->scratch, HlMetaCase, saved.meta_case_len + 1);
      if (saved.meta_case_len > 0) __builtin_memcpy(carr, saved.meta_cases, saved.meta_case_len * sizeof *carr);
      carr[saved.meta_case_len] = (HlMetaCase){loop->loop_var, owner_ms, it};
      hl->meta_cases = carr; hl->meta_case_len = saved.meta_case_len + 1;
    } else {
      const MsTy raw_ft = is_case_fields ? def->cases.ptr[case_idx].fields.ptr[it].ty : def->fields.ptr[it].ty;
      const MsTy fty = ms_check_part_type(hl->cx->program, owner_ms, def, raw_ft);
      HlMetaField *farr = MS_ARENA_NEW_ARRAY(hl->scratch, HlMetaField, saved.meta_field_len + 1);
      if (saved.meta_field_len > 0) __builtin_memcpy(farr, saved.meta_fields, saved.meta_field_len * sizeof *farr);
      farr[saved.meta_field_len] = (HlMetaField){loop->loop_var, owner_ms, case_idx, it, fty, is_case_fields};
      hl->meta_fields = farr; hl->meta_field_len = saved.meta_field_len + 1;
      if (fvar != MS_TY_NONE) hl->subst = hl_extend_subst(hl, &fvar, &fty, 1);
    }

    for (size_t loc = 0; loc < nloc; loc++) {
      if (!loop_only[loc]) continue;
      it_bor[loc] = it_non[loc] = it_ow[loc] = 0; it_ltys[loc] = MIR_NONE; it_slots[loc] = it_vars[loc] = MIR_NONE;
    }
    hl_meta_materialize(hl, body, nbody, loop_only);
    mir_b_jmp(hl->b, it_mb[loop->body_bb]); mir_b_seal_block(hl->b, it_mb[loop->body_bb]);

    uint32_t *pred = MS_ARENA_NEW_ARRAY(hl->scratch, uint32_t, nblk);
    for (uint32_t i = 0; i < nbody; i++) {
      const HirTerm *bt = &hfn->blocks.ptr[body[i]].term;
      for (uint32_t s = 0; s < hir_term_succ_count(bt); s++) {
        const HirBlock sb = hir_term_succ_at(bt, s);
        if (sb < nblk && sb != loop->body_bb) pred[sb]++;
      }
    }
    for (uint32_t i = 0; i < nbody && ok; i++) {
      const HirBlock bi = body[i];
      if (it_h[bi]) continue;
      const HirMetaLoop *inner = hl_find_meta_loop_head(hfn, bi);
      mir_b_switch_to(hl->b, it_mb[bi]);
      if (inner != NULL && it_r[bi]) {
        ok = hl_unroll_meta_loop(hl, inner);
        if (inner->exit_bb < nblk && pred[inner->exit_bb] > 0 && --pred[inner->exit_bb] == 0) mir_b_seal_block(hl->b, it_mb[inner->exit_bb]);
        continue;
      }
      ok = hl_lower_block(hl, bi);
      const HirTerm *bt = &hfn->blocks.ptr[bi].term;
      for (uint32_t s = 0; s < hir_term_succ_count(bt); s++) {
        const HirBlock sb = hir_term_succ_at(bt, s);
        if (sb < nblk && pred[sb] > 0 && --pred[sb] == 0) mir_b_seal_block(hl->b, it_mb[sb]);
      }
    }
    for (uint32_t i = 0; i < nbody; i++) mir_b_seal_block(hl->b, it_mb[body[i]]);
    if (it_r[loop->exit_bb] || (it + 1 == count && it_r[loop->step_bb])) exit_reached = true;
    if (it + 1 < count) {
      mir_b_seal_block(hl->b, step); mir_b_switch_to(hl->b, step);
      if (!it_r[loop->step_bb]) { mir_b_unreachable(hl->b); break; }
    }
  }
  hl->subst = saved.subst; hl->mblocks = saved.mblocks; hl->mir_reachable = saved.mir_reachable;
  hl->slots = saved.slots; hl->vars = saved.vars; hl->local_tys = saved.local_tys;
  hl->borrowed_local = saved.borrowed_local; hl->non_owning_local = saved.non_owning_local;
  hl->owned_written = saved.owned_written; hl->meta_handled_bb = saved.meta_handled_bb;
  hl->meta_fields = saved.meta_fields; hl->meta_field_len = saved.meta_field_len;
  hl->meta_cases = saved.meta_cases; hl->meta_case_len = saved.meta_case_len;
  hl->meta_switches = saved.meta_switches; hl->meta_switch_len = saved.meta_switch_len;
  if (exit_reached) hl->mir_reachable[loop->exit_bb] = 1;
  return ok;
}

/* ---- Partial / CasePartial & compile_error helpers ---- */

static void hl_eval_meta_str(HirLowerCtx *hl, const MsExpr *e, MsStrBuild *out) {
  if (e == NULL) return;
  if (e->kind == MS_E_TEXT) {
    for (uint32_t i = 0; i < e->u.text.len; i++) {
      if (e->u.text.ptr[i].expr == NULL) ms_strbuild_append(out, e->u.text.ptr[i].lit);
      else hl_eval_meta_str(hl, e->u.text.ptr[i].expr, out);
    }
    return;
  }
  if (e->kind == MS_E_CALL && e->u.call.callee != NULL && e->u.call.callee->kind == MS_E_MEMBER) {
    const MsExpr *m = e->u.call.callee;
    const MsTy rty = ms_facts_type(hl->facts, m->u.member.left->id);
    const MsTyTable *t = &hl->cx->program->types;
    if (rty != MS_TY_NONE && ms_span_is_text(ms_names_span(hl->cx->program->names, m->u.member.name), "name")) {
      const MsBuiltin rb = ms_ty_builtin(t, rty);
      if ((rb == MS_BUILTIN_TypeInfo || rb == MS_BUILTIN_RecordInfo || rb == MS_BUILTIN_EnumInfo) && ms_ty_arg_count(t, rty) == 1) {
        const MsTy ct = lower_apply_subst(hl->cx, hl->subst, ms_ty_args(t, rty)[0]);
        if (rb == MS_BUILTIN_TypeInfo) ms_ty_show(out, hl->cx->program->names, t, ct);
        else ms_strbuild_append(out, ms_names_span(hl->cx->program->names, ms_ty_row(t, ct)->name));
        return;
      }
      if (rb == MS_BUILTIN_Field && hl->meta_field_len > 0) {
        const HlMetaField mf = hl->meta_fields[hl->meta_field_len - 1];
        const MsDef *def = ms_check_def_of(hl->cx->program, mf.owner_ms);
        if (def != NULL) {
          ms_strbuild_append(out, ms_names_span(hl->cx->program->names, mf.is_case ? def->cases.ptr[mf.case_idx].fields.ptr[mf.field_idx].name : def->fields.ptr[mf.field_idx].name));
          return;
        }
      }
      if (rb == MS_BUILTIN_Case && hl->meta_case_len > 0) {
        const HlMetaCase mc = hl->meta_cases[hl->meta_case_len - 1];
        const MsDef *def = ms_check_def_of(hl->cx->program, mc.enum_ms);
        if (def != NULL) { ms_strbuild_append(out, ms_names_span(hl->cx->program->names, def->cases.ptr[mc.case_idx].name)); return; }
      }
    }
  }
  ms_strbuild_append_text(out, "<value>");
}

static bool hl_field_has_default(const MsCheckProgram *prog, const MsDef *def, bool is_case, uint32_t fi) {
  if (is_case || def == NULL || def->symbol == 0) return false;
  const MsDecl *decl = prog->symbols.ptr[def->symbol].decl;
  if (decl == NULL || decl->kind != MS_D_TYPE || fi >= decl->u.type.fields.len) return false;
  const MsParam *p = decl->u.type.fields.ptr[fi];
  return p != NULL && p->def != NULL && !p->implied_default;
}

static MirValue hl_missing_err(HirLowerCtx *hl, MirTy res_ty, MsSpan fname) {
  MirBuilder *b = hl->b; MirModule *m = hl->cx->module;
  uint32_t ralt = 0; (void)lower_result_def(m, res_ty, &ralt);
  const MirTy ety = m->alts.ptr[ralt].cases[1].fields[0].ty;
  const uint32_t eid = mir_ty_data(m, ety)->id;
  const MirTypeDef *etd = &m->type_defs.ptr[eid];
  MsStrBuild msg = ms_strbuild_new();
  ms_strbuild_append_text(&msg, "missing field \""); ms_strbuild_append(&msg, fname); ms_strbuild_append_byte(&msg, '"');
  MirValue ef[3] = {mir_b_str_lit(b, ms_strbuild_span(&msg)), 0, 0};
  ms_strbuild_free(&msg);
  if (etd->nfields >= 2) ef[1] = mir_b_opt_some(b, mir_b_str_lit(b, ms_span_of_text("EBADMSG")), etd->fields[1].ty);
  if (etd->nfields >= 3) ef[2] = hl_emit_empty_map(hl, etd->fields[2].ty);
  return mir_b_emit1(b, MOP_AltNew, mir_b_emit(b, MOP_TypeNew, ef, etd->nfields, mir_imm_type(eid), ety), mir_imm_case(ralt, 1), res_ty);
}

static void hl_check_required_fields(HirLowerCtx *hl, MirValue pslot, MirValue pval, MirTy pty, uint32_t pid,
                                     const MsDef *def, MsTy owner_ms, bool is_case, uint32_t case_idx, MirTy res_ty, MirBlock done) {
  MirBuilder *b = hl->b; MirModule *m = hl->cx->module;
  const MsCheckProgram *prog = hl->cx->program;
  const MirTypeDef *ptd = &m->type_defs.ptr[pid];
  for (uint32_t i = 0; i < ptd->nfields; i++) {
    const MsTy raw_ft = is_case ? def->cases.ptr[case_idx].fields.ptr[i].ty : def->fields.ptr[i].ty;
    const MsTy cft = ms_check_part_type(hl->cx->program, owner_ms, def, raw_ft);
    if (ms_ty_unwrap_nullable(&prog->types, cft) != MS_TY_NONE || hl_field_has_default(prog, def, is_case, i)) continue;
    const MirValue fv = pslot != MIR_NONE ? mir_b_load(b, mir_b_ptr_field(b, pslot, pid, i), ptd->fields[i].ty)
                                          : mir_b_type_get(b, pval, pid, i, ptd->fields[i].ty);
    const MirBlock ok_bb = mir_b_new_block(b), err_bb = mir_b_new_block(b);
    mir_b_cond(b, mir_b_opt_is_some(b, fv), ok_bb, err_bb);
    mir_b_seal_block(b, err_bb); mir_b_switch_to(b, err_bb);
    if (pslot != MIR_NONE && mir_needs_drop(m, pty)) mir_b_drop(b, mir_b_take(b, pslot, pty));
    const MsName fn = is_case ? def->cases.ptr[case_idx].fields.ptr[i].name : def->fields.ptr[i].name;
    const MirValue ev = hl_missing_err(hl, res_ty, ms_names_span(prog->names, fn));
    mir_b_br(b, done, &ev, 1);
    mir_b_seal_block(b, ok_bb); mir_b_switch_to(b, ok_bb);
  }
}

static MirValue hl_partial_init(HirLowerCtx *hl, MirTy pty) {
  const uint32_t pid = mir_ty_data(hl->cx->module, pty)->id;
  const MirTypeDef *ptd = &hl->cx->module->type_defs.ptr[pid];
  MirValue *inits = ptd->nfields > 0 ? MS_ARENA_NEW_ARRAY(hl->scratch, MirValue, ptd->nfields) : NULL;
  for (uint32_t i = 0; i < ptd->nfields; i++) inits[i] = mir_b_opt_none(hl->b, ptd->fields[i].ty);
  return mir_b_emit(hl->b, MOP_TypeNew, inits, ptd->nfields, mir_imm_type(pid), pty);
}

static bool hl_emit_partial(HirLowerCtx *hl, const HirTerm *t, MsSpan op, MsTy owner_ms, bool is_case, uint32_t case_idx, MirTy dst_ty) {
  MirBuilder *b = hl->b; MirModule *m = hl->cx->module;
  const MsCheckProgram *prog = hl->cx->program;
  const MsDef *def = ms_check_def_of(prog, owner_ms);
  const MirTy pty = is_case ? lower_meta_case_partial_type(hl->cx, owner_ms, case_idx) : lower_meta_partial_type(hl->cx, owner_ms);
  const uint32_t pid = mir_ty_data(m, pty)->id;
  const MirTypeDef *ptd = &m->type_defs.ptr[pid];

  if (ms_span_is_text(op, "needs_defaults")) { hl_store_call_result(hl, t, mir_b_bconst(b, false), dst_ty, true); return true; }
  if (ms_span_is_text(op, "has")) {
    const HlMetaField *mf = hl_find_meta_field(hl, t->args[1].place);
    const uint32_t fi = mf != NULL ? mf->field_idx : 0;
    const MirValue pval = hl_deref_val(hl, hl_load_operand(hl, t->args[0], false, NULL), NULL);
    hl_store_call_result(hl, t, mir_b_opt_is_some(b, mir_b_type_get(b, pval, pid, fi, ptd->fields[fi].ty)), dst_ty, true);
    return true;
  }
  if (ms_span_is_text(op, "set")) {
    const HlMetaField *mf = hl_find_meta_field(hl, t->args[1].place);
    const uint32_t fi = mf != NULL ? mf->field_idx : 0;
    const MirTy opt_ty = ptd->fields[fi].ty;
    const MirValue wrapped = mir_b_opt_some(b, hl_eval_op(hl, t->args[2], mir_ty_data(m, opt_ty)->elem, true), opt_ty);
    const MirValue fptr = mir_b_ptr_field(b, hl_var_arg_addr(hl, t->args[0].place), pid, fi);
    if (mir_needs_drop(m, opt_ty)) {
      const MirValue old = mir_b_take(b, fptr, opt_ty);
      mir_b_put(b, fptr, wrapped); mir_b_drop(b, old); hl_emit_unwind_check(hl);
    } else mir_b_store(b, fptr, wrapped);
    return true;
  }
  if (ms_span_is_text(op, "validate")) {
    uint32_t ralt = 0; (void)lower_result_def(m, dst_ty, &ralt);
    const MirBlock done = mir_b_new_block(b);
    const MirValue res_p = mir_b_add_block_param(b, done, dst_ty, MM_MOVE);
    const MirValue pval = hl_deref_val(hl, hl_load_operand(hl, t->args[0], false, NULL), NULL);
    hl_check_required_fields(hl, MIR_NONE, pval, pty, pid, def, owner_ms, is_case, case_idx, dst_ty, done);
    const MirCaseDef *okc = &m->alts.ptr[ralt].cases[0];
    const MirValue u = mir_b_unit(b);
    const MirValue okv = mir_b_emit(b, MOP_AltNew, okc->nfields > 0 ? &u : NULL, okc->nfields, mir_imm_case(ralt, 0), dst_ty);
    mir_b_br(b, done, &okv, 1); mir_b_seal_block(b, done); mir_b_switch_to(b, done);
    hl_store_call_result(hl, t, res_p, dst_ty, true);
    return true;
  }
  if (!ms_span_is_text(op, "build")) return false;
  const MirValue pval = hl_load_operand(hl, t->args[0], true, NULL);
  if (t->args[0].place < hl->hfn->places.len) {
    const HirLocal proot = hl->hfn->places.ptr[t->args[0].place].root;
    if (hl->res_live != NULL && hl->res_live[proot] != MIR_NONE) mir_b_store(b, hl->res_live[proot], mir_b_bconst(b, false));
  }
  const MirValue pslot = mir_b_slot_with(b, pty, pval, false);
  uint32_t ralt = 0; (void)lower_result_def(m, dst_ty, &ralt);
  const MirBlock done = mir_b_new_block(b);
  const MirValue res_p = mir_b_add_block_param(b, done, dst_ty, MM_MOVE);
  hl_check_required_fields(hl, pslot, MIR_NONE, pty, pid, def, owner_ms, is_case, case_idx, dst_ty, done);

  const MirTy target_mty = lower_type(hl->cx, NULL, owner_ms);
  MirValue built = MIR_NONE;
  if (!is_case) {
    const uint32_t rid = mir_ty_data(m, target_mty)->id;
    const MirTypeDef *rtd = &m->type_defs.ptr[rid];
    const MirValue rslot = mir_b_slot(b, target_mty);
    for (uint32_t i = 0; i < ptd->nfields; i++) {
      const MirTy opt_ty = ptd->fields[i].ty, fty = rtd->fields[i].ty;
      const MirValue pfptr = mir_b_ptr_field(b, pslot, pid, i), rfptr = mir_b_ptr_field(b, rslot, rid, i);
      const MirValue opt_v = mir_b_load_or_take(b, pfptr, opt_ty, mir_needs_drop(m, opt_ty));
      mir_b_store(b, pfptr, mir_b_opt_none(b, opt_ty));
      const bool has_def = rtd->fields[i].default_fn1 != 0 && hl_field_has_default(prog, def, false, i);
      const bool is_opt = ms_ty_unwrap_nullable(&prog->types, ms_check_part_type(hl->cx->program, owner_ms, def, def->fields.ptr[i].ty)) != MS_TY_NONE;
      if (!has_def && !is_opt) { mir_b_store_or_put(b, rfptr, mir_b_opt_unbox(b, opt_v, fty), mir_needs_drop(m, fty)); continue; }
      const MirBlock has_bb = mir_b_new_block(b), abs_bb = mir_b_new_block(b), next_bb = mir_b_new_block(b);
      mir_b_cond(b, mir_b_opt_is_some(b, opt_v), has_bb, abs_bb);
      mir_b_seal_block(b, has_bb); mir_b_switch_to(b, has_bb);
      mir_b_store_or_put(b, rfptr, mir_b_opt_unbox(b, opt_v, fty), mir_needs_drop(m, fty)); mir_b_jmp(b, next_bb);
      mir_b_seal_block(b, abs_bb); mir_b_switch_to(b, abs_bb);
      if (has_def) { const MirValue da[2] = {rfptr, rslot}; (void)mir_b_call(b, rtd->fields[i].default_fn1 - 1, da, 2); hl_emit_unwind_check(hl); }
      else mir_b_store(b, rfptr, mir_b_opt_none(b, fty));
      mir_b_jmp(b, next_bb); mir_b_seal_block(b, next_bb); mir_b_switch_to(b, next_bb);
    }
    built = mir_b_load_or_take(b, rslot, target_mty, mir_needs_drop(m, target_mty));
  } else {
    const uint32_t aid = mir_ty_data(m, target_mty)->id;
    const MirCaseDef *cd = &m->alts.ptr[aid].cases[case_idx];
    MirValue *vals = ptd->nfields > 0 ? MS_ARENA_NEW_ARRAY(hl->scratch, MirValue, ptd->nfields) : NULL;
    for (uint32_t i = 0; i < ptd->nfields; i++) {
      const MirTy opt_ty = ptd->fields[i].ty, fty = cd->fields[i].ty;
      const MirValue pfptr = mir_b_ptr_field(b, pslot, pid, i);
      const MirValue opt_v = mir_b_load_or_take(b, pfptr, opt_ty, mir_needs_drop(m, opt_ty));
      mir_b_store(b, pfptr, mir_b_opt_none(b, opt_ty));
      const bool is_opt = ms_ty_unwrap_nullable(&prog->types, ms_check_part_type(hl->cx->program, owner_ms, def, def->cases.ptr[case_idx].fields.ptr[i].ty)) != MS_TY_NONE;
      if (!is_opt) vals[i] = mir_b_opt_unbox(b, opt_v, fty);
      else {
        const LowerPick pk = lower_pick_begin(b, mir_b_opt_is_some(b, opt_v), fty, MM_MOVE);
        lower_pick_else(b, &pk, mir_b_opt_unbox(b, opt_v, fty));
        vals[i] = lower_pick_end(b, &pk, mir_b_opt_none(b, fty));
      }
    }
    built = mir_b_emit(b, MOP_AltNew, vals, ptd->nfields, mir_imm_case(aid, case_idx), target_mty);
  }
  const MirValue okv = mir_b_emit1(b, MOP_AltNew, built, mir_imm_case(ralt, 0), dst_ty);
  mir_b_br(b, done, &okv, 1); mir_b_seal_block(b, done); mir_b_switch_to(b, done);
  hl_store_call_result(hl, t, res_p, dst_ty, true);
  return true;
}

/* ---- main @std/meta.ms intrinsic call dispatcher ---- */

bool hl_try_emit_meta_call(HirLowerCtx *hl, const HirTerm *t, const MsCall *call, MirTy dst_ty, bool *diverged, bool *handled) {
  *handled = false;
  const MsCheckProgram *prog = hl->cx->program;
  const MsTyTable *types = &prog->types;
  if (call->callee.kind != MS_REF_NATIVE && !(call->callee.kind == MS_REF_FUNCTION && call->callee.owner == MS_TY_NONE)) return false;
  if (call->callee.decl.module >= prog->modules.len ||
      !ms_span_is_text(ms_names_span(prog->names, prog->modules.ptr[call->callee.decl.module].id), "@std/meta.ms")) return false;

  *handled = true;
  MirBuilder *b = hl->b;
  if (call->callee.owner == MS_TY_NONE) {
    const MsSymbolId sid = fn_symbol_at(hl->cx, call->callee.decl);
    const MsSpan fn = sid != 0 ? ms_names_span(prog->names, prog->symbols.ptr[sid].name) : (MsSpan){0};
    if (ms_span_is_text(fn, "type_of")) return true;
    if (ms_span_is_text(fn, "compile_error")) {
      MsStrBuild msg = ms_strbuild_new();
      if (t->expr != NULL && t->expr->kind == MS_E_CALL && t->expr->u.call.args.len >= 1) hl_eval_meta_str(hl, t->expr->u.call.args.ptr[0].value, &msg);
      else ms_strbuild_append_text(&msg, "compile_error reached");
      const MsSpan s = ms_strbuild_span(&msg);
      (void)lower_user_fail(hl->cx, "compile_error: %.*s", (int)s.len, (const char *)s.ptr);
      ms_strbuild_free(&msg); *diverged = true; return false;
    }
    return lower_fail(hl->cx, "unknown @std/meta.ms function");
  }

  const MsMethodEntry *me = ms_check_method_at(prog, call->callee.decl.module, call->callee.decl.node);
  const MsSpan op = me != NULL && me->source != NULL ? ms_names_span(prog->names, me->source->func.name) : (MsSpan){0};
  const MsTy owner = lower_apply_subst(hl->cx, hl->subst, call->callee.owner);
  const MsBuiltin ob = ms_ty_builtin(types, owner);
  const MsTy arg0 = ms_ty_arg_count(types, owner) >= 1 ? ms_ty_args(types, owner)[0] : MS_TY_NONE;

  if (ob == MS_BUILTIN_TypeInfo) {
    if (ms_span_is_text(op, "name")) {
      MsStrBuild sb = ms_strbuild_new(); ms_ty_show(&sb, prog->names, types, arg0);
      hl_store_call_result(hl, t, mir_b_str_lit(b, ms_strbuild_span(&sb)), dst_ty, true);
      ms_strbuild_free(&sb); return true;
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
      hl_store_call_result(hl, t, mir_b_bconst(b, ms_check_implements(hl->cx->program, ms_ty_unref(types, arg0), iface)), dst_ty, true);
      return true;
    }
  }
  if (ob == MS_BUILTIN_RecordInfo || ob == MS_BUILTIN_EnumInfo) {
    if (ms_span_is_text(op, "name")) {
      hl_store_call_result(hl, t, mir_b_str_lit(b, ms_names_span(prog->names, ms_ty_row(types, arg0)->name)), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "fields") || ms_span_is_text(op, "cases")) return true;
    if (ob == MS_BUILTIN_RecordInfo && ms_span_is_text(op, "partial")) {
      hl_store_call_result(hl, t, hl_partial_init(hl, lower_meta_partial_type(hl->cx, arg0)), dst_ty, true);
      return true;
    }
  }
  if (ob == MS_BUILTIN_Fields || ob == MS_BUILTIN_Cases) {
    uint32_t n = 0;
    if (ob == MS_BUILTIN_Cases) { const MsDef *d = ms_check_def_of(prog, arg0); n = d ? (uint32_t)d->cases.len : 0; }
    else if (ms_ty_is(types, arg0, MS_BUILTIN_CasePayload) && ms_ty_arg_count(types, arg0) == 1) {
      const MsTy ems = ms_ty_args(types, arg0)[0];
      const HlMetaCase *mc = hl_active_case_for(hl, ems);
      const MsDef *d = ms_check_def_of(prog, ems);
      if (mc && d && mc->case_idx < d->cases.len) n = (uint32_t)d->cases.ptr[mc->case_idx].fields.len;
    } else { const MsDef *d = ms_check_def_of(prog, arg0); n = d ? (uint32_t)d->fields.len : 0; }
    if (ms_span_is_text(op, "length")) { hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)n), MIR_UINT64), dst_ty, true); return true; }
    if (ms_span_is_text(op, "is_empty")) { hl_store_call_result(hl, t, mir_b_bconst(b, n == 0), dst_ty, true); return true; }
  }
  if (ob == MS_BUILTIN_Field) {
    const HlMetaField *mf = hl_find_meta_field(hl, t->args[0].place);
    if (mf == NULL) return lower_fail(hl->cx, "Field descriptor used outside fields() loop");
    const MsDef *def = ms_check_def_of(prog, mf->owner_ms);
    if (ms_span_is_text(op, "name")) {
      const MsName fn = mf->is_case ? def->cases.ptr[mf->case_idx].fields.ptr[mf->field_idx].name : def->fields.ptr[mf->field_idx].name;
      hl_store_call_result(hl, t, mir_b_str_lit(b, ms_names_span(prog->names, fn)), dst_ty, true); return true;
    }
    if (ms_span_is_text(op, "index")) { hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)mf->field_idx), MIR_UINT64), dst_ty, true); return true; }
    if (ms_span_is_text(op, "has_default")) { hl_store_call_result(hl, t, mir_b_bconst(b, hl_field_has_default(prog, def, mf->is_case, mf->field_idx)), dst_ty, true); return true; }
    if (ms_span_is_text(op, "is_optional")) { hl_store_call_result(hl, t, mir_b_bconst(b, ms_ty_unwrap_nullable(types, mf->field_ms) != MS_TY_NONE), dst_ty, true); return true; }
    if (ms_span_is_text(op, "get")) {
      if (dst_ty == MIR_VOID) return true;
      const MirTy fmty = lower_type(hl->cx, NULL, mf->field_ms), omty = lower_type(hl->cx, NULL, mf->owner_ms);
      const uint32_t oid = mir_ty_data(hl->cx->module, omty)->id;
      const bool dst_ref = mir_ty_data(hl->cx->module, dst_ty)->kind == MK_REF;
      MirValue res = MIR_NONE;
      if (!mf->is_case) {
        if (dst_ref) {
          MirTy aty = MIR_VOID; MirValue raddr = hl_place_addr(hl, t->args[1].place, &aty);
          if (raddr == MIR_NONE) raddr = mir_b_slot_with(b, omty, hl_deref_val(hl, hl_load_operand(hl, t->args[1], false, NULL), NULL), false);
          res = mir_b_emit1(b, MOP_PtrField, raddr, mir_imm_field(oid, mf->field_idx), dst_ty);
        } else res = mir_b_type_get(b, hl_deref_val(hl, hl_load_operand(hl, t->args[1], false, NULL), NULL), oid, mf->field_idx, fmty);
      } else {
        const MirValue ptr = hl_eval_op(hl, t->args[1], MIR_PTR, false);
        res = dst_ref ? mir_b_emit1(b, MOP_PtrField, ptr, mir_imm_altfield(oid, mf->case_idx, mf->field_idx), dst_ty)
                      : mir_b_alt_get(b, mir_b_load(b, ptr, omty), oid, mf->case_idx, mf->field_idx, fmty);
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
  if (ob == MS_BUILTIN_Partial) return hl_emit_partial(hl, t, op, arg0, false, 0, dst_ty);
  if (ob == MS_BUILTIN_CasePartial) {
    const HlMetaCase *mc = hl_active_case_for(hl, arg0);
    return mc ? hl_emit_partial(hl, t, op, mc->enum_ms, true, mc->case_idx, dst_ty) : lower_fail(hl->cx, "CasePartial used outside cases() loop");
  }
  if (ob == MS_BUILTIN_Case) {
    const HlMetaCase *mc = hl_find_meta_case(hl, t->args[0].place);
    if (mc == NULL) return lower_fail(hl->cx, "Case descriptor used outside cases() loop");
    const MsDef *def = ms_check_def_of(prog, mc->enum_ms);
    const uint32_t nf = (uint32_t)def->cases.ptr[mc->case_idx].fields.len;
    if (ms_span_is_text(op, "name")) { hl_store_call_result(hl, t, mir_b_str_lit(b, ms_names_span(prog->names, def->cases.ptr[mc->case_idx].name)), dst_ty, true); return true; }
    if (ms_span_is_text(op, "index")) { hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)mc->case_idx), MIR_UINT64), dst_ty, true); return true; }
    if (ms_span_is_text(op, "field_count")) { hl_store_call_result(hl, t, mir_b_emit0(b, MOP_Const, mir_imm_int((int64_t)nf), MIR_UINT64), dst_ty, true); return true; }
    if (ms_span_is_text(op, "fields")) return true;
    if (ms_span_is_text(op, "unwrap")) {
      const MirTy emty = lower_type(hl->cx, NULL, mc->enum_ms);
      MirTy aty = MIR_VOID; MirValue eaddr = hl_place_addr(hl, t->args[1].place, &aty), ev = MIR_NONE;
      if (eaddr == MIR_NONE) { ev = hl_deref_val(hl, hl_load_operand(hl, t->args[1], false, NULL), NULL); eaddr = mir_b_slot_with(b, emty, ev, false); }
      else {
        const MirTyData *ad = aty != MIR_NONE ? mir_ty_data(hl->cx->module, aty) : NULL;
        if (ad != NULL && ad->kind == MK_REF) eaddr = mir_b_load(b, eaddr, aty);
        ev = mir_b_load(b, eaddr, emty);
      }
      const LowerPick pk = lower_pick_begin(b, mir_b_icmp(b, MCC_EQ, mir_b_alt_tag(b, ev), mir_b_iconst(b, (int64_t)mc->case_idx)), dst_ty, MM_BORROW);
      lower_pick_else(b, &pk, mir_b_opt_some(b, eaddr, dst_ty));
      hl_store_call_result(hl, t, lower_pick_end(b, &pk, mir_b_opt_none(b, dst_ty)), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "build")) {
      if (nf != 0) {
        const MsSpan en = ms_names_span(prog->names, ms_ty_row(types, mc->enum_ms)->name);
        const MsSpan cn = ms_names_span(prog->names, def->cases.ptr[mc->case_idx].name);
        return lower_user_fail(hl->cx, "Case.build() requires a bare case, but %.*s.%.*s has %u payload fields; check c.field_count() == 0 or use c.partial()",
                               (int)en.len, (const char *)en.ptr, (int)cn.len, (const char *)cn.ptr, nf);
      }
      const MirTy emty = lower_type(hl->cx, NULL, mc->enum_ms);
      hl_store_call_result(hl, t, mir_b_emit(b, MOP_AltNew, NULL, 0, mir_imm_case(mir_ty_data(hl->cx->module, emty)->id, mc->case_idx), emty), dst_ty, true);
      return true;
    }
    if (ms_span_is_text(op, "partial")) {
      hl_store_call_result(hl, t, hl_partial_init(hl, lower_meta_case_partial_type(hl->cx, mc->enum_ms, mc->case_idx)), dst_ty, true);
      return true;
    }
  }
  return lower_fail(hl->cx, "unhandled @std/meta.ms method");
}
