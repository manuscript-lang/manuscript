/* compiler/lower/hir_lower_meta.c: compile-time specialization, loop unrolling, and intrinsics for @std/meta.ms. */
#include "compiler/lower/hir_lower_internal.h"
#include <limits.h>

/* ---- constant MIR evaluation for compile-time HT_BRANCH folding ---- */

static const MirInst *hl_find_def_inst(const MirFunc *f, MirValue v) {
  if (v == MIR_NONE) return NULL;
  for (size_t bi = 0; bi < f->blocks.len; bi++) {
    const MirInstList *il = &f->blocks.ptr[bi].insts;
    for (size_t ii = 0; ii < il->len; ii++) {
      if (il->ptr[ii].res == v) return &il->ptr[ii];
    }
  }
  return NULL;
}

static MirValue hl_single_slot_store(const MirFunc *f, MirValue slot) {
  const MirInst *def = hl_find_def_inst(f, slot);
  if (def == NULL || def->op != MOP_Slot) return MIR_NONE;
  MirValue stored = MIR_NONE;
  for (size_t bi = 0; bi < f->blocks.len; bi++) {
    const MirInstList *il = &f->blocks.ptr[bi].insts;
    for (size_t ii = 0; ii < il->len; ii++) {
      const MirInst *in = &il->ptr[ii];
      for (uint32_t a = 0; a < in->nargs; a++) {
        if (in->args[a] != slot) continue;
        if (in->op == MOP_Load && a == 0) continue;
        if (in->op == MOP_Store && a == 0 && in->nargs == 2) {
          if (stored != MIR_NONE) return MIR_NONE;
          stored = in->args[1];
          continue;
        }
        return MIR_NONE;
      }
    }
  }
  return stored;
}

static bool hl_const_int_rec(const MirFunc *f, MirValue v, int64_t *out, size_t depth) {
  if (depth > f->values.len) return false;
  const MirInst *in = hl_find_def_inst(f, v);
  if (in == NULL) return false;
  if (in->op == MOP_Const && in->imm.tag == MI_INT) {
    *out = in->imm.i;
    return true;
  }
  if (in->op == MOP_Conv && in->nargs == 1) {
    return hl_const_int_rec(f, in->args[0], out, depth + 1);
  }
  if (in->op == MOP_Load && in->nargs == 1) {
    const MirValue sv = hl_single_slot_store(f, in->args[0]);
    if (sv != MIR_NONE) return hl_const_int_rec(f, sv, out, depth + 1);
  }
  return false;
}

static bool hl_const_bool_rec(const MirFunc *f, MirValue v, bool *out, size_t depth) {
  if (depth > f->values.len) return false;
  const MirInst *in = hl_find_def_inst(f, v);
  if (in == NULL) return false;
  if (mir_const_bool(in)) {
    *out = in->imm.a != 0;
    return true;
  }
  if (in->op == MOP_Load && in->nargs == 1) {
    const MirValue sv = hl_single_slot_store(f, in->args[0]);
    if (sv != MIR_NONE) return hl_const_bool_rec(f, sv, out, depth + 1);
  }
  if (in->op == MOP_Unary && in->imm.tag == MI_KIND && in->imm.a == MU_NOT && in->nargs == 1) {
    bool sub = false;
    if (!hl_const_bool_rec(f, in->args[0], &sub, depth + 1)) return false;
    *out = !sub;
    return true;
  }
  if ((in->op == MOP_And || in->op == MOP_Or) && in->nargs == 2) {
    bool a = false, b = false;
    if (!hl_const_bool_rec(f, in->args[0], &a, depth + 1) || !hl_const_bool_rec(f, in->args[1], &b, depth + 1)) return false;
    *out = in->op == MOP_And ? (a && b) : (a || b);
    return true;
  }
  if (in->op == MOP_Cmp && in->imm.tag == MI_CC && in->nargs == 2) {
    int64_t a = 0, b = 0;
    if (!hl_const_int_rec(f, in->args[0], &a, depth + 1) || !hl_const_int_rec(f, in->args[1], &b, depth + 1)) return false;
    const uint64_t ua = (uint64_t)a, ub = (uint64_t)b;
    switch ((MirCc)in->imm.a) {
    case MCC_EQ: *out = a == b; return true;
    case MCC_NE: *out = a != b; return true;
    case MCC_LT: *out = a < b; return true;
    case MCC_LE: *out = a <= b; return true;
    case MCC_GT: *out = a > b; return true;
    case MCC_GE: *out = a >= b; return true;
    case MCC_ULT: *out = ua < ub; return true;
    case MCC_ULE: *out = ua <= ub; return true;
    case MCC_UGT: *out = ua > ub; return true;
    case MCC_UGE: *out = ua >= ub; return true;
    }
  }
  return false;
}

bool hl_eval_const_bool(const HirLowerCtx *hl, MirValue v, bool *out) {
  return hl_const_bool_rec(mir_b_func(hl->b), v, out, 0);
}

/* ---- meta context helpers ---- */

