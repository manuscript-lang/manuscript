/* compiler/lower/hir_lower.c: direct polymorphic HIR -> monomorphized SSA MIR driver (no MOP_Scope / mir_elab). */
#include "base/alloc.h"
#include "base/env.h"
#include "compiler/lower/hir_lower_internal.h"
#include <stdio.h>

bool hl_ty_is_float(MirTy ty) { return ty == MIR_FLOAT || ty == MIR_FLOAT32; }

bool hl_ty_is_unsigned(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  return d != NULL && (d->kind == MK_UINT8 || d->kind == MK_UINT16 || d->kind == MK_UINT32 || d->kind == MK_UINT64);
}

bool hl_ty_is_int_or_bool(const MirModule *m, MirTy ty) {
  const MirTyData *d = mir_ty_data(m, ty);
  if (d == NULL) return false;
  switch ((MirTyKind)d->kind) {
  case MK_BOOL:
  case MK_INT:
  case MK_INT8:
  case MK_INT16:
  case MK_INT32:
  case MK_UINT8:
  case MK_UINT16:
  case MK_UINT32:
  case MK_UINT64:
    return true;
  default:
    return false;
  }
}

MirTy hl_local_mty(Lower *cx, const LowerSubst *subst, const HirLocalInfo *li, MirTy recv_mty) {
  if ((li->flags & HIR_LF_SELF) != 0) return recv_mty;
  if ((li->flags & HIR_LF_FLAG) != 0) return MIR_BOOL;
  if ((li->flags & HIR_LF_INT) != 0) return MIR_INT;
  if (li->ty == MS_TY_NONE) return MIR_VOID;
  const MirTy mty = lower_type(cx, subst, li->ty);
  if (mty == MIR_NONE) return MIR_NONE;
  return (li->flags & HIR_LF_BY_REF) != 0 ? mir_ty_ref(cx->module, mty) : mty;
}

MirTy hl_place_mty(Lower *cx, const LowerSubst *subst, const HirFunc *hfn, HirPlaceId pid, MirTy recv_mty) {
  if (pid == HIR_NO_PLACE || pid >= hfn->places.len) return MIR_VOID;
  const HirPlace p = hfn->places.ptr[pid];
  if (p.proj_len == 0 && (hfn->locals.ptr[p.root].flags & HIR_LF_BY_REF) != 0) {
    return hl_local_mty(cx, subst, &hfn->locals.ptr[p.root], recv_mty);
  }
  if (p.ty != MS_TY_NONE) return lower_type(cx, subst, p.ty);
  return hl_local_mty(cx, subst, &hfn->locals.ptr[p.root], recv_mty);
}

static bool hl_param_is_var(const LowerInstance *inst, const HirFunc *hfn, uint32_t i) {
  if (i == 0 && inst->target.receiver != MS_TY_NONE) return (inst->target.receiver_flags & MS_PARAM_VAR) != 0;
  return i < hfn->locals.len && (hfn->locals.ptr[i].flags & HIR_LF_VAR) != 0;
}

bool hl_param_by_addr(Lower *cx, const LowerInstance *inst, const MirFunc *stub, const LowerSubst *subst,
                             const HirFunc *hfn, MirTy recv_mty, uint32_t i) {
  if (hl_param_is_var(inst, hfn, i)) return true;
  return i < stub->nparams && i < hfn->locals.len && stub->params[i].ty == MIR_PTR &&
         hl_local_mty(cx, subst, &hfn->locals.ptr[i], recv_mty) != MIR_PTR;
}

