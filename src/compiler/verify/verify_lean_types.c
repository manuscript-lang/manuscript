/* compiler/verify/verify_lean_types.c: liftability analysis, Lean 4 type/structure/inductive
 * emission, `inRange` predicates, and default values for Manuscript MIR types. */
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

typedef struct TypeVis {
  MsArena arena;
  uint8_t *rec;
  uint8_t *alt;
  uint8_t *iface;
} TypeVis;

static TypeVis type_vis_new(const MirModule *m, MsArena *borrowed) {
  TypeVis v = {0};
  MsArena *a = borrowed != NULL ? borrowed : (v.arena = ms_arena_new(), &v.arena);
  v.rec = MS_ARENA_NEW_ARRAY(a, uint8_t, m->type_defs.len + 1);
  v.alt = MS_ARENA_NEW_ARRAY(a, uint8_t, m->alts.len + 1);
  v.iface = MS_ARENA_NEW_ARRAY(a, uint8_t, m->ifaces.len + 1);
  return v;
}

static bool is_liftable_ty_rec(const MirModule *m, MirTy ty, TypeVis *v);

static bool is_liftable_record_rec(const MirModule *m, uint32_t tid, TypeVis *v) {
  if (tid >= m->type_defs.len || v->rec[tid] != 0) return false;
  const MirTypeDef *td = &m->type_defs.ptr[tid];
  const MsVerifyCollKind ck = ms_verify_coll_kind(m, tid);
  if (ck != MS_VC_NONE) {
    v->rec[tid] = 1;
    bool ok = true;
    if (ck == MS_VC_LIST) ok = is_liftable_ty_rec(m, (MirTy)(td->seq_elem1 - 1), v);
    else if (ck == MS_VC_SET) ok = is_liftable_ty_rec(m, (MirTy)(td->map_key1 - 1), v);
    else if (ck == MS_VC_MAP) {
      ok = is_liftable_ty_rec(m, (MirTy)(td->map_key1 - 1), v) &&
           is_liftable_ty_rec(m, (MirTy)(td->map_val1 - 1), v);
    }
    v->rec[tid] = 0;
    return ok;
  }
  if (td->opaque || td->native || td->c_struct || td->c_union || td->shared_elem1) return false;
  v->rec[tid] = 1;
  bool ok = true;
  for (uint32_t i = 0; ok && i < td->nfields; i++) ok = is_liftable_ty_rec(m, td->fields[i].ty, v);
  v->rec[tid] = 0;
  return ok;
}

static bool is_liftable_alt_rec(const MirModule *m, uint32_t aid, TypeVis *v) {
  if (aid >= m->alts.len || v->alt[aid] != 0) return false;
  const MirAltDef *ad = &m->alts.ptr[aid];
  if (ad->opaque || ad->ncases == 0) return false;
  v->alt[aid] = 1;
  bool ok = true;
  for (uint32_t c = 0; ok && c < ad->ncases; c++) {
    if (ad->std == MSTD_RESULT && c == 1) continue;
    for (uint32_t f = 0; ok && f < ad->cases[c].nfields; f++) {
      ok = is_liftable_ty_rec(m, ad->cases[c].fields[f].ty, v);
    }
  }
  v->alt[aid] = 0;
  return ok;
}

static bool is_liftable_iface_rec(const MirModule *m, uint32_t iid, TypeVis *v) {
  if (iid >= m->ifaces.len || v->iface[iid] != 0) return false;
  v->iface[iid] = 1;
  uint32_t nv = 0;
  bool ok = true;
  for (uint32_t vid = 0; ok && vid < m->vtables.len; vid++) {
    const MirVtable *vt = &m->vtables.ptr[vid];
    if (vt->iface != iid) continue;
    nv++;
    ok = is_liftable_ty_rec(m, vt->data_ty, v);
  }
  v->iface[iid] = 0;
  return ok && nv > 0;
}