static const LowerSubst *hl_extend_subst(HirLowerCtx *hl, const MsTy *vars, const MsTy *args, size_t nadd) {
  if (nadd == 0) return hl->subst;
  const size_t old_n = hl->subst != NULL ? hl->subst->count : 0;
  const size_t tot = old_n + nadd;
  MsTy *nv = MS_ARENA_NEW_ARRAY(hl->scratch, MsTy, tot);
  MsTy *na = MS_ARENA_NEW_ARRAY(hl->scratch, MsTy, tot);
  if (old_n > 0) {
    __builtin_memcpy(nv, hl->subst->vars, old_n * sizeof *nv);
    __builtin_memcpy(na, hl->subst->args, old_n * sizeof *na);
  }
  for (size_t i = 0; i < nadd; i++) {
    nv[old_n + i] = vars[i];
    na[old_n + i] = args[i];
  }
  LowerSubst *ns = MS_ARENA_NEW(hl->scratch, LowerSubst);
  ns->vars = nv;
  ns->args = na;
  ns->count = tot;
  return ns;
}

const HlMetaField *hl_find_meta_field(const HirLowerCtx *hl, HirPlaceId pid) {
  if (pid >= hl->hfn->places.len) return NULL;
  const HirLocal root = hl->hfn->places.ptr[pid].root;
  for (uint32_t i = hl->meta_field_len; i > 0; i--) {
    if (hl->meta_fields[i - 1].loop_var == root) return &hl->meta_fields[i - 1];
  }
  return hl->meta_field_len > 0 ? &hl->meta_fields[hl->meta_field_len - 1] : NULL;
}

const HlMetaCase *hl_find_meta_case(const HirLowerCtx *hl, HirPlaceId pid) {
  if (pid < hl->hfn->places.len) {
    const HirLocal root = hl->hfn->places.ptr[pid].root;
    for (uint32_t i = hl->meta_case_len; i > 0; i--) {
      if (hl->meta_cases[i - 1].loop_var == root) return &hl->meta_cases[i - 1];
    }
  }
  return hl->meta_case_len > 0 ? &hl->meta_cases[hl->meta_case_len - 1] : NULL;
}

const HlMetaCase *hl_active_case_for(const HirLowerCtx *hl, MsTy enum_ms) {
  for (uint32_t i = hl->meta_case_len; i > 0; i--) {
    if (hl->meta_cases[i - 1].enum_ms == enum_ms) return &hl->meta_cases[i - 1];
  }
  return hl->meta_case_len > 0 ? &hl->meta_cases[hl->meta_case_len - 1] : NULL;
}

static MirTy hl_meta_resolve_local_mty(HirLowerCtx *hl, HirLocal loc) {
  const HirLocalInfo *li = &hl->hfn->locals.ptr[loc];
  if ((li->flags & HIR_LF_SELF) != 0) return hl->receiver_mty;
  if ((li->flags & HIR_LF_FLAG) != 0) return MIR_BOOL;
  if ((li->flags & HIR_LF_INT) != 0) return MIR_INT;
  if (li->ty == MS_TY_NONE) return MIR_VOID;
  const MsTy ct = lower_apply_subst(hl->cx, hl->subst, li->ty);
  if (ms_ty_has_variable(&hl->cx->program->types, ct)) return MIR_NONE;
  if (ms_ty_is(&hl->cx->program->types, ct, MS_BUILTIN_CasePartial) &&
      ms_ty_arg_count(&hl->cx->program->types, ct) == 1) {
    const MsTy ems = ms_ty_args(&hl->cx->program->types, ct)[0];
    const HlMetaCase *mc = hl_active_case_for(hl, ems);
    if (mc == NULL) return MIR_NONE;
    return lower_meta_case_partial_type(hl->cx, mc->enum_ms, mc->case_idx);
  }
  if (ms_ty_is(&hl->cx->program->types, ct, MS_BUILTIN_Partial) &&
      ms_ty_arg_count(&hl->cx->program->types, ct) == 1) {
    const MsTy rms = ms_ty_args(&hl->cx->program->types, ct)[0];
    if (ms_ty_kind(&hl->cx->program->types, rms) != MS_TY_TYPE ||
        ms_ty_builtin(&hl->cx->program->types, rms) != MS_BUILTIN_NONE) return MIR_NONE;
  }
  const MirTy mty = lower_type(hl->cx, hl->subst, li->ty);
  if (mty == MIR_NONE) return MIR_NONE;
  return (li->flags & HIR_LF_BY_REF) != 0 ? mir_ty_ref(hl->cx->module, mty) : mty;
}

