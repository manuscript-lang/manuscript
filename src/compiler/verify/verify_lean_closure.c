/* compiler/verify/verify_lean_closure.c: symbolic Lean 4 lifting for closures (`MK_FN`,
 * `MOP_ClosureNew`, capture environments, `mir_call_ind`) and closed-world interfaces
 * (`MK_IFACE`, `MOP_IfaceNew`, vtable dispatchers, `mir_call_method`, `is`). */
#include "compiler/verify/verify_internal.h"

#include <stdio.h>

static void emit_cv_bytes(MsStrBuild *out, MsSpan s) {
  ms_strbuild_append_byte(out, '[');
  for (size_t i = 0; i < s.len; i++) {
    if (i > 0) ms_strbuild_append_text(out, ", ");
    ms_strbuild_printf(out, "%u", (unsigned)s.ptr[i]);
  }
  ms_strbuild_append_byte(out, ']');
}

void ms_verify_emit_const_view(const MirModule *m, const MirListConst *lc, MsStrBuild *out) {
  MirTy elem = MIR_NONE;
  if (lc == NULL || lc->words == 0 || !mir_ty_is_list(m, lc->ty, &elem)) {
    ms_strbuild_append_text(out, ".const .void");
    return;
  }
  const uint32_t cnt = mir_const_view_count(lc);
  const MirTyKind ek = (MirTyKind)mir_ty_data(m, mir_ty_unscoped(elem))->kind;
  const bool is_int = ek == MK_INT || ek == MK_INT8 || ek == MK_INT16 || ek == MK_INT32 || ek == MK_UINT8 ||
                      ek == MK_UINT16 || ek == MK_UINT32 || ek == MK_UINT64;
  if (!(is_int || ek == MK_BOOL || ek == MK_FLOAT || ek == MK_FLOAT32 || ek == MK_STR) || lc->words < cnt + 1) {
    ms_strbuild_append_text(out, ".const .void");
    return;
  }
  const char *ekind = ms_lean_ty_kind(m, elem);
  ms_strbuild_append_text(out, ".const (.constView [");
  for (uint32_t k = 0; k < cnt; k++) {
    if (k > 0) ms_strbuild_append_text(out, ", ");
    const int64_t w = lc->recipe[k + 1];
    if (ek == MK_BOOL) {
      ms_strbuild_printf(out, ".bool %s", w != 0 ? "true" : "false");
    } else if (ek == MK_FLOAT || ek == MK_FLOAT32) {
      const uint64_t bits = (uint64_t)w;
      ms_strbuild_printf(out, ".float %s %llu (Float.ofBits %llu)", ek == MK_FLOAT32 ? "true" : "false",
                         (unsigned long long)bits, (unsigned long long)bits);
    } else if (ek == MK_STR) {
      ms_strbuild_append_text(out, ".str ");
      emit_cv_bytes(out, ms_names_span(&m->strings, (MsName)w));
    } else if (ek == MK_UINT64) {
      ms_strbuild_printf(out, ".int %s %llu", ekind, (unsigned long long)(uint64_t)w);
    } else {
      ms_strbuild_printf(out, ".int %s ", ekind);
      if (w < 0) { ms_strbuild_append_byte(out, '('); ms_strbuild_append_i64(out, w); ms_strbuild_append_byte(out, ')'); }
      else ms_strbuild_append_i64(out, w);
    }
  }
  ms_strbuild_append_text(out, "])");
}

