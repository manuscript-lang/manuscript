/* compiler/verify/verify_lean_lift.c: symbolic SSA + slot lifter translating acyclic/branching MIR
 * functions, `fn var T.*` methods, and `verify` blocks into clean Lean 4 `Except String` definitions. */
#include "compiler/verify/verify_internal.h"

#include <stdio.h>
#include <string.h>

static bool is_int_ty(const MirModule *m, MirTy ty) {
  const MirTyKind k = (MirTyKind)mir_ty_data(m, mir_ty_unscoped(ty))->kind;
  return k == MK_INT || k == MK_INT8 || k == MK_INT16 || k == MK_INT32 ||
         k == MK_UINT8 || k == MK_UINT16 || k == MK_UINT32 || k == MK_UINT64;
}

static bool int_conv_is_lossless(MirTyKind src, MirTyKind dst) {
  if (src == dst) return true;
  const bool su = src == MK_UINT8 || src == MK_UINT16 || src == MK_UINT32 || src == MK_UINT64;
  const bool du = dst == MK_UINT8 || dst == MK_UINT16 || dst == MK_UINT32 || dst == MK_UINT64;
  const int sb = (src == MK_INT8 || src == MK_UINT8) ? 8 : (src == MK_INT16 || src == MK_UINT16) ? 16 : (src == MK_INT32 || src == MK_UINT32) ? 32 : 64;
  const int db = (dst == MK_INT8 || dst == MK_UINT8) ? 8 : (dst == MK_INT16 || dst == MK_UINT16) ? 16 : (dst == MK_INT32 || dst == MK_UINT32) ? 32 : 64;
  if (su == du) return db >= sb;
  return su && !du && db > sb;
}

MsSpan ms_verify_lift_copy_sb(LiftCx *c, MsStrBuild *sb) {
  const MsSpan res = ms_arena_copy(&c->scratch, ms_strbuild_span(sb));
  ms_strbuild_free(sb);
  return res;
}

static MsSpan copy_sb(LiftCx *c, MsStrBuild *sb) { return ms_verify_lift_copy_sb(c, sb); }

static uint32_t alloc_sym_slot(LiftCx *c, MsSpan init_expr, MirTy ty) {
  if (c->nslots >= c->cap_slots) {
    const uint32_t ncap = c->cap_slots == 0 ? 16u : c->cap_slots * 2u;
    MsSpan *arr = MS_ARENA_NEW_ARRAY(&c->scratch, MsSpan, ncap);
    MirTy *tarr = MS_ARENA_NEW_ARRAY(&c->scratch, MirTy, ncap);
    if (c->nslots > 0) {
      __builtin_memcpy(arr, c->slot_exprs, c->nslots * sizeof(MsSpan));
      __builtin_memcpy(tarr, c->slot_tys, c->nslots * sizeof(MirTy));
    }
    c->slot_exprs = arr;
    c->slot_tys = tarr;
    c->cap_slots = ncap;
  }
  const uint32_t id = c->nslots++;
  c->slot_exprs[id] = init_expr;
  c->slot_tys[id] = ty;
  return id;
}

static uint32_t alloc_given(LiftCx *c, MirTy ty) {
  if (c->ngivens >= c->cap_givens) {
    const uint32_t ncap = c->cap_givens == 0 ? 16u : c->cap_givens * 2u;
    GivenSym *arr = MS_ARENA_NEW_ARRAY(&c->scratch, GivenSym, ncap);
    if (c->ngivens > 0) __builtin_memcpy(arr, c->givens, c->ngivens * sizeof(GivenSym));
    c->givens = arr;
    c->cap_givens = ncap;
  }
  const uint32_t gid = c->ngivens++;
  c->givens[gid] = (GivenSym){.id = gid, .ty = ty};
  return gid;
}

void ms_verify_lift_indent(MsStrBuild *out, uint32_t n) {
  for (uint32_t i = 0; i < n; i++) ms_strbuild_append_text(out, "  ");
}

static void emit_indent(MsStrBuild *out, uint32_t n) { ms_verify_lift_indent(out, n); }

MsSpan ms_verify_lift_val_expr(LiftCx *c, MirValue v) {
  if (v >= c->fn->values.len || !c->vals[v].valid) { c->failed = true; return ms_span_of_text("()"); }
  return c->vals[v].expr;
}

static MsSpan val_expr(LiftCx *c, MirValue v) { return ms_verify_lift_val_expr(c, v); }

void ms_verify_lift_bin(LiftCx *c, const MirInst *in, MirTy rty, MsStrBuild *expr) {
  const MsSpan a = val_expr(c, in->args[0]), b = val_expr(c, in->args[1]);
  switch ((MirBin)in->imm.a) {
  case MB_ADD:
    if (!is_int_ty(c->m, rty)) { c->failed = true; break; }
    ms_strbuild_printf(expr, "(MirTyKind.wrap %s (%.*s + %.*s))", ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr, (int)b.len, b.ptr);
    break;
  case MB_SUB:
    if (!is_int_ty(c->m, rty)) { c->failed = true; break; }
    ms_strbuild_printf(expr, "(MirTyKind.wrap %s (%.*s - %.*s))", ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr, (int)b.len, b.ptr);
    break;
  case MB_MUL:
    if (!is_int_ty(c->m, rty)) { c->failed = true; break; }
    ms_strbuild_printf(expr, "(MirTyKind.wrap %s (%.*s * %.*s))", ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr, (int)b.len, b.ptr);
    break;
  case MB_SDIV: ms_strbuild_printf(expr, "(truncDiv %.*s %.*s)", (int)a.len, a.ptr, (int)b.len, b.ptr); break;
  case MB_SREM: ms_strbuild_printf(expr, "(truncRem %.*s %.*s)", (int)a.len, a.ptr, (int)b.len, b.ptr); break;
  case MB_SMIN: case MB_UMIN: ms_strbuild_printf(expr, "(min %.*s %.*s)", (int)a.len, a.ptr, (int)b.len, b.ptr); break;
  case MB_SMAX: case MB_UMAX: ms_strbuild_printf(expr, "(max %.*s %.*s)", (int)a.len, a.ptr, (int)b.len, b.ptr); break;
  case MB_AND:
    if (rty == MIR_BOOL) ms_strbuild_printf(expr, "(%.*s && %.*s)", (int)a.len, a.ptr, (int)b.len, b.ptr);
    else ms_strbuild_printf(expr, "(MirTyKind.ofU64 %s (MirTyKind.toU64 %.*s &&& MirTyKind.toU64 %.*s))",
                            ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr, (int)b.len, b.ptr);
    break;
  case MB_OR:
    if (rty == MIR_BOOL) ms_strbuild_printf(expr, "(%.*s || %.*s)", (int)a.len, a.ptr, (int)b.len, b.ptr);
    else ms_strbuild_printf(expr, "(MirTyKind.ofU64 %s (MirTyKind.toU64 %.*s ||| MirTyKind.toU64 %.*s))",
                            ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr, (int)b.len, b.ptr);
    break;
  case MB_XOR:
    if (rty == MIR_BOOL) ms_strbuild_printf(expr, "(%.*s != %.*s)", (int)a.len, a.ptr, (int)b.len, b.ptr);
    else ms_strbuild_printf(expr, "(MirTyKind.ofU64 %s (MirTyKind.toU64 %.*s ^^^ MirTyKind.toU64 %.*s))",
                            ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr, (int)b.len, b.ptr);
    break;
  case MB_SHL: {
    const char *sty = mir_ty_unscoped(rty) == MIR_UINT64 ? ".uint64" : ".int";
    ms_strbuild_printf(expr, "(MirTyKind.ofU64 %s (MirTyKind.toU64 %.*s <<< (MirTyKind.toU64 %.*s &&& 63)))",
                       sty, (int)a.len, a.ptr, (int)b.len, b.ptr);
    break;
  }
  case MB_LSHR: {
    const char *sty = mir_ty_unscoped(rty) == MIR_UINT64 ? ".uint64" : ".int";
    ms_strbuild_printf(expr, "(MirTyKind.ofU64 %s (MirTyKind.toU64 %.*s >>> (MirTyKind.toU64 %.*s &&& 63)))",
                       sty, (int)a.len, a.ptr, (int)b.len, b.ptr);
    break;
  }
  case MB_ASHR:
    ms_strbuild_printf(expr, "(Int.fdiv %.*s (2 ^ ((MirTyKind.toU64 %.*s).toNat %% 64)))",
                       (int)a.len, a.ptr, (int)b.len, b.ptr);
    break;
  case MB_ROTL:
    ms_strbuild_printf(expr, "(MirTyKind.ofU64 %s (rotl64 (MirTyKind.toU64 %.*s) (MirTyKind.toU64 %.*s)))",
                       ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr, (int)b.len, b.ptr);
    break;
  case MB_ROTR:
    ms_strbuild_printf(expr, "(MirTyKind.ofU64 %s (rotr64 (MirTyKind.toU64 %.*s) (MirTyKind.toU64 %.*s)))",
                       ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr, (int)b.len, b.ptr);
    break;
  default: c->failed = true; break;
  }
}