static const char *hir_func_ineligible(Lower *cx, const LowerInstance *inst, const MirFunc *stub,
                                       const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty) {
  if (hfn == NULL || hfn->blocks.len == 0) return "no_hir";
  if (inst != NULL && hfn->is_lambda) return "lambda";
  if (hfn->is_test) return "test";
  const bool is_place = inst != NULL && inst->target.place;
  if (is_place && stub->ret != MIR_PTR) return "place_target";
  const uint32_t want_nparams = inst == NULL ? hfn->nparams + 1u : hfn->nparams;
  if (stub->nparams != want_nparams) return "nparams";
  if (stub->ret_view) {
    const MirTyData *rk = mir_ty_data(cx->module, stub->ret);
    if (rk != NULL && (rk->kind == MK_IFACE || (rk->is_opt && mir_ty_data(cx->module, rk->elem)->kind == MK_IFACE))) {
      return "ret_view";
    }
  }
  if (inst != NULL && inst->target.receiver != MS_TY_NONE && !stub->closer &&
      (inst->target.receiver_flags & MS_PARAM_MOVE) != 0) {
    const MsTy r = ms_ty_subst(&cx->program->types, inst->target.receiver, subst->vars, subst->args, subst->count);
    if (r != MS_TY_NONE && ms_check_holds_resource(cx->program, r)) return "recv_resource";
  }
  const MsFacts *facts = &cx->program->modules.ptr[hfn->module].facts;
  for (size_t i = 0; i < hfn->locals.len; i++) {
    const HirLocalInfo *li = &hfn->locals.ptr[i];
    const MirTy lmty = hl_local_mty(cx, subst, li, recv_mty);
    if (lmty == MIR_NONE) return "local_mty";
    if (li->ty != MS_TY_NONE) {
      const MsTy ct = ms_ty_subst(&cx->program->types, li->ty, subst->vars, subst->args, subst->count);
      if (ct != MS_TY_NONE && ms_check_holds_resource(cx->program, ct)) {
        if (lower_resource_closer(cx, ct, lmty) == MIR_NONE) return "local_resource";
      }
    }
  }
  for (size_t i = 0; i < hfn->places.len; i++) {
    const HirPlace p = hfn->places.ptr[i];
    if (hl_place_mty(cx, subst, hfn, (HirPlaceId)i, recv_mty) == MIR_NONE) return "place_mty";
    MirTy cur = hl_local_mty(cx, subst, &hfn->locals.ptr[p.root], recv_mty);
    uint32_t cur_case = UINT32_MAX;
    for (uint32_t k = 0; k < p.proj_len; k++) {
      const HirProj pr = hfn->projs.ptr[p.proj_at + k];
      const MirTyData *d = mir_ty_data(cx->module, cur);
      if (d == NULL) return "proj_ty";
      if (pr.kind == HP_CASE) {
        if (d->kind == MK_REF) { cur = d->elem; d = mir_ty_data(cx->module, cur); }
        if (d == NULL || d->kind != MK_ALT) return "proj_case_non_alt";
        if (d->is_opt) {
          if (pr.idx != MIR_OPT_SOME) return "proj_case_opt";
        } else if (pr.idx >= cx->module->alts.ptr[d->id].ncases) {
          return "proj_case_oob";
        }
        cur_case = pr.idx;
      } else if (pr.kind == HP_FIELD) {
        if (cur_case != UINT32_MAX) {
          if (d->is_opt) {
            if (pr.idx != 0) return "proj_field_opt";
            cur = d->elem;
          } else {
            const MirCaseDef *ac = &cx->module->alts.ptr[d->id].cases[cur_case];
            if (pr.idx >= ac->nfields) return "proj_field_alt";
            cur = ac->fields[pr.idx].ty;
          }
          cur_case = UINT32_MAX;
        } else {
          if (d->kind == MK_REF) { cur = d->elem; d = mir_ty_data(cx->module, cur); }
          if (d != NULL && d->is_opt) { cur = d->elem; d = mir_ty_data(cx->module, cur); }
          if (d == NULL || d->kind != MK_TYPE || cx->module->type_defs.ptr[d->id].c_union) return "proj_field_type";
          if (pr.idx >= cx->module->type_defs.ptr[d->id].nfields) return "proj_field_oob";
          cur = cx->module->type_defs.ptr[d->id].fields[pr.idx].ty;
        }
      } else if (pr.kind == HP_INDEX) {
        if (d->kind == MK_REF) { cur = d->elem; d = mir_ty_data(cx->module, cur); }
        if (d != NULL && d->is_opt) { cur = d->elem; d = mir_ty_data(cx->module, cur); }
        if (d == NULL || cur_case != UINT32_MAX || pr.idx >= hfn->locals.len) return "proj_idx_bad";
        MirTy elem = MIR_NONE;
        const bool is_bytes = d->kind == MK_TYPE && cx->module->type_defs.ptr[d->id].bytes;
        if (!is_bytes && !mir_ty_is_list(cx->module, cur, &elem)) return "proj_idx_non_seq";
        const MirTy ity = hl_local_mty(cx, subst, &hfn->locals.ptr[pr.idx], recv_mty);
        if (!hl_ty_is_int_or_bool(cx->module, ity) || ity == MIR_BOOL) return "proj_idx_key";
        cur = is_bytes ? MIR_UINT8 : elem;
      } else {
        return "proj_other";
      }
    }
  }
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_STORAGE_LIVE || s.kind == HS_STORAGE_DEAD || s.kind == HS_NOP || s.kind == HS_SET_FLAG) continue;
      if (s.kind == HS_DROP) {
        if (hl_place_mty(cx, subst, hfn, s.dst, recv_mty) == MIR_NONE) return "drop_mty";
        continue;
      }
      if (s.kind != HS_ASSIGN) return "stmt_other";
      if (!hl_rvalue_supported(cx, facts, subst, hfn, recv_mty, &s)) {
        switch ((HirRvalueKind)s.rvalue.kind) {
        case HRV_USE: return "rv_use";
        case HRV_CONST_INT: return "rv_int";
        case HRV_MAKE_TEXT: return "rv_text";
        case HRV_MAKE_LIST: return "rv_list";
        case HRV_MAKE_MAP: return "rv_map";
        case HRV_MAKE_CLOSURE: return "rv_mkclos";
        case HRV_REF: return "rv_ref";
        case HRV_UNARY: return "rv_un";
        case HRV_BINARY: return "rv_bin";
        case HRV_PROBE: return "rv_probe";
        default: return "rv_other";
        }
      }
    }
    const HirTerm t = bb->term;
    switch ((HirTermKind)t.kind) {
    case HT_GOTO:
    case HT_UNREACHABLE:
      break;
    case HT_BRANCH:
      if (t.expr != NULL) return "branch_if_var";
      if (hl_place_mty(cx, subst, hfn, t.value.place, recv_mty) != MIR_BOOL) return "branch_non_bool";
      break;
    case HT_RETURN:
      if (!hl_conv_supported(cx, facts, subst, t.value.ast)) return "ret_conv";
      if (is_place && t.value.place != HIR_NO_PLACE) {
        bool is_null = false;
        const HirPlaceId src_pid = hl_place_ret_src(hfn, bb, t.value.place, &is_null);
        const HirPlace rp = hfn->places.ptr[src_pid];
        const MirTy pty = hl_place_mty(cx, subst, hfn, src_pid, recv_mty);
        const MirTyData *pd = pty != MIR_NONE ? mir_ty_data(cx->module, pty) : NULL;
        const bool is_addr = (rp.proj_len == 0 && pty == MIR_PTR) ||
                             hl_is_place_ptr_temp(cx, inst, stub, facts, subst, hfn, recv_mty, src_pid);
        const bool null_ok = is_null && pd != NULL && pd->is_opt;
        const bool from_param = rp.root < hfn->nparams && hl_param_by_addr(cx, inst, stub, subst, hfn, recv_mty, rp.root);
        const bool from_ref = (hfn->locals.ptr[rp.root].flags & HIR_LF_BY_REF) != 0;
        if (!is_addr && !null_ok && !from_param && !from_ref) return "place_target";
      }
      break;
    case HT_CALL:
      if (!hl_call_supported(cx, facts, subst, hfn, recv_mty, &t)) {
        const MsCall *c = ms_facts_call(facts, t.ast);
        if (c == NULL) return "call_null";
        if (c->constructor) return "call_ctor";
        if (c->callee.kind == MS_REF_FUNCTION) return "call_fn";
        if (c->callee.kind == MS_REF_NATIVE) return "call_native";
        if (c->callee.kind == MS_REF_METHOD) return "call_method";
        if (c->callee.kind == MS_REF_OPERATION) return "call_op";
        return "call_other";
      }
      break;
    case HT_SWITCH:
      if (!hl_switch_supported(cx, facts, subst, hfn, recv_mty, &t)) return "switch";
      break;
    default:
      return "term_other";
    }
  }
  return NULL;
}

static MirValue hl_load_index(HirLowerCtx *hl, HirLocal idx_loc) {
  const MirTy ity = hl->local_tys[idx_loc];
  MirValue iv = hl->slots[idx_loc] != MIR_NONE ? mir_b_load(hl->b, hl->slots[idx_loc], ity)
                                               : mir_b_use_var(hl->b, hl->vars[idx_loc]);
  if (ity != MIR_INT) iv = mir_b_emit1(hl->b, MOP_Conv, iv, mir_imm_none(), MIR_INT);
  return iv;
}

static MirValue hl_buf_slot(HirLowerCtx *hl, MirValue seq, MirTy seq_ty, MirValue idx, MirTy *elem_out) {
  const MirTyData *d = mir_ty_data(hl->cx->module, seq_ty);
  MirTy elem = MIR_UINT8;
  const bool is_bytes = d->kind == MK_TYPE && hl->cx->module->type_defs.ptr[d->id].bytes;
  if (!is_bytes) (void)mir_ty_is_list(hl->cx->module, seq_ty, &elem);
  const MirTypeDef *ldef = &hl->cx->module->type_defs.ptr[d->id];
  const MirValue buf = mir_b_type_get(hl->b, seq, d->id, 0, ldef->fields[0].ty);
  const MirTyData *bd = mir_ty_data(hl->cx->module, mir_b_ty(hl->b, buf));
  const MirTypeDef *bdef = &hl->cx->module->type_defs.ptr[bd->id];
  const MirValue base_opt = mir_b_type_get(hl->b, buf, bd->id, 0, bdef->fields[0].ty);
  const MirValue len_u = mir_b_type_get(hl->b, buf, bd->id, 1, bdef->fields[1].ty);
  const MirValue len = mir_b_ty(hl->b, len_u) == MIR_INT ? len_u : mir_b_emit1(hl->b, MOP_Conv, len_u, mir_imm_none(), MIR_INT);
  const MirValue checked = mir_b_emit2(hl->b, MOP_BoundsChk, idx, len, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, checked);
  const MirValue base = mir_b_ty(hl->b, base_opt) == MIR_PTR ? base_opt : mir_b_opt_get(hl->b, base_opt, MIR_PTR);
  MirLayouts l;
  mir_layouts_init(&l, hl->cx->module);
  const int64_t stride = (int64_t)mir_type_mem(&l, elem).size;
  mir_layouts_free(&l);
  if (elem_out != NULL) *elem_out = elem;
  return mir_b_emit2(hl->b, MOP_PtrAdd, base, mir_b_binop(hl->b, MOP_IMul, checked, mir_b_iconst(hl->b, stride)),
                     mir_imm_none(), MIR_PTR);
}

