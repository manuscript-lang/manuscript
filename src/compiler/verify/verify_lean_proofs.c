/* compiler/verify/verify_lean_proofs.c: emits Lean 4 record/alternative types, topological lifted
 * functions, `verify`/`invariant`/`transition`/`constructor`/`faultFree` theorems, and `verifyReport`. */
#include "compiler/verify/verify_internal.h"

#include <stdio.h>

MsVerifyCollKind ms_verify_coll_kind(const MirModule *m, uint32_t tid) {
  if (tid >= m->type_defs.len) return MS_VC_NONE;
  const MirTypeDef *td = &m->type_defs.ptr[tid];
  if (td->bytes) return MS_VC_BYTES;
  if (td->seq_elem1 != 0) return MS_VC_LIST;
  if (td->map_key1 != 0) return td->map_val1 != 0 ? MS_VC_MAP : MS_VC_SET;
  return MS_VC_NONE;
}

static bool is_liftable_ty_rec(const MirModule *m, MirTy ty, uint8_t *vis_rec, uint8_t *vis_alt);

static bool is_liftable_record_rec(const MirModule *m, uint32_t tid, uint8_t *vis_rec, uint8_t *vis_alt) {
  if (tid >= m->type_defs.len || vis_rec[tid] != 0) return false;
  const MirTypeDef *td = &m->type_defs.ptr[tid];
  const MsVerifyCollKind ck = ms_verify_coll_kind(m, tid);
  if (ck != MS_VC_NONE) {
    vis_rec[tid] = 1;
    bool ok = true;
    if (ck == MS_VC_LIST) ok = is_liftable_ty_rec(m, (MirTy)(td->seq_elem1 - 1), vis_rec, vis_alt);
    else if (ck == MS_VC_SET) ok = is_liftable_ty_rec(m, (MirTy)(td->map_key1 - 1), vis_rec, vis_alt);
    else if (ck == MS_VC_MAP) {
      ok = is_liftable_ty_rec(m, (MirTy)(td->map_key1 - 1), vis_rec, vis_alt) &&
           is_liftable_ty_rec(m, (MirTy)(td->map_val1 - 1), vis_rec, vis_alt);
    }
    vis_rec[tid] = 0;
    return ok;
  }
  if (td->opaque || td->native || td->c_struct || td->c_union || td->shared_elem1) {
    return false;
  }
  vis_rec[tid] = 1;
  bool ok = true;
  for (uint32_t i = 0; i < td->nfields; i++) {
    if (!is_liftable_ty_rec(m, td->fields[i].ty, vis_rec, vis_alt)) {
      ok = false;
      break;
    }
  }
  vis_rec[tid] = 0;
  return ok;
}

static bool is_liftable_alt_rec(const MirModule *m, uint32_t aid, uint8_t *vis_rec, uint8_t *vis_alt) {
  if (aid >= m->alts.len || vis_alt[aid] != 0) return false;
  const MirAltDef *ad = &m->alts.ptr[aid];
  if (ad->opaque) return false;
  vis_alt[aid] = 1;
  bool ok = true;
  for (uint32_t c = 0; ok && c < ad->ncases; c++) {
    for (uint32_t f = 0; f < ad->cases[c].nfields; f++) {
      if (ad->std == MSTD_RESULT && c == 1) continue;
      if (!is_liftable_ty_rec(m, ad->cases[c].fields[f].ty, vis_rec, vis_alt)) {
        ok = false;
        break;
      }
    }
  }
  vis_alt[aid] = 0;
  return ok;
}

static bool is_liftable_ty_rec(const MirModule *m, MirTy ty, uint8_t *vis_rec, uint8_t *vis_alt) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  switch ((MirTyKind)d->kind) {
  case MK_VOID:
  case MK_BOOL:
  case MK_INT:
  case MK_INT8:
  case MK_INT16:
  case MK_INT32:
  case MK_UINT8:
  case MK_UINT16:
  case MK_UINT32:
  case MK_UINT64:
  case MK_STR:
    return true;
  case MK_TYPE:
    return is_liftable_record_rec(m, d->id, vis_rec, vis_alt);
  case MK_ALTERNATIVE:
    return is_liftable_alt_rec(m, d->id, vis_rec, vis_alt);
  default:
    return false;
  }
}

bool ms_verify_is_liftable_record(const MirModule *m, uint32_t tid) {
  MsArena tmp = ms_arena_new();
  uint8_t *vis_rec = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->type_defs.len + 1);
  uint8_t *vis_alt = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->alts.len + 1);
  const bool ok = is_liftable_record_rec(m, tid, vis_rec, vis_alt);
  ms_arena_free(&tmp);
  return ok;
}

bool ms_verify_is_liftable_alt(const MirModule *m, uint32_t aid) {
  MsArena tmp = ms_arena_new();
  uint8_t *vis_rec = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->type_defs.len + 1);
  uint8_t *vis_alt = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->alts.len + 1);
  const bool ok = is_liftable_alt_rec(m, aid, vis_rec, vis_alt);
  ms_arena_free(&tmp);
  return ok;
}