static void lift_bin(LiftCx *c, const MirInst *in, MirTy rty, MsStrBuild *expr) { ms_verify_lift_bin(c, in, rty, expr); }

void ms_verify_lift_cmp(LiftCx *c, const MirInst *in, MsStrBuild *expr) {
  const MsSpan a = val_expr(c, in->args[0]), b = val_expr(c, in->args[1]);
  const char *op = "=";
  switch ((MirCc)in->imm.a) {
  case MCC_EQ: op = "="; break;
  case MCC_NE: op = "≠"; break;
  case MCC_LT: case MCC_ULT: op = "<"; break;
  case MCC_LE: case MCC_ULE: op = "≤"; break;
  case MCC_GT: case MCC_UGT: op = ">"; break;
  case MCC_GE: case MCC_UGE: op = "≥"; break;
  }
  ms_strbuild_printf(expr, "(decide (%.*s %s %.*s))", (int)a.len, a.ptr, op, (int)b.len, b.ptr);
}

static void lift_cmp(LiftCx *c, const MirInst *in, MsStrBuild *expr) { ms_verify_lift_cmp(c, in, expr); }

static bool lift_call(LiftCx *c, const MirInst *in, MirTy rty, uint32_t *indent, MsStrBuild *out, MsStrBuild *expr,
                      bool *out_const_bool, bool *out_bool_val, bool *out_terminated) {
  if (mir_call_ext(in)) {
    const MsSpan ename = ms_names_span(&c->m->names, c->m->externs.ptr[in->imm.a].name);
    if (ms_span_starts_with(ename, ms_span_of_text("msrt_verify_given")) && c->is_verify_block) {
      if (!ms_verify_is_liftable_ty(c->m, rty)) { c->failed = true; return false; }
      const uint32_t gid = alloc_given(c, rty);
      ms_strbuild_printf(expr, "g_%u", gid);
      return true;
    }
    if (ms_span_is_text(ename, "msrt_verify_require")) {
      const SymVal cv = in->nargs >= 1 && in->args[0] < c->fn->values.len ? c->vals[in->args[0]] : (SymVal){0};
      if (cv.valid && cv.is_const_bool) {
        if (!cv.const_bool) {
          emit_indent(out, *indent);
          ms_strbuild_append_text(out, c->is_verify_block ? "return ()\n" : ".error \"require() precondition failed\"\n");
          *out_terminated = true;
        }
        return false;
      }
      const MsSpan cond = val_expr(c, in->args[0]);
      emit_indent(out, *indent);
      if (c->is_verify_block) ms_strbuild_printf(out, "if !(%.*s) then return () else do\n", (int)cond.len, cond.ptr);
      else ms_strbuild_printf(out, "if !(%.*s) then .error \"require() precondition failed\" else do\n", (int)cond.len, cond.ptr);
      (*indent)++;
      return false;
    }
    if (ms_span_is_text(ename, "msrt_verify_prove") && c->is_verify_block) {
      const SymVal cv = in->nargs >= 1 && in->args[0] < c->fn->values.len ? c->vals[in->args[0]] : (SymVal){0};
      if (cv.valid && cv.is_const_bool) {
        if (!cv.const_bool) {
          emit_indent(out, *indent);
          ms_strbuild_append_text(out, ".error \"prove() assertion failed\"\n");
          *out_terminated = true;
        }
        return false;
      }
      const MsSpan cond = val_expr(c, in->args[0]);
      emit_indent(out, *indent);
      ms_strbuild_printf(out, "if !(%.*s) then .error \"prove() assertion failed\" else do\n", (int)cond.len, cond.ptr);
      (*indent)++;
      return false;
    }
    if (ms_span_is_text(ename, "msrt_shield_enter") || ms_span_is_text(ename, "msrt_shield_exit") ||
        ms_span_is_text(ename, "msrt_drop_enter") || ms_span_is_text(ename, "msrt_drop_leave") ||
        ms_span_is_text(ename, "msrt_ops_add") || ms_span_is_text(ename, "msrt_task_grow") ||
        ms_span_is_text(ename, "msrt_string_free")) {
      return false;
    }
    if (ms_span_is_text(ename, "msrt_unwinding") || ms_span_is_text(ename, "msrt_fault_posted")) {
      ms_strbuild_append_text(expr, "false");
      *out_const_bool = true;
      *out_bool_val = false;
      return in->res != MIR_NONE;
    }
    if (ms_span_is_text(ename, "msrt_string_length") && in->nargs >= 1) {
      const MsSpan a = val_expr(c, in->args[0]);
      ms_strbuild_printf(expr, "(((%.*s).length : Int))", (int)a.len, a.ptr);
      return in->res != MIR_NONE;
    }
    if (ms_span_is_text(ename, "msrt_string_is_empty") && in->nargs >= 1) {
      const MsSpan a = val_expr(c, in->args[0]);
      ms_strbuild_printf(expr, "(decide ((%.*s).length = 0))", (int)a.len, a.ptr);
      return in->res != MIR_NONE;
    }
    if (ms_span_is_text(ename, "msrt_string_eq") && in->nargs >= 2) {
      const MsSpan a = val_expr(c, in->args[0]), b = val_expr(c, in->args[1]);
      ms_strbuild_printf(expr, "(decide ((%.*s) = (%.*s)))", (int)a.len, a.ptr, (int)b.len, b.ptr);
      return in->res != MIR_NONE;
    }
    if ((ms_span_is_text(ename, "msrt_string_concat") || ms_span_is_text(ename, "msrt_string_append")) && in->nargs >= 2) {
      const MsSpan a = val_expr(c, in->args[0]), b = val_expr(c, in->args[1]);
      ms_strbuild_printf(expr, "((%.*s) ++ (%.*s))", (int)a.len, a.ptr, (int)b.len, b.ptr);
      return in->res != MIR_NONE;
    }
    if ((ms_span_is_text(ename, "msrt_string_clone") || ms_span_is_text(ename, "msrt_string_borrow")) && in->nargs >= 1) {
      ms_strbuild_append(expr, val_expr(c, in->args[0]));
      return in->res != MIR_NONE;
    }
    bool coll_set = false;
    if (ms_verify_lift_coll_ext(c, in, ename, expr, &coll_set)) return coll_set;
    c->failed = true;
    return false;
  }
  {
    bool coll_set = false;
    if (ms_verify_lift_coll_call(c, in, rty, indent, out, expr, &coll_set)) return coll_set;
  }
  if (mir_call_fn(in) && in->imm.a < c->m->funcs.len) {
    const MirFunc *cf = &c->m->funcs.ptr[in->imm.a];
    const MsSpan cfile = cf->loc.file < c->m->files.len ? c->m->files.ptr[cf->loc.file] : (MsSpan){0};
    if (cfile.len == 0) {
      const MsSpan fname = ms_names_span(&c->m->names, cf->name);
      if (ms_span_is_text(fname, "string_eq_fast") && in->nargs >= 2) {
        const MsSpan a = val_expr(c, in->args[0]), b = val_expr(c, in->args[1]);
        ms_strbuild_printf(expr, "(decide ((%.*s) = (%.*s)))", (int)a.len, a.ptr, (int)b.len, b.ptr);
        return in->res != MIR_NONE;
      }
      if (ms_span_is_text(fname, "string_append_fast") && in->nargs >= 2) {
        const MsSpan a = val_expr(c, in->args[0]), b = val_expr(c, in->args[1]);
        ms_strbuild_printf(expr, "((%.*s) ++ (%.*s))", (int)a.len, a.ptr, (int)b.len, b.ptr);
        return in->res != MIR_NONE;
      }
      if (ms_span_is_text(fname, "string_starts_with_fast") && in->nargs >= 2) {
        const MsSpan a = val_expr(c, in->args[0]), b = val_expr(c, in->args[1]);
        ms_strbuild_printf(expr, "(List.isPrefixOf (%.*s) (%.*s))", (int)b.len, b.ptr, (int)a.len, a.ptr);
        return in->res != MIR_NONE;
      }
      if (ms_span_is_text(fname, "string_ends_with_fast") && in->nargs >= 2) {
        const MsSpan a = val_expr(c, in->args[0]), b = val_expr(c, in->args[1]);
        ms_strbuild_printf(expr, "(List.isSuffixOf (%.*s) (%.*s))", (int)b.len, b.ptr, (int)a.len, a.ptr);
        return in->res != MIR_NONE;
      }
    }
  }
  if (mir_call_fn(in) && in->imm.a < c->m->funcs.len && c->lifted_fn[in->imm.a]) {
    const uint32_t callee = in->imm.a, tmp = c->tmp_counter++;
    const bool cmut = c->mut_recv_fn[callee];
    uint32_t mut_slot = 0;
    if (cmut) {
      const SymVal sv = in->nargs > 0 ? c->vals[in->args[0]] : (SymVal){0};
      if (!sv.valid || !sv.is_slot || sv.path_len > 0) { c->failed = true; return false; }
      mut_slot = sv.slot_id;
      if (!ms_verify_lift_note_slot_mut(c, mut_slot, false)) { c->failed = true; return false; }
    }
    emit_indent(out, *indent);
    if (cmut) ms_strbuild_printf(out, "let (s_%u, v_%u) ← msCall (ms_fn_%u", tmp, tmp, callee);
    else ms_strbuild_printf(out, "let v_%u ← msCall (ms_fn_%u", tmp, callee);
    for (uint32_t a = 0; a < in->nargs; a++) {
      const MsSpan av = (a == 0 && cmut) ? c->slot_exprs[mut_slot] : val_expr(c, in->args[a]);
      ms_strbuild_printf(out, " (%.*s)", (int)av.len, av.ptr);
    }
    ms_strbuild_append_text(out, ")\n");
    if (cmut) {
      MsStrBuild sn = ms_strbuild_new();
      ms_strbuild_printf(&sn, "s_%u", tmp);
      c->slot_exprs[mut_slot] = copy_sb(c, &sn);
    }
    ms_strbuild_printf(expr, "v_%u", tmp);
    return in->res != MIR_NONE;
  }
  {
    bool ind_set = false;
    if (ms_verify_lift_ind_call(c, in, rty, indent, out, expr, &ind_set)) return ind_set;
  }
  c->failed = true;
  return false;
}