MirValue hl_place_addr(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  MirValue addr = hl->slots[p.root];
  MirTy cur = hl->local_tys[p.root];
  if (cur == MIR_PTR && p.proj_len > 0) {
    addr = addr != MIR_NONE ? mir_b_load(hl->b, addr, MIR_PTR) : mir_b_use_var(hl->b, hl->vars[p.root]);
    cur = hl_local_mty(hl->cx, hl->subst, &hl->hfn->locals.ptr[p.root], hl->receiver_mty);
  }
  uint32_t cur_case = UINT32_MAX;
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = hl->hfn->projs.ptr[p.proj_at + k];
    const MirTyData *d = mir_ty_data(hl->cx->module, cur);
    if (d->kind == MK_REF && cur_case == UINT32_MAX) {
      addr = mir_b_load(hl->b, addr, cur);
      cur = d->elem;
      d = mir_ty_data(hl->cx->module, cur);
    }
    if (d->is_opt && cur_case == UINT32_MAX && pr.kind != HP_CASE) {
      addr = mir_b_emit1(hl->b, MOP_PtrAlt, addr, mir_imm_altfield(mir_b_opt_alt(hl->b, cur), MIR_OPT_SOME, 0), MIR_PTR);
      cur = d->elem;
      d = mir_ty_data(hl->cx->module, cur);
    }
    if (pr.kind == HP_CASE) {
      cur_case = pr.idx;
    } else if (pr.kind == HP_FIELD) {
      if (cur_case != UINT32_MAX) {
        if (d->is_opt) {
          addr = mir_b_emit1(hl->b, MOP_PtrAlt, addr, mir_imm_altfield(mir_b_opt_alt(hl->b, cur), MIR_OPT_SOME, 0), MIR_PTR);
          cur = d->elem;
        } else {
          addr = mir_b_emit1(hl->b, MOP_PtrAlt, addr, mir_imm_altfield(d->id, cur_case, pr.idx), MIR_PTR);
          cur = hl->cx->module->alts.ptr[d->id].cases[cur_case].fields[pr.idx].ty;
        }
        cur_case = UINT32_MAX;
      } else {
        addr = mir_b_ptr_field(hl->b, addr, d->id, pr.idx);
        cur = hl->cx->module->type_defs.ptr[d->id].fields[pr.idx].ty;
      }
    } else if (pr.kind == HP_INDEX) {
      const MirValue list = mir_b_load(hl->b, addr, cur);
      addr = hl_buf_slot(hl, list, cur, hl_load_index(hl, pr.idx), &cur);
    }
  }
  if (out_ty != NULL) *out_ty = cur;
  return addr;
}

MirValue hl_load_place(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  MirTy cur = hl->local_tys[p.root];
  if (cur == MIR_PTR && p.proj_len > 0) {
    MirTy fty = MIR_VOID;
    const MirValue addr = hl_place_addr(hl, pid, &fty);
    if (out_ty != NULL) *out_ty = fty;
    return mir_b_load(hl->b, addr, fty);
  }
  if (hl->slots[p.root] == MIR_NONE) {
    if (cur == MIR_VOID) {
      if (out_ty != NULL) *out_ty = MIR_VOID;
      return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    }
    MirValue val = mir_b_use_var(hl->b, hl->vars[p.root]);
    uint32_t cur_case = UINT32_MAX;
    for (uint32_t k = 0; k < p.proj_len; k++) {
      const HirProj pr = hl->hfn->projs.ptr[p.proj_at + k];
      const MirTyData *d = mir_ty_data(hl->cx->module, cur);
      if (d->kind == MK_REF && cur_case == UINT32_MAX) {
        cur = d->elem;
        val = mir_b_load(hl->b, val, cur);
        d = mir_ty_data(hl->cx->module, cur);
      }
      if (d->is_opt && cur_case == UINT32_MAX && pr.kind != HP_CASE) {
        cur = d->elem;
        val = mir_b_opt_get(hl->b, val, cur);
        d = mir_ty_data(hl->cx->module, cur);
      }
      if (pr.kind == HP_CASE) {
        cur_case = pr.idx;
      } else if (pr.kind == HP_FIELD) {
        if (cur_case != UINT32_MAX) {
          if (d->is_opt) {
            cur = d->elem;
            val = mir_b_opt_get(hl->b, val, cur);
          } else {
            cur = hl->cx->module->alts.ptr[d->id].cases[cur_case].fields[pr.idx].ty;
            val = mir_b_alt_get(hl->b, val, d->id, cur_case, pr.idx, cur);
          }
          cur_case = UINT32_MAX;
        } else {
          cur = hl->cx->module->type_defs.ptr[d->id].fields[pr.idx].ty;
          val = mir_b_type_get(hl->b, val, d->id, pr.idx, cur);
        }
      } else if (pr.kind == HP_INDEX) {
        const MirValue slot = hl_buf_slot(hl, val, cur, hl_load_index(hl, pr.idx), &cur);
        val = mir_b_load(hl->b, slot, cur);
      }
    }
    if (out_ty != NULL) *out_ty = cur;
    return val;
  }
  MirTy ty = MIR_VOID;
  const MirValue addr = hl_place_addr(hl, pid, &ty);
  if (out_ty != NULL) *out_ty = ty;
  if (ty == MIR_VOID || addr == MIR_NONE) return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
  return mir_b_load(hl->b, addr, ty);
}

MirValue hl_var_arg_addr(HirLowerCtx *hl, HirPlaceId pid) {
  if (pid >= hl->hfn->places.len) return MIR_NONE;
  const HirPlace p = hl->hfn->places.ptr[pid];
  if (hl->slots[p.root] == MIR_NONE && hl->local_tys[p.root] != MIR_PTR) {
    const MirTy rty = hl->local_tys[p.root];
    const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(hl->cx->module, rty) : NULL;
    if (p.proj_len == 0 && rd != NULL && rd->kind == MK_REF) return mir_b_use_var(hl->b, hl->vars[p.root]);
    return MIR_NONE;
  }
  MirTy cur = MIR_VOID;
  const MirValue addr = hl_place_addr(hl, pid, &cur);
  const MirTyData *cd = cur != MIR_NONE ? mir_ty_data(hl->cx->module, cur) : NULL;
  if (cd != NULL && cd->kind == MK_REF) return mir_b_load(hl->b, addr, cur);
  return addr;
}

MirValue hl_coerce_ref(HirLowerCtx *hl, MirValue v, MirTy expected_ty, bool want_owned) {
  const MirTy vty = mir_b_ty(hl->b, v);
  const MirTyData *vd = vty != MIR_NONE ? mir_ty_data(hl->cx->module, vty) : NULL;
  if (vd != NULL && vd->kind == MK_REF && expected_ty == vd->elem) {
    v = mir_b_load(hl->b, v, vd->elem);
    if (want_owned && mir_needs_drop(hl->cx->module, vd->elem)) v = mir_b_clone(hl->b, v, vd->elem);
  }
  return v;
}

