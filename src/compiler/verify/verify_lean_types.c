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

static bool is_liftable_ty_rec(const MirModule *m, MirTy ty, uint8_t *vis_rec, uint8_t *vis_alt, uint8_t *vis_iface);

static bool is_liftable_record_rec(const MirModule *m, uint32_t tid, uint8_t *vis_rec, uint8_t *vis_alt,
                                   uint8_t *vis_iface) {
  if (tid >= m->type_defs.len || vis_rec[tid] != 0) return false;
  const MirTypeDef *td = &m->type_defs.ptr[tid];
  const MsVerifyCollKind ck = ms_verify_coll_kind(m, tid);
  if (ck != MS_VC_NONE) {
    vis_rec[tid] = 1;
    bool ok = true;
    if (ck == MS_VC_LIST) ok = is_liftable_ty_rec(m, (MirTy)(td->seq_elem1 - 1), vis_rec, vis_alt, vis_iface);
    else if (ck == MS_VC_SET) ok = is_liftable_ty_rec(m, (MirTy)(td->map_key1 - 1), vis_rec, vis_alt, vis_iface);
    else if (ck == MS_VC_MAP) {
      ok = is_liftable_ty_rec(m, (MirTy)(td->map_key1 - 1), vis_rec, vis_alt, vis_iface) &&
           is_liftable_ty_rec(m, (MirTy)(td->map_val1 - 1), vis_rec, vis_alt, vis_iface);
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
    if (!is_liftable_ty_rec(m, td->fields[i].ty, vis_rec, vis_alt, vis_iface)) {
      ok = false;
      break;
    }
  }
  vis_rec[tid] = 0;
  return ok;
}

static bool is_liftable_alt_rec(const MirModule *m, uint32_t aid, uint8_t *vis_rec, uint8_t *vis_alt,
                                uint8_t *vis_iface) {
  if (aid >= m->alts.len || vis_alt[aid] != 0) return false;
  const MirAltDef *ad = &m->alts.ptr[aid];
  if (ad->opaque || ad->ncases == 0) return false;
  vis_alt[aid] = 1;
  bool ok = true;
  for (uint32_t c = 0; ok && c < ad->ncases; c++) {
    for (uint32_t f = 0; f < ad->cases[c].nfields; f++) {
      if (ad->std == MSTD_RESULT && c == 1) continue;
      if (!is_liftable_ty_rec(m, ad->cases[c].fields[f].ty, vis_rec, vis_alt, vis_iface)) {
        ok = false;
        break;
      }
    }
  }
  vis_alt[aid] = 0;
  return ok;
}

static bool is_liftable_iface_rec(const MirModule *m, uint32_t iid, uint8_t *vis_rec, uint8_t *vis_alt,
                                  uint8_t *vis_iface) {
  if (iid >= m->ifaces.len || vis_iface[iid] != 0) return false;
  vis_iface[iid] = 1;
  uint32_t nv = 0;
  bool ok = true;
  for (uint32_t vid = 0; vid < m->vtables.len; vid++) {
    const MirVtable *vt = &m->vtables.ptr[vid];
    if (vt->iface != iid) continue;
    nv++;
    if (!is_liftable_ty_rec(m, vt->data_ty, vis_rec, vis_alt, vis_iface)) {
      ok = false;
      break;
    }
  }
  vis_iface[iid] = 0;
  return ok && nv > 0;
}

static bool is_liftable_ty_rec(const MirModule *m, MirTy ty, uint8_t *vis_rec, uint8_t *vis_alt, uint8_t *vis_iface) {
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
    return is_liftable_record_rec(m, d->id, vis_rec, vis_alt, vis_iface);
  case MK_ALTERNATIVE:
    return is_liftable_alt_rec(m, d->id, vis_rec, vis_alt, vis_iface);
  case MK_IFACE:
    return is_liftable_iface_rec(m, d->id, vis_rec, vis_alt, vis_iface);
  case MK_FN: {
    if (!is_liftable_ty_rec(m, d->elem, vis_rec, vis_alt, vis_iface)) return false;
    for (uint32_t i = 0; i < d->nargs; i++) {
      if (!is_liftable_ty_rec(m, d->args[i], vis_rec, vis_alt, vis_iface)) return false;
    }
    return true;
  }
  default:
    return false;
  }
}