static void lift_edge(LiftCx *c, const MirTarget *edge, uint32_t indent, MsStrBuild *out) {
  if (c->loop_depth > 0 && edge->block == c->loop_stack[c->loop_depth - 1].hdr) {
    ms_verify_lift_loop_backedge(c, edge, indent, out);
    return;
  }
  if (c->is_loop_hdr != NULL && edge->block < c->fn->blocks.len && c->is_loop_hdr[edge->block] != 0) {
    for (uint32_t d = 0; d < c->loop_depth; d++) {
      if (c->loop_stack[d].hdr == edge->block) { c->failed = true; return; }
    }
    ms_verify_lift_counted_loop(c, edge->block, edge, indent, out);
    return;
  }
  const MirBlockData *dest = &c->fn->blocks.ptr[edge->block];
  for (uint32_t i = 0; i < edge->nargs && i < dest->params.len; i++) {
    c->vals[dest->params.ptr[i].value] = c->vals[edge->args[i]];
  }
  ms_verify_lift_block(c, edge->block, indent, out);
}

void ms_verify_lift_emit_field_read(MsSpan base, const PathStep *path, uint32_t n, MsStrBuild *out) {
  MsStrBuild cur = ms_strbuild_new();
  ms_strbuild_append(&cur, base);
  for (uint32_t i = 0; i < n; i++) {
    MsStrBuild next = ms_strbuild_new();
    const MsSpan cs = ms_strbuild_span(&cur);
    if (path[i].is_alt) {
      ms_strbuild_printf(&next, "(MsAlt_%u.get_%u_%u (%.*s))",
                         path[i].alt_id, path[i].case_idx, path[i].field_idx, (int)cs.len, cs.ptr);
    } else {
      ms_strbuild_printf(&next, "((%.*s).f_%u)", (int)cs.len, cs.ptr, path[i].field_idx);
    }
    ms_strbuild_free(&cur);
    cur = next;
  }
  ms_strbuild_append(out, ms_strbuild_span(&cur));
  ms_strbuild_free(&cur);
}