MirValue hl_load_operand(HirLowerCtx *hl, HirOperand op, bool want_owned, MirTy *out_ty) {
  MirTy ty = MIR_VOID;
  const MirValue v = hl_load_place(hl, op.place, &ty);
  if (out_ty != NULL) *out_ty = ty;
  const HirPlace p = hl->hfn->places.ptr[op.place];
  const bool is_borrowed = p.proj_len == 0 && hl->borrowed_local != NULL && hl->borrowed_local[p.root] != 0;
  if (want_owned && !is_borrowed && p.proj_len == 0 && hl->res_live != NULL && hl->res_live[p.root] != MIR_NONE &&
      op.mode == HIR_MOVE) {
    mir_b_store(hl->b, hl->res_live[p.root], mir_b_bconst(hl->b, false));
  }
  if (want_owned && !is_borrowed && p.proj_len == 0 && op.mode != HIR_MOVE) {
    const MsTy raw = p.ty;
    const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&hl->cx->program->types, raw, hl->subst->vars, hl->subst->args, hl->subst->count) : MS_TY_NONE;
    if (ct != MS_TY_NONE && ms_check_holds_resource(hl->cx->program, ct)) {
      if (hl->borrowed_local != NULL) hl->borrowed_local[p.root] = 1;
      if (hl->res_live != NULL && hl->res_live[p.root] != MIR_NONE) {
        mir_b_store(hl->b, hl->res_live[p.root], mir_b_bconst(hl->b, false));
      }
      return v;
    }
  }
  if (want_owned && (op.mode != HIR_MOVE || is_borrowed) && mir_needs_drop(hl->cx->module, ty)) {
    return mir_b_clone(hl->b, v, ty);
  }
  return v;
}

void hl_store_place(HirLowerCtx *hl, HirPlaceId pid, MirValue val) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  if (p.proj_len == 0 && hl->res_live != NULL && hl->res_live[p.root] != MIR_NONE) {
    mir_b_store(hl->b, hl->res_live[p.root], mir_b_bconst(hl->b, true));
  }
  if (p.proj_len == 0 && (hl->hfn->locals.ptr[p.root].flags & HIR_LF_ALIAS) != 0) {
    const MirTy lty = hl->local_tys[p.root];
    const MirTyData *ld = lty != MIR_NONE ? mir_ty_data(hl->cx->module, lty) : NULL;
    if (ld != NULL && ld->kind == MK_REF && mir_b_ty(hl->b, val) == ld->elem) {
      const MirValue ptr = hl->slots[p.root] != MIR_NONE ? mir_b_load(hl->b, hl->slots[p.root], lty)
                                                         : mir_b_use_var(hl->b, hl->vars[p.root]);
      if (mir_needs_drop(hl->cx->module, ld->elem)) {
        const MirValue old = mir_b_load(hl->b, ptr, ld->elem);
        mir_b_drop(hl->b, old);
        mir_b_put(hl->b, ptr, val);
      } else {
        mir_b_store(hl->b, ptr, val);
      }
      return;
    }
  }
  if (hl->slots[p.root] == MIR_NONE) {
    if (hl->local_tys[p.root] != MIR_VOID) mir_b_def_var(hl->b, hl->vars[p.root], val);
    return;
  }
  MirTy ty = MIR_VOID;
  const MirValue addr = hl_place_addr(hl, pid, &ty);
  if (ty == MIR_VOID || addr == MIR_NONE) return;
  if (mir_needs_drop(hl->cx->module, ty)) mir_b_put(hl->b, addr, val);
  else mir_b_store(hl->b, addr, val);
}
static uint32_t hir_term_succ_count(const HirTerm *t) {
  switch ((HirTermKind)t->kind) {
  case HT_GOTO: return t->target != HIR_NO_BLOCK ? 1u : 0u;
  case HT_BRANCH: return (t->target != HIR_NO_BLOCK ? 1u : 0u) + (t->alt != HIR_NO_BLOCK ? 1u : 0u);
  case HT_CALL: return (t->target != HIR_NO_BLOCK ? 1u : 0u) + (t->alt != HIR_NO_BLOCK ? 1u : 0u);
  case HT_SWITCH: return t->narms + (t->target != HIR_NO_BLOCK ? 1u : 0u);
  default: return 0u;
  }
}

static HirBlock hir_term_succ_at(const HirTerm *t, uint32_t i) {
  switch ((HirTermKind)t->kind) {
  case HT_GOTO: return t->target;
  case HT_BRANCH: return i == 0 && t->target != HIR_NO_BLOCK ? t->target : t->alt;
  case HT_CALL: return i == 0 && t->target != HIR_NO_BLOCK ? t->target : t->alt;
  case HT_SWITCH: return i < t->narms ? t->arms[i].target : t->target;
  default: return HIR_NO_BLOCK;
  }
}

static uint32_t hl_compute_rpo(const HirFunc *fn, HirBlock *rpo) {
  const uint32_t nb = (uint32_t)fn->blocks.len;
  uint8_t *vis = ms_alloc_zeroed(nb);
  HirBlock *stk = ms_alloc(nb * sizeof *stk);
  uint32_t *idx = ms_alloc_zeroed(nb * sizeof *idx);
  uint32_t sp = 0, out = 0;
  vis[0] = 1;
  stk[sp++] = 0;
  while (sp > 0) {
    const HirBlock b = stk[sp - 1];
    const HirTerm *t = &fn->blocks.ptr[b].term;
    const uint32_t ns = hir_term_succ_count(t);
    if (idx[b] < ns) {
      const HirBlock sb = hir_term_succ_at(t, idx[b]++);
      if (sb < nb && !vis[sb]) { vis[sb] = 1; stk[sp++] = sb; }
    } else {
      sp--;
      rpo[out++] = b;
    }
  }
  for (uint32_t i = 0; i < out / 2; i++) {
    const HirBlock tmp = rpo[i];
    rpo[i] = rpo[out - 1 - i];
    rpo[out - 1 - i] = tmp;
  }
  ms_free(idx);
  ms_free(stk);
  ms_free(vis);
  return out;
}