uint32_t ms_verify_unwrap_vtable_thunk(const MirModule *m, uint32_t thunk_fid) {
  if (thunk_fid >= m->funcs.len) return MIR_NONE;
  const MirFunc *tf = &m->funcs.ptr[thunk_fid];
  if (tf->blocks.len != 1 || tf->nparams < 1) return MIR_NONE;
  const MirBlockData *blk = &tf->blocks.ptr[0];
  if (blk->term.kind != MT_RET) return MIR_NONE;
  /* Pattern: load self from param 0 -> direct call to target_fid(self, param 1..n-1) -> ret. */
  const MirValue env_v = blk->params.len > 0 ? blk->params.ptr[0].value : MIR_NONE;
  MirValue loaded_self = MIR_NONE;
  uint32_t target_fid = MIR_NONE;
  MirValue call_res = MIR_NONE;
  for (size_t ii = 0; ii < blk->insts.len; ii++) {
    const MirInst *in = &blk->insts.ptr[ii];
    if ((in->op == MOP_Load || in->op == MOP_MoveOut) && in->nargs >= 1 && in->args[0] == env_v &&
        loaded_self == MIR_NONE) {
      loaded_self = in->res;
    } else if (mir_call_fn(in) && in->imm.a < m->funcs.len && target_fid == MIR_NONE) {
      if (in->nargs != tf->nparams) return MIR_NONE;
      if (in->args[0] != loaded_self && in->args[0] != env_v) return MIR_NONE;
      bool args_ok = true;
      for (uint32_t a = 1; a < in->nargs; a++) {
        if (a >= blk->params.len || in->args[a] != blk->params.ptr[a].value) {
          args_ok = false;
          break;
        }
      }
      if (!args_ok) return MIR_NONE;
      target_fid = in->imm.a;
      call_res = in->res;
    } else if (in->op == MOP_Drop || in->op == MOP_Release ||
               (in->op == MOP_Clone && (in->res == MIR_NONE || mir_clone_is_pure(m, mir_value_ty(tf, in->res))))) {
      continue;
    } else {
      return MIR_NONE;
    }
  }
  if (target_fid == MIR_NONE) return MIR_NONE;
  if (blk->term.value != MIR_NONE && blk->term.value != call_res) return MIR_NONE;
  return target_fid;
}

void ms_verify_collect_closures(const MirModule *m, bool *is_closure_fn) {
  const size_t nf = m->funcs.len;
  for (size_t fi = 0; fi < nf; fi++) {
    const MirFunc *fn = &m->funcs.ptr[fi];
    for (size_t bi = 0; bi < fn->blocks.len; bi++) {
      const MirBlockData *blk = &fn->blocks.ptr[bi];
      for (size_t ii = 0; ii < blk->insts.len; ii++) {
        const MirInst *in = &blk->insts.ptr[ii];
        if (in->op == MOP_ClosureNew && in->imm.tag == MI_FUNC && in->imm.a < nf) {
          is_closure_fn[in->imm.a] = true;
        }
      }
    }
  }
}