bool ms_verify_is_liftable_ty(const MirModule *m, MirTy ty) {
  MsArena tmp = ms_arena_new();
  uint8_t *vis_rec = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->type_defs.len + 1);
  uint8_t *vis_alt = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->alts.len + 1);
  const bool ok = is_liftable_ty_rec(m, ty, vis_rec, vis_alt);
  ms_arena_free(&tmp);
  return ok;
}

static bool is_int_ty_proof(const MirModule *m, MirTy ty) {
  const MirTyKind k = (MirTyKind)mir_ty_data(m, mir_ty_unscoped(ty))->kind;
  return k == MK_INT || k == MK_INT8 || k == MK_INT16 || k == MK_INT32 ||
         k == MK_UINT8 || k == MK_UINT16 || k == MK_UINT32 || k == MK_UINT64;
}

void ms_verify_emit_lean_type(const MirModule *m, MirTy ty, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  switch ((MirTyKind)d->kind) {
  case MK_VOID: ms_strbuild_append_text(out, "Unit"); return;
  case MK_BOOL: ms_strbuild_append_text(out, "Bool"); return;
  case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64:
    ms_strbuild_append_text(out, "Int"); return;
  case MK_STR: ms_strbuild_append_text(out, "(List UInt8)"); return;
  case MK_TYPE: {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    const MsVerifyCollKind ck = ms_verify_coll_kind(m, d->id);
    if (ck == MS_VC_BYTES) {
      ms_strbuild_append_text(out, "(List UInt8)");
    } else if (ck == MS_VC_LIST) {
      ms_strbuild_append_text(out, "(List ");
      ms_verify_emit_lean_type(m, (MirTy)(td->seq_elem1 - 1), out);
      ms_strbuild_append_byte(out, ')');
    } else if (ck == MS_VC_SET) {
      ms_strbuild_append_text(out, "(MsSet ");
      ms_verify_emit_lean_type(m, (MirTy)(td->map_key1 - 1), out);
      ms_strbuild_append_byte(out, ')');
    } else if (ck == MS_VC_MAP) {
      ms_strbuild_append_text(out, "(MsMap ");
      ms_verify_emit_lean_type(m, (MirTy)(td->map_key1 - 1), out);
      ms_strbuild_append_byte(out, ' ');
      ms_verify_emit_lean_type(m, (MirTy)(td->map_val1 - 1), out);
      ms_strbuild_append_byte(out, ')');
    } else {
      ms_strbuild_printf(out, "MsRec_%u", d->id);
    }
    return;
  }
  case MK_ALTERNATIVE: ms_strbuild_printf(out, "MsAlt_%u", d->id); return;
  default: ms_strbuild_append_text(out, "Unit"); return;
  }
}

static bool emit_range_prop_rec(const MirModule *m, MirTy ty, MsSpan expr, bool *any, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  if (is_int_ty_proof(m, ty)) {
    if (*any) ms_strbuild_append_text(out, " ∧ ");
    ms_strbuild_printf(out, "MirTyKind.inRange %s (%.*s)", ms_lean_ty_kind(m, ty), (int)expr.len, expr.ptr);
    *any = true;
    return true;
  }
  if (d->kind == MK_TYPE && ms_verify_coll_kind(m, d->id) == MS_VC_NONE && ms_verify_is_liftable_record(m, d->id)) {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    for (uint32_t i = 0; i < td->nfields; i++) {
      MsStrBuild sub = ms_strbuild_new();
      ms_strbuild_printf(&sub, "(%.*s).f_%u", (int)expr.len, expr.ptr, i);
      (void)emit_range_prop_rec(m, td->fields[i].ty, ms_strbuild_span(&sub), any, out);
      ms_strbuild_free(&sub);
    }
    return *any;
  }
  return false;
}

void ms_verify_emit_range_prop(const MirModule *m, MirTy ty, const char *expr, MsStrBuild *out) {
  bool any = false;
  (void)emit_range_prop_rec(m, ty, ms_span_of_text(expr), &any, out);
  if (!any) ms_strbuild_append_text(out, "True");
}

