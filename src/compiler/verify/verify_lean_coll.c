/* compiler/verify/verify_lean_coll.c: symbolic Lean 4 lifting for Manuscript's built-in
 * collections (`List[T]`, `Bytes`, `Set[K]`, `Map[K, V]`): methods, indexing, literals, and empty ctors. */
#include "compiler/verify/verify_internal.h"

#include <stdio.h>

static bool read_slot_expr(LiftCx *c, MirValue ptr_v, MsStrBuild *out) {
  if (ptr_v >= c->fn->values.len) return false;
  const SymVal sv = c->vals[ptr_v];
  if (!sv.valid || !sv.is_slot) return false;
  const MsSpan base = c->slot_exprs[sv.slot_id];
  if (sv.path_len > 0) ms_verify_lift_emit_field_read(base, sv.field_path, sv.path_len, out);
  else ms_strbuild_append(out, base);
  return true;
}

static bool write_slot_expr(LiftCx *c, MirValue ptr_v, MsSpan nv) {
  if (ptr_v >= c->fn->values.len) return false;
  const SymVal sv = c->vals[ptr_v];
  if (!sv.valid || !sv.is_slot) return false;
  if (!ms_verify_lift_note_slot_mut(c, sv.slot_id, false)) {
    c->failed = true;
    return false;
  }
  if (sv.path_len > 0) {
    MsStrBuild upd = ms_strbuild_new();
    ms_verify_lift_emit_field_update(c->m, c->slot_exprs[sv.slot_id], sv.field_path, 0, sv.path_len, nv, &upd);
    c->slot_exprs[sv.slot_id] = ms_verify_lift_copy_sb(c, &upd);
  } else {
    c->slot_exprs[sv.slot_id] = nv;
  }
  return true;
}

static void lit_buf_push(LiftCx *c, LitBuf *lb, int64_t off, MsSpan elem) {
  if (lb->len >= lb->cap) {
    const uint32_t ncap = lb->cap == 0 ? 8u : lb->cap * 2u;
    MsSpan *ne = MS_ARENA_NEW_ARRAY(&c->scratch, MsSpan, ncap);
    int64_t *no = MS_ARENA_NEW_ARRAY(&c->scratch, int64_t, ncap);
    if (lb->len > 0) {
      __builtin_memcpy(ne, lb->elems, lb->len * sizeof(MsSpan));
      __builtin_memcpy(no, lb->offs, lb->len * sizeof(int64_t));
    }
    lb->elems = ne;
    lb->offs = no;
    lb->cap = ncap;
  }
  lb->elems[lb->len] = elem;
  lb->offs[lb->len] = off;
  lb->len++;
}

static MirTy slot_target_ty(const LiftCx *c, MirValue ptr_v) {
  if (ptr_v >= c->fn->values.len) return MIR_VOID;
  const SymVal sv = c->vals[ptr_v];
  if (!sv.valid || !sv.is_slot) return MIR_VOID;
  MirTy ty = mir_ty_unscoped(c->slot_tys[sv.slot_id]);
  for (uint32_t i = 0; i < sv.path_len; i++) {
    const MirTyData *td = mir_ty_data(c->m, ty);
    if (sv.field_path[i].is_alt) {
      if (td->kind != MK_ALTERNATIVE || td->id >= c->m->alts.len) return MIR_VOID;
      const MirAltDef *ad = &c->m->alts.ptr[td->id];
      if (sv.field_path[i].case_idx >= ad->ncases) return MIR_VOID;
      const MirCaseDef *ac = &ad->cases[sv.field_path[i].case_idx];
      if (sv.field_path[i].field_idx >= ac->nfields) return MIR_VOID;
      ty = mir_ty_unscoped(ac->fields[sv.field_path[i].field_idx].ty);
    } else {
      if (td->kind != MK_TYPE || td->id >= c->m->type_defs.len) return MIR_VOID;
      const MirTypeDef *def = &c->m->type_defs.ptr[td->id];
      if (sv.field_path[i].field_idx >= def->nfields) return MIR_VOID;
      ty = mir_ty_unscoped(def->fields[sv.field_path[i].field_idx].ty);
    }
  }
  return ty;
}

static bool write_empty_slot(LiftCx *c, MirValue ptr_v) {
  const MirTy ty = slot_target_ty(c, ptr_v);
  if (ty == MIR_VOID) return false;
  MsStrBuild empty = ms_strbuild_new();
  ms_verify_emit_default_val(c->m, ty, &empty);
  return write_slot_expr(c, ptr_v, ms_verify_lift_copy_sb(c, &empty));
}

static bool is_std_file(const MirModule *m, const MirFunc *cf) {
  return cf->loc.file < m->files.len &&
         ms_span_starts_with(m->files.ptr[cf->loc.file], ms_span_of_text("@std/"));
}

static bool is_empty_file(const MirModule *m, const MirFunc *cf) {
  return cf->loc.file >= m->files.len || m->files.ptr[cf->loc.file].len == 0;
}

static bool is_std_func(const MirModule *m, const MirFunc *cf) {
  if (is_std_file(m, cf)) return true;
  if (!is_empty_file(m, cf) || cf->display == MS_NAME_EMPTY) return false;
  /* Synthetic `.read` wrappers (e.g. `fn hold Map[K, V].get`) have empty file spans and wrap a `@std/` callee. */
  for (size_t bi = 0; bi < cf->blocks.len; bi++) {
    const MirBlockData *blk = &cf->blocks.ptr[bi];
    for (size_t ii = 0; ii < blk->insts.len; ii++) {
      const MirInst *in = &blk->insts.ptr[ii];
      if (mir_call_fn(in) && in->imm.a < m->funcs.len) {
        const MirFunc *callee = &m->funcs.ptr[in->imm.a];
        if (is_std_file(m, callee) && callee->display == cf->display) return true;
      }
    }
  }
  return false;
}