bool ms_verify_emit_iface_dispatchers(const MirModule *m, const bool *lifted_fn, const bool *mut_recv_fn,
                                      bool *iface_m_lifted, uint32_t max_slots, MsStrBuild *out) {
  bool progress = false;
  if (max_slots == 0) return false;
  for (uint32_t iid = 0; iid < m->ifaces.len; iid++) {
    if (!ms_verify_is_liftable_iface(m, iid)) continue;
    const MirIfaceDef *id = &m->ifaces.ptr[iid];
    for (uint32_t slot = 0; slot < id->nmethods && slot < max_slots; slot++) {
      const uint32_t key = iid * max_slots + slot;
      if (iface_m_lifted[key]) continue;
      const MirMethodSig *msig = &id->methods[slot];
      bool sig_ok = ms_verify_is_liftable_ty(m, msig->ret);
      for (uint32_t p = 0; sig_ok && p < msig->nparams; p++) {
        if (!ms_verify_is_liftable_ty(m, msig->params[p])) sig_ok = false;
      }
      if (!sig_ok) continue;

      /* Every vtable implementing `iid` must resolve to a lifted non-mutating function. */
      bool all_ready = true;
      uint32_t nv = 0;
      for (uint32_t vid = 0; vid < m->vtables.len; vid++) {
        const MirVtable *vt = &m->vtables.ptr[vid];
        if (vt->iface != iid) continue;
        nv++;
        if (slot >= vt->nmethods) { all_ready = false; break; }
        const uint32_t raw_fid = vt->methods[slot];
        const uint32_t target = ms_verify_unwrap_vtable_thunk(m, raw_fid);
        if (target == MIR_NONE || !lifted_fn[target] || mut_recv_fn[target]) {
          all_ready = false;
          break;
        }
        const MirFunc *tf = &m->funcs.ptr[target];
        if (tf->nparams != msig->nparams + 1) {
          all_ready = false;
          break;
        }
      }
      if (!all_ready || nv == 0) continue;

      ms_strbuild_printf(out, "@[simp] def ms_iface_%u_m_%u (self : MsIface_%u)", iid, slot, iid);
      for (uint32_t p = 0; p < msig->nparams; p++) {
        ms_strbuild_printf(out, " (a_%u : ", p);
        ms_verify_emit_lean_type(m, msig->params[p], out);
        ms_strbuild_append_byte(out, ')');
      }
      ms_strbuild_append_text(out, " : Except String ");
      ms_verify_emit_lean_type(m, msig->ret, out);
      ms_strbuild_append_text(out, " :=\n  match self with\n");
      for (uint32_t vid = 0; vid < m->vtables.len; vid++) {
        const MirVtable *vt = &m->vtables.ptr[vid];
        if (vt->iface != iid) continue;
        const uint32_t target = ms_verify_unwrap_vtable_thunk(m, vt->methods[slot]);
        ms_strbuild_printf(out, "  | .v_%u x => ms_fn_%u x", vid, target);
        for (uint32_t p = 0; p < msig->nparams; p++) ms_strbuild_printf(out, " a_%u", p);
        ms_strbuild_append_byte(out, '\n');
      }
      ms_strbuild_append_byte(out, '\n');
      iface_m_lifted[key] = true;
      progress = true;
    }
  }
  return progress;
}

bool ms_verify_lift_closure_new(LiftCx *c, const MirInst *in, MsStrBuild *expr, bool *out_set_res) {
  if (in->imm.tag != MI_FUNC || in->imm.a >= c->m->funcs.len) return false;
  const uint32_t cfid = in->imm.a;
  if (!c->lifted_fn[cfid] || !c->is_closure_fn[cfid]) return false;
  const MirFunc *cf = &c->m->funcs.ptr[cfid];
  if (in->nargs != cf->ncaptures) return false;
  ms_strbuild_printf(expr, "(ms_fn_%u", cfid);
  for (uint32_t k = 0; k < in->nargs; k++) {
    const MsSpan cv = ms_verify_lift_val_expr(c, in->args[k]);
    ms_strbuild_printf(expr, " (%.*s)", (int)cv.len, cv.ptr);
  }
  ms_strbuild_append_byte(expr, ')');
  *out_set_res = in->res != MIR_NONE;
  return true;
}