void ms_verify_emit_default_val(const MirModule *m, MirTy ty, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  switch ((MirTyKind)d->kind) {
  case MK_VOID: ms_strbuild_append_text(out, "()"); return;
  case MK_BOOL: ms_strbuild_append_text(out, "false"); return;
  case MK_INT: case MK_INT8: case MK_INT16: case MK_INT32:
  case MK_UINT8: case MK_UINT16: case MK_UINT32: case MK_UINT64:
    ms_strbuild_append_text(out, "(0 : Int)"); return;
  case MK_STR: ms_strbuild_append_text(out, "([] : List UInt8)"); return;
  case MK_TYPE: {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    const MsVerifyCollKind ck = ms_verify_coll_kind(m, d->id);
    if (ck == MS_VC_SET) {
      ms_strbuild_append_text(out, "(MsSet.empty : ");
      ms_verify_emit_lean_type(m, ty, out);
      ms_strbuild_append_byte(out, ')');
      return;
    }
    if (ck == MS_VC_MAP) {
      ms_strbuild_append_text(out, "(MsMap.empty : ");
      ms_verify_emit_lean_type(m, ty, out);
      ms_strbuild_append_byte(out, ')');
      return;
    }
    if (ck != MS_VC_NONE) {
      ms_strbuild_append_text(out, "([] : ");
      ms_verify_emit_lean_type(m, ty, out);
      ms_strbuild_append_byte(out, ')');
      return;
    }
    ms_strbuild_printf(out, "(MsRec_%u.mk", d->id);
    for (uint32_t i = 0; i < td->nfields; i++) {
      ms_strbuild_append_byte(out, ' ');
      ms_verify_emit_default_val(m, td->fields[i].ty, out);
    }
    ms_strbuild_append_byte(out, ')');
    return;
  }
  case MK_ALTERNATIVE: {
    const MirAltDef *ad = &m->alts.ptr[d->id];
    ms_strbuild_printf(out, "(MsAlt_%u.c_0", d->id);
    if (ad->ncases > 0) {
      for (uint32_t i = 0; i < ad->cases[0].nfields; i++) {
        ms_strbuild_append_byte(out, ' ');
        ms_verify_emit_default_val(m, ad->cases[0].fields[i].ty, out);
      }
    }
    ms_strbuild_append_byte(out, ')');
    return;
  }
  default: ms_strbuild_append_text(out, "()"); return;
  }
}

uint32_t ms_verify_func_line(const MirFunc *fn) {
  if (fn->loc.line > 0) return fn->loc.line;
  for (size_t b = 0; b < fn->blocks.len; b++) {
    const MirBlockData *blk = &fn->blocks.ptr[b];
    for (size_t i = 0; i < blk->insts.len; i++) {
      if (blk->insts.ptr[i].loc.line > 0) return blk->insts.ptr[i].loc.line;
    }
    if (blk->term_loc.line > 0) return blk->term_loc.line;
  }
  return 1;
}

static bool matches_filter(const MirModule *m, const MirFunc *fn, MsSpan filter) {
  if (filter.len == 0) return true;
  if (fn->loc.file >= m->files.len) return false;
  size_t at = 0;
  return ms_span_find(m->files.ptr[fn->loc.file], filter, &at);
}

static void topo_dfs(const MirModule *m, uint32_t fi, uint8_t *vis, uint32_t *order, uint32_t *count) {
  if (vis[fi] != 0) return;
  vis[fi] = 1;
  const MirFunc *fn = &m->funcs.ptr[fi];
  for (size_t b = 0; b < fn->blocks.len; b++) {
    const MirBlockData *blk = &fn->blocks.ptr[b];
    for (size_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      if (mir_call_fn(in) && in->imm.a < m->funcs.len && vis[in->imm.a] == 0) {
        topo_dfs(m, in->imm.a, vis, order, count);
      }
    }
  }
  vis[fi] = 2;
  order[(*count)++] = fi;
}

static void emit_one_rec(const MirModule *m, uint32_t tid, uint8_t *vis_rec, uint8_t *vis_alt, MsStrBuild *out);
static void emit_one_alt(const MirModule *m, uint32_t aid, uint8_t *vis_rec, uint8_t *vis_alt, MsStrBuild *out);

static void emit_type_deps(const MirModule *m, MirTy ty, uint8_t *vis_rec, uint8_t *vis_alt, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  if (d->kind == MK_TYPE) emit_one_rec(m, d->id, vis_rec, vis_alt, out);
  else if (d->kind == MK_ALTERNATIVE) emit_one_alt(m, d->id, vis_rec, vis_alt, out);
}

static void emit_one_rec(const MirModule *m, uint32_t tid, uint8_t *vis_rec, uint8_t *vis_alt, MsStrBuild *out) {
  if (tid >= m->type_defs.len || vis_rec[tid] != 0 || !ms_verify_is_liftable_record(m, tid)) return;
  vis_rec[tid] = 1;
  const MirTypeDef *td = &m->type_defs.ptr[tid];
  const MsVerifyCollKind ck = ms_verify_coll_kind(m, tid);
  if (ck != MS_VC_NONE) {
    if (ck == MS_VC_LIST) emit_type_deps(m, (MirTy)(td->seq_elem1 - 1), vis_rec, vis_alt, out);
    else if (ck == MS_VC_SET) emit_type_deps(m, (MirTy)(td->map_key1 - 1), vis_rec, vis_alt, out);
    else if (ck == MS_VC_MAP) {
      emit_type_deps(m, (MirTy)(td->map_key1 - 1), vis_rec, vis_alt, out);
      emit_type_deps(m, (MirTy)(td->map_val1 - 1), vis_rec, vis_alt, out);
    }
    return;
  }
  for (uint32_t f = 0; f < td->nfields; f++) emit_type_deps(m, td->fields[f].ty, vis_rec, vis_alt, out);
  ms_strbuild_printf(out, "structure MsRec_%u where\n", tid);
  for (uint32_t f = 0; f < td->nfields; f++) {
    ms_strbuild_printf(out, "  f_%u : ", f);
    ms_verify_emit_lean_type(m, td->fields[f].ty, out);
    ms_strbuild_append_byte(out, '\n');
  }
  ms_strbuild_append_text(out, "  deriving Repr, DecidableEq\n\n");
}