static bool is_liftable_ty_rec(const MirModule *m, MirTy ty, TypeVis *v) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  const MirTyKind k = (MirTyKind)d->kind;
  if (k == MK_VOID || k == MK_BOOL || k == MK_STR || ms_verify_is_int_kind(k)) return true;
  if (k == MK_TYPE) return is_liftable_record_rec(m, d->id, v);
  if (k == MK_ALTERNATIVE) return is_liftable_alt_rec(m, d->id, v);
  if (k == MK_IFACE) return is_liftable_iface_rec(m, d->id, v);
  if (k == MK_FN) {
    if (!is_liftable_ty_rec(m, d->elem, v)) return false;
    for (uint32_t i = 0; i < d->nargs; i++) {
      if (!is_liftable_ty_rec(m, d->args[i], v)) return false;
    }
    return true;
  }
  return false;
}

bool ms_verify_is_liftable_record(const MirModule *m, uint32_t tid) {
  TypeVis v = type_vis_new(m, NULL);
  const bool ok = is_liftable_record_rec(m, tid, &v);
  ms_arena_free(&v.arena);
  return ok;
}

bool ms_verify_is_liftable_alt(const MirModule *m, uint32_t aid) {
  TypeVis v = type_vis_new(m, NULL);
  const bool ok = is_liftable_alt_rec(m, aid, &v);
  ms_arena_free(&v.arena);
  return ok;
}

bool ms_verify_is_liftable_iface(const MirModule *m, uint32_t iid) {
  TypeVis v = type_vis_new(m, NULL);
  const bool ok = is_liftable_iface_rec(m, iid, &v);
  ms_arena_free(&v.arena);
  return ok;
}

bool ms_verify_is_liftable_ty(const MirModule *m, MirTy ty) {
  TypeVis v = type_vis_new(m, NULL);
  const bool ok = is_liftable_ty_rec(m, ty, &v);
  ms_arena_free(&v.arena);
  return ok;
}

static bool ty_has_fn_rec(const MirModule *m, MirTy ty, TypeVis *v) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  if (d->kind == MK_FN) return true;
  if (d->kind == MK_TYPE && d->id < m->type_defs.len && v->rec[d->id] == 0) {
    v->rec[d->id] = 1;
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    const MsVerifyCollKind ck = ms_verify_coll_kind(m, d->id);
    bool res = false;
    if (ck == MS_VC_LIST) res = ty_has_fn_rec(m, (MirTy)(td->seq_elem1 - 1), v);
    else if (ck == MS_VC_SET) res = ty_has_fn_rec(m, (MirTy)(td->map_key1 - 1), v);
    else if (ck == MS_VC_MAP) {
      res = ty_has_fn_rec(m, (MirTy)(td->map_key1 - 1), v) || ty_has_fn_rec(m, (MirTy)(td->map_val1 - 1), v);
    } else {
      for (uint32_t i = 0; !res && i < td->nfields; i++) res = ty_has_fn_rec(m, td->fields[i].ty, v);
    }
    v->rec[d->id] = 0;
    return res;
  }
  if (d->kind == MK_ALTERNATIVE && d->id < m->alts.len && v->alt[d->id] == 0) {
    v->alt[d->id] = 1;
    const MirAltDef *ad = &m->alts.ptr[d->id];
    bool res = false;
    for (uint32_t c = 0; !res && c < ad->ncases; c++) {
      if (ad->std == MSTD_RESULT && c == 1) continue;
      for (uint32_t f = 0; !res && f < ad->cases[c].nfields; f++) res = ty_has_fn_rec(m, ad->cases[c].fields[f].ty, v);
    }
    v->alt[d->id] = 0;
    return res;
  }
  if (d->kind == MK_IFACE && d->id < m->ifaces.len && v->iface[d->id] == 0) {
    v->iface[d->id] = 1;
    bool res = false;
    for (uint32_t vid = 0; !res && vid < m->vtables.len; vid++) {
      if (m->vtables.ptr[vid].iface == d->id) res = ty_has_fn_rec(m, m->vtables.ptr[vid].data_ty, v);
    }
    v->iface[d->id] = 0;
    return res;
  }
  return false;
}