bool ms_verify_lift_iface_new(LiftCx *c, const MirInst *in, MsStrBuild *expr, bool *out_set_res) {
  if (mir_iface_is_own(in) && in->nargs >= 1) {
    /* Copy borrowed interface value to owned: pure identity in Lean. */
    ms_strbuild_append(expr, ms_verify_lift_val_expr(c, in->args[0]));
    *out_set_res = in->res != MIR_NONE;
    return true;
  }
  if (in->imm.tag != MI_VTABLE || in->imm.a >= c->m->vtables.len || in->nargs < 1) return false;
  const uint32_t vid = in->imm.a;
  const MirVtable *vt = &c->m->vtables.ptr[vid];
  if (!ms_verify_is_liftable_iface(c->m, vt->iface)) return false;

  if (mir_iface_is_is(in)) {
    const MsSpan obj = ms_verify_lift_val_expr(c, in->args[0]);
    ms_strbuild_printf(expr, "(match (%.*s) with | MsIface_%u.v_%u _ => true | _ => false)",
                       (int)obj.len, obj.ptr, vt->iface, vid);
    *out_set_res = in->res != MIR_NONE;
    return true;
  }

  /* Owned (`b == 0`), borrowed (`b == 1`), or pointer-backed view (`b == 3`) interface boxing. */
  MsSpan val_sp = {0};
  if (mir_iface_is_borrow(in) || mir_iface_is_view(in)) {
    const SymVal sv = in->args[0] < c->fn->values.len ? c->vals[in->args[0]] : (SymVal){0};
    if (sv.valid && sv.is_slot) {
      MsStrBuild sb = ms_strbuild_new();
      if (sv.path_len > 0) ms_verify_lift_emit_field_read(c->slot_exprs[sv.slot_id], sv.field_path, sv.path_len, &sb);
      else ms_strbuild_append(&sb, c->slot_exprs[sv.slot_id]);
      val_sp = ms_verify_lift_copy_sb(c, &sb);
    } else if (sv.valid && sv.is_cap_ptr) {
      MsStrBuild sb = ms_strbuild_new();
      ms_strbuild_printf(&sb, "c_%u", sv.cap_idx);
      val_sp = ms_verify_lift_copy_sb(c, &sb);
    } else if (sv.valid && sv.list_tag == 3) {
      MsStrBuild list_sb = ms_strbuild_new();
      if (sv.has_src_slot) {
        if (sv.src_path_len > 0) {
          ms_verify_lift_emit_field_read(c->slot_exprs[sv.src_slot_id], sv.src_field_path, sv.src_path_len, &list_sb);
        } else {
          ms_strbuild_append(&list_sb, c->slot_exprs[sv.src_slot_id]);
        }
      } else {
        ms_strbuild_append(&list_sb, sv.expr);
      }
      const MsSpan lsp = ms_strbuild_span(&list_sb);
      MsStrBuild elem_sb = ms_strbuild_new();
      ms_strbuild_printf(&elem_sb, "((%.*s).getD ((%.*s).toNat) ", (int)lsp.len, lsp.ptr,
                         (int)sv.idx_expr.len, sv.idx_expr.ptr);
      ms_verify_emit_default_val(c->m, sv.elem_ty, &elem_sb);
      ms_strbuild_append_byte(&elem_sb, ')');
      MsStrBuild sb = ms_strbuild_new();
      if (sv.path_len > 0) ms_verify_lift_emit_field_read(ms_strbuild_span(&elem_sb), sv.field_path, sv.path_len, &sb);
      else ms_strbuild_append(&sb, ms_strbuild_span(&elem_sb));
      ms_strbuild_free(&elem_sb);
      ms_strbuild_free(&list_sb);
      val_sp = ms_verify_lift_copy_sb(c, &sb);
    } else if (mir_iface_is_view(in) || mir_value_ty(c->fn, in->args[0]) == MIR_PTR) {
      return false;
    } else {
      val_sp = ms_verify_lift_val_expr(c, in->args[0]);
    }
  } else {
    val_sp = ms_verify_lift_val_expr(c, in->args[0]);
  }
  ms_strbuild_printf(expr, "(MsIface_%u.v_%u (%.*s))", vt->iface, vid, (int)val_sp.len, val_sp.ptr);
  *out_set_res = in->res != MIR_NONE;
  return true;
}

bool ms_verify_lift_cap_field(LiftCx *c, const MirInst *in, bool *out_set_res) {
  if (in->imm.tag != MI_IDX || in->nargs < 1 || in->args[0] >= c->fn->values.len || in->res == MIR_NONE) return false;
  const SymVal base = c->vals[in->args[0]];
  if (!base.valid || !base.is_cap_env || in->imm.a >= c->fn->ncaptures) return false;
  c->vals[in->res] = (SymVal){.valid = true, .ty = MIR_PTR, .expr = ms_span_of_text("()"),
                              .is_cap_ptr = true, .cap_idx = in->imm.a};
  *out_set_res = false;
  return true;
}