static void emit_one_alt(const MirModule *m, uint32_t aid, uint8_t *vis_rec, uint8_t *vis_alt, MsStrBuild *out) {
  if (aid >= m->alts.len || vis_alt[aid] != 0 || !ms_verify_is_liftable_alt(m, aid)) return;
  vis_alt[aid] = 1;
  const MirAltDef *ad = &m->alts.ptr[aid];
  for (uint32_t c = 0; c < ad->ncases; c++) {
    if (ad->std == MSTD_RESULT && c == 1) continue;
    for (uint32_t f = 0; f < ad->cases[c].nfields; f++) emit_type_deps(m, ad->cases[c].fields[f].ty, vis_rec, vis_alt, out);
  }
  ms_strbuild_printf(out, "inductive MsAlt_%u where\n", aid);
  for (uint32_t c = 0; c < ad->ncases; c++) {
    ms_strbuild_printf(out, "  | c_%u", c);
    if (!(ad->std == MSTD_RESULT && c == 1)) {
      for (uint32_t f = 0; f < ad->cases[c].nfields; f++) {
        ms_strbuild_printf(out, " (f_%u : ", f);
        ms_verify_emit_lean_type(m, ad->cases[c].fields[f].ty, out);
        ms_strbuild_append_byte(out, ')');
      }
    }
    ms_strbuild_append_byte(out, '\n');
  }
  ms_strbuild_append_text(out, "  deriving Repr, DecidableEq\n\n");
  ms_strbuild_printf(out, "@[simp] def MsAlt_%u.tag : MsAlt_%u → Int\n", aid, aid);
  for (uint32_t c = 0; c < ad->ncases; c++) {
    ms_strbuild_printf(out, "  | .c_%u", c);
    if (!(ad->std == MSTD_RESULT && c == 1)) {
      for (uint32_t f = 0; f < ad->cases[c].nfields; f++) ms_strbuild_append_text(out, " _");
    }
    ms_strbuild_printf(out, " => %u\n", c);
  }
  ms_strbuild_append_byte(out, '\n');
  for (uint32_t c = 0; c < ad->ncases; c++) {
    if (ad->std == MSTD_RESULT && c == 1) continue;
    for (uint32_t f = 0; f < ad->cases[c].nfields; f++) {
      ms_strbuild_printf(out, "@[simp] def MsAlt_%u.get_%u_%u : MsAlt_%u → ", aid, c, f, aid);
      ms_verify_emit_lean_type(m, ad->cases[c].fields[f].ty, out);
      ms_strbuild_printf(out, "\n  | .c_%u", c);
      for (uint32_t k = 0; k < ad->cases[c].nfields; k++) ms_strbuild_append_text(out, k == f ? " x" : " _");
      ms_strbuild_append_text(out, " => x\n");
      if (ad->ncases > 1) {
        ms_strbuild_append_text(out, "  | _ => ");
        ms_verify_emit_default_val(m, ad->cases[c].fields[f].ty, out);
        ms_strbuild_append_byte(out, '\n');
      }
      ms_strbuild_append_byte(out, '\n');
    }
  }
}

static void emit_lean_types(const MirModule *m, MsArena *scratch, MsStrBuild *out) {
  uint8_t *vis_rec = MS_ARENA_NEW_ARRAY(scratch, uint8_t, m->type_defs.len + 1);
  uint8_t *vis_alt = MS_ARENA_NEW_ARRAY(scratch, uint8_t, m->alts.len + 1);
  for (uint32_t tid = 0; tid < m->type_defs.len; tid++) emit_one_rec(m, tid, vis_rec, vis_alt, out);
  for (uint32_t aid = 0; aid < m->alts.len; aid++) emit_one_alt(m, aid, vis_rec, vis_alt, out);
}