static void hl_meta_alloc_local(HirLowerCtx *hl, HirLocal loc, MirTy mty, bool force_slot) {
  hl->local_tys[loc] = mty;
  hl->slots[loc] = MIR_NONE;
  hl->vars[loc] = MIR_NONE;
  if (hl->single_def_ok != NULL) { hl->single_def_ok[loc] = 0; hl->single_def_val[loc] = MIR_NONE; }
  if (mty == MIR_VOID || mty == MIR_NONE) return;
  const HirLocalInfo *li = &hl->hfn->locals.ptr[loc];
  const MsTy ct = li->ty != MS_TY_NONE ? lower_apply_subst(hl->cx, hl->subst, li->ty) : MS_TY_NONE;
  const bool is_partial = ct != MS_TY_NONE && ms_builtin_is_meta_partial(ms_ty_builtin(&hl->cx->program->types, ct));
  const bool use_slot = force_slot || is_partial || (li->flags & HIR_LF_VAR) != 0 ||
                        (hl->needs_slot != NULL && hl->needs_slot[loc] != 0);
  if (use_slot) {
    hl->slots[loc] = mir_b_slot(hl->b, mty);
    if ((li->flags & HIR_LF_FLAG) != 0) mir_b_store(hl->b, hl->slots[loc], mir_b_bconst(hl->b, false));
  } else {
    hl->vars[loc] = mir_b_declare_var(hl->b, mty, mir_needs_drop(hl->cx->module, mty) ? MM_MOVE : MM_BORROW);
    if ((li->flags & HIR_LF_FLAG) != 0) mir_b_def_var(hl->b, hl->vars[loc], mir_b_bconst(hl->b, false));
  }
}

static void hl_collect_place_local(const HirFunc *hfn, HirPlaceId pid, uint8_t *touched) {
  if (pid < hfn->places.len) touched[hfn->places.ptr[pid].root] = 1;
}

static void hl_collect_block_locals(const HirFunc *hfn, HirBlock bi, uint8_t *touched, uint8_t *defined) {
  const HirBlockData *bb = &hfn->blocks.ptr[bi];
  for (size_t si = 0; si < bb->stmts.len; si++) {
    const HirStmt s = bb->stmts.ptr[si];
    if (s.kind == HS_STORAGE_LIVE && s.local < hfn->locals.len) { touched[s.local] = 1; if (defined != NULL) defined[s.local] = 1; }
    if (s.kind == HS_ASSIGN) {
      hl_collect_place_local(hfn, s.dst, touched);
      if (defined != NULL && s.dst < hfn->places.len && hfn->places.ptr[s.dst].proj_len == 0) defined[hfn->places.ptr[s.dst].root] = 1;
      hl_collect_place_local(hfn, s.rvalue.a.place, touched);
      hl_collect_place_local(hfn, s.rvalue.b.place, touched);
      for (uint32_t k = 0; k < s.rvalue.nargs; k++) hl_collect_place_local(hfn, s.rvalue.args[k].place, touched);
    }
    if (s.kind == HS_DROP || s.kind == HS_RELEASE_BOX) {
      hl_collect_place_local(hfn, s.dst, touched);
      if (s.local < hfn->locals.len) touched[s.local] = 1;
    }
    if (s.kind == HS_SET_FLAG && s.local < hfn->locals.len) touched[s.local] = 1;
  }
  const HirTerm t = bb->term;
  hl_collect_place_local(hfn, t.dst, touched);
  if (defined != NULL && t.dst < hfn->places.len && hfn->places.ptr[t.dst].proj_len == 0) defined[hfn->places.ptr[t.dst].root] = 1;
  hl_collect_place_local(hfn, t.value.place, touched);
  for (uint32_t k = 0; k < t.nargs; k++) hl_collect_place_local(hfn, t.args[k].place, touched);
}

static void hl_meta_materialize_blocks(HirLowerCtx *hl, const HirBlock *blocks, uint32_t nblocks, const uint8_t *only_locals) {
  const size_t nloc = hl->hfn->locals.len;
  uint8_t *touched = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
  for (uint32_t i = 0; i < nblocks; i++) hl_collect_block_locals(hl->hfn, blocks[i], touched, NULL);
  for (size_t loc = 0; loc < nloc; loc++) {
    if (!touched[loc]) continue;
    if (only_locals != NULL) {
      if (!only_locals[loc]) continue;
    } else if (hl->local_tys[loc] != MIR_NONE) {
      continue;
    }
    const MirTy mty = hl_meta_resolve_local_mty(hl, (HirLocal)loc);
    if (mty != MIR_NONE) hl_meta_alloc_local(hl, (HirLocal)loc, mty, false);
  }
  /* Resolve any iterator locals (HRV_ITER_INIT / HRV_ITER_NEXT) whose types just became concrete. */
  for (uint32_t i = 0; i < nblocks; i++) {
    const HirBlockData *bb = &hl->hfn->blocks.ptr[blocks[i]];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && (s.rvalue.kind == HRV_ITER_INIT || s.rvalue.kind == HRV_ITER_NEXT) &&
          s.dst < hl->hfn->places.len) {
        const HirLocal root = hl->hfn->places.ptr[s.dst].root;
        if (only_locals != NULL && !only_locals[root]) continue;
        if (hl->local_tys[root] == MIR_NONE || hl->local_tys[root] == MIR_VOID || only_locals != NULL) {
          hl_resolve_iter_stmt(hl, s);
        }
      }
    }
  }
}

/* ---- TypeInfo[T] classification & HT_SWITCH specialization ---- */