void ms_verify_lift_emit_field_update(const MirModule *m, MsSpan base, const PathStep *path, uint32_t idx, uint32_t n,
                                      MsSpan nv, MsStrBuild *out) {
  const PathStep st = path[idx];
  if (st.is_alt) {
    const MirAltDef *ad = &m->alts.ptr[st.alt_id];
    const uint32_t nf = st.case_idx < ad->ncases ? ad->cases[st.case_idx].nfields : 0;
    ms_strbuild_printf(out, "(MsAlt_%u.c_%u", st.alt_id, st.case_idx);
    for (uint32_t j = 0; j < nf; j++) {
      ms_strbuild_append_byte(out, ' ');
      if (j == st.field_idx) {
        if (idx + 1 == n) {
          ms_strbuild_printf(out, "(%.*s)", (int)nv.len, nv.ptr);
        } else {
          MsStrBuild sub_base = ms_strbuild_new();
          ms_strbuild_printf(&sub_base, "(MsAlt_%u.get_%u_%u (%.*s))",
                             st.alt_id, st.case_idx, st.field_idx, (int)base.len, base.ptr);
          ms_strbuild_append_byte(out, '(');
          ms_verify_lift_emit_field_update(m, ms_strbuild_span(&sub_base), path, idx + 1, n, nv, out);
          ms_strbuild_append_byte(out, ')');
          ms_strbuild_free(&sub_base);
        }
      } else {
        ms_strbuild_printf(out, "(MsAlt_%u.get_%u_%u (%.*s))",
                           st.alt_id, st.case_idx, j, (int)base.len, base.ptr);
      }
    }
    ms_strbuild_append_byte(out, ')');
    return;
  }
  if (idx + 1 == n) {
    ms_strbuild_printf(out, "(MsRec_%u.set_%u (%.*s) (%.*s))",
                       st.rec_tid, st.field_idx, (int)base.len, base.ptr, (int)nv.len, nv.ptr);
    return;
  }
  MsStrBuild sub_base = ms_strbuild_new();
  ms_strbuild_printf(&sub_base, "((%.*s).f_%u)", (int)base.len, base.ptr, st.field_idx);
  ms_strbuild_printf(out, "(MsRec_%u.set_%u (%.*s) ", st.rec_tid, st.field_idx, (int)base.len, base.ptr);
  ms_verify_lift_emit_field_update(m, ms_strbuild_span(&sub_base), path, idx + 1, n, nv, out);
  ms_strbuild_append_byte(out, ')');
  ms_strbuild_free(&sub_base);
}