/* Soundness gate: a stdlib collection method can only be abstracted to Lean's structural
 * `List`/`MsSet`/`MsMap` model when its transitive MIR callgraph invokes no user-defined
 * code (e.g. custom `equals`, `hash`, or impure `clone`) or dynamic interface methods. */
static bool std_callgraph_is_pure_std(const MirModule *m, uint32_t root_fid) {
  const size_t nf = m->funcs.len;
  if (root_fid >= nf) return false;
  MsArena arena = ms_arena_new();
  uint8_t *vis = MS_ARENA_NEW_ARRAY(&arena, uint8_t, nf + 1);
  uint32_t *stack = MS_ARENA_NEW_ARRAY(&arena, uint32_t, nf + 1);
  uint32_t sp = 0;
  vis[root_fid] = 1;
  stack[sp++] = root_fid;
  bool pure = true;
  while (sp > 0 && pure) {
    const uint32_t fid = stack[--sp];
    const MirFunc *f = &m->funcs.ptr[fid];
    if (fid != root_fid && !is_std_file(m, f) && !is_empty_file(m, f)) {
      pure = false;
      break;
    }
    for (size_t bi = 0; bi < f->blocks.len && pure; bi++) {
      const MirBlockData *blk = &f->blocks.ptr[bi];
      for (size_t ii = 0; ii < blk->insts.len; ii++) {
        const MirInst *in = &blk->insts.ptr[ii];
        if (mir_call_fn(in) || in->op == MOP_ClosureNew) {
          if (in->imm.a < nf && !vis[in->imm.a]) {
            vis[in->imm.a] = 1;
            stack[sp++] = in->imm.a;
          }
        } else if (in->op == MOP_Clone && in->res != MIR_NONE &&
                   !mir_clone_is_pure(m, mir_value_ty(f, in->res))) {
          const MirTyData *cd = mir_ty_data(m, mir_ty_unscoped(mir_value_ty(f, in->res)));
          const uint32_t cfn1 = cd == NULL ? 0
                                : cd->kind == MK_TYPE ? m->type_defs.ptr[cd->id].clone_fn1
                                : (cd->kind == MK_ALTERNATIVE && !cd->is_opt) ? m->alts.ptr[cd->id].clone_fn1
                                : 0;
          if (cfn1 == 0 || cfn1 - 1 >= nf) {
            pure = false;
            break;
          }
          if (!vis[cfn1 - 1]) {
            vis[cfn1 - 1] = 1;
            stack[sp++] = cfn1 - 1;
          }
        } else if (mir_call_method(in)) {
          pure = false;
          break;
        }
      }
    }
  }
  ms_arena_free(&arena);
  return pure;
}

bool ms_verify_is_modeled_std_fn(const MirModule *m, uint32_t fid, bool *may_fault_out) {
  if (may_fault_out != NULL) *may_fault_out = false;
  if (fid >= m->funcs.len) return false;
  const MirFunc *cf = &m->funcs.ptr[fid];
  if (!is_std_func(m, cf)) return false;
  const MsSpan dname = cf->display != MS_NAME_EMPTY ? ms_names_span(&m->names, cf->display)
                                                    : ms_names_span(&m->names, cf->name);
  static const char *const TOTAL_MODELED[] = {
      "table_empty", "buf_empty",
      "List.length", "List.is_empty", "List.contains", "List.clone", "List.append",
      "List.clear", "List.reverse", "List.pop",
      "Bytes.length", "Bytes.is_empty", "Bytes.get_or", "Bytes.concat", "Bytes.equals",
      "Bytes.starts_with", "Bytes.ends_with", "Bytes.clone", "Bytes.reversed",
      "Set.contains", "Set.length", "Set.is_empty", "Set.clone", "Set.add", "Set.remove", "Set.clear",
      "Map.contains", "Map.length", "Map.is_empty", "Map.clone", "Map.get", "Map.add",
      "Map.add_default", "Map.remove", "Map.clear",
  };
  for (size_t i = 0; i < MS_COUNT_OF(TOTAL_MODELED); i++) {
    if (ms_span_is_text(dname, TOTAL_MODELED[i])) return std_callgraph_is_pure_std(m, fid);
  }
  static const char *const FAULTING_MODELED[] = {
      "List.get", "List.set", "Bytes.get", "Bytes.with_value",
  };
  for (size_t i = 0; i < MS_COUNT_OF(FAULTING_MODELED); i++) {
    if (ms_span_is_text(dname, FAULTING_MODELED[i])) {
      if (!std_callgraph_is_pure_std(m, fid)) return false;
      if (may_fault_out != NULL) *may_fault_out = true;
      return true;
    }
  }
  return false;
}

static bool is_opt_alt(const MirModule *m, MirTy ty, uint32_t *aid_out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  if (d->kind != MK_ALTERNATIVE || !ms_verify_is_liftable_alt(m, d->id)) return false;
  if (aid_out != NULL) *aid_out = d->id;
  return true;
}