static void emit_method_params_and_ranges(const MirModule *m, const MirFunc *mf, MirTy self_ty, MsStrBuild *out) {
  ms_strbuild_append_text(out, " (p_0 : ");
  ms_verify_emit_lean_type(m, self_ty, out);
  ms_strbuild_append_byte(out, ')');
  for (uint32_t p = 1; p < mf->nparams; p++) {
    ms_strbuild_printf(out, " (p_%u : ", p);
    ms_verify_emit_lean_type(m, mf->params[p].ty, out);
    ms_strbuild_append_byte(out, ')');
  }
  ms_strbuild_append_text(out, " (hp_0 : ");
  ms_verify_emit_range_prop(m, self_ty, "p_0", out);
  ms_strbuild_append_byte(out, ')');
  for (uint32_t p = 1; p < mf->nparams; p++) {
    char pn[32];
    snprintf(pn, sizeof pn, "p_%u", p);
    ms_strbuild_printf(out, " (hp_%u : ", p);
    ms_verify_emit_range_prop(m, mf->params[p].ty, pn, out);
    ms_strbuild_append_byte(out, ')');
  }
}

static void emit_law_theorems(const MsVerifyLeanMeta *meta, const bool *lifted_fn, const bool *mut_recv_fn, MsStrBuild *out) {
  const MirModule *m = meta->module;
  const MsVerifyLowered *low = meta->lowered;
  if (low == NULL) return;

  for (uint32_t i = 0; i < low->nlaws; i++) {
    const MsVerifyLawMir *law = &low->laws[i];
    const bool has_inv = law->invariant_fn != MIR_NONE && lifted_fn[law->invariant_fn];
    const bool has_tr = law->transition_fn != MIR_NONE && lifted_fn[law->transition_fn];
    const MsSpan tname = ms_names_span(&m->names, law->type_name);
    for (uint32_t k = 0; k < law->nmut_methods; k++) {
      const uint32_t mid = law->mut_methods[k];
      if (!lifted_fn[mid] || !mut_recv_fn[mid]) continue;
      const MirFunc *mf = &m->funcs.ptr[mid];
      if (!matches_filter(m, mf, meta->only_filter)) continue;
      const MsSpan file = mf->loc.file < m->files.len ? m->files.ptr[mf->loc.file] : (MsSpan){0};
      const MsSpan mname = ms_names_span(&m->names, mf->name);
      const uint32_t line = ms_verify_func_line(mf);
      if (has_inv) {
        ms_strbuild_printf(out, "-- @ms-verify-site %.*s:%u invariant %.*s\n", (int)file.len, file.ptr, line, (int)mname.len, mname.ptr);
        ms_strbuild_append_text(out, "theorem invariant_");
        ms_lean_ident(out, tname);
        ms_strbuild_append_byte(out, '_');
        ms_lean_ident(out, mname);
        ms_strbuild_printf(out, "_%u", mid);
        emit_method_params_and_ranges(m, mf, law->mir_ty, out);
        ms_strbuild_printf(out, " (hInv : ms_fn_%u p_0 = .ok true) :\n    match ms_fn_%u p_0", law->invariant_fn, mid);
        for (uint32_t p = 1; p < mf->nparams; p++) ms_strbuild_printf(out, " p_%u", p);
        ms_strbuild_printf(out, " with\n    | .ok (s', _) => ms_fn_%u s' = .ok true\n    | .error msg => msg = \"require() precondition failed\" := by\n",
                           law->invariant_fn);
        ms_strbuild_printf(out, "  simp only [ms_fn_%u, ms_fn_%u, bind, Except.bind, pure, Except.pure] at *\n  ms_prove\n\n", law->invariant_fn, mid);
      }
      if (has_tr) {
        ms_strbuild_printf(out, "-- @ms-verify-site %.*s:%u transition %.*s\n", (int)file.len, file.ptr, line, (int)mname.len, mname.ptr);
        ms_strbuild_append_text(out, "theorem transition_");
        ms_lean_ident(out, tname);
        ms_strbuild_append_byte(out, '_');
        ms_lean_ident(out, mname);
        ms_strbuild_printf(out, "_%u", mid);
        emit_method_params_and_ranges(m, mf, law->mir_ty, out);
        if (has_inv) ms_strbuild_printf(out, " (hInv : ms_fn_%u p_0 = .ok true)", law->invariant_fn);
        ms_strbuild_printf(out, " :\n    match ms_fn_%u p_0", mid);
        for (uint32_t p = 1; p < mf->nparams; p++) ms_strbuild_printf(out, " p_%u", p);
        ms_strbuild_printf(out, " with\n    | .ok (s', _) => ms_fn_%u p_0 s' = .ok true\n    | .error msg => msg = \"require() precondition failed\" := by\n",
                           law->transition_fn);
        if (has_inv) ms_strbuild_printf(out, "  simp only [ms_fn_%u, ms_fn_%u, ms_fn_%u, bind, Except.bind, pure, Except.pure] at *\n  ms_prove\n\n", law->invariant_fn, law->transition_fn, mid);
        else ms_strbuild_printf(out, "  simp only [ms_fn_%u, ms_fn_%u, bind, Except.bind, pure, Except.pure] at *\n  ms_prove\n\n", law->transition_fn, mid);
      }
    }
    if (!has_inv) continue;
    for (uint32_t k = 0; k < law->nconstructors; k++) {
      const uint32_t cid = law->constructors[k];
      if (!lifted_fn[cid]) continue;
      const MirFunc *cf = &m->funcs.ptr[cid];
      if (!matches_filter(m, cf, meta->only_filter)) continue;
      const MsSpan file = cf->loc.file < m->files.len ? m->files.ptr[cf->loc.file] : (MsSpan){0};
      const MsSpan cname = ms_names_span(&m->names, cf->name);
      const MirTyData *rd = mir_ty_data(m, mir_ty_unscoped(cf->ret));
      const bool ret_direct = cf->ret == law->mir_ty;
      const bool ret_alt = rd->kind == MK_ALTERNATIVE &&
                           (m->alts.ptr[rd->id].std == MSTD_OPTION || m->alts.ptr[rd->id].std == MSTD_RESULT);
      if (!ret_direct && !ret_alt) continue;
      ms_strbuild_printf(out, "-- @ms-verify-site %.*s:%u constructor %.*s\n", (int)file.len, file.ptr, ms_verify_func_line(cf), (int)cname.len, cname.ptr);
      ms_strbuild_append_text(out, "theorem constructor_");
      ms_lean_ident(out, tname);
      ms_strbuild_append_byte(out, '_');
      ms_lean_ident(out, cname);
      ms_strbuild_printf(out, "_%u", cid);
      for (uint32_t p = 0; p < cf->nparams; p++) {
        ms_strbuild_printf(out, " (p_%u : ", p);
        ms_verify_emit_lean_type(m, cf->params[p].ty, out);
        ms_strbuild_append_byte(out, ')');
      }
      for (uint32_t p = 0; p < cf->nparams; p++) {
        char pn[32];
        snprintf(pn, sizeof pn, "p_%u", p);
        ms_strbuild_printf(out, " (hp_%u : ", p);
        ms_verify_emit_range_prop(m, cf->params[p].ty, pn, out);
        ms_strbuild_append_byte(out, ')');
        const MirTy pty = mir_ty_unscoped(cf->params[p].ty);
        for (uint32_t li = 0; li < low->nlaws; li++) {
          const MsVerifyLawMir *plaw = &low->laws[li];
          if (plaw->invariant_fn != MIR_NONE && lifted_fn[plaw->invariant_fn] &&
              mir_ty_unscoped(plaw->mir_ty) == pty) {
            ms_strbuild_printf(out, " (hInv_%u : ms_fn_%u p_%u = .ok true)", p, plaw->invariant_fn, p);
            break;
          }
        }
      }
      ms_strbuild_printf(out, " :\n    match ms_fn_%u", cid);
      for (uint32_t p = 0; p < cf->nparams; p++) ms_strbuild_printf(out, " p_%u", p);
      if (ret_direct) {
        ms_strbuild_printf(out, " with\n    | .ok v => ms_fn_%u v = .ok true\n    | .error msg => msg = \"require() precondition failed\" := by\n", law->invariant_fn);
      } else {
        const uint32_t ok_case = m->alts.ptr[rd->id].std == MSTD_OPTION ? 1u : 0u;
        ms_strbuild_printf(out, " with\n    | .ok (.c_%u v) => ms_fn_%u v = .ok true\n    | .ok _ => True\n    | .error msg => msg = \"require() precondition failed\" := by\n",
                           ok_case, law->invariant_fn);
      }
      ms_strbuild_printf(out, "  simp only [ms_fn_%u, ms_fn_%u", law->invariant_fn, cid);
      for (uint32_t p = 0; p < cf->nparams; p++) {
        const MirTy pty = mir_ty_unscoped(cf->params[p].ty);
        for (uint32_t li = 0; li < low->nlaws; li++) {
          const MsVerifyLawMir *plaw = &low->laws[li];
          if (plaw->invariant_fn != MIR_NONE && lifted_fn[plaw->invariant_fn] &&
              plaw->invariant_fn != law->invariant_fn && mir_ty_unscoped(plaw->mir_ty) == pty) {
            ms_strbuild_printf(out, ", ms_fn_%u", plaw->invariant_fn);
            break;
          }
        }
      }
      ms_strbuild_append_text(out, ", bind, Except.bind, pure, Except.pure] at *\n  ms_prove\n\n");
    }
  }
}