void ms_verify_lift_block(LiftCx *c, uint32_t bid, uint32_t indent, MsStrBuild *out) {
  if (c->failed || bid >= c->fn->blocks.len || c->in_stack[bid] != 0) { c->failed = true; return; }
  c->in_stack[bid] = 1;
  const MirBlockData *blk = &c->fn->blocks.ptr[bid];
  const uint32_t saved_nslots = c->nslots;
  MsSpan *saved_slots = MS_ARENA_NEW_ARRAY(&c->scratch, MsSpan, saved_nslots + 1);
  if (saved_nslots > 0) __builtin_memcpy(saved_slots, c->slot_exprs, saved_nslots * sizeof(MsSpan));

  bool terminated = false;
  for (size_t ii = 0; !c->failed && !terminated && ii < blk->insts.len; ii++) {
    const MirInst *in = &blk->insts.ptr[ii];
    const MirTy rty = in->res != MIR_NONE ? mir_value_ty(c->fn, in->res) : MIR_VOID;
    MsStrBuild expr = ms_strbuild_new();
    bool set_res = in->res != MIR_NONE;
    bool is_cbool = false, cbool_val = false;
    bool is_cint = false;
    int64_t cint_val = 0;
    bool has_mul_lhs = false;
    MirValue mul_lhs = MIR_NONE;
    int64_t mul_const = 0;
    bool has_src_slot = false;
    uint32_t src_slot_id = 0, src_path_len = 0;
    PathStep *src_field_path = NULL;

    switch ((MirOp)in->op) {
    case MOP_Const:
      if (in->imm.tag == MI_INT && in->imm.a == 0) {
        const bool is_u64 = mir_ty_data(c->m, mir_ty_unscoped(rty))->kind == MK_UINT64;
        ms_strbuild_append_byte(&expr, '(');
        if (is_u64) ms_strbuild_printf(&expr, "%llu", (unsigned long long)(uint64_t)in->imm.i);
        else ms_strbuild_append_i64(&expr, in->imm.i);
        ms_strbuild_append_text(&expr, " : Int)");
        if (!is_u64 || in->imm.i >= 0) {
          is_cint = true;
          cint_val = in->imm.i;
        }
      } else if (in->imm.tag == MI_BOOL) {
        ms_strbuild_append_text(&expr, in->imm.a ? "true" : "false");
        is_cbool = true;
        cbool_val = in->imm.a != 0;
      } else if (in->imm.tag == MI_STR) {
        const MsSpan bytes = ms_names_span(&c->m->strings, in->imm.a);
        ms_strbuild_append_text(&expr, "([");
        for (size_t k = 0; k < bytes.len; k++) {
          if (k > 0) ms_strbuild_append_text(&expr, ", ");
          ms_strbuild_printf(&expr, "%u", (unsigned)bytes.ptr[k]);
        }
        ms_strbuild_append_text(&expr, "] : List UInt8)");
      } else if (in->imm.tag == MI_NONE) {
        ms_verify_emit_default_val(c->m, rty, &expr);
      } else {
        c->failed = true;
      }
      break;
    case MOP_Bin:
      lift_bin(c, in, rty, &expr);
      if ((MirBin)in->imm.a == MB_MUL && in->nargs >= 2) {
        const SymVal s0 = in->args[0] < c->fn->values.len ? c->vals[in->args[0]] : (SymVal){0};
        const SymVal s1 = in->args[1] < c->fn->values.len ? c->vals[in->args[1]] : (SymVal){0};
        if (s1.valid && s1.is_const_int && s1.const_int > 0) {
          has_mul_lhs = true;
          mul_lhs = in->args[0];
          mul_const = s1.const_int;
        } else if (s0.valid && s0.is_const_int && s0.const_int > 0) {
          has_mul_lhs = true;
          mul_lhs = in->args[1];
          mul_const = s0.const_int;
        }
      }
      break;
    case MOP_Cmp: lift_cmp(c, in, &expr); break;
    case MOP_Chk: {
      const MsSpan a = val_expr(c, in->args[0]);
      const char *tk = ms_lean_ty_kind(c->m, rty);
      const uint32_t tmp = c->tmp_counter++;
      emit_indent(out, indent);
      if (in->imm.a == MIC_NARROW) {
        ms_strbuild_printf(out, "let v_%u ← chkNarrow %s (%.*s)\n", tmp, tk, (int)a.len, a.ptr);
      } else {
        const MsSpan b = val_expr(c, in->args[1]);
        const char *h = (in->imm.a == MIC_IADD || in->imm.a == MIC_UADD) ? "chkAdd"
                      : (in->imm.a == MIC_ISUB || in->imm.a == MIC_USUB) ? "chkSub"
                      : (in->imm.a == MIC_IMUL || in->imm.a == MIC_UMUL) ? "chkMul"
                      : (in->imm.a == MIC_SDIV || in->imm.a == MIC_UDIV) ? "chkDiv"
                      : (in->imm.a == MIC_SREM || in->imm.a == MIC_UREM) ? "chkRem" : "chkBounds";
        if (in->imm.a == MIC_BOUNDS) ms_strbuild_printf(out, "let v_%u ← chkBounds (%.*s) (%.*s)\n", tmp, (int)a.len, a.ptr, (int)b.len, b.ptr);
        else ms_strbuild_printf(out, "let v_%u ← %s %s (%.*s) (%.*s)\n", tmp, h, tk, (int)a.len, a.ptr, (int)b.len, b.ptr);
      }
      ms_strbuild_printf(&expr, "v_%u", tmp);
      break;
    }
    case MOP_Unary: {
      const MsSpan a = val_expr(c, in->args[0]);
      if (in->imm.a == MU_NOT && rty == MIR_BOOL) {
        ms_strbuild_printf(&expr, "(!(%.*s))", (int)a.len, a.ptr);
      } else if (in->imm.a == MU_NOT && is_int_ty(c->m, rty)) {
        ms_strbuild_printf(&expr, "(MirTyKind.ofU64 %s (~~~(MirTyKind.toU64 %.*s)))",
                           ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr);
      } else if (in->imm.a == MU_NEG && is_int_ty(c->m, rty)) {
        ms_strbuild_printf(&expr, "(MirTyKind.wrap %s (-(%.*s)))", ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr);
      } else if (in->imm.a == MU_ABS && is_int_ty(c->m, rty)) {
        ms_strbuild_printf(&expr, "(MirTyKind.wrap %s ((Int.natAbs (%.*s) : Int)))",
                           ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr);
      } else if (in->imm.a == MU_CLZ && is_int_ty(c->m, rty)) {
        ms_strbuild_printf(&expr, "(Int.ofNat (clz64 (MirTyKind.toU64 %.*s)))", (int)a.len, a.ptr);
      } else if (in->imm.a == MU_CTZ && is_int_ty(c->m, rty)) {
        ms_strbuild_printf(&expr, "(Int.ofNat (ctz64 (MirTyKind.toU64 %.*s)))", (int)a.len, a.ptr);
      } else if (in->imm.a == MU_POPCNT && is_int_ty(c->m, rty)) {
        ms_strbuild_printf(&expr, "(Int.ofNat (popcnt64 (MirTyKind.toU64 %.*s)))", (int)a.len, a.ptr);
      } else {
        c->failed = true;
      }
      break;
    }
    case MOP_Leaf: {
      if (in->imm.a == MWD_LEN && in->nargs >= 1) {
        const MirTyData *ad = mir_ty_data(c->m, mir_ty_unscoped(mir_value_ty(c->fn, in->args[0])));
        const MsSpan a = val_expr(c, in->args[0]);
        if (ad->kind == MK_STR) {
          ms_strbuild_printf(&expr, "(((%.*s).length : Int))", (int)a.len, a.ptr);
        } else if (ad->kind == MK_TYPE) {
          const MsVerifyCollKind ck = ms_verify_coll_kind(c->m, ad->id);
          if (ck == MS_VC_BYTES || ck == MS_VC_LIST) {
            ms_strbuild_printf(&expr, "(((%.*s).length : Int))", (int)a.len, a.ptr);
          } else if (ck == MS_VC_SET) {
            ms_strbuild_printf(&expr, "(MsSet.length (%.*s))", (int)a.len, a.ptr);
          } else if (ck == MS_VC_MAP) {
            ms_strbuild_printf(&expr, "(MsMap.length (%.*s))", (int)a.len, a.ptr);
          } else {
            c->failed = true;
          }
        } else {
          c->failed = true;
        }
      } else {
        c->failed = true;
      }
      break;
    }
    case MOP_Conv: {
      const MsSpan a = val_expr(c, in->args[0]);
      const MirTy sty = mir_value_ty(c->fn, in->args[0]);
      if (in->imm.tag == MI_NONE && is_int_ty(c->m, rty) && is_int_ty(c->m, sty)) {
        const MirTyKind sk = (MirTyKind)mir_ty_data(c->m, mir_ty_unscoped(sty))->kind;
        const MirTyKind dk = (MirTyKind)mir_ty_data(c->m, mir_ty_unscoped(rty))->kind;
        if (int_conv_is_lossless(sk, dk)) ms_strbuild_append(&expr, a);
        else ms_strbuild_printf(&expr, "(MirTyKind.wrap %s (%.*s))", ms_lean_ty_kind(c->m, rty), (int)a.len, a.ptr);
      } else if (in->imm.tag == MI_KIND && in->imm.a == MCA_B2I) {
        ms_strbuild_printf(&expr, "(if %.*s then (1 : Int) else (0 : Int))", (int)a.len, a.ptr);
      } else if (in->imm.tag == MI_KIND && (in->imm.a == MCA_ALT_PLAIN || in->imm.a == MCA_ALT_BORROW)) {
        ms_strbuild_append(&expr, a);
      } else if (in->imm.tag == MI_KIND && in->imm.a == MCA_NARROW_OPT && is_int_ty(c->m, sty)) {
        const MirTyData *rd = mir_ty_data(c->m, mir_ty_unscoped(rty));
        if (rd->kind == MK_ALTERNATIVE && ms_verify_is_liftable_alt(c->m, rd->id) &&
            c->m->alts.ptr[rd->id].ncases == 2 && c->m->alts.ptr[rd->id].cases[1].nfields == 1 &&
            is_int_ty(c->m, c->m->alts.ptr[rd->id].cases[1].fields[0].ty)) {
          const MirTy dty = c->m->alts.ptr[rd->id].cases[1].fields[0].ty;
          ms_strbuild_printf(&expr, "(if MirTyKind.inRangeBool %s (%.*s) then MsAlt_%u.c_1 (%.*s) else MsAlt_%u.c_0)",
                             ms_lean_ty_kind(c->m, dty), (int)a.len, a.ptr, rd->id, (int)a.len, a.ptr, rd->id);
        } else {
          c->failed = true;
        }
      } else {
        c->failed = true;
      }
      break;
    }
    case MOP_Select: {
      const MsSpan cond = val_expr(c, in->args[0]), tv = val_expr(c, in->args[1]), fv = val_expr(c, in->args[2]);
      ms_strbuild_printf(&expr, "(if %.*s then %.*s else %.*s)", (int)cond.len, cond.ptr, (int)tv.len, tv.ptr, (int)fv.len, fv.ptr);
      break;
    }
    case MOP_TypeNew:
      if (ms_verify_lift_coll_type_new(c, in, rty, &expr, &set_res)) break;
      if (!ms_verify_is_liftable_record(c->m, in->imm.a)) { c->failed = true; break; }
      ms_strbuild_printf(&expr, "(MsRec_%u.mk", in->imm.a);
      for (uint32_t k = 0; k < in->nargs; k++) {
        const MsSpan a = val_expr(c, in->args[k]);
        ms_strbuild_printf(&expr, " (%.*s)", (int)a.len, a.ptr);
      }
      ms_strbuild_append_byte(&expr, ')');
      break;
    case MOP_TypeGet: {
      if (ms_verify_lift_coll_type_get(c, in, rty, &expr, &set_res)) break;
      const MsSpan a = val_expr(c, in->args[0]);
      ms_strbuild_printf(&expr, "((%.*s).f_%u)", (int)a.len, a.ptr, in->imm.b);
      break;
    }
    case MOP_AltNew: {
      if (ms_verify_lift_coll_alt_new(c, in, &set_res)) break;
      if (!ms_verify_is_liftable_alt(c->m, in->imm.a)) { c->failed = true; break; }
      const MirAltDef *ad = &c->m->alts.ptr[in->imm.a];
      ms_strbuild_printf(&expr, "(MsAlt_%u.c_%u", in->imm.a, in->imm.b);
      if (!(ad->std == MSTD_RESULT && in->imm.b == 1)) {
        for (uint32_t k = 0; k < in->nargs; k++) {
          const MsSpan a = val_expr(c, in->args[k]);
          ms_strbuild_printf(&expr, " (%.*s)", (int)a.len, a.ptr);
        }
      }
      ms_strbuild_append_byte(&expr, ')');
      break;
    }
    case MOP_AltGet: {
      if (ms_verify_lift_coll_alt_get(c, in, &set_res)) break;
      const MsSpan a = val_expr(c, in->args[0]);
      const MirTyData *sd = mir_ty_data(c->m, mir_ty_unscoped(mir_value_ty(c->fn, in->args[0])));
      if (sd->kind != MK_ALTERNATIVE || !ms_verify_is_liftable_alt(c->m, sd->id)) { c->failed = true; break; }
      if (mir_alt_is_tag(in)) {
        ms_strbuild_printf(&expr, "(MsAlt_%u.tag (%.*s))", sd->id, (int)a.len, a.ptr);
      } else if (c->m->alts.ptr[sd->id].std == MSTD_RESULT && in->imm.b == 1) {
        c->failed = true;
      } else {
        ms_strbuild_printf(&expr, "(MsAlt_%u.get_%u_%u (%.*s))", sd->id, in->imm.b, in->imm.c, (int)a.len, a.ptr);
      }
      break;
    }
    case MOP_Slot: {
      if (in->imm.tag != MI_TY || !ms_verify_is_liftable_ty(c->m, in->imm.a)) { c->failed = true; break; }
      MsStrBuild def = ms_strbuild_new();
      ms_verify_emit_default_val(c->m, in->imm.a, &def);
      const uint32_t sid = alloc_sym_slot(c, copy_sb(c, &def), in->imm.a);
      c->vals[in->res] = (SymVal){.valid = true, .ty = MIR_PTR, .expr = ms_span_of_text("()"), .is_slot = true, .slot_id = sid};
      set_res = false;
      break;
    }
    case MOP_PtrOf: {
      const MirTy vty = mir_value_ty(c->fn, in->args[0]);
      if (!ms_verify_is_liftable_ty(c->m, vty)) { c->failed = true; break; }
      const uint32_t sid = alloc_sym_slot(c, val_expr(c, in->args[0]), vty);
      c->vals[in->res] = (SymVal){.valid = true, .ty = MIR_PTR, .expr = ms_span_of_text("()"), .is_slot = true, .slot_id = sid};
      set_res = false;
      break;
    }
    case MOP_PtrField: {
      if (ms_verify_lift_cap_field(c, in, &set_res)) break;
      const SymVal base = in->args[0] < c->fn->values.len ? c->vals[in->args[0]] : (SymVal){0};
      if (!base.valid || !base.is_slot || (in->imm.tag != MI_FIELD && in->imm.tag != MI_ALTFIELD)) {
        c->failed = true;
        break;
      }
      if (in->imm.tag == MI_ALTFIELD &&
          (!ms_verify_is_liftable_alt(c->m, in->imm.a) ||
           (c->m->alts.ptr[in->imm.a].std == MSTD_RESULT && in->imm.b == 1))) {
        c->failed = true;
        break;
      }
      PathStep *npath = MS_ARENA_NEW_ARRAY(&c->scratch, PathStep, base.path_len + 1);
      if (base.path_len > 0) __builtin_memcpy(npath, base.field_path, base.path_len * sizeof(PathStep));
      if (in->imm.tag == MI_ALTFIELD) {
        npath[base.path_len] = (PathStep){.is_alt = true, .field_idx = in->imm.c, .alt_id = in->imm.a, .case_idx = in->imm.b};
      } else {
        npath[base.path_len] = (PathStep){.is_alt = false, .field_idx = in->imm.b, .rec_tid = in->imm.a};
      }
      c->vals[in->res] = (SymVal){.valid = true, .ty = MIR_PTR, .expr = ms_span_of_text("()"),
                                  .is_slot = true, .slot_id = base.slot_id,
                                  .field_path = npath, .path_len = base.path_len + 1};
      set_res = false;
      break;
    }
    case MOP_PtrAdd:
      if (!ms_verify_lift_coll_ptr_add(c, in, &set_res)) c->failed = true;
      break;
    case MOP_Load:
    case MOP_MoveOut: {
      if (ms_verify_lift_cap_load(c, in, &expr, &set_res)) break;
      if (ms_verify_lift_coll_load(c, in, &expr, &set_res)) break;
      const SymVal ptr = in->args[0] < c->fn->values.len ? c->vals[in->args[0]] : (SymVal){0};
      if (!ptr.valid || !ptr.is_slot) { c->failed = true; break; }
      const MsSpan sval = c->slot_exprs[ptr.slot_id];
      if (ptr.path_len > 0) ms_verify_lift_emit_field_read(sval, ptr.field_path, ptr.path_len, &expr);
      else ms_strbuild_append(&expr, sval);
      has_src_slot = true;
      src_slot_id = ptr.slot_id;
      src_field_path = ptr.field_path;
      src_path_len = ptr.path_len;
      break;
    }
    case MOP_Store: {
      if (ms_verify_lift_coll_store(c, in, &set_res)) break;
      const SymVal ptr = in->args[0] < c->fn->values.len ? c->vals[in->args[0]] : (SymVal){0};
      if (!ptr.valid || !ptr.is_slot) { c->failed = true; break; }
      if (!ms_verify_lift_note_slot_mut(c, ptr.slot_id, blk->term.kind == MT_RET)) {
        c->failed = true;
        break;
      }
      const MsSpan nv = val_expr(c, in->args[1]);
      if (ptr.path_len > 0) {
        const MsSpan old_rec = c->slot_exprs[ptr.slot_id];
        MsStrBuild upd = ms_strbuild_new();
        ms_verify_lift_emit_field_update(c->m, old_rec, ptr.field_path, 0, ptr.path_len, nv, &upd);
        c->slot_exprs[ptr.slot_id] = copy_sb(c, &upd);
      } else {
        c->slot_exprs[ptr.slot_id] = nv;
      }
      set_res = false;
      break;
    }
    case MOP_ClosureNew:
      if (!ms_verify_lift_closure_new(c, in, &expr, &set_res)) c->failed = true;
      break;
    case MOP_IfaceNew:
      if (!ms_verify_lift_iface_new(c, in, &expr, &set_res)) c->failed = true;
      break;
    case MOP_Clone:
      if (!mir_clone_is_pure(c->m, rty)) { c->failed = true; break; }
      ms_strbuild_append(&expr, val_expr(c, in->args[0]));
      break;
    case MOP_Drop: case MOP_Release: case MOP_FaultSite: case MOP_StackNear:
      if (in->res != MIR_NONE) {
        ms_strbuild_append_text(&expr, "false");
        is_cbool = true;
        cbool_val = false;
      }
      break;
    case MOP_Call: set_res = lift_call(c, in, rty, &indent, out, &expr, &is_cbool, &cbool_val, &terminated); break;
    default: c->failed = true; break;
    }

    if (!c->failed && !terminated && set_res) {
      c->vals[in->res] = (SymVal){.valid = true, .ty = rty, .expr = copy_sb(c, &expr),
                                  .is_const_bool = is_cbool, .const_bool = cbool_val,
                                  .is_const_int = is_cint, .const_int = cint_val,
                                  .has_src_slot = has_src_slot, .src_slot_id = src_slot_id,
                                  .src_field_path = src_field_path, .src_path_len = src_path_len,
                                  .has_mul_lhs = has_mul_lhs, .mul_lhs = mul_lhs, .mul_const = mul_const};
    } else {
      ms_strbuild_free(&expr);
    }
  }

  if (!c->failed && !terminated) {
    const MirTerm *t = &blk->term;
    if (t->kind == MT_BR) {
      lift_edge(c, &t->a, indent, out);
    } else if (t->kind == MT_CONDBR) {
      const SymVal cv = t->value < c->fn->values.len ? c->vals[t->value] : (SymVal){0};
      if (cv.valid && cv.is_const_bool) {
        lift_edge(c, cv.const_bool ? &t->a : &t->b, indent, out);
      } else {
        const MsSpan cond = val_expr(c, t->value);
        emit_indent(out, indent);
        ms_strbuild_printf(out, "if (%.*s) then do\n", (int)cond.len, cond.ptr);
        const bool track = t->value < c->fn->values.len;
        if (track) {
          c->vals[t->value].is_const_bool = true;
          c->vals[t->value].const_bool = true;
        }
        lift_edge(c, &t->a, indent + 1, out);
        emit_indent(out, indent);
        ms_strbuild_append_text(out, "else do\n");
        if (track) {
          c->vals[t->value].is_const_bool = true;
          c->vals[t->value].const_bool = false;
        }
        lift_edge(c, &t->b, indent + 1, out);
        if (track) c->vals[t->value] = cv;
      }
    } else if (t->kind == MT_SWITCH) {
      const MsSpan scrut = val_expr(c, t->value);
      const bool is_u64 = t->value < c->fn->values.len &&
                          mir_ty_data(c->m, mir_ty_unscoped(mir_value_ty(c->fn, t->value)))->kind == MK_UINT64;
      for (uint32_t ci = 0; ci < t->ncases; ci++) {
        emit_indent(out, indent);
        if (is_u64) {
          ms_strbuild_printf(out, "if (%.*s) == (%llu : Int) then do\n", (int)scrut.len, scrut.ptr,
                             (unsigned long long)(uint64_t)t->cases[ci].value);
        } else {
          ms_strbuild_printf(out, "if (%.*s) == (%lld : Int) then do\n", (int)scrut.len, scrut.ptr,
                             (long long)t->cases[ci].value);
        }
        lift_edge(c, &t->cases[ci].target, indent + 1, out);
        emit_indent(out, indent);
        ms_strbuild_append_text(out, "else ");
      }
      ms_strbuild_append_text(out, "do\n");
      lift_edge(c, &t->b, indent + 1, out);
    } else if (t->kind == MT_RET) {
      if (c->loop_depth > 0) {
        if (!c->loop_stack[c->loop_depth - 1].early_ret) {
          c->failed = true;
        } else {
          emit_indent(out, indent);
          if (t->value == MIR_NONE) {
            ms_strbuild_append_text(out, "return (.inl ())\n");
          } else {
            const MsSpan rv = val_expr(c, t->value);
            ms_strbuild_printf(out, "return (.inl (%.*s))\n", (int)rv.len, rv.ptr);
          }
        }
      } else {
        emit_indent(out, indent);
        if (c->is_verify_block) {
          ms_strbuild_append_text(out, "return ()\n");
        } else if (c->is_mut_method) {
          const MsSpan sf = c->slot_exprs[0];
          if (t->value == MIR_NONE) ms_strbuild_printf(out, "return ((%.*s), ())\n", (int)sf.len, sf.ptr);
          else { const MsSpan rv = val_expr(c, t->value); ms_strbuild_printf(out, "return ((%.*s), (%.*s))\n", (int)sf.len, sf.ptr, (int)rv.len, rv.ptr); }
        } else if (t->value == MIR_NONE) {
          ms_strbuild_append_text(out, "return ()\n");
        } else {
          const MsSpan rv = val_expr(c, t->value);
          ms_strbuild_printf(out, "return (%.*s)\n", (int)rv.len, rv.ptr);
        }
      }
    } else if (t->kind == MT_FAULT) {
      emit_indent(out, indent);
      ms_strbuild_append_text(out, ".error \"fault\"\n");
    } else {
      emit_indent(out, indent);
      ms_strbuild_append_text(out, c->is_verify_block ? "return ()\n" : ".error \"unreachable\"\n");
    }
  }

  if (saved_nslots > 0) __builtin_memcpy(c->slot_exprs, saved_slots, saved_nslots * sizeof(MsSpan));
  c->nslots = saved_nslots;
  c->in_stack[bid] = 0;
}