static bool hl_lower_body_into(Lower *cx, const LowerInstance *inst, const MirFunc *stub, uint32_t func_slot,
                               const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, bool is_closure) {
  MirBuilder b;
  mir_b_init(&b, cx->module, stub->name, stub->params, stub->nparams, stub->ret);
  b.func.display = stub->display;
  b.func.loc = stub->loc;
  b.func.ret_borrowed = stub->ret_borrowed;
  b.func.ret_view = stub->ret_view;
  b.func.keeps_scoped = stub->keeps_scoped;
  if (b.func.loc.file == MIR_NONE) b.func.loc.file = lower_file(cx, hfn->module);
  if (is_closure) {
    b.func.captures = stub->captures;
    b.func.ncaptures = stub->ncaptures;
  }

  const size_t nblocks = hfn->blocks.len;
  const size_t nlocals = hfn->locals.len;
  HirBlock *rpo = ms_alloc(nblocks * sizeof *rpo);
  const uint32_t nrpo = hl_compute_rpo(hfn, rpo);
  MirBlock *mblocks = ms_alloc(nblocks * sizeof *mblocks);
  uint32_t *pred_rem = ms_alloc_zeroed(nblocks * sizeof *pred_rem);
  for (size_t i = 0; i < nblocks; i++) mblocks[i] = MIR_NONE;
  mblocks[0] = b.cur;
  for (uint32_t ri = 1; ri < nrpo; ri++) mblocks[rpo[ri]] = mir_b_new_block(&b);
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirTerm *t = &hfn->blocks.ptr[rpo[ri]].term;
    const uint32_t ns = hir_term_succ_count(t);
    for (uint32_t s = 0; s < ns; s++) {
      const HirBlock sb = hir_term_succ_at(t, s);
      if (sb < nblocks && mblocks[sb] != MIR_NONE) pred_rem[sb]++;
    }
  }

  const MsFacts *facts = &cx->program->modules.ptr[hfn->module].facts;
  uint8_t *needs_slot = ms_alloc_zeroed(nlocals + 1);
  for (size_t bi = 0; bi < nblocks; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < hfn->places.len && hfn->places.ptr[s.dst].proj_len > 0) {
        needs_slot[hfn->places.ptr[s.dst].root] = 1;
      }
      if (s.kind == HS_ASSIGN && (s.rvalue.kind == HRV_ADDR_OF || s.rvalue.kind == HRV_ITER_INIT) &&
          s.rvalue.a.place < hfn->places.len) {
        needs_slot[hfn->places.ptr[s.rvalue.a.place].root] = 1;
      }
    }
    const HirTerm t = bb->term;
    if (inst != NULL && inst->target.place && t.kind == HT_RETURN && t.value.place < hfn->places.len) {
      needs_slot[hfn->places.ptr[t.value.place].root] = 1;
      const HirPlaceId sp = hl_place_ret_src(hfn, bb, t.value.place, NULL);
      if (sp < hfn->places.len) needs_slot[hfn->places.ptr[sp].root] = 1;
    }
    if (t.kind == HT_CALL) {
      const MsCall *call = ms_facts_call(facts, t.ast);
      if (call != NULL) {
        for (uint32_t i = 0; i < call->arg_count && i < t.nargs; i++) {
          if ((call->args[i].flags & MS_PARAM_VAR) != 0) {
            const MsNode target = call->args[i].node.node;
            HirOperand op = t.args[i];
            for (uint32_t j = 0; j < t.nargs; j++) {
              if (t.args[j].ast == target) { op = t.args[j]; break; }
            }
            if (op.place < hfn->places.len) needs_slot[hfn->places.ptr[op.place].root] = 1;
          }
        }
        if (t.value.place != HIR_NO_PLACE) {
          const MirTy cty = hl_place_mty(cx, subst, hfn, t.value.place, recv_mty);
          const MirTyData *cd = cty != MIR_NONE ? mir_ty_data(cx->module, cty) : NULL;
          if (cd != NULL && cd->kind == MK_FN) {
            for (uint32_t i = 0; i < cd->nargs && i < t.nargs; i++) {
              if (mir_param_is_var(cd->owned, i) && t.args[i].place < hfn->places.len) {
                needs_slot[hfn->places.ptr[t.args[i].place].root] = 1;
              }
            }
          }
        }
        if (call->callee.kind == MS_REF_FUNCTION && t.nargs >= 1 && t.args[0].place < hfn->places.len) {
          const MsSymbolId sym = fn_symbol_at(cx, call->callee.decl);
          if (hl_is_c_fn(cx, sym) && ms_span_is_text(ms_names_span(cx->program->names, cx->program->symbols.ptr[sym].name), "pointer_to")) {
            needs_slot[hfn->places.ptr[t.args[0].place].root] = 1;
          }
        }
        if (call->callee.kind == MS_REF_METHOD && t.nargs >= 1 && t.args[0].place < hfn->places.len) {
          const MsMethodEntry *entry = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
          if (entry != NULL && entry->source != NULL && entry->source->mutating) {
            needs_slot[hfn->places.ptr[t.args[0].place].root] = 1;
          }
        }
      }
    }
  }

  for (size_t i = 0; i < nlocals; i++) {
    const MsTy raw = hfn->locals.ptr[i].ty;
    const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count) : MS_TY_NONE;
    if (ct != MS_TY_NONE && ms_check_holds_resource(cx->program, ct)) needs_slot[i] = 1;
  }

  MirValue *slots = ms_alloc((nlocals + 1) * sizeof *slots);
  MirVar *vars = ms_alloc((nlocals + 1) * sizeof *vars);
  MirTy *local_tys = ms_alloc((nlocals + 1) * sizeof *local_tys);
  MirValue stack_params[33];
  MirValue *pvals = stub->nparams <= 33 ? stack_params : ms_alloc(stub->nparams * sizeof *pvals);
  mir_b_params(&b, pvals, stub->nparams);

  const bool is_drop = stub->closer || (inst != NULL && inst->target.receiver != MS_TY_NONE &&
                       ms_span_is_text(ms_names_span(cx->program->names, hfn->name), ms_hook_name(MS_HOOK_DROP)));
  if (is_drop && nlocals > 0) needs_slot[0] = 1;

  const uint32_t poff = is_closure ? 1u : 0u;
  const uint32_t np = hfn->nparams;
  for (size_t i = 0; i < nlocals; i++) local_tys[i] = hl_local_mty(cx, subst, &hfn->locals.ptr[i], recv_mty);
  hl_resolve_iter_locals(cx, inst, stub, facts, subst, hfn, recv_mty, local_tys, needs_slot);
  for (size_t i = 0; i < nlocals; i++) {
    slots[i] = MIR_NONE;
    vars[i] = MIR_NONE;
    if (local_tys[i] == MIR_VOID) continue;
    if (!is_closure && i < np && hl_param_by_addr(cx, inst, stub, subst, hfn, recv_mty, (uint32_t)i)) {
      slots[i] = pvals[i];
    } else if (needs_slot[i]) {
      slots[i] = mir_b_slot(&b, local_tys[i]);
      if (i < np) {
        if (!is_drop && stub->params[i + poff].mode == MM_MOVE && mir_needs_drop(cx->module, local_tys[i])) {
          mir_b_put(&b, slots[i], pvals[i + poff]);
        } else {
          mir_b_store(&b, slots[i], pvals[i + poff]);
          if (is_drop && i == 0) mir_b_forget(&b, pvals[i]);
        }
      } else if ((hfn->locals.ptr[i].flags & HIR_LF_FLAG) != 0) {
        mir_b_store(&b, slots[i], mir_b_bconst(&b, false));
      }
    } else {
      const MirMode mode = mir_needs_drop(cx->module, local_tys[i]) ? MM_MOVE : MM_BORROW;
      vars[i] = mir_b_declare_var(&b, local_tys[i], mode);
      if (i < np) mir_b_def_var(&b, vars[i], pvals[i + poff]);
      else if ((hfn->locals.ptr[i].flags & HIR_LF_FLAG) != 0) mir_b_def_var(&b, vars[i], mir_b_bconst(&b, false));
    }
  }
  if (is_closure) {
    for (uint32_t k = 0; k < hfn->captures.len; k++) {
      const HirLocal il = hfn->captures.ptr[k].inner_local;
      if (il >= nlocals || local_tys[il] == MIR_VOID) continue;
      const MirValue cv = mir_b_closure_cap(&b, pvals[0], k, local_tys[il]);
      if (slots[il] != MIR_NONE) mir_b_store(&b, slots[il], cv);
      else if (vars[il] != MIR_NONE) mir_b_def_var(&b, vars[il], cv);
    }
  }
  if (pvals != stack_params) ms_free(pvals);
  ms_free(needs_slot);

  uint8_t *borrowed_local = ms_alloc_zeroed(nlocals + 1);
  uint32_t *res_closer = ms_alloc((nlocals + 1) * sizeof *res_closer);
  MirValue *res_live = ms_alloc((nlocals + 1) * sizeof *res_live);
  bool has_res_unwind = false;
  for (uint32_t i = 0; i < nlocals; i++) {
    res_closer[i] = MIR_NONE;
    res_live[i] = MIR_NONE;
    if (slots[i] == MIR_NONE || (hfn->locals.ptr[i].flags & HIR_LF_ALIAS) != 0) continue;
    if (i < np && stub->params[i + poff].mode != MM_MOVE) continue;
    if (is_drop && i == 0) continue;
    const MsTy raw = hfn->locals.ptr[i].ty;
    const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count) : MS_TY_NONE;
    if (ct == MS_TY_NONE || !ms_check_holds_resource(cx->program, ct)) continue;
    const uint32_t cl = lower_resource_closer(cx, ct, local_tys[i]);
    if (cl == MIR_NONE) continue;
    res_closer[i] = cl;
    res_live[i] = mir_b_slot(&b, MIR_BOOL);
    mir_b_store(&b, res_live[i], mir_b_bconst(&b, i < np));
    has_res_unwind = true;
  }
  uint32_t ret_alt_id = 0;
  MirTy err_ty = MIR_NONE, opt_err_ty = MIR_NONE;
  MirValue close_err_slot = MIR_NONE;
  if (has_res_unwind && lower_result_def(cx->module, stub->ret, &ret_alt_id) &&
      cx->module->alts.ptr[ret_alt_id].cases[1].nfields > 0) {
    err_ty = cx->module->alts.ptr[ret_alt_id].cases[1].fields[0].ty;
    opt_err_ty = mir_ty_opt(cx->module, err_ty);
    close_err_slot = mir_b_slot(&b, opt_err_ty);
    mir_b_store(&b, close_err_slot, mir_b_opt_none(&b, opt_err_ty));
  }
  HirLowerCtx hl = {.cx = cx, .facts = &cx->program->modules.ptr[hfn->module].facts, .subst = subst,
                    .hfn = hfn, .b = &b, .slots = slots, .vars = vars, .local_tys = local_tys,
                    .borrowed_local = borrowed_local, .res_closer = res_closer, .res_live = res_live,
                    .has_res_unwind = has_res_unwind, .mblocks = mblocks,
                    .receiver_ty = inst != NULL ? inst->target.receiver : MS_TY_NONE, .receiver_mty = recv_mty,
                    .close_err_slot = close_err_slot, .ret_alt_id = ret_alt_id, .err_ty = err_ty, .opt_err_ty = opt_err_ty};
  bool ok = true;
  for (uint32_t ri = 0; ri < nrpo && ok; ri++) {
    const HirBlock bi = rpo[ri];
    mir_b_switch_to(&b, mblocks[bi]);
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len && ok; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      mir_b_set_loc(&b, (MirLoc){.file = b.func.loc.file, .line = s.pos.line, .col = s.pos.column});
      switch ((HirStmtKind)s.kind) {
      case HS_STORAGE_LIVE:
      case HS_NOP:
        break;
      case HS_STORAGE_DEAD:
        if (s.flag_val && s.local < nlocals && vars[s.local] != MIR_NONE &&
            mir_needs_drop(cx->module, local_tys[s.local]) &&
            !(s.local < np && stub->params[s.local + poff].mode != MM_MOVE)) {
          mir_b_forget(&b, mir_b_use_var(&b, vars[s.local]));
        }
        break;
      case HS_SET_FLAG:
        if (slots[s.local] != MIR_NONE) mir_b_store(&b, slots[s.local], mir_b_bconst(&b, s.flag_val));
        else mir_b_def_var(&b, vars[s.local], mir_b_bconst(&b, s.flag_val));
        break;
      case HS_DROP: {
        if (s.dst < hfn->places.len && hfn->places.ptr[s.dst].proj_len == 0) {
          const HirLocal root = hfn->places.ptr[s.dst].root;
          if (is_drop && root == 0) break;
          if (root < np && stub->params[root + poff].mode != MM_MOVE &&
              (hfn->locals.ptr[root].flags & HIR_LF_VAR) == 0) {
            break;
          }
          if (borrowed_local[root] != 0) break;
          if (res_live[root] != MIR_NONE) mir_b_store(&b, res_live[root], mir_b_bconst(&b, false));
        }
        const MsTy raw = s.dst < hfn->places.len ? hfn->places.ptr[s.dst].ty : MS_TY_NONE;
        const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count) : MS_TY_NONE;
        const MirTy dty_pre = hl_place_mty(cx, subst, hfn, s.dst, recv_mty);
        if (dty_pre == MIR_NONE || mir_ty_data(cx->module, dty_pre)->kind == MK_REF) break;
        if (ct != MS_TY_NONE && ms_check_holds_resource(cx->program, ct)) {
          const uint32_t closer = lower_resource_closer(cx, ct, dty_pre);
          if (closer != MIR_NONE) {
            hl_emit_resource_drop(&hl, s.dst, s.local, closer, bb->term.kind != HT_RETURN);
            break;
          }
        }
        MirTy dty = MIR_VOID;
        const MirValue v = hl_load_place(&hl, s.dst, &dty);
        if (mir_needs_drop(cx->module, dty)) {
          if (s.local != HIR_NO_LOCAL) {
            const MirValue f = slots[s.local] != MIR_NONE ? mir_b_load(&b, slots[s.local], MIR_BOOL) : mir_b_use_var(&b, vars[s.local]);
            (void)mir_b_emit2(&b, MOP_DropIf, f, v, mir_imm_none(), MIR_NONE);
          } else {
            mir_b_drop(&b, v);
          }
        }
        break;
      }
      case HS_ASSIGN: {
        if (inst != NULL && inst->target.place && s.rvalue.kind == HRV_USE && bb->term.kind == HT_RETURN &&
            bb->term.value.place == s.dst) {
          break;
        }
        MirTy dty = hl_place_mty(cx, subst, hfn, s.dst, recv_mty);
        if (s.dst < hfn->places.len && hfn->places.ptr[s.dst].proj_len == 0 &&
            (dty == MIR_VOID || (inst != NULL && inst->target.place && local_tys[hfn->places.ptr[s.dst].root] == MIR_PTR))) {
          dty = local_tys[hfn->places.ptr[s.dst].root];
        }
        if (s.rvalue.kind == HRV_REF) {
          const MsRef *ref = ms_facts_ref(hl.facts, s.rvalue.ref_id);
          const MirTyData *rd = mir_ty_data(cx->module, dty);
          const bool is_case = ref != NULL && ref->kind == MS_REF_CASE && rd != NULL && rd->kind == MK_ALT;
          const bool is_const = ref != NULL && ref->kind == MS_REF_CONSTANT;
          if (!is_case && !is_const) break;
        }
        const MirValue val = hl_emit_rvalue(&hl, &s.rvalue, dty, s.ast);
        hl_store_place(&hl, s.dst, val);
        if (s.rvalue.kind == HRV_USE && s.rvalue.a.place < hfn->places.len && s.dst < hfn->places.len &&
            hfn->places.ptr[s.dst].proj_len == 0) {
          const HirPlace sp = hfn->places.ptr[s.rvalue.a.place];
          const bool from_borrowed =
              (sp.proj_len == 0 && borrowed_local[sp.root] != 0) ||
              (sp.proj_len > 0 && sp.root < np && stub->params[sp.root + poff].mode != MM_MOVE);
          if (from_borrowed) {
            const MsTy raw = hfn->places.ptr[s.dst].ty;
            const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count) : MS_TY_NONE;
            if (ct != MS_TY_NONE && ms_check_holds_resource(cx->program, ct)) {
              borrowed_local[hfn->places.ptr[s.dst].root] = 1;
            }
          }
        }
        break;
      }
      case HS_CLOSE:
        ok = false;
        break;
      }
    }
    const HirTerm t = bb->term;
    mir_b_set_loc(&b, (MirLoc){.file = b.func.loc.file, .line = t.pos.line, .col = t.pos.column});
    switch ((HirTermKind)t.kind) {
    case HT_GOTO:
      mir_b_jmp(&b, mblocks[t.target]);
      break;
    case HT_BRANCH:
      mir_b_cond(&b, hl_load_operand(&hl, t.value, false, NULL), mblocks[t.target], mblocks[t.alt]);
      break;
    case HT_RETURN:
      if (inst != NULL && inst->target.place) {
        if (t.value.place == HIR_NO_PLACE) { mir_b_ret(&b, mir_b_ptr_null(&b)); break; }
        bool is_null = false;
        const HirPlaceId src_pid = hl_place_ret_src(hfn, bb, t.value.place, &is_null);
        const HirPlace rp = hfn->places.ptr[src_pid];
        const MirTy pty = rp.proj_len == 0 ? local_tys[rp.root] : hl_place_mty(cx, subst, hfn, src_pid, recv_mty);
        const MirTyData *pd = pty != MIR_NONE ? mir_ty_data(cx->module, pty) : NULL;
        if (rp.proj_len == 0 && pty == MIR_PTR) mir_b_ret(&b, hl_load_place(&hl, src_pid, NULL));
        else if (rp.proj_len == 0 && pd != NULL && pd->kind == MK_REF && (hfn->locals.ptr[rp.root].flags & HIR_LF_BY_REF) != 0) {
          mir_b_ret(&b, mir_b_emit1(&b, MOP_Conv, hl_load_place(&hl, src_pid, NULL), mir_imm_none(), MIR_PTR));
        } else if (pty == MIR_VOID || (is_null && pd != NULL && pd->is_opt)) mir_b_ret(&b, mir_b_ptr_null(&b));
        else mir_b_ret(&b, hl_place_addr(&hl, src_pid, NULL));
        break;
      }
      if (stub->ret == MIR_VOID) {
        mir_b_ret(&b, MIR_NONE);
      } else if (t.value.place == HIR_NO_PLACE) {
        const MirTyData *dd = mir_ty_data(cx->module, stub->ret);
        if (dd != NULL && dd->kind == MK_ALT && !dd->is_opt && cx->module->alts.ptr[dd->id].ncases >= 1 &&
            cx->module->alts.ptr[dd->id].cases[0].nfields == 0) {
          mir_b_ret(&b, hl_emit_return_with_close_err(&hl, mir_b_emit(&b, MOP_AltNew, NULL, 0, mir_imm_case(dd->id, 0), stub->ret), stub->ret));
        } else if (dd != NULL && dd->is_opt) {
          mir_b_ret(&b, mir_b_opt_none(&b, stub->ret));
        } else {
          ok = false;
        }
      } else {
        const bool ret_owned = !stub->ret_borrowed;
        MirValue rv = hl_coerce_ref(&hl, hl_apply_conv(&hl, t.value.ast, hl_load_operand(&hl, t.value, ret_owned, NULL), ret_owned),
                                    stub->ret, ret_owned);
        const MirTy rty = mir_b_ty(&b, rv);
        if (rty != stub->ret) {
          const MirTyData *sd = mir_ty_data(cx->module, rty);
          const MirTyData *dd = mir_ty_data(cx->module, stub->ret);
          if (sd != NULL && dd != NULL && sd->is_opt && dd->is_opt) {
            rv = mir_b_opt_none(&b, stub->ret);
          } else {
            const MirValue conv = hl_convert_result_alt(&hl, rv, stub->ret);
            if (conv != MIR_NONE) rv = conv;
            else ok = false;
          }
        }
        if (ok) mir_b_ret(&b, hl_emit_return_with_close_err(&hl, rv, stub->ret));
      }
      break;
    case HT_CALL: {
      bool diverged = false;
      if (!hl_emit_call(&hl, &t, &diverged)) { ok = false; break; }
      if (!diverged) mir_b_jmp(&b, mblocks[t.target]);
      break;
    }
    case HT_SWITCH:
      if (!hl_emit_switch(&hl, &t)) { ok = false; break; }
      break;
    case HT_UNREACHABLE:
      mir_b_unreachable(&b);
      break;
    default:
      ok = false;
      break;
    }
    const uint32_t ns = hir_term_succ_count(&t);
    for (uint32_t s = 0; s < ns; s++) {
      const HirBlock sb = hir_term_succ_at(&t, s);
      if (sb < nblocks && mblocks[sb] != MIR_NONE && pred_rem[sb] > 0) {
        if (--pred_rem[sb] == 0) mir_b_seal_block(&b, mblocks[sb]);
      }
    }
  }
  for (uint32_t ri = 1; ri < nrpo; ri++) mir_b_seal_block(&b, mblocks[rpo[ri]]);

  ms_free(res_live);
  ms_free(res_closer);
  ms_free(borrowed_local);
  ms_free(local_tys);
  ms_free(vars);
  ms_free(slots);
  ms_free(pred_rem);
  ms_free(mblocks);
  ms_free(rpo);
  const MirFuncKind fk = is_closure ? MFK_CLOSURE : MFK_NORMAL;
  const MirLinkage lk = is_closure ? ML_INTERNAL : (MirLinkage)cx->module->funcs.ptr[func_slot].linkage;
  return lower_install_built(cx, func_slot, &b, ok, fk, lk);
}