bool ms_verify_lift_cap_load(LiftCx *c, const MirInst *in, MsStrBuild *expr, bool *out_set_res) {
  if (in->nargs < 1 || in->args[0] >= c->fn->values.len) return false;
  const SymVal ptr = c->vals[in->args[0]];
  if (!ptr.valid || !ptr.is_cap_ptr) return false;
  ms_strbuild_printf(expr, "c_%u", ptr.cap_idx);
  *out_set_res = in->res != MIR_NONE;
  return true;
}

bool ms_verify_lift_ind_call(LiftCx *c, const MirInst *in, MirTy rty, uint32_t *indent, MsStrBuild *out,
                             MsStrBuild *expr, bool *out_set_res) {
  if (mir_call_ind(in) && in->nargs >= 1) {
    const MirTy fty = mir_ty_unscoped(mir_value_ty(c->fn, in->args[0]));
    if (mir_ty_data(c->m, fty)->kind != MK_FN || !ms_verify_is_liftable_ty(c->m, fty)) return false;
    const MsSpan fn_e = ms_verify_lift_val_expr(c, in->args[0]);
    const uint32_t tmp = c->tmp_counter++;
    ms_verify_lift_indent(out, *indent);
    if (in->res != MIR_NONE && rty != MIR_VOID) ms_strbuild_printf(out, "let v_%u ← msCall ((%.*s)", tmp, (int)fn_e.len, fn_e.ptr);
    else ms_strbuild_printf(out, "let _ ← msCall ((%.*s)", (int)fn_e.len, fn_e.ptr);
    if (in->nargs == 1) {
      ms_strbuild_append_text(out, " ()");
    } else {
      for (uint32_t a = 1; a < in->nargs; a++) {
        const MsSpan ae = ms_verify_lift_val_expr(c, in->args[a]);
        ms_strbuild_printf(out, " (%.*s)", (int)ae.len, ae.ptr);
      }
    }
    ms_strbuild_append_text(out, ")\n");
    if (in->res != MIR_NONE && rty != MIR_VOID) {
      ms_strbuild_printf(expr, "v_%u", tmp);
      *out_set_res = true;
    } else {
      *out_set_res = false;
    }
    return true;
  }

  if (mir_call_method(in) && in->nargs >= 1) {
    const uint32_t iid = in->imm.a;
    const uint32_t slot = in->imm.b;
    if (iid >= c->m->ifaces.len || slot >= c->max_iface_methods) return false;
    if (!c->iface_m_lifted[iid * c->max_iface_methods + slot]) return false;
    const MsSpan obj = ms_verify_lift_val_expr(c, in->args[0]);
    const uint32_t tmp = c->tmp_counter++;
    ms_verify_lift_indent(out, *indent);
    if (in->res != MIR_NONE && rty != MIR_VOID) ms_strbuild_printf(out, "let v_%u ← msCall (ms_iface_%u_m_%u (%.*s)", tmp, iid, slot, (int)obj.len, obj.ptr);
    else ms_strbuild_printf(out, "let _ ← msCall (ms_iface_%u_m_%u (%.*s)", iid, slot, (int)obj.len, obj.ptr);
    for (uint32_t a = 1; a < in->nargs; a++) {
      const MsSpan ae = ms_verify_lift_val_expr(c, in->args[a]);
      ms_strbuild_printf(out, " (%.*s)", (int)ae.len, ae.ptr);
    }
    ms_strbuild_append_text(out, ")\n");
    if (in->res != MIR_NONE && rty != MIR_VOID) {
      ms_strbuild_printf(expr, "v_%u", tmp);
      *out_set_res = true;
    } else {
      *out_set_res = false;
    }
    return true;
  }
  return false;
}
