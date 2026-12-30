/* compiler/verify/verify_lean_coll.c: symbolic Lean 4 lifting for Manuscript's built-in
 * collections (`List[T]`, `Bytes`, `Set[K]`, `Map[K, V]`): methods, indexing, literals, and empty ctors. */
#include "compiler/verify/verify_internal.h"

void ms_verify_lift_read_slot(const LiftCx *c, uint32_t slot_id, const PathStep *path, uint32_t path_len,
                              MsStrBuild *out) {
  const MsSpan base = c->slot_exprs[slot_id];
  if (path_len > 0) ms_verify_lift_emit_field_read(base, path, path_len, out);
  else ms_strbuild_append(out, base);
}

bool ms_verify_lift_write_slot(LiftCx *c, uint32_t slot_id, const PathStep *path, uint32_t path_len, MsSpan nv,
                               bool is_early_ret_blk) {
  if (!ms_verify_lift_note_slot_mut(c, slot_id, is_early_ret_blk)) {
    c->failed = true;
    return false;
  }
  if (path_len > 0) {
    MsStrBuild upd = ms_strbuild_new();
    ms_verify_lift_emit_field_update(c->m, c->slot_exprs[slot_id], path, 0, path_len, nv, &upd);
    c->slot_exprs[slot_id] = ms_verify_lift_copy_sb(c, &upd);
  } else {
    c->slot_exprs[slot_id] = nv;
  }
  return true;
}

static bool read_slot_expr(LiftCx *c, MirValue ptr_v, MsStrBuild *out) {
  if (ptr_v >= c->fn->values.len) return false;
  const SymVal sv = c->vals[ptr_v];
  if (!sv.valid || !sv.is_slot) return false;
  ms_verify_lift_read_slot(c, sv.slot_id, sv.field_path, sv.path_len, out);
  return true;
}