typedef struct HlTypeInfoClass {
  const char *case_name;
  MsTy type_args[2];
  uint32_t ntype_args;
  uint32_t array_len;
} HlTypeInfoClass;

static HlTypeInfoClass hl_classify_type(Lower *cx, MsTy ty) {
  const MsTyTable *t = &cx->program->types;
  ty = ms_ty_unref(t, ty);
  const MsBuiltin b = ms_ty_builtin(t, ty);
  const MsTyKind k = ms_ty_kind(t, ty);
  if (b == MS_BUILTIN_Void) return (HlTypeInfoClass){.case_name = "Void"};
  if (b == MS_BUILTIN_Bool) return (HlTypeInfoClass){.case_name = "Bool"};
  if (ms_builtin_is_int(b)) return (HlTypeInfoClass){.case_name = "Int"};
  if (ms_builtin_is_float(b)) return (HlTypeInfoClass){.case_name = "Float"};
  if (b == MS_BUILTIN_String) return (HlTypeInfoClass){.case_name = "String"};
  if (b == MS_BUILTIN_Bytes) return (HlTypeInfoClass){.case_name = "Bytes"};
  if (b == MS_BUILTIN_Nullable && ms_ty_arg_count(t, ty) == 1) {
    return (HlTypeInfoClass){.case_name = "Optional", .type_args = {ms_ty_args(t, ty)[0]}, .ntype_args = 1};
  }
  if (b == MS_BUILTIN_List && ms_ty_arg_count(t, ty) == 1) {
    return (HlTypeInfoClass){.case_name = "List", .type_args = {ms_ty_args(t, ty)[0]}, .ntype_args = 1};
  }
  uint32_t alen = 0;
  MsTy aelem = MS_TY_NONE;
  if (ms_ty_array(t, ty, &alen, &aelem)) {
    return (HlTypeInfoClass){.case_name = "Array", .type_args = {aelem}, .ntype_args = 1, .array_len = alen};
  }
  if (b == MS_BUILTIN_Map && ms_ty_arg_count(t, ty) == 2) {
    return (HlTypeInfoClass){.case_name = "Map", .type_args = {ms_ty_args(t, ty)[0], ms_ty_args(t, ty)[1]}, .ntype_args = 2};
  }
  if (b == MS_BUILTIN_Set && ms_ty_arg_count(t, ty) == 1) {
    return (HlTypeInfoClass){.case_name = "Set", .type_args = {ms_ty_args(t, ty)[0]}, .ntype_args = 1};
  }
  if (b == MS_BUILTIN_Shared && ms_ty_arg_count(t, ty) == 1) {
    return (HlTypeInfoClass){.case_name = "Shared", .type_args = {ms_ty_args(t, ty)[0]}, .ntype_args = 1};
  }
  if (k == MS_TY_FUNCTION) return (HlTypeInfoClass){.case_name = "Function"};
  if (k == MS_TY_CONTRACT) return (HlTypeInfoClass){.case_name = "Interface"};
  if (k == MS_TY_NATIVE) return (HlTypeInfoClass){.case_name = "Opaque"};
  const MsDef *def = ms_check_def_of(cx->program, ty);
  if (def != NULL && ms_check_def_opaque(cx->program, def)) return (HlTypeInfoClass){.case_name = "Opaque"};
  if (k == MS_TY_TYPE) {
    const MsDecl *decl = def != NULL && def->symbol != 0 ? cx->program->symbols.ptr[def->symbol].decl : NULL;
    if (b == MS_BUILTIN_Simd || (decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union)) {
      return (HlTypeInfoClass){.case_name = "Opaque"};
    }
    return (HlTypeInfoClass){.case_name = "Record"};
  }
  if (k == MS_TY_ALTERNATIVE) return (HlTypeInfoClass){.case_name = "Enum"};
  return (HlTypeInfoClass){.case_name = "Opaque"};
}

bool hl_is_meta_switch(const HirLowerCtx *hl, const HirTerm *t) {
  if (t->expr == NULL || t->expr->kind != MS_E_MATCH || t->expr->u.match.scrutinee == NULL) return false;
  const MsTy scrut = ms_facts_type(hl->facts, t->expr->u.match.scrutinee->id);
  return scrut != MS_TY_NONE && ms_ty_is(&hl->cx->program->types, scrut, MS_BUILTIN_TypeInfo) &&
         ms_ty_arg_count(&hl->cx->program->types, scrut) == 1;
}

static MsName hl_pat_case_name(const MsArmPat *pat) {
  if (pat->path == NULL) return MS_NAME_EMPTY;
  if (pat->path->kind == MS_E_NAME) return pat->path->u.sym;
  if (pat->path->kind == MS_E_MEMBER) return pat->path->u.member.name;
  return MS_NAME_EMPTY;
}