void ms_verify_emit_lean_proofs(const MsVerifyLeanMeta *meta, MsStrBuild *out) {
  const MirModule *m = meta->module;
  const MsVerifyLowered *low = meta->lowered;
  MsArena scratch = ms_arena_new();

  emit_lean_types(m, &scratch, out);

  const size_t nf = m->funcs.len;
  bool *lifted_fn = MS_ARENA_NEW_ARRAY(&scratch, bool, nf + 1);
  bool *mut_recv_fn = MS_ARENA_NEW_ARRAY(&scratch, bool, nf + 1);
  MirTy *mut_recv_ty = MS_ARENA_NEW_ARRAY(&scratch, MirTy, nf + 1);

  if (low != NULL) {
    for (uint32_t i = 0; i < low->nlaws; i++) {
      const MsVerifyLawMir *law = &low->laws[i];
      for (uint32_t k = 0; k < law->nmut_methods; k++) {
        const uint32_t fid = law->mut_methods[k];
        if (fid < nf && m->funcs.ptr[fid].nparams > 0 && m->funcs.ptr[fid].params[0].ty == MIR_PTR) {
          mut_recv_fn[fid] = true;
          mut_recv_ty[fid] = law->mir_ty;
        }
      }
    }
  }

  uint8_t *vis = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, nf + 1);
  uint32_t *order = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, nf + 1);
  uint32_t norder = 0;
  for (uint32_t fi = 0; fi < nf; fi++) topo_dfs(m, fi, vis, order, &norder);

  bool *is_vb = MS_ARENA_NEW_ARRAY(&scratch, bool, nf + 1);
  if (low != NULL) {
    for (uint32_t i = 0; i < low->nblocks; i++) {
      if (low->blocks[i].func < nf) is_vb[low->blocks[i].func] = true;
    }
  }

  for (uint32_t oi = 0; oi < norder; oi++) {
    const uint32_t fid = order[oi];
    if (is_vb[fid]) continue;
    lifted_fn[fid] = ms_verify_lift_func(meta, fid, mut_recv_fn[fid], mut_recv_ty[fid], lifted_fn, mut_recv_fn, out);
  }

  if (low != NULL) {
    for (uint32_t i = 0; i < low->nblocks; i++) {
      const MsVerifyBlockMir *vb = &low->blocks[i];
      if (!matches_filter(m, &m->funcs.ptr[vb->func], meta->only_filter)) continue;
      if (!ms_verify_lift_verify_block(meta, vb, i, lifted_fn, mut_recv_fn, out)) {
        const MsSpan file = m->funcs.ptr[vb->func].loc.file < m->files.len ? m->files.ptr[m->funcs.ptr[vb->func].loc.file] : (MsSpan){0};
        ms_strbuild_printf(out, "-- @ms-verify-unverified %.*s:%u verify \"", (int)file.len, file.ptr, vb->pos.line);
        ms_lean_comment_span(out, vb->name);
        ms_strbuild_append_text(out, "\"\n\n");
      }
    }
  }

  emit_law_theorems(meta, lifted_fn, mut_recv_fn, out);

  for (uint32_t oi = 0; oi < norder; oi++) {
    const uint32_t fid = order[oi];
    if (!lifted_fn[fid] || is_vb[fid]) continue;
    const MirFunc *fn = &m->funcs.ptr[fid];
    if (!matches_filter(m, fn, meta->only_filter)) continue;
    bool has_req = false;
    for (size_t b = 0; !has_req && b < fn->blocks.len; b++) {
      const MirBlockData *blk = &fn->blocks.ptr[b];
      for (size_t i = 0; i < blk->insts.len; i++) {
        const MirInst *in = &blk->insts.ptr[i];
        if (mir_call_ext(in) &&
            ms_span_is_text(ms_names_span(&m->names, m->externs.ptr[in->imm.a].name), "msrt_verify_require")) {
          has_req = true;
          break;
        }
      }
    }
    if (meta->finfo[fid].trans_has_fault_sites && !has_req) continue;
    const MsSpan file = fn->loc.file < m->files.len ? m->files.ptr[fn->loc.file] : (MsSpan){0};
    const MsSpan fname = ms_names_span(&m->names, fn->name);
    if (!meta->finfo[fid].trans_has_fault_sites && !has_req) {
      ms_strbuild_printf(out, "-- @ms-verify-site %.*s:%u fault_free %.*s\n", (int)file.len, file.ptr, ms_verify_func_line(fn), (int)fname.len, fname.ptr);
      ms_strbuild_append_text(out, "theorem faultFree_");
      ms_lean_ident(out, fname);
      ms_strbuild_printf(out, "_%u", fid);
      for (uint32_t p = 0; p < fn->nparams; p++) {
        ms_strbuild_printf(out, " (p_%u : ", p);
        ms_verify_emit_lean_type(m, (p == 0 && mut_recv_fn[fid]) ? mut_recv_ty[fid] : fn->params[p].ty, out);
        ms_strbuild_append_byte(out, ')');
      }
      for (uint32_t p = 0; p < fn->nparams; p++) {
        char pn[32];
        snprintf(pn, sizeof pn, "p_%u", p);
        ms_strbuild_printf(out, " (hp_%u : ", p);
        ms_verify_emit_range_prop(m, (p == 0 && mut_recv_fn[fid]) ? mut_recv_ty[fid] : fn->params[p].ty, pn, out);
        ms_strbuild_append_byte(out, ')');
      }
      ms_strbuild_printf(out, " : (ms_fn_%u", fid);
      for (uint32_t p = 0; p < fn->nparams; p++) ms_strbuild_printf(out, " p_%u", p);
      ms_strbuild_printf(out, ").isOk = true := by\n  simp only [ms_fn_%u", fid);
      for (uint32_t cj = 0; cj < oi; cj++) {
        if (lifted_fn[order[cj]] && !is_vb[order[cj]]) ms_strbuild_printf(out, ", ms_fn_%u", order[cj]);
      }
      ms_strbuild_append_text(out, "]\n  ms_prove\n\n");
    } else if (!mut_recv_fn[fid]) {
      ms_strbuild_printf(out, "-- @ms-verify-site %.*s:%u precond_safe %.*s\n", (int)file.len, file.ptr, ms_verify_func_line(fn), (int)fname.len, fname.ptr);
      ms_strbuild_append_text(out, "theorem precondSafe_");
      ms_lean_ident(out, fname);
      ms_strbuild_printf(out, "_%u", fid);
      for (uint32_t p = 0; p < fn->nparams; p++) {
        ms_strbuild_printf(out, " (p_%u : ", p);
        ms_verify_emit_lean_type(m, fn->params[p].ty, out);
        ms_strbuild_append_byte(out, ')');
      }
      for (uint32_t p = 0; p < fn->nparams; p++) {
        char pn[32];
        snprintf(pn, sizeof pn, "p_%u", p);
        ms_strbuild_printf(out, " (hp_%u : ", p);
        ms_verify_emit_range_prop(m, fn->params[p].ty, pn, out);
        ms_strbuild_append_byte(out, ')');
      }
      ms_strbuild_printf(out, " :\n    match ms_fn_%u", fid);
      for (uint32_t p = 0; p < fn->nparams; p++) ms_strbuild_printf(out, " p_%u", p);
      ms_strbuild_append_text(out, " with\n    | .ok _ => True\n    | .error msg => msg = \"require() precondition failed\" := by\n");
      ms_strbuild_printf(out, "  simp only [ms_fn_%u", fid);
      for (uint32_t cj = 0; cj < oi; cj++) {
        if (lifted_fn[order[cj]] && !is_vb[order[cj]]) ms_strbuild_printf(out, ", ms_fn_%u", order[cj]);
      }
      ms_strbuild_append_text(out, "]\n  ms_prove\n\n");
    }
  }

  ms_strbuild_append_text(out, "def verifyReport : List VerifyEntry := [\n");
  bool first = true;
  for (size_t fi = 0; fi < nf; fi++) {
    const MirFunc *fn = &m->funcs.ptr[fi];
    if (fn->glue || !matches_filter(m, fn, meta->only_filter)) continue;
    const MsVerifyFuncInfo *fi_info = &meta->finfo[fi];
    const MsSpan fname = ms_names_span(&m->names, fn->name);
    const MsSpan file = fn->loc.file < m->files.len ? m->files.ptr[fn->loc.file] : (MsSpan){0};
    const char *status = "VerifyStatus.unverified", *detail = "requires proof";
    if (!fi_info->trans_has_fault_sites && fi_info->trust == MS_VT_PROVEN && !fi_info->trans_has_loops && !fi_info->trans_has_indirect) {
      status = "VerifyStatus.proven"; detail = "fault-free (pure MIR)";
    } else if (!fi_info->trans_has_fault_sites && !fi_info->trans_has_indirect && fi_info->trust == MS_VT_ASSUMED && !fi_info->trans_has_loops) {
      status = "VerifyStatus.assumed"; detail = "fault-free under Manuscript runtime contracts";
    } else if (!fi_info->trans_has_fault_sites && !fi_info->trans_has_indirect && fi_info->counted_loop &&
               !fi_info->trans_has_uncounted_loop && fi_info->trust != MS_VT_UNVERIFIED) {
      status = "VerifyStatus.assumed"; detail = "counted loop (use Manuscript.Loop.counted_up_fault_free / counted_down_fault_free)";
    } else if (fi_info->unmodeled_extern_count > 0) {
      detail = "calls unmodeled external/FFI function";
    } else if (fi_info->trans_has_loops) {
      detail = "general loop requires invariant and ranking function";
    } else if (fi_info->trans_has_fault_sites) {
      detail = "contains checked fault site requiring precondition proof";
    }
    if (!first) ms_strbuild_append_text(out, ",\n");
    first = false;
    ms_strbuild_append_text(out, "  { name := ");
    ms_lean_string(out, fname);
    ms_strbuild_append_text(out, ", kind := \"fn\", file := ");
    ms_lean_string(out, file);
    ms_strbuild_printf(out, ", line := %u, status := %s, detail := \"%s\" }", ms_verify_func_line(fn), status, detail);
  }
  ms_strbuild_append_text(out, "\n]\n\nend ManuscriptGen\n");
  ms_arena_free(&scratch);
}