bool ms_verify_is_liftable_record(const MirModule *m, uint32_t tid) {
  MsArena tmp = ms_arena_new();
  uint8_t *vis_rec = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->type_defs.len + 1);
  uint8_t *vis_alt = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->alts.len + 1);
  uint8_t *vis_iface = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->ifaces.len + 1);
  const bool ok = is_liftable_record_rec(m, tid, vis_rec, vis_alt, vis_iface);
  ms_arena_free(&tmp);
  return ok;
}

bool ms_verify_is_liftable_alt(const MirModule *m, uint32_t aid) {
  MsArena tmp = ms_arena_new();
  uint8_t *vis_rec = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->type_defs.len + 1);
  uint8_t *vis_alt = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->alts.len + 1);
  uint8_t *vis_iface = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->ifaces.len + 1);
  const bool ok = is_liftable_alt_rec(m, aid, vis_rec, vis_alt, vis_iface);
  ms_arena_free(&tmp);
  return ok;
}

bool ms_verify_is_liftable_iface(const MirModule *m, uint32_t iid) {
  MsArena tmp = ms_arena_new();
  uint8_t *vis_rec = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->type_defs.len + 1);
  uint8_t *vis_alt = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->alts.len + 1);
  uint8_t *vis_iface = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->ifaces.len + 1);
  const bool ok = is_liftable_iface_rec(m, iid, vis_rec, vis_alt, vis_iface);
  ms_arena_free(&tmp);
  return ok;
}

bool ms_verify_is_liftable_ty(const MirModule *m, MirTy ty) {
  MsArena tmp = ms_arena_new();
  uint8_t *vis_rec = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->type_defs.len + 1);
  uint8_t *vis_alt = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->alts.len + 1);
  uint8_t *vis_iface = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->ifaces.len + 1);
  const bool ok = is_liftable_ty_rec(m, ty, vis_rec, vis_alt, vis_iface);
  ms_arena_free(&tmp);
  return ok;
}

static bool ty_has_fn_rec(const MirModule *m, MirTy ty, uint8_t *vis_rec, uint8_t *vis_alt, uint8_t *vis_iface) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  if (d->kind == MK_FN) return true;
  if (d->kind == MK_TYPE && d->id < m->type_defs.len && vis_rec[d->id] == 0) {
    vis_rec[d->id] = 1;
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    const MsVerifyCollKind ck = ms_verify_coll_kind(m, d->id);
    bool res = false;
    if (ck == MS_VC_LIST) res = ty_has_fn_rec(m, (MirTy)(td->seq_elem1 - 1), vis_rec, vis_alt, vis_iface);
    else if (ck == MS_VC_SET) res = ty_has_fn_rec(m, (MirTy)(td->map_key1 - 1), vis_rec, vis_alt, vis_iface);
    else if (ck == MS_VC_MAP) {
      res = ty_has_fn_rec(m, (MirTy)(td->map_key1 - 1), vis_rec, vis_alt, vis_iface) ||
            ty_has_fn_rec(m, (MirTy)(td->map_val1 - 1), vis_rec, vis_alt, vis_iface);
    } else {
      for (uint32_t i = 0; !res && i < td->nfields; i++) {
        res = ty_has_fn_rec(m, td->fields[i].ty, vis_rec, vis_alt, vis_iface);
      }
    }
    vis_rec[d->id] = 0;
    return res;
  }
  if (d->kind == MK_ALTERNATIVE && d->id < m->alts.len && vis_alt[d->id] == 0) {
    vis_alt[d->id] = 1;
    const MirAltDef *ad = &m->alts.ptr[d->id];
    bool res = false;
    for (uint32_t c = 0; !res && c < ad->ncases; c++) {
      if (ad->std == MSTD_RESULT && c == 1) continue;
      for (uint32_t f = 0; !res && f < ad->cases[c].nfields; f++) {
        res = ty_has_fn_rec(m, ad->cases[c].fields[f].ty, vis_rec, vis_alt, vis_iface);
      }
    }
    vis_alt[d->id] = 0;
    return res;
  }
  if (d->kind == MK_IFACE && d->id < m->ifaces.len && vis_iface[d->id] == 0) {
    vis_iface[d->id] = 1;
    bool res = false;
    for (uint32_t vid = 0; !res && vid < m->vtables.len; vid++) {
      if (m->vtables.ptr[vid].iface == d->id) {
        res = ty_has_fn_rec(m, m->vtables.ptr[vid].data_ty, vis_rec, vis_alt, vis_iface);
      }
    }
    vis_iface[d->id] = 0;
    return res;
  }
  return false;
}