bool hl_closure_supported(Lower *cx, const LowerSubst *subst, const HirFunc *parent, MirTy recv_mty,
                          uint32_t child_id, MirTy fn_ty) {
  HirProgram *hir = ms_hir_attach(cx->program);
  if (hir == NULL || child_id >= hir->funcs.len) return false;
  const HirFunc *child = &hir->funcs.ptr[child_id];
  if (!child->is_lambda || child->blocks.len == 0) return false;
  const MirTyData *d = fn_ty != MIR_NONE ? mir_ty_data(cx->module, fn_ty) : NULL;
  if (d == NULL || d->kind != MK_FN || d->nargs != child->nparams || d->ret_borrowed) return false;
  for (uint32_t i = 0; i < d->nargs; i++) {
    if (mir_param_is_var(d->owned, i)) return false;
    if (hl_local_mty(cx, subst, &child->locals.ptr[i], recv_mty) != d->args[i]) return false;
  }
  const MsFacts *cfacts = &cx->program->modules.ptr[child->module].facts;
  for (size_t k = 0; k < child->captures.len; k++) {
    const HirCapture cap = child->captures.ptr[k];
    if (cap.outer_local >= parent->locals.len || cap.inner_local >= child->locals.len) return false;
    if ((parent->locals.ptr[cap.outer_local].flags & HIR_LF_VAR) != 0) return false;
    const MsTy raw_cap = parent->locals.ptr[cap.outer_local].ty;
    const MsTy cap_ct = raw_cap != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw_cap, subst->vars, subst->args, subst->count) : MS_TY_NONE;
    if (cap_ct != MS_TY_NONE && ms_check_holds_resource(cx->program, cap_ct)) return false;
    const MirTy oty = hl_local_mty(cx, subst, &parent->locals.ptr[cap.outer_local], recv_mty);
    const MirTy ity = hl_local_mty(cx, subst, &child->locals.ptr[cap.inner_local], recv_mty);
    const MirTyData *od = oty != MIR_NONE ? mir_ty_data(cx->module, oty) : NULL;
    if (oty == MIR_NONE || oty == MIR_VOID || (oty != ity && !(od != NULL && od->kind == MK_REF && od->elem == ity))) {
      return false;
    }
    for (size_t bi = 0; bi < child->blocks.len; bi++) {
      const HirBlockData *bb = &child->blocks.ptr[bi];
      for (size_t si = 0; si < bb->stmts.len; si++) {
        const HirStmt st = bb->stmts.ptr[si];
        if (st.kind == HS_ASSIGN && st.dst < child->places.len && child->places.ptr[st.dst].root == cap.inner_local) return false;
        if (st.kind == HS_ASSIGN && st.rvalue.kind == HRV_ADDR_OF && st.rvalue.flag &&
            st.rvalue.a.place < child->places.len && child->places.ptr[st.rvalue.a.place].root == cap.inner_local) return false;
      }
      if (bb->term.kind == HT_CALL) {
        const MsCall *call = ms_facts_call(cfacts, bb->term.ast);
        if (call != NULL) {
          for (uint32_t ai = 0; ai < bb->term.nargs; ai++) {
            const HirPlaceId pid = bb->term.args[ai].place;
            if (pid < child->places.len && child->places.ptr[pid].root == cap.inner_local) {
              if (ai == 0 && call->callee.kind == MS_REF_METHOD) {
                const MsMethodEntry *me = ms_check_method_at(cx->program, call->callee.decl.module, call->callee.decl.node);
                if (me != NULL && me->source != NULL && me->source->mutating) return false;
              }
              for (uint32_t pi = 0; pi < call->arg_count; pi++) {
                if (call->args[pi].source == MS_ARG_WRITTEN && call->args[pi].node.node == bb->term.args[ai].ast &&
                    (call->args[pi].flags & MS_PARAM_VAR) != 0) return false;
              }
            }
          }
        }
      }
    }
  }
  MirFunc fake_stub = {.nparams = d->nargs + 1u, .ret = d->elem};
  return hir_func_ineligible(cx, NULL, &fake_stub, subst, child, recv_mty) == NULL;
}