bool hl_emit_meta_switch(HirLowerCtx *hl, const HirTerm *t) {
  const MsTyTable *types = &hl->cx->program->types;
  const MsTy raw_scrut = ms_facts_type(hl->facts, t->expr->u.match.scrutinee->id);
  const MsTy target = lower_apply_subst(hl->cx, hl->subst, ms_ty_args(types, raw_scrut)[0]);
  const HlTypeInfoClass cls = hl_classify_type(hl->cx, target);
  HirBlock chosen_bb = t->target;
  const MsArmPat *matched_pat = NULL;
  MsArmPat pat_copy = {0};
  for (uint32_t i = 0; i < t->narms; i++) {
    const HirSwitchArm sw = t->arms[i];
    const MsArm *arm = t->expr->u.match.arms.ptr[sw.arm_index];
    const uint32_t p0 = sw.alt_index != UINT32_MAX ? sw.alt_index : 0u;
    const uint32_t p1 = sw.alt_index != UINT32_MAX ? sw.alt_index + 1u : ms_arm_pat_count(arm);
    for (uint32_t p = p0; p < p1; p++) {
      const MsArmPat pat = ms_arm_pat_at(arm, p);
      const MsName cname = hl_pat_case_name(&pat);
      const MsSpan cspan = ms_names_span(hl->cx->program->names, cname);
      if (ms_span_is_text(cspan, "_") || ms_span_is_text(cspan, cls.case_name)) {
        chosen_bb = sw.target;
        pat_copy = pat;
        matched_pat = &pat_copy;
        goto found_arm;
      }
    }
  }
found_arm:
  /* Bind any TypeArg pattern variables (Elem, Key, Val) into hl->subst. */
  if (matched_pat != NULL && cls.ntype_args > 0) {
    MsTy bvars[4], bargs[4];
    uint32_t nb = 0, ta_i = 0;
    for (uint32_t k = 0; k < matched_pat->bindings.len && ta_i < cls.ntype_args; k++) {
      const MsArmBinding ab = matched_pat->bindings.ptr[k];
      const MsRef *abr = ms_facts_ref(hl->facts, ab.id);
      if (abr != NULL && abr->kind == MS_REF_TYPE) {
        const MsTy bvar = ms_facts_type(hl->facts, ab.id);
        if (bvar != MS_TY_NONE && ms_ty_kind(types, bvar) == MS_TY_VARIABLE && nb < 4) {
          bvars[nb] = bvar;
          bargs[nb] = cls.type_args[ta_i];
          nb++;
        }
        ta_i++;
      }
    }
    if (nb > 0) hl->subst = hl_extend_subst(hl, bvars, bargs, nb);
  }
  /* Record switch scrutinee -> concrete target for Array(Elem, len) / Opaque(name) payload reads. */
  if (t->value.place < hl->hfn->places.len) {
    const HirLocal sroot = hl->hfn->places.ptr[t->value.place].root;
    HlMetaSwitchVal *arr = MS_ARENA_NEW_ARRAY(hl->scratch, HlMetaSwitchVal, hl->meta_switch_len + 1);
    if (hl->meta_switch_len > 0) __builtin_memcpy(arr, hl->meta_switches, hl->meta_switch_len * sizeof *arr);
    arr[hl->meta_switch_len] = (HlMetaSwitchVal){.scrut_root = sroot, .target_ms = target, .array_len = cls.array_len};
    hl->meta_switches = arr;
    hl->meta_switch_len++;
  }
  /* Materialize any locals in the chosen arm whose types depended on Elem/Key/Val or Partial[T]. */
  if (chosen_bb < hl->hfn->blocks.len) {
    const size_t nblk = hl->hfn->blocks.len;
    uint8_t *vis = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nblk);
    HirBlock *queue = MS_ARENA_NEW_ARRAY(hl->scratch, HirBlock, nblk);
    uint32_t qh = 0, qt = 0;
    vis[chosen_bb] = 1;
    queue[qt++] = chosen_bb;
    while (qh < qt) {
      const HirBlock cur = queue[qh++];
      const HirTerm *ct = &hl->hfn->blocks.ptr[cur].term;
      const uint32_t ns = hir_term_succ_count(ct);
      for (uint32_t s = 0; s < ns; s++) {
        const HirBlock sb = hir_term_succ_at(ct, s);
        if (sb < nblk && !vis[sb]) { vis[sb] = 1; queue[qt++] = sb; }
      }
    }
    hl_meta_materialize_blocks(hl, queue, qt, NULL);
    hl->mir_reachable[chosen_bb] = 1;
  }
  mir_b_jmp(hl->b, hl->mblocks[chosen_bb]);
  return true;
}

bool hl_load_meta_place(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty, MirValue *out_val) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  if (p.proj_len == 0) return false;
  for (uint32_t i = hl->meta_switch_len; i > 0; i--) {
    const HlMetaSwitchVal ms = hl->meta_switches[i - 1];
    if (ms.scrut_root != p.root) continue;
    const MsTy pty = p.ty;
    if (pty != MS_TY_NONE && ms_ty_is(&hl->cx->program->types, pty, MS_BUILTIN_UInt64)) {
      if (out_ty != NULL) *out_ty = MIR_UINT64;
      *out_val = mir_b_emit0(hl->b, MOP_Const, mir_imm_int((int64_t)ms.array_len), MIR_UINT64);
      return true;
    }
    if (pty != MS_TY_NONE && ms_ty_is(&hl->cx->program->types, pty, MS_BUILTIN_String)) {
      const MsSpan nm = ms_names_span(hl->cx->program->names, ms_ty_row(&hl->cx->program->types, ms.target_ms)->name);
      if (out_ty != NULL) *out_ty = MIR_STR;
      *out_val = mir_b_str_lit(hl->b, nm);
      return true;
    }
  }
  return false;
}