bool ms_verify_lift_func(const MsVerifyLeanMeta *meta, uint32_t fid, bool is_mut_method, MirTy mut_self_ty,
                         bool is_closure, const bool *lifted_fn, const bool *mut_recv_fn,
                         const bool *is_closure_fn, const bool *iface_m_lifted, uint32_t max_iface_methods,
                         MsStrBuild *out) {
  const MirModule *m = meta->module;
  const MirFunc *fn = &m->funcs.ptr[fid];
  const MsVerifyFuncInfo *fi = &meta->finfo[fid];
  if (fn->glue || fn->blocks.len == 0) return false;
  if (fi->has_loops && !fi->counted_loop) return false;
  if (!ms_verify_is_liftable_ty(m, fn->ret)) return false;
  if (is_closure) {
    if (fn->nparams < 1) return false;
    for (uint32_t k = 0; k < fn->ncaptures; k++) {
      if (!ms_verify_is_liftable_ty(m, fn->captures[k])) return false;
    }
    for (uint32_t p = 1; p < fn->nparams; p++) {
      if (!ms_verify_is_liftable_ty(m, fn->params[p].ty)) return false;
    }
  } else {
    for (uint32_t p = 0; p < fn->nparams; p++) {
      if (!ms_verify_is_liftable_ty(m, (p == 0 && is_mut_method) ? mut_self_ty : fn->params[p].ty)) return false;
    }
  }

  LiftCx c = {.m = m, .fn = fn, .lifted_fn = lifted_fn, .mut_recv_fn = mut_recv_fn,
              .is_closure_fn = is_closure_fn, .iface_m_lifted = iface_m_lifted,
              .max_iface_methods = max_iface_methods,
              .scratch = ms_arena_new(),
              .is_mut_method = is_mut_method, .is_closure = is_closure};
  mir_layouts_init(&c.layouts, m);
  c.vals = MS_ARENA_NEW_ARRAY(&c.scratch, SymVal, fn->values.len + 1);
  c.in_stack = MS_ARENA_NEW_ARRAY(&c.scratch, uint8_t, fn->blocks.len + 1);
  if (fi->counted_loop) {
    c.is_loop_hdr = MS_ARENA_NEW_ARRAY(&c.scratch, uint8_t, fn->blocks.len + 1);
    c.loop_stack = MS_ARENA_NEW_ARRAY(&c.scratch, LoopFrame, fn->blocks.len + 1);
    ms_verify_collect_loop_headers(fn, c.is_loop_hdr);
  }

  const MirBlockData *entry = &fn->blocks.ptr[0];
  for (uint32_t p = 0; p < fn->nparams && p < entry->params.len; p++) {
    const MirValue pv = entry->params.ptr[p].value;
    if (p == 0 && is_closure) {
      c.vals[pv] = (SymVal){.valid = true, .ty = MIR_PTR, .expr = ms_span_of_text("()"), .is_cap_env = true};
      continue;
    }
    MsStrBuild pn = ms_strbuild_new();
    ms_strbuild_printf(&pn, "p_%u", p);
    const MsSpan pspan = copy_sb(&c, &pn);
    if (p == 0 && is_mut_method) {
      const uint32_t sid = alloc_sym_slot(&c, pspan, mut_self_ty);
      c.vals[pv] = (SymVal){.valid = true, .ty = MIR_PTR, .expr = pspan, .is_slot = true, .slot_id = sid};
    } else {
      c.vals[pv] = (SymVal){.valid = true, .ty = fn->params[p].ty, .expr = pspan};
    }
  }

  MsStrBuild body = ms_strbuild_new();
  ms_verify_lift_block(&c, 0, 1, &body);
  const bool ok = !c.failed;
  if (ok) {
    ms_strbuild_printf(out, "@[simp] def ms_fn_%u", fid);
    if (is_closure) {
      for (uint32_t k = 0; k < fn->ncaptures; k++) {
        ms_strbuild_printf(out, " (c_%u : ", k);
        ms_verify_emit_lean_type(m, fn->captures[k], out);
        ms_strbuild_append_byte(out, ')');
      }
      if (fn->nparams == 1) {
        ms_strbuild_append_text(out, " (_u : Unit)");
      } else {
        for (uint32_t p = 1; p < fn->nparams; p++) {
          ms_strbuild_printf(out, " (p_%u : ", p);
          ms_verify_emit_lean_type(m, fn->params[p].ty, out);
          ms_strbuild_append_byte(out, ')');
        }
      }
    } else {
      for (uint32_t p = 0; p < fn->nparams; p++) {
        ms_strbuild_printf(out, " (p_%u : ", p);
        ms_verify_emit_lean_type(m, (p == 0 && is_mut_method) ? mut_self_ty : fn->params[p].ty, out);
        ms_strbuild_append_byte(out, ')');
      }
    }
    ms_strbuild_append_text(out, " : Except String ");
    if (is_mut_method) {
      ms_strbuild_append_byte(out, '(');
      ms_verify_emit_lean_type(m, mut_self_ty, out);
      ms_strbuild_append_text(out, " × ");
      ms_verify_emit_lean_type(m, fn->ret, out);
      ms_strbuild_append_byte(out, ')');
    } else {
      ms_verify_emit_lean_type(m, fn->ret, out);
    }
    ms_strbuild_append_text(out, " := do\n");
    ms_strbuild_append(out, ms_strbuild_span(&body));
    ms_strbuild_append_byte(out, '\n');
  }
  ms_strbuild_free(&body);
  mir_layouts_free(&c.layouts);
  ms_arena_free(&c.scratch);
  return ok;
}