bool ms_verify_ty_has_fn(const MirModule *m, MirTy ty) {
  MsArena tmp = ms_arena_new();
  uint8_t *vis_rec = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->type_defs.len + 1);
  uint8_t *vis_alt = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->alts.len + 1);
  uint8_t *vis_iface = MS_ARENA_NEW_ARRAY(&tmp, uint8_t, m->ifaces.len + 1);
  const bool res = ty_has_fn_rec(m, ty, vis_rec, vis_alt, vis_iface);
  ms_arena_free(&tmp);
  return res;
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
  case MK_IFACE: ms_strbuild_printf(out, "MsIface_%u", d->id); return;
  case MK_FN: {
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
  default: ms_strbuild_append_text(out, "Unit"); return;
  }
}

static bool emit_range_prop_rec(const MirModule *m, MirTy ty, MsSpan expr, uint32_t qdepth, bool *any, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  if (is_int_ty_proof(m, ty)) {
    if (*any) ms_strbuild_append_text(out, " ∧ ");
    ms_strbuild_printf(out, "MirTyKind.inRange %s (%.*s)", ms_lean_ty_kind(m, ty), (int)expr.len, expr.ptr);
    *any = true;
    return true;
  }
  if (d->kind == MK_STR) {
    if (*any) ms_strbuild_append_text(out, " ∧ ");
    ms_strbuild_printf(out, "(((%.*s).length : Int) ≤ MirTyKind.intMax .int)", (int)expr.len, expr.ptr);
    *any = true;
    return true;
  }
  if (d->kind == MK_TYPE) {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    const MsVerifyCollKind ck = ms_verify_coll_kind(m, d->id);
    if (ck == MS_VC_BYTES) {
      if (*any) ms_strbuild_append_text(out, " ∧ ");
      ms_strbuild_printf(out, "(((%.*s).length : Int) ≤ MirTyKind.intMax .int)", (int)expr.len, expr.ptr);
      *any = true;
      return true;
    }
    if (ck == MS_VC_LIST) {
      if (*any) ms_strbuild_append_text(out, " ∧ ");
      ms_strbuild_printf(out, "(((%.*s).length : Int) ≤ MirTyKind.intMax .int)", (int)expr.len, expr.ptr);
      *any = true;
      char var[32];
      snprintf(var, sizeof var, "el_%u", qdepth);
      MsStrBuild elem_prop = ms_strbuild_new();
      bool elem_any = false;
      (void)emit_range_prop_rec(m, (MirTy)(td->seq_elem1 - 1), ms_span_of_text(var), qdepth + 1, &elem_any, &elem_prop);
      if (elem_any) {
        const MsSpan ep = ms_strbuild_span(&elem_prop);
        ms_strbuild_printf(out, " ∧ (∀ %s ∈ (%.*s), %.*s)", var, (int)expr.len, expr.ptr, (int)ep.len, ep.ptr);
      }
      ms_strbuild_free(&elem_prop);
      return true;
    }
    if (ck == MS_VC_SET) {
      if (*any) ms_strbuild_append_text(out, " ∧ ");
      ms_strbuild_printf(out, "MsSet.Valid (%.*s) ∧ MsSet.length (%.*s) ≤ MirTyKind.intMax .int",
                         (int)expr.len, expr.ptr, (int)expr.len, expr.ptr);
      *any = true;
      char var[32];
      snprintf(var, sizeof var, "el_%u", qdepth);
      MsStrBuild key_prop = ms_strbuild_new();
      bool key_any = false;
      (void)emit_range_prop_rec(m, (MirTy)(td->map_key1 - 1), ms_span_of_text(var), qdepth + 1, &key_any, &key_prop);
      if (key_any) {
        const MsSpan kp = ms_strbuild_span(&key_prop);
        ms_strbuild_printf(out, " ∧ (∀ %s ∈ (%.*s).elems, %.*s)", var, (int)expr.len, expr.ptr, (int)kp.len, kp.ptr);
      }
      ms_strbuild_free(&key_prop);
      return true;
    }
    if (ck == MS_VC_MAP) {
      if (*any) ms_strbuild_append_text(out, " ∧ ");
      ms_strbuild_printf(out, "MsMap.Valid (%.*s) ∧ MsMap.length (%.*s) ≤ MirTyKind.intMax .int",
                         (int)expr.len, expr.ptr, (int)expr.len, expr.ptr);
      *any = true;
      char kvar[32], vvar[32], evar[32];
      snprintf(evar, sizeof evar, "el_%u", qdepth);
      snprintf(kvar, sizeof kvar, "el_%u.1", qdepth);
      snprintf(vvar, sizeof vvar, "el_%u.2", qdepth);
      MsStrBuild ent_prop = ms_strbuild_new();
      bool ent_any = false;
      (void)emit_range_prop_rec(m, (MirTy)(td->map_key1 - 1), ms_span_of_text(kvar), qdepth + 1, &ent_any, &ent_prop);
      (void)emit_range_prop_rec(m, (MirTy)(td->map_val1 - 1), ms_span_of_text(vvar), qdepth + 1, &ent_any, &ent_prop);
      if (ent_any) {
        const MsSpan ep = ms_strbuild_span(&ent_prop);
        ms_strbuild_printf(out, " ∧ (∀ %s ∈ (%.*s).entries, %.*s)", evar, (int)expr.len, expr.ptr, (int)ep.len, ep.ptr);
      }
      ms_strbuild_free(&ent_prop);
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
    if (*any) ms_strbuild_append_text(out, " ∧ ");
    ms_strbuild_printf(out, "MsAlt_%u.inRange (%.*s)", d->id, (int)expr.len, expr.ptr);
    *any = true;
    return true;
  }
  if (d->kind == MK_IFACE && ms_verify_is_liftable_iface(m, d->id)) {
    if (*any) ms_strbuild_append_text(out, " ∧ ");
    ms_strbuild_printf(out, "MsIface_%u.inRange (%.*s)", d->id, (int)expr.len, expr.ptr);
    *any = true;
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
  case MK_IFACE: {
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
  case MK_FN: {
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
  default: ms_strbuild_append_text(out, "()"); return;
  }
}

static void emit_one_rec(const MirModule *m, uint32_t tid, uint8_t *vis_rec, uint8_t *vis_alt, uint8_t *vis_iface, MsStrBuild *out);
static void emit_one_alt(const MirModule *m, uint32_t aid, uint8_t *vis_rec, uint8_t *vis_alt, uint8_t *vis_iface, MsStrBuild *out);
static void emit_one_iface(const MirModule *m, uint32_t iid, uint8_t *vis_rec, uint8_t *vis_alt, uint8_t *vis_iface, MsStrBuild *out);

static void emit_type_deps(const MirModule *m, MirTy ty, uint8_t *vis_rec, uint8_t *vis_alt, uint8_t *vis_iface, MsStrBuild *out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  if (d->kind == MK_TYPE) emit_one_rec(m, d->id, vis_rec, vis_alt, vis_iface, out);
  else if (d->kind == MK_ALTERNATIVE) emit_one_alt(m, d->id, vis_rec, vis_alt, vis_iface, out);
  else if (d->kind == MK_IFACE) emit_one_iface(m, d->id, vis_rec, vis_alt, vis_iface, out);
  else if (d->kind == MK_FN) {
    emit_type_deps(m, d->elem, vis_rec, vis_alt, vis_iface, out);
    for (uint32_t i = 0; i < d->nargs; i++) emit_type_deps(m, d->args[i], vis_rec, vis_alt, vis_iface, out);
  }
}

static void emit_one_rec(const MirModule *m, uint32_t tid, uint8_t *vis_rec, uint8_t *vis_alt, uint8_t *vis_iface, MsStrBuild *out) {
  if (tid >= m->type_defs.len || vis_rec[tid] != 0 || !ms_verify_is_liftable_record(m, tid)) return;
  vis_rec[tid] = 1;
  const MirTypeDef *td = &m->type_defs.ptr[tid];
  const MsVerifyCollKind ck = ms_verify_coll_kind(m, tid);
  if (ck != MS_VC_NONE) {
    if (ck == MS_VC_LIST) emit_type_deps(m, (MirTy)(td->seq_elem1 - 1), vis_rec, vis_alt, vis_iface, out);
    else if (ck == MS_VC_SET) emit_type_deps(m, (MirTy)(td->map_key1 - 1), vis_rec, vis_alt, vis_iface, out);
    else if (ck == MS_VC_MAP) {
      emit_type_deps(m, (MirTy)(td->map_key1 - 1), vis_rec, vis_alt, vis_iface, out);
      emit_type_deps(m, (MirTy)(td->map_val1 - 1), vis_rec, vis_alt, vis_iface, out);
    }
    return;
  }
  bool has_fn = false;
  for (uint32_t f = 0; f < td->nfields; f++) {
    emit_type_deps(m, td->fields[f].ty, vis_rec, vis_alt, vis_iface, out);
    if (ms_verify_ty_has_fn(m, td->fields[f].ty)) has_fn = true;
  }
  ms_strbuild_printf(out, "structure MsRec_%u where\n", tid);
  for (uint32_t f = 0; f < td->nfields; f++) {
    ms_strbuild_printf(out, "  f_%u : ", f);
    ms_verify_emit_lean_type(m, td->fields[f].ty, out);
    ms_strbuild_append_byte(out, '\n');
  }
  if (!has_fn) ms_strbuild_append_text(out, "  deriving Repr, DecidableEq\n\n");
  else ms_strbuild_append_byte(out, '\n');
  for (uint32_t f = 0; f < td->nfields; f++) {
    ms_strbuild_printf(out, "abbrev MsRec_%u.set_%u (s : MsRec_%u) (v : ", tid, f, tid);
    ms_verify_emit_lean_type(m, td->fields[f].ty, out);
    ms_strbuild_printf(out, ") : MsRec_%u := { s with f_%u := v }\n", tid, f);
  }
  if (td->nfields > 0) ms_strbuild_append_byte(out, '\n');
}

static void emit_one_alt(const MirModule *m, uint32_t aid, uint8_t *vis_rec, uint8_t *vis_alt, uint8_t *vis_iface, MsStrBuild *out) {
  if (aid >= m->alts.len || vis_alt[aid] != 0 || !ms_verify_is_liftable_alt(m, aid)) return;
  vis_alt[aid] = 1;
  const MirAltDef *ad = &m->alts.ptr[aid];
  bool has_fn = false;
  for (uint32_t c = 0; c < ad->ncases; c++) {
    if (ad->std == MSTD_RESULT && c == 1) continue;
    for (uint32_t f = 0; f < ad->cases[c].nfields; f++) {
      emit_type_deps(m, ad->cases[c].fields[f].ty, vis_rec, vis_alt, vis_iface, out);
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
  if (!has_fn) ms_strbuild_append_text(out, "  deriving Repr, DecidableEq\n\n");
  else ms_strbuild_append_byte(out, '\n');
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
      MsStrBuild fprop = ms_strbuild_new();
      MsStrBuild gexpr = ms_strbuild_new();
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

static void emit_one_iface(const MirModule *m, uint32_t iid, uint8_t *vis_rec, uint8_t *vis_alt, uint8_t *vis_iface, MsStrBuild *out) {
  if (iid >= m->ifaces.len || vis_iface[iid] != 0 || !ms_verify_is_liftable_iface(m, iid)) return;
  vis_iface[iid] = 1;
  bool has_fn = false;
  for (uint32_t vid = 0; vid < m->vtables.len; vid++) {
    if (m->vtables.ptr[vid].iface != iid) continue;
    emit_type_deps(m, m->vtables.ptr[vid].data_ty, vis_rec, vis_alt, vis_iface, out);
    if (ms_verify_ty_has_fn(m, m->vtables.ptr[vid].data_ty)) has_fn = true;
  }
  ms_strbuild_printf(out, "inductive MsIface_%u where\n", iid);
  for (uint32_t vid = 0; vid < m->vtables.len; vid++) {
    if (m->vtables.ptr[vid].iface != iid) continue;
    ms_strbuild_printf(out, "  | v_%u (f_0 : ", vid);
    ms_verify_emit_lean_type(m, m->vtables.ptr[vid].data_ty, out);
    ms_strbuild_append_text(out, ")\n");
  }
  if (!has_fn) ms_strbuild_append_text(out, "  deriving Repr, DecidableEq\n\n");
  else ms_strbuild_append_byte(out, '\n');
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
  uint8_t *vis_rec = MS_ARENA_NEW_ARRAY(scratch, uint8_t, m->type_defs.len + 1);
  uint8_t *vis_alt = MS_ARENA_NEW_ARRAY(scratch, uint8_t, m->alts.len + 1);
  uint8_t *vis_iface = MS_ARENA_NEW_ARRAY(scratch, uint8_t, m->ifaces.len + 1);
  for (uint32_t tid = 0; tid < m->type_defs.len; tid++) emit_one_rec(m, tid, vis_rec, vis_alt, vis_iface, out);
  for (uint32_t aid = 0; aid < m->alts.len; aid++) emit_one_alt(m, aid, vis_rec, vis_alt, vis_iface, out);
  for (uint32_t iid = 0; iid < m->ifaces.len; iid++) emit_one_iface(m, iid, vis_rec, vis_alt, vis_iface, out);
}