/* ---- HirMetaLoop unrolling ---- */

const HirMetaLoop *hl_find_meta_loop_head(const HirFunc *hfn, HirBlock bb) {
  for (size_t i = 0; i < hfn->meta_loops.len; i++) {
    if (hfn->meta_loops.ptr[i].head_bb == bb) return &hfn->meta_loops.ptr[i];
  }
  return NULL;
}

static uint32_t hl_collect_loop_blocks(MsArena *scratch, const HirFunc *hfn, const HirMetaLoop *loop, uint8_t *in_loop,
                                       HirBlock *order) {
  const size_t nblk = hfn->blocks.len;
  uint8_t *vis = MS_ARENA_NEW_ARRAY(scratch, uint8_t, nblk);
  HirBlock *q = MS_ARENA_NEW_ARRAY(scratch, HirBlock, nblk);
  uint32_t qh = 0, qt = 0;
  vis[loop->body_bb] = 1;
  q[qt++] = loop->body_bb;
  while (qh < qt) {
    const HirBlock cur = q[qh++];
    in_loop[cur] = 1;
    const HirTerm *t = &hfn->blocks.ptr[cur].term;
    const uint32_t ns = hir_term_succ_count(t);
    for (uint32_t s = 0; s < ns; s++) {
      const HirBlock sb = hir_term_succ_at(t, s);
      if (sb >= nblk || sb == loop->step_bb || sb == loop->exit_bb || sb == loop->head_bb || vis[sb]) continue;
      vis[sb] = 1;
      q[qt++] = sb;
    }
  }
  /* Order internal blocks in global RPO order so every definition precedes its uses. */
  HirBlock *rpo = MS_ARENA_NEW_ARRAY(scratch, HirBlock, nblk);
  const uint32_t nrpo = hir_compute_rpo(hfn, rpo);
  uint32_t count = 0;
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    if (in_loop[rpo[ri]]) order[count++] = rpo[ri];
  }
  return count;
}