bool ms_verify_ty_has_fn(const MirModule *m, MirTy ty) {
  TypeVis v = type_vis_new(m, NULL);
  const bool res = ty_has_fn_rec(m, ty, &v);
  ms_arena_free(&v.arena);
  return res;
}

void ms_verify_emit_lean_type(const MirModule *m, MirTy ty, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  const MirTyKind k = (MirTyKind)d->kind;
  if (k == MK_VOID) { ms_strbuild_append_text(out, "Unit"); return; }
  if (k == MK_BOOL) { ms_strbuild_append_text(out, "Bool"); return; }
  if (ms_verify_is_int_kind(k)) { ms_strbuild_append_text(out, "Int"); return; }
  if (k == MK_STR) { ms_strbuild_append_text(out, "(List UInt8)"); return; }
  if (k == MK_TYPE) {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    const MsVerifyCollKind ck = ms_verify_coll_kind(m, d->id);
    if (ck == MS_VC_BYTES) {
      ms_strbuild_append_text(out, "(List UInt8)");
    } else if (ck == MS_VC_LIST || ck == MS_VC_SET) {
      ms_strbuild_append_text(out, ck == MS_VC_LIST ? "(List " : "(MsSet ");
      ms_verify_emit_lean_type(m, (MirTy)((ck == MS_VC_LIST ? td->seq_elem1 : td->map_key1) - 1), out);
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
  if (k == MK_ALTERNATIVE) { ms_strbuild_printf(out, "MsAlt_%u", d->id); return; }
  if (k == MK_IFACE) { ms_strbuild_printf(out, "MsIface_%u", d->id); return; }
  if (k == MK_FN) {
    ms_strbuild_append_byte(out, '(');
    if (d->nargs == 0) {
      ms_strbuild_append_text(out, "Unit → ");
    } else {
      for (uint32_t i = 0; i < d->nargs; i++) {
        ms_verify_emit_lean_type(m, d->args[i], out);
        ms_strbuild_append_text(out, " → ");
      }
    }
    ms_strbuild_append_text(out, "Except String ");
    ms_verify_emit_lean_type(m, d->elem, out);
    ms_strbuild_append_byte(out, ')');
    return;
  }
  ms_strbuild_append_text(out, "Unit");
}

static void emit_conj(MsStrBuild *out, bool *any) {
  if (*any) ms_strbuild_append_text(out, " ∧ ");
  *any = true;
}

static bool emit_range_prop_rec(const MirModule *m, MirTy ty, MsSpan expr, uint32_t qdepth, bool *any, MsStrBuild *out);

static void emit_coll_forall(const MirModule *m, MsSpan expr, const char *suffix, uint32_t qdepth,
                             MirTy ty1, MirTy ty2, MsStrBuild *out) {
  char evar[32], v1[32], v2[32];
  snprintf(evar, sizeof evar, "el_%u", qdepth);
  snprintf(v1, sizeof v1, ty2 != MIR_NONE ? "el_%u.1" : "el_%u", qdepth);
  MsStrBuild body = ms_strbuild_new();
  bool b_any = false;
  (void)emit_range_prop_rec(m, ty1, ms_span_of_text(v1), qdepth + 1, &b_any, &body);
  if (ty2 != MIR_NONE) {
    snprintf(v2, sizeof v2, "el_%u.2", qdepth);
    (void)emit_range_prop_rec(m, ty2, ms_span_of_text(v2), qdepth + 1, &b_any, &body);
  }
  if (b_any) {
    const MsSpan bp = ms_strbuild_span(&body);
    ms_strbuild_printf(out, " ∧ (∀ %s ∈ (%.*s)%s, %.*s)", evar, (int)expr.len, expr.ptr, suffix, (int)bp.len, bp.ptr);
  }
  ms_strbuild_free(&body);
}

static bool emit_range_prop_rec(const MirModule *m, MirTy ty, MsSpan expr, uint32_t qdepth, bool *any, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  if (ms_verify_is_int_ty(m, ty)) {
    emit_conj(out, any);
    ms_strbuild_printf(out, "MirTyKind.inRange %s (%.*s)", ms_lean_ty_kind(m, ty), (int)expr.len, expr.ptr);
    return true;
  }
  if (d->kind == MK_STR) {
    emit_conj(out, any);
    ms_strbuild_printf(out, "(((%.*s).length : Int) ≤ MirTyKind.intMax .int)", (int)expr.len, expr.ptr);
    return true;
  }
  if (d->kind == MK_TYPE) {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    const MsVerifyCollKind ck = ms_verify_coll_kind(m, d->id);
    if (ck == MS_VC_BYTES || ck == MS_VC_LIST) {
      emit_conj(out, any);
      ms_strbuild_printf(out, "(((%.*s).length : Int) ≤ MirTyKind.intMax .int)", (int)expr.len, expr.ptr);
      if (ck == MS_VC_LIST) emit_coll_forall(m, expr, "", qdepth, (MirTy)(td->seq_elem1 - 1), MIR_NONE, out);
      return true;
    }
    if (ck == MS_VC_SET || ck == MS_VC_MAP) {
      const char *pfx = ck == MS_VC_SET ? "MsSet" : "MsMap";
      emit_conj(out, any);
      ms_strbuild_printf(out, "%s.Valid (%.*s) ∧ %s.length (%.*s) ≤ MirTyKind.intMax .int",
                         pfx, (int)expr.len, expr.ptr, pfx, (int)expr.len, expr.ptr);
      emit_coll_forall(m, expr, ck == MS_VC_SET ? ".elems" : ".entries", qdepth,
                       (MirTy)(td->map_key1 - 1), ck == MS_VC_MAP ? (MirTy)(td->map_val1 - 1) : MIR_NONE, out);
      return true;
    }
    if (ms_verify_is_liftable_record(m, d->id)) {
      for (uint32_t i = 0; i < td->nfields; i++) {
        MsStrBuild sub = ms_strbuild_new();
        ms_strbuild_printf(&sub, "(%.*s).f_%u", (int)expr.len, expr.ptr, i);
        (void)emit_range_prop_rec(m, td->fields[i].ty, ms_strbuild_span(&sub), qdepth, any, out);
        ms_strbuild_free(&sub);
      }
      return *any;
    }
    return false;
  }
  if (d->kind == MK_ALTERNATIVE && ms_verify_is_liftable_alt(m, d->id)) {
    emit_conj(out, any);
    ms_strbuild_printf(out, "MsAlt_%u.inRange (%.*s)", d->id, (int)expr.len, expr.ptr);
    return true;
  }
  if (d->kind == MK_IFACE && ms_verify_is_liftable_iface(m, d->id)) {
    emit_conj(out, any);
    ms_strbuild_printf(out, "MsIface_%u.inRange (%.*s)", d->id, (int)expr.len, expr.ptr);
    return true;
  }
  return false;
}

void ms_verify_emit_range_prop(const MirModule *m, MirTy ty, const char *expr, MsStrBuild *out) {
  bool any = false;
  (void)emit_range_prop_rec(m, ty, ms_span_of_text(expr), 0, &any, out);
  if (!any) ms_strbuild_append_text(out, "True");
}

void ms_verify_emit_default_val(const MirModule *m, MirTy ty, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  const MirTyKind k = (MirTyKind)d->kind;
  if (k == MK_VOID) { ms_strbuild_append_text(out, "()"); return; }
  if (k == MK_BOOL) { ms_strbuild_append_text(out, "false"); return; }
  if (ms_verify_is_int_kind(k)) { ms_strbuild_append_text(out, "(0 : Int)"); return; }
  if (k == MK_STR) { ms_strbuild_append_text(out, "([] : List UInt8)"); return; }
  if (k == MK_TYPE) {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    const MsVerifyCollKind ck = ms_verify_coll_kind(m, d->id);
    if (ck != MS_VC_NONE) {
      const char *tok = ck == MS_VC_SET ? "MsSet.empty" : ck == MS_VC_MAP ? "MsMap.empty" : "[]";
      ms_strbuild_printf(out, "(%s : ", tok);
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
  if (k == MK_ALTERNATIVE) {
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
  if (k == MK_IFACE) {
    for (uint32_t vid = 0; vid < m->vtables.len; vid++) {
      if (m->vtables.ptr[vid].iface == d->id) {
        ms_strbuild_printf(out, "(MsIface_%u.v_%u ", d->id, vid);
        ms_verify_emit_default_val(m, m->vtables.ptr[vid].data_ty, out);
        ms_strbuild_append_byte(out, ')');
        return;
      }
    }
    ms_strbuild_append_text(out, "()");
    return;
  }
  if (k == MK_FN) {
    ms_strbuild_append_text(out, "(fun");
    if (d->nargs == 0) {
      ms_strbuild_append_text(out, " (_ : Unit)");
    } else {
      for (uint32_t i = 0; i < d->nargs; i++) {
        ms_strbuild_append_text(out, " (_ : ");
        ms_verify_emit_lean_type(m, d->args[i], out);
        ms_strbuild_append_byte(out, ')');
      }
    }
    ms_strbuild_append_text(out, " => Except.ok ");
    ms_verify_emit_default_val(m, d->elem, out);
    ms_strbuild_append_byte(out, ')');
    return;
  }
  ms_strbuild_append_text(out, "()");
}

static void emit_one_rec(const MirModule *m, uint32_t tid, TypeVis *v, MsStrBuild *out);
static void emit_one_alt(const MirModule *m, uint32_t aid, TypeVis *v, MsStrBuild *out);
static void emit_one_iface(const MirModule *m, uint32_t iid, TypeVis *v, MsStrBuild *out);

static void emit_type_deps(const MirModule *m, MirTy ty, TypeVis *v, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  if (d->kind == MK_TYPE) emit_one_rec(m, d->id, v, out);
  else if (d->kind == MK_ALTERNATIVE) emit_one_alt(m, d->id, v, out);
  else if (d->kind == MK_IFACE) emit_one_iface(m, d->id, v, out);
  else if (d->kind == MK_FN) {
    emit_type_deps(m, d->elem, v, out);
    for (uint32_t i = 0; i < d->nargs; i++) emit_type_deps(m, d->args[i], v, out);
  }
}

static void emit_one_rec(const MirModule *m, uint32_t tid, TypeVis *v, MsStrBuild *out) {
  if (tid >= m->type_defs.len || v->rec[tid] != 0 || !ms_verify_is_liftable_record(m, tid)) return;
  v->rec[tid] = 1;
  const MirTypeDef *td = &m->type_defs.ptr[tid];
  const MsVerifyCollKind ck = ms_verify_coll_kind(m, tid);
  if (ck != MS_VC_NONE) {
    if (ck == MS_VC_LIST) emit_type_deps(m, (MirTy)(td->seq_elem1 - 1), v, out);
    else if (ck == MS_VC_SET) emit_type_deps(m, (MirTy)(td->map_key1 - 1), v, out);
    else if (ck == MS_VC_MAP) {
      emit_type_deps(m, (MirTy)(td->map_key1 - 1), v, out);
      emit_type_deps(m, (MirTy)(td->map_val1 - 1), v, out);
    }
    return;
  }
  bool has_fn = false;
  for (uint32_t f = 0; f < td->nfields; f++) {
    emit_type_deps(m, td->fields[f].ty, v, out);
    if (ms_verify_ty_has_fn(m, td->fields[f].ty)) has_fn = true;
  }
  ms_strbuild_printf(out, "structure MsRec_%u where\n", tid);
  for (uint32_t f = 0; f < td->nfields; f++) {
    ms_strbuild_printf(out, "  f_%u : ", f);
    ms_verify_emit_lean_type(m, td->fields[f].ty, out);
    ms_strbuild_append_byte(out, '\n');
  }
  ms_strbuild_append_text(out, has_fn ? "\n" : "  deriving Repr, DecidableEq\n\n");
  for (uint32_t f = 0; f < td->nfields; f++) {
    ms_strbuild_printf(out, "abbrev MsRec_%u.set_%u (s : MsRec_%u) (v : ", tid, f, tid);
    ms_verify_emit_lean_type(m, td->fields[f].ty, out);
    ms_strbuild_printf(out, ") : MsRec_%u := { s with f_%u := v }\n", tid, f);
  }
  if (td->nfields > 0) ms_strbuild_append_byte(out, '\n');
}

static void emit_one_alt(const MirModule *m, uint32_t aid, TypeVis *v, MsStrBuild *out) {
  if (aid >= m->alts.len || v->alt[aid] != 0 || !ms_verify_is_liftable_alt(m, aid)) return;
  v->alt[aid] = 1;
  const MirAltDef *ad = &m->alts.ptr[aid];
  bool has_fn = false;
  for (uint32_t c = 0; c < ad->ncases; c++) {
    if (ad->std == MSTD_RESULT && c == 1) continue;
    for (uint32_t f = 0; f < ad->cases[c].nfields; f++) {
      emit_type_deps(m, ad->cases[c].fields[f].ty, v, out);
      if (ms_verify_ty_has_fn(m, ad->cases[c].fields[f].ty)) has_fn = true;
    }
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
  ms_strbuild_append_text(out, has_fn ? "\n" : "  deriving Repr, DecidableEq\n\n");
  ms_strbuild_printf(out, "@[simp, grind =] def MsAlt_%u.tag : MsAlt_%u → Int\n", aid, aid);
  for (uint32_t c = 0; c < ad->ncases; c++) {
    ms_strbuild_printf(out, "  | .c_%u", c);
    if (!(ad->std == MSTD_RESULT && c == 1)) {
      for (uint32_t f = 0; f < ad->cases[c].nfields; f++) ms_strbuild_append_text(out, " _");
    }
    ms_strbuild_printf(out, " => %u\n", c);
  }
  ms_strbuild_printf(out, "\ntheorem MsAlt_%u.tag_bounds (x : MsAlt_%u) : 0 ≤ MsAlt_%u.tag x ∧ MsAlt_%u.tag x < %u := by\n"
                          "  cases x <;> simp [MsAlt_%u.tag]\ngrind_pattern MsAlt_%u.tag_bounds => MsAlt_%u.tag x\n\n",
                     aid, aid, aid, aid, ad->ncases, aid, aid, aid);

  ms_strbuild_printf(out, "@[simp] def MsAlt_%u.inRange : MsAlt_%u → Prop\n", aid, aid);
  for (uint32_t c = 0; c < ad->ncases; c++) {
    ms_strbuild_printf(out, "  | .c_%u", c);
    const uint32_t nf = (ad->std == MSTD_RESULT && c == 1) ? 0u : ad->cases[c].nfields;
    for (uint32_t f = 0; f < nf; f++) ms_strbuild_printf(out, " x_%u", f);
    ms_strbuild_append_text(out, " => ");
    bool any = false;
    for (uint32_t f = 0; f < nf; f++) {
      char xn[32];
      snprintf(xn, sizeof xn, "x_%u", f);
      (void)emit_range_prop_rec(m, ad->cases[c].fields[f].ty, ms_span_of_text(xn), 0, &any, out);
    }
    if (!any) ms_strbuild_append_text(out, "True");
    ms_strbuild_append_byte(out, '\n');
  }
  ms_strbuild_append_byte(out, '\n');

  for (uint32_t c = 0; c < ad->ncases; c++) {
    if (ad->std == MSTD_RESULT && c == 1) continue;
    for (uint32_t f = 0; f < ad->cases[c].nfields; f++) {
      const MirTy fty = ad->cases[c].fields[f].ty;
      ms_strbuild_printf(out, "@[simp, grind =] def MsAlt_%u.get_%u_%u : MsAlt_%u → ", aid, c, f, aid);
      ms_verify_emit_lean_type(m, fty, out);
      ms_strbuild_printf(out, "\n  | .c_%u", c);
      for (uint32_t k = 0; k < ad->cases[c].nfields; k++) ms_strbuild_append_text(out, k == f ? " x" : " _");
      ms_strbuild_append_text(out, " => x\n");
      if (ad->ncases > 1) {
        ms_strbuild_append_text(out, "  | _ => ");
        ms_verify_emit_default_val(m, fty, out);
        ms_strbuild_append_byte(out, '\n');
      }
      MsStrBuild fprop = ms_strbuild_new(), gexpr = ms_strbuild_new();
      ms_strbuild_printf(&gexpr, "MsAlt_%u.get_%u_%u x", aid, c, f);
      bool fany = false;
      (void)emit_range_prop_rec(m, fty, ms_strbuild_span(&gexpr), 0, &fany, &fprop);
      if (fany) {
        const MsSpan fp = ms_strbuild_span(&fprop);
        ms_strbuild_printf(out, "theorem MsAlt_%u.inRange_get_%u_%u {x : MsAlt_%u} (h : MsAlt_%u.inRange x) "
                                "(ht : MsAlt_%u.tag x = %u) : %.*s := by\n"
                                "  cases x <;> simp_all [MsAlt_%u.inRange, MsAlt_%u.tag, MsAlt_%u.get_%u_%u]\n"
                                "grind_pattern MsAlt_%u.inRange_get_%u_%u => MsAlt_%u.get_%u_%u x\n",
                           aid, c, f, aid, aid, aid, c, (int)fp.len, fp.ptr, aid, aid, aid, c, f, aid, c, f, aid, c, f);
      }
      ms_strbuild_free(&fprop);
      ms_strbuild_free(&gexpr);
      ms_strbuild_append_byte(out, '\n');
    }
  }
}

static void emit_one_iface(const MirModule *m, uint32_t iid, TypeVis *v, MsStrBuild *out) {
  if (iid >= m->ifaces.len || v->iface[iid] != 0 || !ms_verify_is_liftable_iface(m, iid)) return;
  v->iface[iid] = 1;
  bool has_fn = false;
  for (uint32_t vid = 0; vid < m->vtables.len; vid++) {
    if (m->vtables.ptr[vid].iface != iid) continue;
    emit_type_deps(m, m->vtables.ptr[vid].data_ty, v, out);
    if (ms_verify_ty_has_fn(m, m->vtables.ptr[vid].data_ty)) has_fn = true;
  }
  ms_strbuild_printf(out, "inductive MsIface_%u where\n", iid);
  for (uint32_t vid = 0; vid < m->vtables.len; vid++) {
    if (m->vtables.ptr[vid].iface != iid) continue;
    ms_strbuild_printf(out, "  | v_%u (f_0 : ", vid);
    ms_verify_emit_lean_type(m, m->vtables.ptr[vid].data_ty, out);
    ms_strbuild_append_text(out, ")\n");
  }
  ms_strbuild_append_text(out, has_fn ? "\n" : "  deriving Repr, DecidableEq\n\n");
  ms_strbuild_printf(out, "@[simp] def MsIface_%u.inRange : MsIface_%u → Prop\n", iid, iid);
  for (uint32_t vid = 0; vid < m->vtables.len; vid++) {
    if (m->vtables.ptr[vid].iface != iid) continue;
    ms_strbuild_printf(out, "  | .v_%u x => ", vid);
    ms_verify_emit_range_prop(m, m->vtables.ptr[vid].data_ty, "x", out);
    ms_strbuild_append_byte(out, '\n');
  }
  ms_strbuild_append_byte(out, '\n');
}

void ms_verify_emit_lean_types(const MirModule *m, MsArena *scratch, MsStrBuild *out) {
  TypeVis v = type_vis_new(m, scratch);
  for (uint32_t tid = 0; tid < m->type_defs.len; tid++) emit_one_rec(m, tid, &v, out);
  for (uint32_t aid = 0; aid < m->alts.len; aid++) emit_one_alt(m, aid, &v, out);
  for (uint32_t iid = 0; iid < m->ifaces.len; iid++) emit_one_iface(m, iid, &v, out);
}