static bool write_slot_expr(LiftCx *c, MirValue ptr_v, MsSpan nv) {
  if (ptr_v >= c->fn->values.len) return false;
  const SymVal sv = c->vals[ptr_v];
  if (!sv.valid || !sv.is_slot) return false;
  return ms_verify_lift_write_slot(c, sv.slot_id, sv.field_path, sv.path_len, nv, false);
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
    if (fid != root_fid && !is_std_file(m, f) && !is_empty_file(m, f)) { pure = false; break; }
    for (size_t bi = 0; bi < f->blocks.len && pure; bi++) {
      const MirBlockData *blk = &f->blocks.ptr[bi];
      for (size_t ii = 0; ii < blk->insts.len; ii++) {
        const MirInst *in = &blk->insts.ptr[ii];
        if (mir_call_fn(in) || in->op == MOP_ClosureNew) {
          if (in->imm.a < nf && !vis[in->imm.a]) { vis[in->imm.a] = 1; stack[sp++] = in->imm.a; }
        } else if (in->op == MOP_Clone && in->res != MIR_NONE && !mir_clone_is_pure(m, mir_value_ty(f, in->res))) {
          const uint32_t cfn1 = ms_verify_clone_callee(m, mir_value_ty(f, in->res));
          if (cfn1 == 0 || cfn1 - 1 >= nf) { pure = false; break; }
          if (!vis[cfn1 - 1]) { vis[cfn1 - 1] = 1; stack[sp++] = cfn1 - 1; }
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

typedef enum CollMethodKind {
  CMK_EMPTY,
  CMK_CLONE,
  CMK_CLEAR,
  CMK_EXPR,
  CMK_MUT,
  CMK_CUSTOM,
} CollMethodKind;

typedef struct CollMethodSpec {
  const char *name;
  uint8_t min_args;
  uint8_t kind;
  bool may_fault;
  const char *tpl;
} CollMethodSpec;

static const CollMethodSpec COLL_METHODS[] = {
    {"table_empty", 0, CMK_EMPTY, false, NULL},
    {"buf_empty", 0, CMK_EMPTY, false, NULL},
    {"List.length", 1, CMK_EXPR, false, "((($0).length : Int))"},
    {"List.is_empty", 1, CMK_EXPR, false, "(($0).isEmpty)"},
    {"List.contains", 2, CMK_EXPR, false, "(($0).contains ($1))"},
    {"List.clone", 1, CMK_CLONE, false, NULL},
    {"List.append", 2, CMK_MUT, false, "(($0) ++ [($1)])"},
    {"List.clear", 1, CMK_CLEAR, false, NULL},
    {"List.reverse", 1, CMK_MUT, false, "(($0).reverse)"},
    {"List.pop", 1, CMK_CUSTOM, false, NULL},
    {"List.get", 2, CMK_CUSTOM, true, NULL},
    {"List.set", 3, CMK_CUSTOM, true, NULL},
    {"Bytes.length", 1, CMK_EXPR, false, "((($0).length : Int))"},
    {"Bytes.is_empty", 1, CMK_EXPR, false, "(($0).isEmpty)"},
    {"Bytes.get", 2, CMK_CUSTOM, true, NULL},
    {"Bytes.get_or", 3, CMK_CUSTOM, false, NULL},
    {"Bytes.concat", 2, CMK_EXPR, false, "(($0) ++ ($1))"},
    {"Bytes.equals", 2, CMK_EXPR, false, "(decide (($0) = ($1)))"},
    {"Bytes.starts_with", 2, CMK_EXPR, false, "(List.isPrefixOf ($1) ($0))"},
    {"Bytes.ends_with", 2, CMK_EXPR, false, "(List.isSuffixOf ($1) ($0))"},
    {"Bytes.clone", 1, CMK_CLONE, false, NULL},
    {"Bytes.reversed", 1, CMK_EXPR, false, "(($0).reverse)"},
    {"Bytes.with_value", 3, CMK_CUSTOM, true, NULL},
    {"Set.contains", 2, CMK_EXPR, false, "(MsSet.contains ($0) ($1))"},
    {"Set.length", 1, CMK_EXPR, false, "(MsSet.length ($0))"},
    {"Set.is_empty", 1, CMK_EXPR, false, "(MsSet.isEmpty ($0))"},
    {"Set.clone", 1, CMK_CLONE, false, NULL},
    {"Set.add", 2, CMK_MUT, false, "(MsSet.add ($0) ($1))"},
    {"Set.remove", 2, CMK_MUT, false, "(MsSet.remove ($0) ($1))"},
    {"Set.clear", 1, CMK_CLEAR, false, NULL},
    {"Map.contains", 2, CMK_EXPR, false, "(MsMap.contains ($0) ($1))"},
    {"Map.length", 1, CMK_EXPR, false, "(MsMap.length ($0))"},
    {"Map.is_empty", 1, CMK_EXPR, false, "(MsMap.isEmpty ($0))"},
    {"Map.clone", 1, CMK_CLONE, false, NULL},
    {"Map.get", 2, CMK_CUSTOM, false, NULL},
    {"Map.add", 3, CMK_MUT, false, "(MsMap.add ($0) ($1) ($2))"},
    {"Map.add_default", 3, CMK_MUT, false, "(MsMap.addDefault ($0) ($1) ($2))"},
    {"Map.remove", 2, CMK_MUT, false, "(MsMap.remove ($0) ($1))"},
    {"Map.clear", 1, CMK_CLEAR, false, NULL},
};

static const CollMethodSpec *find_coll_method(MsSpan dname) {
  for (size_t i = 0; i < MS_COUNT_OF(COLL_METHODS); i++) {
    if (ms_span_is_text(dname, COLL_METHODS[i].name)) return &COLL_METHODS[i];
  }
  return NULL;
}

bool ms_verify_is_modeled_std_fn(const MirModule *m, uint32_t fid, bool *may_fault_out) {
  if (may_fault_out != NULL) *may_fault_out = false;
  if (fid >= m->funcs.len) return false;
  const MirFunc *cf = &m->funcs.ptr[fid];
  if (!is_std_func(m, cf)) return false;
  const MsSpan dname = cf->display != MS_NAME_EMPTY ? ms_names_span(&m->names, cf->display)
                                                    : ms_names_span(&m->names, cf->name);
  const CollMethodSpec *spec = find_coll_method(dname);
  if (spec == NULL || !std_callgraph_is_pure_std(m, fid)) return false;
  if (may_fault_out != NULL) *may_fault_out = spec->may_fault;
  return true;
}

static bool is_opt_alt(const MirModule *m, MirTy ty, uint32_t *aid_out) {
  const MirTyData *d = mir_ty_data(m, mir_ty_unscoped(ty));
  if (d->kind != MK_ALTERNATIVE || !ms_verify_is_liftable_alt(m, d->id)) return false;
  if (aid_out != NULL) *aid_out = d->id;
  return true;
}

static uint32_t emit_chk_bounds(LiftCx *c, MsSpan idx, MsSpan coll, uint32_t indent, MsStrBuild *out) {
  const uint32_t tmp = c->tmp_counter++;
  ms_verify_lift_indent(out, indent);
  ms_strbuild_printf(out, "let v_%u ← chkBounds (%.*s) (((%.*s).length : Int))\n",
                     tmp, (int)idx.len, idx.ptr, (int)coll.len, coll.ptr);
  return tmp;
}

bool ms_verify_lift_coll_ext(LiftCx *c, const MirInst *in, MsSpan ename, MsStrBuild *expr, bool *out_set_res) {
  if (ms_span_is_text(ename, "msrt_string_to_bytes") && in->nargs >= 1) {
    ms_strbuild_append(expr, ms_verify_lift_val_expr(c, in->args[0]));
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(ename, "msrt_bytes_concat") && in->nargs >= 2) {
    const MsSpan a[2] = {ms_verify_lift_val_expr(c, in->args[0]), ms_verify_lift_val_expr(c, in->args[1])};
    ms_lean_emit_tpl(expr, "(($0) ++ ($1))", a);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(ename, "msrt_alloc") && in->res != MIR_NONE) {
    LitBuf *lb = MS_ARENA_NEW(&c->scratch, LitBuf);
    *lb = (LitBuf){0};
    c->vals[in->res] = (SymVal){.valid = true, .expr = ms_span_of_text("()"), .list_tag = 4, .lit_buf = lb};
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
  const CollMethodSpec *spec = find_coll_method(dname);
  if (spec == NULL || in->nargs < spec->min_args) return false;

  if (spec->kind == CMK_EMPTY) {
    if (in->res == MIR_NONE) return false;
    c->vals[in->res] = (SymVal){.valid = true, .expr = ms_span_of_text("()"), .is_empty_coll = true};
    *out_set_res = false;
    return true;
  }
  if (spec->kind == CMK_CLONE) {
    ms_strbuild_append(expr, ms_verify_lift_val_expr(c, in->args[0]));
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (spec->kind == CMK_CLEAR) {
    if (!write_empty_slot(c, in->args[0])) return false;
    *out_set_res = false;
    return true;
  }
  if (spec->kind == CMK_EXPR) {
    MsSpan args[3] = {0};
    for (uint8_t k = 0; k < spec->min_args; k++) args[k] = ms_verify_lift_val_expr(c, in->args[k]);
    ms_lean_emit_tpl(expr, spec->tpl, args);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (spec->kind == CMK_MUT) {
    MsStrBuild cur = ms_strbuild_new();
    if (!read_slot_expr(c, in->args[0], &cur)) { ms_strbuild_free(&cur); return false; }
    MsSpan args[3] = {ms_strbuild_span(&cur), {0}, {0}};
    for (uint8_t k = 1; k < spec->min_args; k++) args[k] = ms_verify_lift_val_expr(c, in->args[k]);
    MsStrBuild next = ms_strbuild_new();
    ms_lean_emit_tpl(&next, spec->tpl, args);
    ms_strbuild_free(&cur);
    if (!write_slot_expr(c, in->args[0], ms_verify_lift_copy_sb(c, &next))) c->failed = true;
    *out_set_res = false;
    return true;
  }

  /* Custom collection methods requiring option unwrapping or bounds checks. */
  if (ms_span_is_text(dname, "List.pop")) {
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
  if (ms_span_is_text(dname, "List.get")) {
    const MsSpan xs = ms_verify_lift_val_expr(c, in->args[0]);
    const uint32_t tmp = emit_chk_bounds(c, ms_verify_lift_val_expr(c, in->args[1]), xs, *indent, out);
    ms_strbuild_printf(expr, "((%.*s).getD (v_%u.toNat) ", (int)xs.len, xs.ptr, tmp);
    ms_verify_emit_default_val(c->m, rty, expr);
    ms_strbuild_append_byte(expr, ')');
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "List.set")) {
    MsStrBuild cur = ms_strbuild_new();
    if (!read_slot_expr(c, in->args[0], &cur)) { ms_strbuild_free(&cur); return false; }
    const MsSpan cs = ms_verify_lift_copy_sb(c, &cur);
    const MsSpan val = ms_verify_lift_val_expr(c, in->args[2]);
    const uint32_t tmp = emit_chk_bounds(c, ms_verify_lift_val_expr(c, in->args[1]), cs, *indent, out);
    MsStrBuild next = ms_strbuild_new();
    ms_strbuild_printf(&next, "((%.*s).set (v_%u.toNat) (%.*s))", (int)cs.len, cs.ptr, tmp, (int)val.len, val.ptr);
    if (!write_slot_expr(c, in->args[0], ms_verify_lift_copy_sb(c, &next))) c->failed = true;
    *out_set_res = false;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.get")) {
    const MsSpan b = ms_verify_lift_val_expr(c, in->args[0]);
    const uint32_t tmp = emit_chk_bounds(c, ms_verify_lift_val_expr(c, in->args[1]), b, *indent, out);
    ms_strbuild_printf(expr, "((((%.*s).getD (v_%u.toNat) 0).toNat : Int))", (int)b.len, b.ptr, tmp);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.get_or")) {
    const MsSpan a[3] = {ms_verify_lift_val_expr(c, in->args[0]), ms_verify_lift_val_expr(c, in->args[1]),
                         ms_verify_lift_val_expr(c, in->args[2])};
    ms_lean_emit_tpl(expr,
                     "(if decide (0 ≤ ($1) ∧ ($1) < ((($0).length : Int))) then "
                     "(((($0).getD (($1).toNat) 0).toNat : Int)) else ($2))",
                     a);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Bytes.with_value")) {
    const MsSpan b = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan val = ms_verify_lift_val_expr(c, in->args[2]);
    const uint32_t tmp = emit_chk_bounds(c, ms_verify_lift_val_expr(c, in->args[1]), b, *indent, out);
    ms_strbuild_printf(expr, "((%.*s).set (v_%u.toNat) (UInt8.ofNat ((%.*s).toNat)))",
                       (int)b.len, b.ptr, tmp, (int)val.len, val.ptr);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (ms_span_is_text(dname, "Map.get")) {
    uint32_t aid = 0;
    if (!is_opt_alt(c->m, rty, &aid)) return false;
    const MsSpan m = ms_verify_lift_val_expr(c, in->args[0]);
    const MsSpan k = ms_verify_lift_val_expr(c, in->args[1]);
    ms_strbuild_printf(expr, "(match MsMap.get? (%.*s) (%.*s) with | none => MsAlt_%u.c_0 | some v => MsAlt_%u.c_1 v)",
                       (int)m.len, m.ptr, (int)k.len, k.ptr, aid, aid);
    *out_set_res = in->res != MIR_NONE;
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
        c->vals[in->res] = (SymVal){.valid = true, .expr = ms_span_of_text("()"), .is_empty_coll = true};
        *out_set_res = false;
        return true;
      }
      if (ptr_v.valid && ptr_v.list_tag == 4 && ptr_v.lit_buf != NULL &&
          len_v.valid && len_v.is_const_int && len_v.const_int == (int64_t)ptr_v.lit_buf->len) {
        c->vals[in->res] = (SymVal){.valid = true, .expr = ms_span_of_text("()"),
                                    .list_tag = 4, .lit_buf = ptr_v.lit_buf};
        *out_set_res = false;
        return true;
      }
    }
    if (ms_span_starts_with(tname, ms_span_of_text("Table[")) && in->nargs >= 3 && in->res != MIR_NONE) {
      const SymVal len_v = in->args[2] < c->fn->values.len ? c->vals[in->args[2]] : (SymVal){0};
      if (len_v.valid && len_v.is_const_int && len_v.const_int == 0) {
        c->vals[in->res] = (SymVal){.valid = true, .expr = ms_span_of_text("()"), .is_empty_coll = true};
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
  (void)rty;
  if (in->nargs < 1 || in->args[0] >= c->fn->values.len) return false;
  const SymVal base = c->vals[in->args[0]];
  const MirTy bty = mir_ty_unscoped(mir_value_ty(c->fn, in->args[0]));
  const MirTyData *bd = mir_ty_data(c->m, bty);

  if (bd->kind == MK_TYPE && ms_verify_coll_kind(c->m, bd->id) == MS_VC_LIST && in->imm.b == 0 && in->res != MIR_NONE) {
    if (!base.valid) { c->failed = true; *out_set_res = false; return true; }
    const MirTypeDef *td = &c->m->type_defs.ptr[bd->id];
    c->vals[in->res] = (SymVal){.valid = true, .expr = base.expr,
                                .list_tag = 1, .elem_ty = (MirTy)(td->seq_elem1 - 1),
                                .has_src_slot = base.has_src_slot, .src_slot_id = base.src_slot_id,
                                .src_field_path = base.src_field_path, .src_path_len = base.src_path_len};
    *out_set_res = false;
    return true;
  }
  if (base.valid && base.list_tag == 1 && in->res != MIR_NONE) {
    if (in->imm.b == 0) {
      c->vals[in->res] = (SymVal){.valid = true, .expr = base.expr,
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
      c->vals[in->res] = (SymVal){.valid = true, .expr = ms_span_of_text("()"), .list_tag = 4, .lit_buf = a.lit_buf};
      *out_set_res = false;
      return true;
    }
  }
  const MirAltDef *ad = in->imm.a < c->m->alts.len ? &c->m->alts.ptr[in->imm.a] : NULL;
  if (ad != NULL && !ms_verify_is_liftable_alt(c->m, in->imm.a) && in->nargs == 0 && in->imm.b == 0) {
    c->vals[in->res] = (SymVal){.valid = true, .expr = ms_span_of_text("()"), .is_empty_coll = true};
    *out_set_res = false;
    return true;
  }
  return false;
}

bool ms_verify_lift_coll_alt_get(LiftCx *c, const MirInst *in, bool *out_set_res) {
  if (in->res == MIR_NONE || in->nargs < 1 || in->args[0] >= c->fn->values.len) return false;
  const SymVal a = c->vals[in->args[0]];
  if (a.valid && a.list_tag == 2 && !mir_alt_is_tag(in)) {
    c->vals[in->res] = (SymVal){.valid = true, .expr = a.expr,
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
      ms_lean_typed_int(&ib, off.const_int / (int64_t)elem_size, false);
      idx_expr = ms_verify_lift_copy_sb(c, &ib);
    } else {
      return false;
    }
    c->vals[in->res] = (SymVal){.valid = true, .expr = base.expr,
                                .list_tag = 3, .elem_ty = base.elem_ty, .idx_expr = idx_expr,
                                .has_src_slot = base.has_src_slot, .src_slot_id = base.src_slot_id,
                                .src_field_path = base.src_field_path, .src_path_len = base.src_path_len};
    *out_set_res = false;
    return true;
  }
  if (base.valid && base.list_tag == 4 && base.lit_buf != NULL && off.valid && off.is_const_int) {
    c->vals[in->res] = (SymVal){.valid = true, .expr = ms_span_of_text("()"),
                                .list_tag = 4, .lit_buf = base.lit_buf, .lit_off = base.lit_off + off.const_int};
    *out_set_res = false;
    return true;
  }
  return false;
}

static void read_live_list_expr(const LiftCx *c, const SymVal *ptr, MsStrBuild *out) {
  if (ptr->has_src_slot) ms_verify_lift_read_slot(c, ptr->src_slot_id, ptr->src_field_path, ptr->src_path_len, out);
  else ms_strbuild_append(out, ptr->expr);
}

void ms_verify_lift_read_list_elem(const LiftCx *c, const SymVal *sv, bool apply_field_path, MsStrBuild *out) {
  MsStrBuild cur = ms_strbuild_new();
  read_live_list_expr(c, sv, &cur);
  const MsSpan cs = ms_strbuild_span(&cur);
  MsStrBuild elem = ms_strbuild_new();
  ms_strbuild_printf(&elem, "((%.*s).getD ((%.*s).toNat) ",
                     (int)cs.len, cs.ptr, (int)sv->idx_expr.len, sv->idx_expr.ptr);
  ms_verify_emit_default_val(c->m, sv->elem_ty, &elem);
  ms_strbuild_append_byte(&elem, ')');
  if (apply_field_path && sv->path_len > 0) {
    ms_verify_lift_emit_field_read(ms_strbuild_span(&elem), sv->field_path, sv->path_len, out);
  } else {
    ms_strbuild_append(out, ms_strbuild_span(&elem));
  }
  ms_strbuild_free(&elem);
  ms_strbuild_free(&cur);
}

bool ms_verify_lift_coll_load(LiftCx *c, const MirInst *in, MsStrBuild *expr, bool *out_set_res) {
  if (in->nargs < 1 || in->args[0] >= c->fn->values.len) return false;
  const SymVal ptr = c->vals[in->args[0]];
  if (!ptr.valid || ptr.list_tag != 3) return false;
  ms_verify_lift_read_list_elem(c, &ptr, true, expr);
  *out_set_res = in->res != MIR_NONE;
  return true;
}

bool ms_verify_lift_coll_store(LiftCx *c, const MirInst *in, bool *out_set_res) {
  if (in->nargs < 2 || in->args[0] >= c->fn->values.len) return false;
  const SymVal ptr = c->vals[in->args[0]];
  if (ptr.valid && ptr.list_tag == 4 && ptr.lit_buf != NULL) {
    lit_buf_push(c, ptr.lit_buf, ptr.lit_off, ms_verify_lift_val_expr(c, in->args[1]));
    *out_set_res = false;
    return true;
  }
  if (ptr.valid && ptr.list_tag == 3 && ptr.has_src_slot) {
    const MsSpan nv = ms_verify_lift_val_expr(c, in->args[1]);
    MsStrBuild cur = ms_strbuild_new();
    read_live_list_expr(c, &ptr, &cur);
    const MsSpan cs = ms_strbuild_span(&cur);
    MsStrBuild elem_val = ms_strbuild_new();
    if (ptr.path_len > 0) {
      MsStrBuild old_elem = ms_strbuild_new();
      ms_verify_lift_read_list_elem(c, &ptr, false, &old_elem);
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
    (void)ms_verify_lift_write_slot(c, ptr.src_slot_id, ptr.src_field_path, ptr.src_path_len,
                                    ms_verify_lift_copy_sb(c, &next), false);
    *out_set_res = false;
    return true;
  }
  return false;
}