bool hl_unroll_meta_loop(HirLowerCtx *hl, const HirMetaLoop *loop) {
  const HirFunc *hfn = hl->hfn;
  const size_t nblk = hfn->blocks.len;
  const size_t nloc = hfn->locals.len;
  const MsTyTable *types = &hl->cx->program->types;

  uint8_t *in_loop = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nblk);
  HirBlock *body_order = MS_ARENA_NEW_ARRAY(hl->scratch, HirBlock, nblk);
  const uint32_t nbody = hl_collect_loop_blocks(hl->scratch, hfn, loop, in_loop, body_order);
  if (hl->meta_handled_bb != NULL) {
    hl->meta_handled_bb[loop->head_bb] = 1;
    hl->meta_handled_bb[loop->step_bb] = 1;
    for (uint32_t i = 0; i < nbody; i++) hl->meta_handled_bb[body_order[i]] = 1;
  }

  /* Determine concrete iteration count & owner descriptor. */
  const MsTy iter_ms = lower_apply_subst(hl->cx, hl->subst, loop->iter_ty);
  const MsTy arg0 = ms_ty_arg_count(types, iter_ms) >= 1 ? ms_ty_args(types, iter_ms)[0] : MS_TY_NONE;
  uint32_t count = 0;
  bool is_case_fields = false;
  MsTy owner_ms = arg0;
  uint32_t active_case_idx = 0;
  const MsDef *def = NULL;
  if (loop->is_cases) {
    def = ms_check_def_of(hl->cx->program, owner_ms);
    count = def != NULL ? (uint32_t)def->cases.len : 0;
  } else if (ms_ty_is(types, arg0, MS_BUILTIN_CasePayload) && ms_ty_arg_count(types, arg0) == 1) {
    is_case_fields = true;
    owner_ms = ms_ty_args(types, arg0)[0];
    const HlMetaCase *mc = hl_active_case_for(hl, owner_ms);
    def = ms_check_def_of(hl->cx->program, owner_ms);
    if (mc != NULL && def != NULL && mc->case_idx < def->cases.len) {
      active_case_idx = mc->case_idx;
      count = (uint32_t)def->cases.ptr[active_case_idx].fields.len;
    }
  } else {
    def = ms_check_def_of(hl->cx->program, owner_ms);
    count = def != NULL ? (uint32_t)def->fields.len : 0;
  }

  if (count == 0) {
    mir_b_jmp(hl->b, hl->mblocks[loop->exit_bb]);
    hl->mir_reachable[loop->exit_bb] = 1;
    return true;
  }

  /* Classify locals defined exclusively inside this loop vs outer locals. */
  uint8_t *in_touched = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
  uint8_t *in_defined = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
  uint8_t *out_touched = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
  for (uint32_t i = 0; i < nbody; i++) hl_collect_block_locals(hfn, body_order[i], in_touched, in_defined);
  for (size_t bi = 0; bi < nblk; bi++) {
    if (bi == loop->head_bb || bi == loop->step_bb || in_loop[bi]) continue;
    hl_collect_block_locals(hfn, (HirBlock)bi, out_touched, NULL);
  }
  uint8_t *loop_only = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
  for (size_t loc = 0; loc < nloc; loc++) {
    if (loc < hfn->nparams) continue;
    if (in_defined[loc] && !out_touched[loc]) loop_only[loc] = 1;
    else if (in_defined[loc] && hl->single_def_ok != NULL) {
      hl->single_def_ok[loc] = 0;
      hl->single_def_val[loc] = MIR_NONE;
    }
  }

  const MsTy fvar = (!loop->is_cases && ms_ty_arg_count(types, loop->elem_ty) == 2)
                        ? ms_ty_args(types, loop->elem_ty)[1]
                        : MS_TY_NONE;

  /* Save outer lowering arrays that each unrolled iteration overrides. */
  const LowerSubst *saved_subst = hl->subst;
  MirBlock *saved_mblocks = hl->mblocks;
  uint8_t *saved_reach = hl->mir_reachable;
  MirValue *saved_slots = hl->slots;
  MirVar *saved_vars = hl->vars;
  MirTy *saved_ltys = hl->local_tys;
  uint8_t *saved_bor = hl->borrowed_local;
  uint8_t *saved_nonown = hl->non_owning_local;
  uint8_t *saved_ow = hl->owned_written;
  uint8_t *saved_handled = hl->meta_handled_bb;
  const uint32_t saved_mf = hl->meta_field_len;
  const uint32_t saved_mc = hl->meta_case_len;
  const uint32_t saved_ms = hl->meta_switch_len;

  const MirBlock outer_exit = saved_mblocks[loop->exit_bb];
  bool exit_reached = false;
  bool ok = true;

  for (uint32_t it = 0; it < count && ok; it++) {
    const MirBlock iter_entry = mir_b_new_block(hl->b);
    const MirBlock iter_step = (it + 1 < count) ? mir_b_new_block(hl->b) : outer_exit;
    mir_b_jmp(hl->b, iter_entry);
    mir_b_seal_block(hl->b, iter_entry);
    mir_b_switch_to(hl->b, iter_entry);

    /* Fresh copies of per-iteration tables sharing outer locals' slots/vars. */
    MirBlock *it_mblocks = MS_ARENA_NEW_ARRAY(hl->scratch, MirBlock, nblk);
    uint8_t *it_reach = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nblk);
    uint8_t *it_handled = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nblk);
    __builtin_memcpy(it_mblocks, saved_mblocks, nblk * sizeof *it_mblocks);
    for (uint32_t i = 0; i < nbody; i++) it_mblocks[body_order[i]] = mir_b_new_block(hl->b);
    it_mblocks[loop->step_bb] = iter_step;
    it_mblocks[loop->exit_bb] = outer_exit;
    it_reach[loop->body_bb] = 1;

    MirValue *it_slots = MS_ARENA_NEW_ARRAY(hl->scratch, MirValue, nloc + 1);
    MirVar *it_vars = MS_ARENA_NEW_ARRAY(hl->scratch, MirVar, nloc + 1);
    MirTy *it_ltys = MS_ARENA_NEW_ARRAY(hl->scratch, MirTy, nloc + 1);
    uint8_t *it_bor = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
    uint8_t *it_nonown = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
    uint8_t *it_ow = MS_ARENA_NEW_ARRAY(hl->scratch, uint8_t, nloc + 1);
    __builtin_memcpy(it_slots, saved_slots, (nloc + 1) * sizeof *it_slots);
    __builtin_memcpy(it_vars, saved_vars, (nloc + 1) * sizeof *it_vars);
    __builtin_memcpy(it_ltys, saved_ltys, (nloc + 1) * sizeof *it_ltys);
    __builtin_memcpy(it_bor, saved_bor, (nloc + 1) * sizeof *it_bor);
    __builtin_memcpy(it_nonown, saved_nonown, (nloc + 1) * sizeof *it_nonown);
    __builtin_memcpy(it_ow, saved_ow, (nloc + 1) * sizeof *it_ow);

    hl->mblocks = it_mblocks;
    hl->mir_reachable = it_reach;
    hl->meta_handled_bb = it_handled;
    hl->slots = it_slots;
    hl->vars = it_vars;
    hl->local_tys = it_ltys;
    hl->borrowed_local = it_bor;
    hl->non_owning_local = it_nonown;
    hl->owned_written = it_ow;
    hl->subst = saved_subst;
    hl->meta_field_len = saved_mf;
    hl->meta_case_len = saved_mc;
    hl->meta_switch_len = saved_ms;

    if (loop->is_cases) {
      HlMetaCase *carr = MS_ARENA_NEW_ARRAY(hl->scratch, HlMetaCase, saved_mc + 1);
      if (saved_mc > 0) __builtin_memcpy(carr, hl->meta_cases, saved_mc * sizeof *carr);
      carr[saved_mc] = (HlMetaCase){.loop_var = loop->loop_var, .enum_ms = owner_ms, .case_idx = it};
      hl->meta_cases = carr;
      hl->meta_case_len = saved_mc + 1;
    } else {
      const MsTy raw_fty = is_case_fields ? def->cases.ptr[active_case_idx].fields.ptr[it].ty : def->fields.ptr[it].ty;
      const MsTy fty = ms_check_part_type(hl->cx->program, owner_ms, def, raw_fty);
      HlMetaField *farr = MS_ARENA_NEW_ARRAY(hl->scratch, HlMetaField, saved_mf + 1);
      if (saved_mf > 0) __builtin_memcpy(farr, hl->meta_fields, saved_mf * sizeof *farr);
      farr[saved_mf] = (HlMetaField){.loop_var = loop->loop_var, .owner_ms = owner_ms, .case_idx = active_case_idx,
                                     .field_idx = it, .field_ms = fty, .is_case = is_case_fields};
      hl->meta_fields = farr;
      hl->meta_field_len = saved_mf + 1;
      if (fvar != MS_TY_NONE) hl->subst = hl_extend_subst(hl, &fvar, &fty, 1);
    }

    /* Freshly allocate all loop-internal locals in iter_entry (dominates the whole iteration). */
    for (size_t loc = 0; loc < nloc; loc++) {
      if (!loop_only[loc]) continue;
      it_bor[loc] = 0;
      it_nonown[loc] = 0;
      it_ow[loc] = 0;
      it_ltys[loc] = MIR_NONE;
      it_slots[loc] = MIR_NONE;
      it_vars[loc] = MIR_NONE;
    }
    hl_meta_materialize_blocks(hl, body_order, nbody, loop_only);
    mir_b_jmp(hl->b, it_mblocks[loop->body_bb]);
    mir_b_seal_block(hl->b, it_mblocks[loop->body_bb]);

    uint32_t *it_pred = MS_ARENA_NEW_ARRAY(hl->scratch, uint32_t, nblk);
    for (uint32_t i = 0; i < nbody; i++) {
      const HirTerm *bt = &hfn->blocks.ptr[body_order[i]].term;
      const uint32_t ns = hir_term_succ_count(bt);
      for (uint32_t s = 0; s < ns; s++) {
        const HirBlock sb = hir_term_succ_at(bt, s);
        if (sb < nblk && sb != loop->body_bb) it_pred[sb]++;
      }
    }

    for (uint32_t i = 0; i < nbody && ok; i++) {
      const HirBlock bi = body_order[i];
      if (it_handled[bi]) continue;
      const HirMetaLoop *inner = hl_find_meta_loop_head(hfn, bi);
      mir_b_switch_to(hl->b, it_mblocks[bi]);
      if (inner != NULL && it_reach[bi]) {
        ok = hl_unroll_meta_loop(hl, inner);
        if (inner->exit_bb < nblk && it_pred[inner->exit_bb] > 0 && --it_pred[inner->exit_bb] == 0) {
          mir_b_seal_block(hl->b, it_mblocks[inner->exit_bb]);
        }
        continue;
      }
      ok = hl_lower_block(hl, bi);
      const HirTerm *bt = &hfn->blocks.ptr[bi].term;
      const uint32_t ns = hir_term_succ_count(bt);
      for (uint32_t s = 0; s < ns; s++) {
        const HirBlock sb = hir_term_succ_at(bt, s);
        if (sb < nblk && it_pred[sb] > 0 && --it_pred[sb] == 0) mir_b_seal_block(hl->b, it_mblocks[sb]);
      }
    }
    for (uint32_t i = 0; i < nbody; i++) mir_b_seal_block(hl->b, it_mblocks[body_order[i]]);
    if (it_reach[loop->exit_bb]) exit_reached = true;
    if (it + 1 < count) {
      mir_b_seal_block(hl->b, iter_step);
      mir_b_switch_to(hl->b, iter_step);
      if (!it_reach[loop->step_bb]) {
        mir_b_unreachable(hl->b);
        break;
      }
    } else if (it_reach[loop->step_bb]) {
      exit_reached = true;
    }
  }

  hl->subst = saved_subst;
  hl->mblocks = saved_mblocks;
  hl->mir_reachable = saved_reach;
  hl->slots = saved_slots;
  hl->vars = saved_vars;
  hl->local_tys = saved_ltys;
  hl->borrowed_local = saved_bor;
  hl->non_owning_local = saved_nonown;
  hl->owned_written = saved_ow;
  hl->meta_handled_bb = saved_handled;
  hl->meta_field_len = saved_mf;
  hl->meta_case_len = saved_mc;
  hl->meta_switch_len = saved_ms;
  if (exit_reached) saved_reach[loop->exit_bb] = 1;
  return ok;
}