MirValue hl_emit_closure(HirLowerCtx *hl, uint32_t child_id, MirTy fn_ty) {
  HirProgram *hir = ms_hir_attach(hl->cx->program);
  const HirFunc *child = &hir->funcs.ptr[child_id];
  const uint32_t ncaps = (uint32_t)child->captures.len;
  LowerCapture scaps[16];
  LowerCapture *caps = ncaps <= 16 ? scaps : ms_alloc((ncaps + 1u) * sizeof *caps);
  MirValue svals[16];
  MirValue *cvals = ncaps <= 16 ? svals : ms_alloc((ncaps + 1u) * sizeof *cvals);
  for (uint32_t k = 0; k < ncaps; k++) {
    const HirLocal ol = child->captures.ptr[k].outer_local;
    const HirLocal il = child->captures.ptr[k].inner_local;
    const MirTy oty = hl->local_tys[ol];
    const MirTy ity = hl_local_mty(hl->cx, hl->subst, &child->locals.ptr[il], hl->receiver_mty);
    caps[k] = (LowerCapture){.kind = MS_REF_LOCAL, .ty = ity};
    MirValue cv = hl->slots[ol] != MIR_NONE ? mir_b_load(hl->b, hl->slots[ol], oty) : mir_b_use_var(hl->b, hl->vars[ol]);
    cv = hl_coerce_ref(hl, cv, ity, true);
    if (oty == ity && mir_needs_drop(hl->cx->module, ity)) cv = mir_b_clone(hl->b, cv, ity);
    cvals[k] = cv;
  }
  const uint32_t slot = lower_closure_func(hl->cx, fn_ty, caps, ncaps);
  MirFunc stub = hl->cx->module->funcs.ptr[slot];
  const MsName enc = hl->b->func.display != MS_NAME_EMPTY ? hl->b->func.display : hl->b->func.name;
  const MsSpan pfx = ms_names_span(&hl->cx->module->names, enc);
  stub.display = lower_fmt_name(hl->cx, "%.*s.closure", (int)pfx.len, (const char *)pfx.ptr);
  (void)hl_lower_body_into(hl->cx, NULL, &stub, slot, hl->subst, child, hl->receiver_mty, true);
  const MirValue made = mir_b_emit(hl->b, MOP_ClosureNew, cvals, ncaps, mir_imm_func(slot), fn_ty);
  if (cvals != svals) ms_free(cvals);
  if (caps != scaps) ms_free(caps);
  return made;
}