bool ms_verify_lift_verify_block(const MsVerifyLeanMeta *meta, const MsVerifyBlockMir *vb, uint32_t vb_idx,
                                 const bool *lifted_fn, const bool *mut_recv_fn, const bool *is_closure_fn,
                                 const bool *iface_m_lifted, uint32_t max_iface_methods, MsStrBuild *out) {
  const MirModule *m = meta->module;
  const MirFunc *fn = &m->funcs.ptr[vb->func];
  const MsVerifyFuncInfo *vfi = &meta->finfo[vb->func];
  if ((vfi->has_loops && !vfi->counted_loop) || fn->blocks.len == 0) return false;

  LiftCx c = {.m = m, .fn = fn, .lifted_fn = lifted_fn, .mut_recv_fn = mut_recv_fn,
              .is_closure_fn = is_closure_fn, .iface_m_lifted = iface_m_lifted,
              .max_iface_methods = max_iface_methods,
              .scratch = ms_arena_new(), .is_verify_block = true};
  mir_layouts_init(&c.layouts, m);
  c.vals = MS_ARENA_NEW_ARRAY(&c.scratch, SymVal, fn->values.len + 1);
  c.in_stack = MS_ARENA_NEW_ARRAY(&c.scratch, uint8_t, fn->blocks.len + 1);
  if (vfi->counted_loop) {
    c.is_loop_hdr = MS_ARENA_NEW_ARRAY(&c.scratch, uint8_t, fn->blocks.len + 1);
    c.loop_stack = MS_ARENA_NEW_ARRAY(&c.scratch, LoopFrame, fn->blocks.len + 1);
    ms_verify_collect_loop_headers(fn, c.is_loop_hdr);
  }

  MsStrBuild body = ms_strbuild_new();
  ms_verify_lift_block(&c, 0, 1, &body);
  if (c.failed) { ms_strbuild_free(&body); mir_layouts_free(&c.layouts); ms_arena_free(&c.scratch); return false; }

  const MsSpan file = fn->loc.file < m->files.len ? m->files.ptr[fn->loc.file] : (MsSpan){0};
  ms_strbuild_printf(out, "-- @ms-verify-site %.*s:%u verify \"", (int)file.len, file.ptr, vb->pos.line);
  ms_lean_comment_span(out, vb->name);
  ms_strbuild_append_text(out, "\"\n");
  ms_strbuild_printf(out, "@[simp] def ms_verify_%u", vb_idx);
  for (uint32_t g = 0; g < c.ngivens; g++) {
    ms_strbuild_printf(out, " (g_%u : ", g);
    ms_verify_emit_lean_type(m, c.givens[g].ty, out);
    ms_strbuild_append_byte(out, ')');
  }
  ms_strbuild_append_text(out, " : Except String Unit := do\n");
  ms_strbuild_append(out, ms_strbuild_span(&body));
  ms_strbuild_append_byte(out, '\n');

  ms_strbuild_printf(out, "theorem verify_%u_", vb_idx);
  ms_lean_ident(out, vb->name);
  for (uint32_t g = 0; g < c.ngivens; g++) {
    ms_strbuild_printf(out, " (g_%u : ", g);
    ms_verify_emit_lean_type(m, c.givens[g].ty, out);
    ms_strbuild_append_byte(out, ')');
  }
  for (uint32_t g = 0; g < c.ngivens; g++) {
    char gname[32];
    snprintf(gname, sizeof gname, "g_%u", g);
    ms_strbuild_printf(out, " (hg_%u : ", g);
    ms_verify_emit_range_prop(m, c.givens[g].ty, gname, out);
    ms_strbuild_append_byte(out, ')');
  }
  ms_strbuild_printf(out, " : ms_verify_%u", vb_idx);
  for (uint32_t g = 0; g < c.ngivens; g++) ms_strbuild_printf(out, " g_%u", g);
  ms_strbuild_append_text(out, " = .ok () := by\n");
  bool any_iface = false;
  for (uint32_t g = 0; g < c.ngivens; g++) {
    if (mir_ty_data(m, mir_ty_unscoped(c.givens[g].ty))->kind == MK_IFACE) {
      ms_strbuild_printf(out, "  %scases g_%u\n", any_iface ? "all_goals " : "", g);
      any_iface = true;
    }
  }
  ms_strbuild_printf(out, "  %ssimp only [ms_verify_%u", any_iface ? "all_goals " : "", vb_idx);
  for (uint32_t f = 0; f < m->funcs.len; f++) {
    if (lifted_fn[f]) ms_strbuild_printf(out, ", ms_fn_%u", f);
  }
  for (uint32_t iid = 0; iid < m->ifaces.len; iid++) {
    if (ms_verify_is_liftable_iface(m, iid)) ms_strbuild_printf(out, ", MsIface_%u.inRange", iid);
    for (uint32_t slot = 0; slot < max_iface_methods; slot++) {
      if (iface_m_lifted[iid * max_iface_methods + slot]) ms_strbuild_printf(out, ", ms_iface_%u_m_%u", iid, slot);
    }
  }
  ms_strbuild_printf(out, "]%s\n  %sms_prove\n\n", any_iface ? " at *" : "", any_iface ? "all_goals " : "");

  ms_strbuild_free(&body);
  mir_layouts_free(&c.layouts);
  ms_arena_free(&c.scratch);
  return true;
}