bool ms_verify_lift_coll_ext(LiftCx *c, const MirInst *in, MsSpan ename, MsStrBuild *expr, bool *out_set_res) {
  if (ms_span_is_text(ename, "msrt_string_to_bytes") && in->nargs >= 1) {
    ms_strbuild_append(expr, ms_verify_lift_val_expr(c, in->args[0]));
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(ename, "msrt_bytes_concat") && in->nargs >= 2) {
    const MsSpan a = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan b = ms_verify_lift_val_expr(c, in->args[1]);
    ms_strbuild_printf(expr, "((%.*s) ++ (%.*s))", (int)a.len, a.ptr, (int)b.len, b.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(ename, "msrt_alloc") && in->res != MIR_NONE) {
    LitBuf *lb = MS_ARENA_NEW(&c->scratch, LitBuf);
    *lb = (LitBuf){0};
    c->vals[in->res] = (SymVal){.valid = true, .ty = MIR_PTR, .expr = ms_span_of_text("()"),
                                .list_tag = 4, .lit_buf = lb, .lit_off = 0};
    *out_set_res = false;
    return true;
  }
  return false;
}

bool ms_verify_lift_coll_call(LiftCx *c, const MirInst *in, MirTy rty, uint32_t *indent, MsStrBuild *out,
                              MsStrBuild *expr, bool *out_set_res) {
  if (!mir_call_fn(in) || in->imm.a >= c->m->funcs.len) return false;
  if (!ms_verify_is_modeled_std_fn(c->m, in->imm.a, NULL)) return false;
  const MirFunc *cf = &c->m->funcs.ptr[in->imm.a];
  const MsSpan dname = cf->display != MS_NAME_EMPTY ? ms_names_span(&c->m->names, cf->display)
                                                    : ms_names_span(&c->m->names, cf->name);

  if ((ms_span_is_text(dname, "table_empty") || ms_span_is_text(dname, "buf_empty")) && in->res != MIR_NONE) {
    c->vals[in->res] = (SymVal){.valid = true, .ty = rty, .expr = ms_span_of_text("()"), .is_empty_coll = true};
    *out_set_res = false;
    return true;
  }

  /* === List[T] methods === */
  if (ms_span_is_text(dname, "List.length") && in->nargs >= 1) {
    const MsSpan xs = ms_verify_lift_val_expr(c, in->args[0]);
    ms_strbuild_printf(expr, "(((%.*s).length : Int))", (int)xs.len, xs.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "List.is_empty") && in->nargs >= 1) {
    const MsSpan xs = ms_verify_lift_val_expr(c, in->args[0]);
    ms_strbuild_printf(expr, "((%.*s).isEmpty)", (int)xs.len, xs.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "List.contains") && in->nargs >= 2) {
    const MsSpan xs = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan v = ms_verify_lift_val_expr(c, in->args[1]);
    ms_strbuild_printf(expr, "((%.*s).contains (%.*s))", (int)xs.len, xs.ptr, (int)v.len, v.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "List.clone") && in->nargs >= 1) {
    ms_strbuild_append(expr, ms_verify_lift_val_expr(c, in->args[0]));
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "List.append") && in->nargs >= 2) {
    MsStrBuild cur = ms_strbuild_new();
    if (!read_slot_expr(c, in->args[0], &cur)) { ms_strbuild_free(&cur); return false; }
    const MsSpan v = ms_verify_lift_val_expr(c, in->args[1]);
    MsStrBuild next = ms_strbuild_new();
    const MsSpan cs = ms_strbuild_span(&cur);
    ms_strbuild_printf(&next, "((%.*s) ++ [(%.*s)])", (int)cs.len, cs.ptr, (int)v.len, v.ptr);
    ms_strbuild_free(&cur);
    if (!write_slot_expr(c, in->args[0], ms_verify_lift_copy_sb(c, &next))) c->failed = true;
    *out_set_res = false;
    return true;
  }
  if (ms_span_is_text(dname, "List.clear") && in->nargs >= 1) {
    if (!write_empty_slot(c, in->args[0])) return false;
    *out_set_res = false;
    return true;
  }
  if (ms_span_is_text(dname, "List.reverse") && in->nargs >= 1) {
    MsStrBuild cur = ms_strbuild_new();
    if (!read_slot_expr(c, in->args[0], &cur)) { ms_strbuild_free(&cur); return false; }
    MsStrBuild next = ms_strbuild_new();
    const MsSpan cs = ms_strbuild_span(&cur);
    ms_strbuild_printf(&next, "((%.*s).reverse)", (int)cs.len, cs.ptr);
    ms_strbuild_free(&cur);
    if (!write_slot_expr(c, in->args[0], ms_verify_lift_copy_sb(c, &next))) c->failed = true;
    *out_set_res = false;
    return true;
  }
  if (ms_span_is_text(dname, "List.pop") && in->nargs >= 1) {
    uint32_t aid = 0;
    if (!is_opt_alt(c->m, rty, &aid)) return false;
    MsStrBuild cur = ms_strbuild_new();
    if (!read_slot_expr(c, in->args[0], &cur)) { ms_strbuild_free(&cur); return false; }
    const MsSpan cs = ms_verify_lift_copy_sb(c, &cur);
    MsStrBuild next = ms_strbuild_new();
    ms_strbuild_printf(&next, "((%.*s).dropLast)", (int)cs.len, cs.ptr);
    if (!write_slot_expr(c, in->args[0], ms_verify_lift_copy_sb(c, &next))) {
      c->failed = true;
      *out_set_res = false;
      return true;
    }
    ms_strbuild_printf(expr, "(match (%.*s).getLast? with | none => MsAlt_%u.c_0 | some v => MsAlt_%u.c_1 v)",
                       (int)cs.len, cs.ptr, aid, aid);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "List.get") && in->nargs >= 2) {
    const MsSpan xs = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan idx = ms_verify_lift_val_expr(c, in->args[1]);
    const uint32_t tmp = c->tmp_counter++;
    ms_verify_lift_indent(out, *indent);
    ms_strbuild_printf(out, "let v_%u ← chkBounds (%.*s) (((%.*s).length : Int))\n",
                       tmp, (int)idx.len, idx.ptr, (int)xs.len, xs.ptr);
    ms_strbuild_printf(expr, "((%.*s).getD (v_%u.toNat) ", (int)xs.len, xs.ptr, tmp);
    ms_verify_emit_default_val(c->m, rty, expr);
    ms_strbuild_append_byte(expr, ')');
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "List.set") && in->nargs >= 3) {
    MsStrBuild cur = ms_strbuild_new();
    if (!read_slot_expr(c, in->args[0], &cur)) { ms_strbuild_free(&cur); return false; }
    const MsSpan idx = ms_verify_lift_val_expr(c, in->args[1]);
    const MsSpan val = ms_verify_lift_val_expr(c, in->args[2]);
    const MsSpan cs = ms_verify_lift_copy_sb(c, &cur);
    const uint32_t tmp = c->tmp_counter++;
    ms_verify_lift_indent(out, *indent);
    ms_strbuild_printf(out, "let v_%u ← chkBounds (%.*s) (((%.*s).length : Int))\n",
                       tmp, (int)idx.len, idx.ptr, (int)cs.len, cs.ptr);
    MsStrBuild next = ms_strbuild_new();
    ms_strbuild_printf(&next, "((%.*s).set (v_%u.toNat) (%.*s))",
                       (int)cs.len, cs.ptr, tmp, (int)val.len, val.ptr);
    if (!write_slot_expr(c, in->args[0], ms_verify_lift_copy_sb(c, &next))) c->failed = true;
    *out_set_res = false;
    return true;
  }

  /* === Bytes methods === */
  if (ms_span_is_text(dname, "Bytes.length") && in->nargs >= 1) {
    const MsSpan b = ms_verify_lift_val_expr(c, in->args[0]);
    ms_strbuild_printf(expr, "(((%.*s).length : Int))", (int)b.len, b.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.is_empty") && in->nargs >= 1) {
    const MsSpan b = ms_verify_lift_val_expr(c, in->args[0]);
    ms_strbuild_printf(expr, "((%.*s).isEmpty)", (int)b.len, b.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.get") && in->nargs >= 2) {
    const MsSpan b = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan idx = ms_verify_lift_val_expr(c, in->args[1]);
    const uint32_t tmp = c->tmp_counter++;
    ms_verify_lift_indent(out, *indent);
    ms_strbuild_printf(out, "let v_%u ← chkBounds (%.*s) (((%.*s).length : Int))\n",
                       tmp, (int)idx.len, idx.ptr, (int)b.len, b.ptr);
    ms_strbuild_printf(expr, "((((%.*s).getD (v_%u.toNat) 0).toNat : Int))", (int)b.len, b.ptr, tmp);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.get_or") && in->nargs >= 3) {
    const MsSpan b = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan idx = ms_verify_lift_val_expr(c, in->args[1]);
    const MsSpan def = ms_verify_lift_val_expr(c, in->args[2]);
    ms_strbuild_printf(expr,
                       "(if decide (0 ≤ (%.*s) ∧ (%.*s) < (((%.*s).length : Int))) then "
                       "((((%.*s).getD ((%.*s).toNat) 0).toNat : Int)) else (%.*s))",
                       (int)idx.len, idx.ptr, (int)idx.len, idx.ptr, (int)b.len, b.ptr,
                       (int)b.len, b.ptr, (int)idx.len, idx.ptr, (int)def.len, def.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.concat") && in->nargs >= 2) {
    const MsSpan a = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan b = ms_verify_lift_val_expr(c, in->args[1]);
    ms_strbuild_printf(expr, "((%.*s) ++ (%.*s))", (int)a.len, a.ptr, (int)b.len, b.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.equals") && in->nargs >= 2) {
    const MsSpan a = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan b = ms_verify_lift_val_expr(c, in->args[1]);
    ms_strbuild_printf(expr, "(decide ((%.*s) = (%.*s)))", (int)a.len, a.ptr, (int)b.len, b.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.starts_with") && in->nargs >= 2) {
    const MsSpan a = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan p = ms_verify_lift_val_expr(c, in->args[1]);
    ms_strbuild_printf(expr, "(List.isPrefixOf (%.*s) (%.*s))", (int)p.len, p.ptr, (int)a.len, a.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.ends_with") && in->nargs >= 2) {
    const MsSpan a = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan s = ms_verify_lift_val_expr(c, in->args[1]);
    ms_strbuild_printf(expr, "(List.isSuffixOf (%.*s) (%.*s))", (int)s.len, s.ptr, (int)a.len, a.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.clone") && in->nargs >= 1) {
    ms_strbuild_append(expr, ms_verify_lift_val_expr(c, in->args[0]));
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.reversed") && in->nargs >= 1) {
    const MsSpan a = ms_verify_lift_val_expr(c, in->args[0]);
    ms_strbuild_printf(expr, "((%.*s).reverse)", (int)a.len, a.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.with_value") && in->nargs >= 3) {
    const MsSpan b = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan idx = ms_verify_lift_val_expr(c, in->args[1]);
    const MsSpan val = ms_verify_lift_val_expr(c, in->args[2]);
    const uint32_t tmp = c->tmp_counter++;
    ms_verify_lift_indent(out, *indent);
    ms_strbuild_printf(out, "let v_%u ← chkBounds (%.*s) (((%.*s).length : Int))\n",
                       tmp, (int)idx.len, idx.ptr, (int)b.len, b.ptr);
    ms_strbuild_printf(expr, "((%.*s).set (v_%u.toNat) (UInt8.ofNat ((%.*s).toNat)))",
                       (int)b.len, b.ptr, tmp, (int)val.len, val.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }

  /* === Set[K] methods === */
  if (ms_span_is_text(dname, "Set.contains") && in->nargs >= 2) {
    const MsSpan s = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan k = ms_verify_lift_val_expr(c, in->args[1]);
    ms_strbuild_printf(expr, "(MsSet.contains (%.*s) (%.*s))", (int)s.len, s.ptr, (int)k.len, k.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Set.length") && in->nargs >= 1) {
    const MsSpan s = ms_verify_lift_val_expr(c, in->args[0]);
    ms_strbuild_printf(expr, "(MsSet.length (%.*s))", (int)s.len, s.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Set.is_empty") && in->nargs >= 1) {
    const MsSpan s = ms_verify_lift_val_expr(c, in->args[0]);
    ms_strbuild_printf(expr, "(MsSet.isEmpty (%.*s))", (int)s.len, s.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Set.clone") && in->nargs >= 1) {
    ms_strbuild_append(expr, ms_verify_lift_val_expr(c, in->args[0]));
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Set.add") && in->nargs >= 2) {
    MsStrBuild cur = ms_strbuild_new();
    if (!read_slot_expr(c, in->args[0], &cur)) { ms_strbuild_free(&cur); return false; }
    const MsSpan k = ms_verify_lift_val_expr(c, in->args[1]);
    MsStrBuild next = ms_strbuild_new();
    const MsSpan cs = ms_strbuild_span(&cur);
    ms_strbuild_printf(&next, "(MsSet.add (%.*s) (%.*s))", (int)cs.len, cs.ptr, (int)k.len, k.ptr);
    ms_strbuild_free(&cur);
    if (!write_slot_expr(c, in->args[0], ms_verify_lift_copy_sb(c, &next))) c->failed = true;
    *out_set_res = false;
    return true;
  }
  if (ms_span_is_text(dname, "Set.remove") && in->nargs >= 2) {
    MsStrBuild cur = ms_strbuild_new();
    if (!read_slot_expr(c, in->args[0], &cur)) { ms_strbuild_free(&cur); return false; }
    const MsSpan k = ms_verify_lift_val_expr(c, in->args[1]);
    MsStrBuild next = ms_strbuild_new();
    const MsSpan cs = ms_strbuild_span(&cur);
    ms_strbuild_printf(&next, "(MsSet.remove (%.*s) (%.*s))", (int)cs.len, cs.ptr, (int)k.len, k.ptr);
    ms_strbuild_free(&cur);
    if (!write_slot_expr(c, in->args[0], ms_verify_lift_copy_sb(c, &next))) c->failed = true;
    *out_set_res = false;
    return true;
  }
  if (ms_span_is_text(dname, "Set.clear") && in->nargs >= 1) {
    if (!write_empty_slot(c, in->args[0])) return false;
    *out_set_res = false;
    return true;
  }

  /* === Map[K, V] methods === */
  if (ms_span_is_text(dname, "Map.contains") && in->nargs >= 2) {
    const MsSpan m = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan k = ms_verify_lift_val_expr(c, in->args[1]);
    ms_strbuild_printf(expr, "(MsMap.contains (%.*s) (%.*s))", (int)m.len, m.ptr, (int)k.len, k.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Map.length") && in->nargs >= 1) {
    const MsSpan m = ms_verify_lift_val_expr(c, in->args[0]);
    ms_strbuild_printf(expr, "(MsMap.length (%.*s))", (int)m.len, m.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Map.is_empty") && in->nargs >= 1) {
    const MsSpan m = ms_verify_lift_val_expr(c, in->args[0]);
    ms_strbuild_printf(expr, "(MsMap.isEmpty (%.*s))", (int)m.len, m.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Map.clone") && in->nargs >= 1) {
    ms_strbuild_append(expr, ms_verify_lift_val_expr(c, in->args[0]));
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Map.get") && in->nargs >= 2) {
    uint32_t aid = 0;
    if (!is_opt_alt(c->m, rty, &aid)) return false;
    const MsSpan m = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan k = ms_verify_lift_val_expr(c, in->args[1]);
    ms_strbuild_printf(expr, "(match MsMap.get? (%.*s) (%.*s) with | none => MsAlt_%u.c_0 | some v => MsAlt_%u.c_1 v)",
                       (int)m.len, m.ptr, (int)k.len, k.ptr, aid, aid);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if ((ms_span_is_text(dname, "Map.add") || ms_span_is_text(dname, "Map.add_default")) && in->nargs >= 3) {
    MsStrBuild cur = ms_strbuild_new();
    if (!read_slot_expr(c, in->args[0], &cur)) { ms_strbuild_free(&cur); return false; }
    const MsSpan k = ms_verify_lift_val_expr(c, in->args[1]);
    const MsSpan v = ms_verify_lift_val_expr(c, in->args[2]);
    MsStrBuild next = ms_strbuild_new();
    const MsSpan cs = ms_strbuild_span(&cur);
    const char *op = ms_span_is_text(dname, "Map.add") ? "MsMap.add" : "MsMap.addDefault";
    ms_strbuild_printf(&next, "(%s (%.*s) (%.*s) (%.*s))", op, (int)cs.len, cs.ptr, (int)k.len, k.ptr, (int)v.len, v.ptr);
    ms_strbuild_free(&cur);
    if (!write_slot_expr(c, in->args[0], ms_verify_lift_copy_sb(c, &next))) c->failed = true;
    *out_set_res = false;
    return true;
  }
  if (ms_span_is_text(dname, "Map.remove") && in->nargs >= 2) {
    MsStrBuild cur = ms_strbuild_new();
    if (!read_slot_expr(c, in->args[0], &cur)) { ms_strbuild_free(&cur); return false; }
    const MsSpan k = ms_verify_lift_val_expr(c, in->args[1]);
    MsStrBuild next = ms_strbuild_new();
    const MsSpan cs = ms_strbuild_span(&cur);
    ms_strbuild_printf(&next, "(MsMap.remove (%.*s) (%.*s))", (int)cs.len, cs.ptr, (int)k.len, k.ptr);
    ms_strbuild_free(&cur);
    if (!write_slot_expr(c, in->args[0], ms_verify_lift_copy_sb(c, &next))) c->failed = true;
    *out_set_res = false;
    return true;
  }
  if (ms_span_is_text(dname, "Map.clear") && in->nargs >= 1) {
    if (!write_empty_slot(c, in->args[0])) return false;
    *out_set_res = false;
    return true;
  }

  return false;
}

bool ms_verify_lift_coll_type_new(LiftCx *c, const MirInst *in, MirTy rty, MsStrBuild *expr, bool *out_set_res) {
  const uint32_t tid = in->imm.a;
  if (tid >= c->m->type_defs.len) return false;
  const MirTypeDef *td = &c->m->type_defs.ptr[tid];
  const MsVerifyCollKind ck = ms_verify_coll_kind(c->m, tid);

  /* Internal Buf[T] / Table[S] backing structs used to construct empty or literal collections. */
  if (ck == MS_VC_NONE) {
    const MsSpan tname = ms_names_span(&c->m->names, td->name);
    if (ms_span_starts_with(tname, ms_span_of_text("Buf[")) && in->nargs >= 2 && in->res != MIR_NONE) {
      const SymVal ptr_v = in->args[0] < c->fn->values.len ? c->vals[in->args[0]] : (SymVal){0};
      const SymVal len_v = in->args[1] < c->fn->values.len ? c->vals[in->args[1]] : (SymVal){0};
      if (len_v.valid && len_v.is_const_int && len_v.const_int == 0) {
        c->vals[in->res] = (SymVal){.valid = true, .ty = rty, .expr = ms_span_of_text("()"), .is_empty_coll = true};
        *out_set_res = false;
        return true;
      }
      if (ptr_v.valid && ptr_v.list_tag == 4 && ptr_v.lit_buf != NULL &&
          len_v.valid && len_v.is_const_int && len_v.const_int == (int64_t)ptr_v.lit_buf->len) {
        c->vals[in->res] = (SymVal){.valid = true, .ty = rty, .expr = ms_span_of_text("()"),
                                    .list_tag = 4, .lit_buf = ptr_v.lit_buf};
        *out_set_res = false;
        return true;
      }
    }
    if (ms_span_starts_with(tname, ms_span_of_text("Table[")) && in->nargs >= 3 && in->res != MIR_NONE) {
      const SymVal len_v = in->args[2] < c->fn->values.len ? c->vals[in->args[2]] : (SymVal){0};
      if (len_v.valid && len_v.is_const_int && len_v.const_int == 0) {
        c->vals[in->res] = (SymVal){.valid = true, .ty = rty, .expr = ms_span_of_text("()"), .is_empty_coll = true};
        *out_set_res = false;
        return true;
      }
    }
    return false;
  }

  /* Wrapper collection construction: List[T], Set[K], Map[K, V], Bytes. */
  if (!ms_verify_is_liftable_record(c->m, tid) || in->nargs < 1) {
    c->failed = true;
    *out_set_res = false;
    return true;
  }
  const SymVal arg = in->args[0] < c->fn->values.len ? c->vals[in->args[0]] : (SymVal){0};
  if (arg.valid && arg.is_empty_coll) {
    ms_verify_emit_default_val(c->m, rty, expr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ck == MS_VC_LIST && arg.valid && arg.list_tag == 4 && arg.lit_buf != NULL) {
    const LitBuf *lb = arg.lit_buf;
    const uint32_t elem_size = mir_type_mem(&c->layouts, (MirTy)(td->seq_elem1 - 1)).size;
    /* Emit elements ordered by byte offset and verify dense 0, elem_size, 2*elem_size layout. */
    uint32_t *ord = MS_ARENA_NEW_ARRAY(&c->scratch, uint32_t, lb->len + 1);
    for (uint32_t k = 0; k < lb->len; k++) ord[k] = k;
    for (uint32_t i = 0; i < lb->len; i++) {
      for (uint32_t j = i + 1; j < lb->len; j++) {
        if (lb->offs[ord[j]] < lb->offs[ord[i]]) {
          const uint32_t t = ord[i];
          ord[i] = ord[j];
          ord[j] = t;
        }
      }
    }
    for (uint32_t k = 0; k < lb->len; k++) {
      if (elem_size == 0 || lb->offs[ord[k]] != (int64_t)k * (int64_t)elem_size) {
        c->failed = true;
        *out_set_res = false;
        return true;
      }
    }
    ms_strbuild_append_text(expr, "([");
    for (uint32_t k = 0; k < lb->len; k++) {
      if (k > 0) ms_strbuild_append_text(expr, ", ");
      const MsSpan e = lb->elems[ord[k]];
      ms_strbuild_printf(expr, "(%.*s)", (int)e.len, e.ptr);
    }
    ms_strbuild_append_text(expr, "] : ");
    ms_verify_emit_lean_type(c->m, rty, expr);
    ms_strbuild_append_byte(expr, ')');
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  c->failed = true;
  *out_set_res = false;
  return true;
}

bool ms_verify_lift_coll_type_get(LiftCx *c, const MirInst *in, MirTy rty, MsStrBuild *expr, bool *out_set_res) {
  if (in->nargs < 1 || in->args[0] >= c->fn->values.len) return false;
  const SymVal base = c->vals[in->args[0]];
  const MirTy bty = mir_ty_unscoped(mir_value_ty(c->fn, in->args[0]));
  const MirTyData *bd = mir_ty_data(c->m, bty);

  /* `type.get List[T].buf xs` -> Buf[T] view carrying the symbolic list expression & slot provenance. */
  if (bd->kind == MK_TYPE && ms_verify_coll_kind(c->m, bd->id) == MS_VC_LIST && in->imm.b == 0 && in->res != MIR_NONE) {
    if (!base.valid) { c->failed = true; *out_set_res = false; return true; }
    const MirTypeDef *td = &c->m->type_defs.ptr[bd->id];
    c->vals[in->res] = (SymVal){.valid = true, .ty = rty, .expr = base.expr,
                                .list_tag = 1, .elem_ty = (MirTy)(td->seq_elem1 - 1),
                                .has_src_slot = base.has_src_slot, .src_slot_id = base.src_slot_id,
                                .src_field_path = base.src_field_path, .src_path_len = base.src_path_len};
    *out_set_res = false;
    return true;
  }

  /* `type.get Buf[T].ptr / .len` on a list view. */
  if (base.valid && base.list_tag == 1 && in->res != MIR_NONE) {
    if (in->imm.b == 0) {
      c->vals[in->res] = (SymVal){.valid = true, .ty = rty, .expr = base.expr,
                                  .list_tag = 2, .elem_ty = base.elem_ty,
                                  .has_src_slot = base.has_src_slot, .src_slot_id = base.src_slot_id,
                                  .src_field_path = base.src_field_path, .src_path_len = base.src_path_len};
      *out_set_res = false;
      return true;
    }
    if (in->imm.b == 1) {
      ms_strbuild_printf(expr, "(((%.*s).length : Int))", (int)base.expr.len, base.expr.ptr);
      *out_set_res = true;
      return true;
    }
  }
  return false;
}

bool ms_verify_lift_coll_alt_new(LiftCx *c, const MirInst *in, bool *out_set_res) {
  if (in->res == MIR_NONE) return false;
  if (in->nargs == 1 && in->args[0] < c->fn->values.len) {
    const SymVal a = c->vals[in->args[0]];
    if (a.valid && a.list_tag == 4 && a.lit_buf != NULL) {
      c->vals[in->res] = (SymVal){.valid = true, .ty = mir_value_ty(c->fn, in->res), .expr = ms_span_of_text("()"),
                                  .list_tag = 4, .lit_buf = a.lit_buf};
      *out_set_res = false;
      return true;
    }
  }
  /* opt<ptr>.none used during empty/literal Buf/Table construction. */
  const MirAltDef *ad = in->imm.a < c->m->alts.len ? &c->m->alts.ptr[in->imm.a] : NULL;
  if (ad != NULL && !ms_verify_is_liftable_alt(c->m, in->imm.a) && in->nargs == 0 && in->imm.b == 0) {
    c->vals[in->res] = (SymVal){.valid = true, .ty = mir_value_ty(c->fn, in->res), .expr = ms_span_of_text("()"),
                                .is_empty_coll = true};
    *out_set_res = false;
    return true;
  }
  return false;
}

bool ms_verify_lift_coll_alt_get(LiftCx *c, const MirInst *in, bool *out_set_res) {
  if (in->res == MIR_NONE || in->nargs < 1 || in->args[0] >= c->fn->values.len) return false;
  const SymVal a = c->vals[in->args[0]];
  if (a.valid && a.list_tag == 2 && !mir_alt_is_tag(in)) {
    c->vals[in->res] = (SymVal){.valid = true, .ty = MIR_PTR, .expr = a.expr,
                                .list_tag = 2, .elem_ty = a.elem_ty,
                                .has_src_slot = a.has_src_slot, .src_slot_id = a.src_slot_id,
                                .src_field_path = a.src_field_path, .src_path_len = a.src_path_len};
    *out_set_res = false;
    return true;
  }
  return false;
}

bool ms_verify_lift_coll_ptr_add(LiftCx *c, const MirInst *in, bool *out_set_res) {
  if (in->res == MIR_NONE || in->nargs < 2 || in->args[0] >= c->fn->values.len || in->args[1] >= c->fn->values.len) {
    return false;
  }
  const SymVal base = c->vals[in->args[0]];
  const SymVal off = c->vals[in->args[1]];
  if (base.valid && base.list_tag == 2) {
    const uint32_t elem_size = mir_type_mem(&c->layouts, base.elem_ty).size;
    if (elem_size == 0) return false;
    MsSpan idx_expr;
    if (off.valid && off.has_mul_lhs && off.mul_const == (int64_t)elem_size) {
      idx_expr = ms_verify_lift_val_expr(c, off.mul_lhs);
    } else if (elem_size == 1) {
      idx_expr = ms_verify_lift_val_expr(c, in->args[1]);
    } else if (off.valid && off.has_mul_lhs && off.mul_const > (int64_t)elem_size &&
               (off.mul_const % (int64_t)elem_size) == 0) {
      const MsSpan lhs = ms_verify_lift_val_expr(c, off.mul_lhs);
      MsStrBuild ib = ms_strbuild_new();
      ms_strbuild_printf(&ib, "((%.*s) * (%lld : Int))", (int)lhs.len, lhs.ptr,
                         (long long)(off.mul_const / (int64_t)elem_size));
      idx_expr = ms_verify_lift_copy_sb(c, &ib);
    } else if (off.valid && off.is_const_int && off.const_int >= 0 &&
               (off.const_int % (int64_t)elem_size) == 0) {
      MsStrBuild ib = ms_strbuild_new();
      ms_strbuild_printf(&ib, "(%lld : Int)", (long long)(off.const_int / (int64_t)elem_size));
      idx_expr = ms_verify_lift_copy_sb(c, &ib);
    } else {
      return false;
    }
    c->vals[in->res] = (SymVal){.valid = true, .ty = MIR_PTR, .expr = base.expr,
                                .list_tag = 3, .elem_ty = base.elem_ty, .idx_expr = idx_expr,
                                .has_src_slot = base.has_src_slot, .src_slot_id = base.src_slot_id,
                                .src_field_path = base.src_field_path, .src_path_len = base.src_path_len};
    *out_set_res = false;
    return true;
  }
  if (base.valid && base.list_tag == 4 && base.lit_buf != NULL && off.valid && off.is_const_int) {
    c->vals[in->res] = (SymVal){.valid = true, .ty = MIR_PTR, .expr = ms_span_of_text("()"),
                                .list_tag = 4, .lit_buf = base.lit_buf, .lit_off = base.lit_off + off.const_int};
    *out_set_res = false;
    return true;
  }
  return false;
}

static void read_live_list_expr(const LiftCx *c, const SymVal *ptr, MsStrBuild *out) {
  if (ptr->has_src_slot) {
    if (ptr->src_path_len > 0) {
      ms_verify_lift_emit_field_read(c->slot_exprs[ptr->src_slot_id], ptr->src_field_path, ptr->src_path_len, out);
    } else {
      ms_strbuild_append(out, c->slot_exprs[ptr->src_slot_id]);
    }
  } else {
    ms_strbuild_append(out, ptr->expr);
  }
}

bool ms_verify_lift_coll_load(LiftCx *c, const MirInst *in, MsStrBuild *expr, bool *out_set_res) {
  if (in->nargs < 1 || in->args[0] >= c->fn->values.len) return false;
  const SymVal ptr = c->vals[in->args[0]];
  if (ptr.valid && ptr.list_tag == 3) {
    MsStrBuild cur = ms_strbuild_new();
    read_live_list_expr(c, &ptr, &cur);
    const MsSpan cs = ms_strbuild_span(&cur);
    MsStrBuild elem = ms_strbuild_new();
    ms_strbuild_printf(&elem, "((%.*s).getD ((%.*s).toNat) ",
                       (int)cs.len, cs.ptr, (int)ptr.idx_expr.len, ptr.idx_expr.ptr);
    ms_verify_emit_default_val(c->m, ptr.elem_ty, &elem);
    ms_strbuild_append_byte(&elem, ')');
    if (ptr.path_len > 0) ms_verify_lift_emit_field_read(ms_strbuild_span(&elem), ptr.field_path, ptr.path_len, expr);
    else ms_strbuild_append(expr, ms_strbuild_span(&elem));
    ms_strbuild_free(&elem);
    ms_strbuild_free(&cur);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  return false;
}

bool ms_verify_lift_coll_store(LiftCx *c, const MirInst *in, bool *out_set_res) {
  if (in->nargs < 2 || in->args[0] >= c->fn->values.len) return false;
  const SymVal ptr = c->vals[in->args[0]];
  if (ptr.valid && ptr.list_tag == 4 && ptr.lit_buf != NULL) {
    const MsSpan nv = ms_verify_lift_val_expr(c, in->args[1]);
    lit_buf_push(c, ptr.lit_buf, ptr.lit_off, nv);
    *out_set_res = false;
    return true;
  }
  if (ptr.valid && ptr.list_tag == 3 && ptr.has_src_slot) {
    if (!ms_verify_lift_note_slot_mut(c, ptr.src_slot_id, false)) {
      c->failed = true;
      *out_set_res = false;
      return true;
    }
    const MsSpan nv = ms_verify_lift_val_expr(c, in->args[1]);
    MsStrBuild cur = ms_strbuild_new();
    read_live_list_expr(c, &ptr, &cur);
    const MsSpan cs = ms_strbuild_span(&cur);
    MsStrBuild elem_val = ms_strbuild_new();
    if (ptr.path_len > 0) {
      MsStrBuild old_elem = ms_strbuild_new();
      ms_strbuild_printf(&old_elem, "((%.*s).getD ((%.*s).toNat) ",
                         (int)cs.len, cs.ptr, (int)ptr.idx_expr.len, ptr.idx_expr.ptr);
      ms_verify_emit_default_val(c->m, ptr.elem_ty, &old_elem);
      ms_strbuild_append_byte(&old_elem, ')');
      ms_verify_lift_emit_field_update(c->m, ms_strbuild_span(&old_elem), ptr.field_path, 0, ptr.path_len, nv, &elem_val);
      ms_strbuild_free(&old_elem);
    } else {
      ms_strbuild_append(&elem_val, nv);
    }
    const MsSpan evs = ms_strbuild_span(&elem_val);
    MsStrBuild next = ms_strbuild_new();
    ms_strbuild_printf(&next, "((%.*s).set ((%.*s).toNat) (%.*s))",
                       (int)cs.len, cs.ptr, (int)ptr.idx_expr.len, ptr.idx_expr.ptr,
                       (int)evs.len, evs.ptr);
    ms_strbuild_free(&elem_val);
    ms_strbuild_free(&cur);
    const MsSpan next_sp = ms_verify_lift_copy_sb(c, &next);
    if (ptr.src_path_len > 0) {
      MsStrBuild upd = ms_strbuild_new();
      ms_verify_lift_emit_field_update(c->m, c->slot_exprs[ptr.src_slot_id], ptr.src_field_path, 0, ptr.src_path_len,
                                       next_sp, &upd);
      c->slot_exprs[ptr.src_slot_id] = ms_verify_lift_copy_sb(c, &upd);
    } else {
      c->slot_exprs[ptr.src_slot_id] = next_sp;
    }
    *out_set_res = false;
    return true;
  }
  return false;
}