bool lower_hir_try_body(Lower *cx, uint32_t index, const MirFunc *stub, const LowerSubst *subst) {
  if (!cx->hir_lower) return false;
  const LowerInstance instance = cx->instances.ptr[index];
  HirProgram *hir = ms_hir_attach(cx->program);
  const HirFunc *hfn = ms_hir_find_func(hir, instance.target.module, instance.target.node);
  const MirTy recv_mty = instance.target.receiver != MS_TY_NONE ? lower_type(cx, subst, instance.target.receiver) : MIR_VOID;
  if (instance.target.receiver != MS_TY_NONE && recv_mty == MIR_NONE) {
    cx->hir_fallback++;
    return false;
  }
  const char *why = hir_func_ineligible(cx, &instance, stub, subst, hfn, recv_mty);
  if (why != NULL) {
    if (cx->hir_lower_stats) {
      MsString tr = ms_string_empty();
      if (ms_env_get("MS_HIR_LOWER_TRACE", &tr) && ms_string_span(&tr).len != 0) {
        const MsSpan fnm = ms_names_span(&cx->module->names, stub->name);
        fprintf(stderr, "hir_fallback: %s %.*s\n", why, (int)fnm.len, fnm.ptr);
      }
      ms_string_release(&tr);
    }
    cx->hir_fallback++;
    return false;
  }
  if (!hl_lower_body_into(cx, &instance, stub, instance.func, subst, hfn, recv_mty, false)) {
    cx->hir_fallback++;
    return false;
  }
  cx->instances.ptr[index].lowered = true;
  cx->hir_lowered++;
  return true;
}
