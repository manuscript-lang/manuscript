/* compiler/lower/hir_lower.c: direct polymorphic HIR -> monomorphized SSA MIR driver (no MOP_Scope / mir_elab). */
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

const char *hir_func_ineligible(Lower *cx, const LowerInstance *inst, const MirFunc *stub,
                                const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty) {
  if (hfn == NULL || hfn->blocks.len == 0) return "no_hir";
  if (inst != NULL && hfn->is_lambda) return "lambda";
  const bool is_place = inst != NULL && inst->target.place;
  if (is_place && stub->ret != MIR_PTR) return "place_target";
  const uint32_t want_nparams = (inst == NULL && (hfn->is_lambda || hfn->is_test)) ? hfn->nparams + 1u : hfn->nparams;
  if (stub->nparams != want_nparams) return "nparams";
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
          if (d == NULL || d->kind != MK_TYPE) return "proj_field_type";
          if (cx->module->type_defs.ptr[d->id].c_union) {
            cur = hl_c_union_field_ty(cx, cur, pr.idx);
            if (cur == MIR_NONE) return "proj_field_oob";
          } else {
            if (pr.idx >= cx->module->type_defs.ptr[d->id].nfields) return "proj_field_oob";
            cur = cx->module->type_defs.ptr[d->id].fields[pr.idx].ty;
          }
        }
      } else if (pr.kind == HP_INDEX) {
        if (d->kind == MK_REF) { cur = d->elem; d = mir_ty_data(cx->module, cur); }
        if (d != NULL && d->is_opt) { cur = d->elem; d = mir_ty_data(cx->module, cur); }
        if (d == NULL || cur_case != UINT32_MAX || pr.idx >= hfn->locals.len) return "proj_idx_bad";
        MirTy kty = MIR_NONE, vty = MIR_NONE;
        uint32_t alen = 0;
        const bool is_bytes = d->kind == MK_TYPE && cx->module->type_defs.ptr[d->id].bytes;
        const bool is_array = hl_array_info(cx, cur, &alen, &vty);
        const bool is_cmem = !is_array && hl_c_memory_elem(cx, cur, &vty);
        const bool is_map = !is_array && !is_cmem && mir_ty_is_map(cx->module, cur, &kty, &vty);
        const bool is_list = !is_array && !is_cmem && !is_map && mir_ty_is_list(cx->module, cur, &vty);
        const bool is_idx = !is_bytes && !is_array && !is_cmem && !is_map && !is_list &&
                            hl_indexed_at_info(cx, cur, &kty, &vty, NULL, NULL);
        if (!is_bytes && !is_array && !is_cmem && !is_map && !is_list && !is_idx) return "proj_idx_non_seq";
        const MirTy ity = hl_local_mty(cx, subst, &hfn->locals.ptr[pr.idx], recv_mty);
        if (is_map || is_idx) {
          const MirTyData *id = ity != MIR_NONE ? mir_ty_data(cx->module, ity) : NULL;
          const MirTy eff_k = (id != NULL && id->kind == MK_REF) ? id->elem : ity;
          const MirTyData *kd = kty != MIR_NONE ? mir_ty_data(cx->module, kty) : NULL;
          if (eff_k != kty && !(kd != NULL && kd->is_opt && kd->elem == eff_k)) return "proj_idx_key";
        } else if (!hl_ty_is_int_or_bool(cx->module, ity) || ity == MIR_BOOL) {
          return "proj_idx_key";
        }
        cur = is_bytes ? MIR_UINT8 : vty;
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
        case HRV_ADDR_OF: return "rv_addr";
        case HRV_TAG: return "rv_tag";
        case HRV_LEN: return "rv_len";
        case HRV_ITER_INIT: return "rv_iter_init";
        case HRV_ITER_NEXT: return "rv_iter_next";
        case HRV_CONST_VOID: return "rv_void";
        case HRV_CONST_TEXT: return "rv_str";
        default: return "rv_other";
        }
      }
    }
    const HirTerm t = bb->term;
    switch ((HirTermKind)t.kind) {
    case HT_GOTO:
    case HT_UNREACHABLE:
      break;
    case HT_BRANCH: {
      if (t.expr != NULL) break;
      const MirTy cty = hl_place_mty(cx, subst, hfn, t.value.place, recv_mty);
      if (cty != MIR_BOOL && cty != MIR_VOID) return "branch_non_bool";
      break;
    }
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

bool hl_place_is_c_view(const HirLowerCtx *hl, HirPlaceId pid) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  if (hl->c_view_local != NULL && hl->c_view_local[p.root] != 0) return true;
  MirTy rty = hl->local_tys[p.root];
  const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(hl->cx->module, rty) : NULL;
  if (rd != NULL && rd->kind == MK_REF) {
    if (mir_is_c_struct(hl->cx->module, rd->elem)) return true;
    rty = rd->elem;
  }
  return p.proj_len > 0 && hl_c_memory_elem(hl->cx, rty, NULL);
}

MirValue hl_place_addr(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  MirValue addr = hl->slots[p.root];
  MirTy cur = hl->local_tys[p.root];
  bool ptr_is_opt_elem = false;
  bool c_view = hl->c_view_local != NULL && hl->c_view_local[p.root] != 0;
  const MirTyData *init_d = cur != MIR_NONE ? mir_ty_data(hl->cx->module, cur) : NULL;
  if (addr == MIR_NONE && init_d != NULL && init_d->kind == MK_REF && mir_is_c_struct(hl->cx->module, init_d->elem)) {
    addr = mir_b_emit1(hl->b, MOP_Conv, mir_b_use_var(hl->b, hl->vars[p.root]), mir_imm_none(), MIR_PTR);
    cur = init_d->elem;
    c_view = true;
  } else if (cur == MIR_PTR && p.proj_len > 0) {
    addr = addr != MIR_NONE ? mir_b_load(hl->b, addr, MIR_PTR) : mir_b_use_var(hl->b, hl->vars[p.root]);
    cur = hl_local_mty(hl->cx, hl->subst, &hl->hfn->locals.ptr[p.root], hl->receiver_mty);
    const MirTyData *cd = mir_ty_data(hl->cx->module, cur);
    ptr_is_opt_elem = cd != NULL && cd->is_opt;
  }
  uint32_t cur_case = UINT32_MAX;
  for (uint32_t k = 0; k < p.proj_len; k++) {
    const HirProj pr = hl->hfn->projs.ptr[p.proj_at + k];
    const MirTyData *d = mir_ty_data(hl->cx->module, cur);
    if (d->kind == MK_REF && cur_case == UINT32_MAX) {
      addr = addr != MIR_NONE ? mir_b_load(hl->b, addr, cur) : mir_b_use_var(hl->b, hl->vars[p.root]);
      cur = d->elem;
      c_view |= mir_is_c_struct(hl->cx->module, cur);
      d = mir_ty_data(hl->cx->module, cur);
    }
    if (d->is_opt && cur_case == UINT32_MAX && pr.kind != HP_CASE) {
      if (!ptr_is_opt_elem) {
        addr = mir_b_emit1(hl->b, MOP_PtrAlt, addr, mir_imm_altfield(mir_b_opt_alt(hl->b, cur), MIR_OPT_SOME, 0), MIR_PTR);
      }
      ptr_is_opt_elem = false;
      cur = d->elem;
      d = mir_ty_data(hl->cx->module, cur);
    }
    if (pr.kind == HP_CASE) {
      cur_case = pr.idx;
    } else if (pr.kind == HP_FIELD) {
      if (cur_case != UINT32_MAX) {
        if (d->is_opt) {
          if (!ptr_is_opt_elem) {
            addr = mir_b_emit1(hl->b, MOP_PtrAlt, addr, mir_imm_altfield(mir_b_opt_alt(hl->b, cur), MIR_OPT_SOME, 0), MIR_PTR);
          }
          ptr_is_opt_elem = false;
          cur = d->elem;
        } else {
          addr = mir_b_emit1(hl->b, MOP_PtrAlt, addr, mir_imm_altfield(d->id, cur_case, pr.idx), MIR_PTR);
          cur = hl->cx->module->alts.ptr[d->id].cases[cur_case].fields[pr.idx].ty;
        }
        cur_case = UINT32_MAX;
      } else {
        if (hl->cx->module->type_defs.ptr[d->id].c_union) {
          cur = hl_c_union_field_ty(hl->cx, cur, pr.idx);
        } else {
          if (c_view && mir_is_c_struct(hl->cx->module, cur)) {
            const uint32_t off = hl_c_field_offset(hl->cx->module, cur, pr.idx);
            if (off != 0) addr = mir_b_emit2(hl->b, MOP_PtrAdd, addr, mir_b_iconst(hl->b, (int64_t)off), mir_imm_none(), MIR_PTR);
          } else {
            addr = mir_b_ptr_field(hl->b, addr, d->id, pr.idx);
          }
          cur = hl->cx->module->type_defs.ptr[d->id].fields[pr.idx].ty;
        }
      }
    } else if (pr.kind == HP_INDEX) {
      uint32_t alen = 0;
      MirTy aelem = MIR_NONE;
      if (hl_array_info(hl->cx, cur, &alen, &aelem)) {
        if (d->kind == MK_ARRAY && !c_view) addr = mir_b_load(hl->b, addr, cur);
        const MirValue iv = hl_load_index(hl, pr.idx);
        const MirValue ok = mir_b_emit2(hl->b, MOP_BoundsChk, iv, mir_b_iconst(hl->b, (int64_t)alen), mir_imm_none(), MIR_INT);
        hl_emit_fault_site(hl, ok);
        MirLayouts l;
        mir_layouts_init(&l, hl->cx->module);
        const int64_t stride = (int64_t)(c_view ? mir_c_layout(&l, aelem, NULL).size : mir_type_mem(&l, aelem).size);
        mir_layouts_free(&l);
        addr = mir_b_emit2(hl->b, MOP_PtrAdd, addr, mir_b_binop(hl->b, MOP_IMul, ok, mir_b_iconst(hl->b, stride)), mir_imm_none(), MIR_PTR);
        cur = aelem;
      } else if (hl_c_memory_elem(hl->cx, cur, &aelem)) {
        const MirValue cont = addr != MIR_NONE ? mir_b_load(hl->b, addr, cur) : mir_b_use_var(hl->b, hl->vars[p.root]);
        addr = hl_c_memory_at(hl, cont, hl_load_index(hl, pr.idx), aelem);
        cur = aelem;
        c_view = true;
      } else if (mir_ty_is_map(hl->cx->module, cur, NULL, NULL)) {
        const MirValue cont = mir_b_load(hl->b, addr, cur);
        addr = hl_map_slot(hl, cont, cur, pr.idx, &cur);
      } else if (mir_ty_is_list(hl->cx->module, cur, NULL) ||
                 (d->kind == MK_TYPE && hl->cx->module->type_defs.ptr[d->id].bytes)) {
        const MirValue cont = mir_b_load(hl->b, addr, cur);
        addr = hl_buf_slot(hl, cont, cur, hl_load_index(hl, pr.idx), &cur);
      } else {
        addr = hl_emit_indexed_slot(hl, addr, cur, pr.idx, &cur);
        c_view = mir_is_c_struct(hl->cx->module, cur);
      }
    }
  }
  if (out_ty != NULL) *out_ty = cur;
  return addr;
}

MirValue hl_load_place(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  MirTy cur = hl->local_tys[p.root];
  if (p.proj_len > 0 && hl_place_is_c_view(hl, pid)) {
    MirTy fty = MIR_VOID;
    const MirValue addr = hl_place_addr(hl, pid, &fty);
    if (out_ty != NULL) *out_ty = fty;
    return hl_c_load_val(hl, addr, fty);
  }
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
        } else if (hl->cx->module->type_defs.ptr[d->id].c_union) {
          const MirTy fty = hl_c_union_field_ty(hl->cx, cur, pr.idx);
          const MirValue slot = mir_b_slot(hl->b, cur);
          mir_b_store(hl->b, slot, val);
          cur = fty;
          val = hl_c_load_val(hl, slot, fty);
        } else {
          cur = hl->cx->module->type_defs.ptr[d->id].fields[pr.idx].ty;
          val = mir_b_type_get(hl->b, val, d->id, pr.idx, cur);
        }
      } else if (pr.kind == HP_INDEX) {
        uint32_t alen = 0;
        MirTy aelem = MIR_NONE;
        if (hl_array_info(hl->cx, cur, &alen, &aelem)) {
          const MirValue iv = hl_load_index(hl, pr.idx);
          const MirValue ok = mir_b_emit2(hl->b, MOP_BoundsChk, iv, mir_b_iconst(hl->b, (int64_t)alen), mir_imm_none(), MIR_INT);
          hl_emit_fault_site(hl, ok);
          if (d->kind == MK_ARRAY) {
            cur = aelem;
            val = mir_b_array_get(hl->b, val, ok, cur);
          } else {
            const MirValue slot = mir_b_slot(hl->b, cur);
            mir_b_store(hl->b, slot, val);
            MirLayouts l;
            mir_layouts_init(&l, hl->cx->module);
            const int64_t stride = (int64_t)mir_type_mem(&l, aelem).size;
            mir_layouts_free(&l);
            const MirValue ep = mir_b_emit2(hl->b, MOP_PtrAdd, slot, mir_b_binop(hl->b, MOP_IMul, ok, mir_b_iconst(hl->b, stride)), mir_imm_none(), MIR_PTR);
            cur = aelem;
            val = mir_b_load(hl->b, ep, cur);
          }
        } else if (hl_c_memory_elem(hl->cx, cur, &aelem)) {
          const MirValue slot = hl_c_memory_at(hl, val, hl_load_index(hl, pr.idx), aelem);
          cur = aelem;
          val = hl_c_load_val(hl, slot, cur);
        } else if (mir_ty_is_map(hl->cx->module, cur, NULL, NULL)) {
          val = mir_b_load(hl->b, hl_map_slot(hl, val, cur, pr.idx, &cur), cur);
        } else if (mir_ty_is_list(hl->cx->module, cur, NULL) ||
                   (d->kind == MK_TYPE && hl->cx->module->type_defs.ptr[d->id].bytes)) {
          val = mir_b_load(hl->b, hl_buf_slot(hl, val, cur, hl_load_index(hl, pr.idx), &cur), cur);
        } else {
          val = hl_emit_indexed_at(hl, val, MIR_NONE, cur, pr.idx, &cur);
        }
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

void hl_store_place(HirLowerCtx *hl, HirPlaceId pid, MirValue val) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  if (p.proj_len == 0 && hl->res_live != NULL && hl->res_live[p.root] != MIR_NONE) {
    mir_b_store(hl->b, hl->res_live[p.root], mir_b_bconst(hl->b, true));
  }
  hl_res_field_mask_update(hl, pid, true);
  if (p.proj_len == 0 && (hl->hfn->locals.ptr[p.root].flags & HIR_LF_ALIAS) != 0) {
    const MirTy lty = hl->local_tys[p.root];
    const MirTyData *ld = lty != MIR_NONE ? mir_ty_data(hl->cx->module, lty) : NULL;
    if (ld != NULL && ld->kind == MK_REF && mir_b_ty(hl->b, val) == ld->elem) {
      const MirValue ptr = hl->slots[p.root] != MIR_NONE ? mir_b_load(hl->b, hl->slots[p.root], lty)
                                                         : mir_b_use_var(hl->b, hl->vars[p.root]);
      if (mir_is_c_struct(hl->cx->module, ld->elem)) {
        hl_c_store_val(hl, mir_b_emit1(hl->b, MOP_Conv, ptr, mir_imm_none(), MIR_PTR), val, ld->elem);
        return;
      }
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
  if (p.proj_len > 0 && hl_place_is_c_view(hl, pid)) {
    MirTy ty = MIR_VOID;
    const MirValue addr = hl_place_addr(hl, pid, &ty);
    if (ty != MIR_VOID && addr != MIR_NONE) hl_c_store_val(hl, addr, val, ty);
    return;
  }
  if (p.proj_len == 0 && hl->slots[p.root] == MIR_NONE) {
    if (hl->local_tys[p.root] != MIR_VOID) {
      if (mir_b_ty(hl->b, val) != hl->local_tys[p.root]) val = hl_coerce_ref(hl, val, hl->local_tys[p.root], false);
      mir_b_def_var(hl->b, hl->vars[p.root], val);
    }
    return;
  }
  MirTy ty = MIR_VOID;
  const MirValue addr = hl_place_addr(hl, pid, &ty);
  if (ty == MIR_VOID || addr == MIR_NONE) return;
  const MirTyData *td = mir_ty_data(hl->cx->module, ty);
  if (p.proj_len > 0 && td != NULL && td->kind == MK_ARRAY) {
    MirLayouts l;
    mir_layouts_init(&l, hl->cx->module);
    const uint32_t bytes = mir_type_mem(&l, td->elem).size * td->id;
    mir_layouts_free(&l);
    const MirValue dst_arr = mir_b_load(hl->b, addr, ty);
    const MirValue mc[3] = {dst_arr, val, mir_b_iconst(hl->b, (int64_t)bytes)};
    (void)mir_b_emit(hl->b, MOP_MemCopy, mc, 3, mir_imm_none(), MIR_NONE);
    mir_b_forget(hl->b, val);
    return;
  }
  if (mir_needs_drop(hl->cx->module, ty)) mir_b_put(hl->b, addr, val);
  else mir_b_store(hl->b, addr, val);
}

bool hl_lower_body_into(Lower *cx, const LowerInstance *inst, const MirFunc *stub, uint32_t func_slot,
                        const LowerSubst *subst, const HirFunc *hfn, MirTy recv_mty, bool is_closure) {
  MirBuilder b;
  mir_b_init(&b, cx->module, stub->name, stub->params, stub->nparams, stub->ret);
  b.func.display = stub->display;
  b.func.loc = stub->loc;
  b.func.ret_borrowed = stub->ret_borrowed;
  b.func.ret_view = stub->ret_view;
  b.func.keeps_scoped = stub->keeps_scoped;
  b.func.loc.file = lower_file(cx, hfn->module);
  if (is_closure) {
    b.func.captures = stub->captures;
    b.func.ncaptures = stub->ncaptures;
    b.func.capture_closers = stub->capture_closers;
    b.func.ncapture_closers = stub->ncapture_closers;
    b.func.scoped = stub->scoped;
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
    const uint32_t ns = hl_term_succ_count(t);
    for (uint32_t s = 0; s < ns; s++) {
      const HirBlock sb = hl_term_succ_at(t, s);
      if (sb < nblocks && mblocks[sb] != MIR_NONE) pred_rem[sb]++;
    }
  }

  const MsFacts *facts = &cx->program->modules.ptr[hfn->module].facts;
  uint8_t *needs_slot = ms_alloc_zeroed(nlocals + 1);
  const bool fn_has_call =
      hl_compute_needs_slot(cx, inst, stub, facts, subst, hfn, recv_mty, is_closure, needs_slot);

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
  for (size_t i = 0; i < nlocals; i++) {
    local_tys[i] = hl_local_mty(cx, subst, &hfn->locals.ptr[i], recv_mty);
    if (local_tys[i] == MIR_NONE && i < np && i + poff < stub->nparams) local_tys[i] = stub->params[i + poff].ty;
  }
  uint8_t *borrowed_local = ms_alloc_zeroed(nlocals + 1);
  hl_resolve_iter_locals(cx, inst, stub, facts, subst, hfn, recv_mty, local_tys, needs_slot, borrowed_local);
  MirValue opt_params_buf[32], def_drop_buf[32];
  MirValue *opt_params = is_closure && np > 0 ? (np <= 32 ? opt_params_buf : ms_alloc(np * sizeof *opt_params)) : NULL;
  MirValue *def_drop_flags = is_closure && np > 0 ? (np <= 32 ? def_drop_buf : ms_alloc(np * sizeof *def_drop_flags)) : NULL;
  for (uint32_t i = 0; is_closure && i < np; i++) { opt_params[i] = MIR_NONE; def_drop_flags[i] = MIR_NONE; }
  for (size_t i = 0; i < nlocals; i++) {
    slots[i] = MIR_NONE;
    vars[i] = MIR_NONE;
    if (local_tys[i] == MIR_VOID) continue;
    if (i < np && hl_param_by_addr(cx, inst, stub, subst, hfn, recv_mty, (uint32_t)i)) {
      slots[i] = pvals[i + poff];
    } else {
      MirValue pv = i < np ? pvals[i + poff] : MIR_NONE;
      const bool lifted_opt = is_closure && pv != MIR_NONE && mir_b_ty(&b, pv) != local_tys[i] &&
                              mir_ty_data(cx->module, mir_b_ty(&b, pv))->is_opt &&
                              mir_ty_data(cx->module, mir_b_ty(&b, pv))->elem == local_tys[i];
      const bool def_opt = lifted_opt && (hfn->locals.ptr[i].flags & HIR_LF_DEFAULTED) != 0;
      if (def_opt) {
        opt_params[i] = pv;
        if (stub->params[i + poff].mode != MM_MOVE && mir_needs_drop(cx->module, local_tys[i])) {
          def_drop_flags[i] = mir_b_slot(&b, MIR_BOOL);
          mir_b_store(&b, def_drop_flags[i], mir_b_bconst(&b, false));
        }
      } else if (lifted_opt) {
        const LowerPick pk = lower_pick_begin(&b, mir_b_opt_is_some(&b, pv), local_tys[i], stub->params[i + poff].mode);
        lower_pick_else(&b, &pk, stub->params[i + poff].mode == MM_MOVE ? mir_b_opt_unbox(&b, pv, local_tys[i])
                                                                        : mir_b_opt_get(&b, pv, local_tys[i]));
        pv = lower_pick_end(&b, &pk, mir_b_opt_none(&b, local_tys[i]));
      }
      if (needs_slot[i]) {
        slots[i] = mir_b_slot(&b, local_tys[i]);
        if (i < np && !def_opt) {
          if (!is_drop && stub->params[i + poff].mode == MM_MOVE && mir_needs_drop(cx->module, local_tys[i])) mir_b_put(&b, slots[i], pv);
          else { mir_b_store(&b, slots[i], pv); if (is_drop && i == 0) mir_b_forget(&b, pv); }
        } else if ((hfn->locals.ptr[i].flags & HIR_LF_FLAG) != 0) mir_b_store(&b, slots[i], mir_b_bconst(&b, false));
      } else {
        vars[i] = mir_b_declare_var(&b, local_tys[i], mir_needs_drop(cx->module, local_tys[i]) ? MM_MOVE : MM_BORROW);
        if (i < np && !def_opt) mir_b_def_var(&b, vars[i], pv);
        else if ((hfn->locals.ptr[i].flags & HIR_LF_FLAG) != 0) mir_b_def_var(&b, vars[i], mir_b_bconst(&b, false));
      }
    }
    if (i < np && hfn->locals.ptr[i].name != 0) {
      const MsSpan nm = ms_names_span(cx->program->names, hfn->locals.ptr[i].name);
      if (nm.len > 0) {
        mir_named_value_list_push(&mir_b_func(&b)->names, (MirNamedValue){pvals[i + poff], mir_name(cx->module, nm), true, 0});
      }
    }
  }
  uint8_t *c_view_local = ms_alloc_zeroed(nlocals + 1);
  for (uint32_t i = 0; i < np; i++) {
    if (stub->params[i + poff].mode != MM_MOVE && (hfn->locals.ptr[i].flags & HIR_LF_VAR) == 0) {
      borrowed_local[i] = 1;
    }
  }
  if (is_closure) {
    for (uint32_t k = 0; k < hfn->captures.len; k++) {
      const HirLocal il = hfn->captures.ptr[k].inner_local;
      if (il >= nlocals || local_tys[il] == MIR_VOID) continue;
      borrowed_local[il] = 1;
      if (k < stub->ncaptures && stub->captures[k] == MIR_PTR && local_tys[il] != MIR_PTR) {
        slots[il] = mir_b_closure_cap(&b, pvals[0], k, MIR_PTR);
        vars[il] = MIR_NONE;
      } else if (slots[il] != MIR_NONE) {
        slots[il] = mir_b_emit1(&b, MOP_ClosureCapAddr, pvals[0], mir_imm_idx(k), MIR_PTR);
      } else if (vars[il] != MIR_NONE) {
        mir_b_def_var(&b, vars[il], mir_b_closure_cap(&b, pvals[0], k, local_tys[il]));
      }
    }
  }
  if (pvals != stack_params) ms_free(pvals);
  ms_free(needs_slot);

  uint32_t *res_closer = ms_alloc((nlocals + 1) * sizeof *res_closer);
  MirValue *res_live = ms_alloc((nlocals + 1) * sizeof *res_live);
  MirValue *res_field_mask = ms_alloc((nlocals + 1) * sizeof *res_field_mask);
  bool has_res_unwind = false;
  bool has_drop_unwind = false;
  for (uint32_t i = 0; i < nlocals; i++) {
    res_closer[i] = MIR_NONE;
    res_live[i] = MIR_NONE;
    res_field_mask[i] = MIR_NONE;
    if ((hfn->locals.ptr[i].flags & HIR_LF_ALIAS) != 0 && (hfn->locals.ptr[i].flags & HIR_LF_BY_REF) == 0) {
      borrowed_local[i] = 1;
    }
    if (slots[i] == MIR_NONE || borrowed_local[i] != 0 || (hfn->locals.ptr[i].flags & HIR_LF_ALIAS) != 0) continue;
    if (i < np && stub->params[i + poff].mode != MM_MOVE) continue;
    if (is_drop && i == 0 && !stub->closer) continue;
    const MsTy raw = (stub->closer && i == 0 && inst != NULL && inst->target.receiver != MS_TY_NONE)
                         ? inst->target.receiver
                         : hfn->locals.ptr[i].ty;
    const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count) : MS_TY_NONE;
    if (ct != MS_TY_NONE && ms_check_holds_resource(cx->program, ct)) {
      bool self_field_moved = false;
      if (stub->closer && i == 0) {
        for (size_t bi = 0; bi < hfn->blocks.len && !self_field_moved; bi++) {
          const HirBlockData *bb = &hfn->blocks.ptr[bi];
          if (bb->term.kind == HT_CALL) {
            for (uint32_t ai = 0; ai < bb->term.nargs; ai++) {
              const HirPlaceId pid = bb->term.args[ai].place;
              if (pid < hfn->places.len && hfn->places.ptr[pid].root == 0 && hfn->places.ptr[pid].proj_len > 0) {
                self_field_moved = true;
                break;
              }
            }
          }
        }
      }
      const uint32_t cl = (stub->closer && i == 0)
                              ? (self_field_moved ? MIR_NONE : lower_resource_parts_closer(cx, ct, local_tys[i]))
                              : lower_resource_closer(cx, ct, local_tys[i]);
      if (cl != MIR_NONE) {
        res_closer[i] = cl;
        res_live[i] = mir_b_slot(&b, MIR_BOOL);
        mir_b_store(&b, res_live[i], mir_b_bconst(&b, i < np));
        has_res_unwind = true;
        continue;
      }
    }
    if (stub->closer && i == 0) continue;
    if (fn_has_call && mir_needs_drop(cx->module, local_tys[i])) {
      res_live[i] = mir_b_slot(&b, MIR_BOOL);
      mir_b_store(&b, res_live[i], mir_b_bconst(&b, i < np));
      has_drop_unwind = true;
    }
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
                    .borrowed_local = borrowed_local, .c_view_local = c_view_local, .res_closer = res_closer, .res_live = res_live,
                    .res_field_mask = res_field_mask,
                    .has_res_unwind = has_res_unwind, .has_drop_unwind = has_drop_unwind, .mblocks = mblocks,
                    .receiver_ty = inst != NULL ? inst->target.receiver : MS_TY_NONE, .receiver_mty = recv_mty,
                    .close_err_slot = close_err_slot, .ret_alt_id = ret_alt_id, .err_ty = err_ty,
                    .opt_err_ty = opt_err_ty, .stub = stub, .poff = poff, .is_drop = is_drop, .unwind_bb = MIR_NONE};
  if (has_res_unwind) hl_res_field_mask_init(&hl);
  uint8_t *mir_reachable = ms_alloc_zeroed(nblocks);
  mblocks[rpo[0]] = b.cur; mir_reachable[0] = 1;
  bool ok = true;
  for (uint32_t ri = 0; ri < nrpo && ok; ri++) {
    const HirBlock bi = rpo[ri];
    mir_b_switch_to(&b, mblocks[bi]);
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    if (!mir_reachable[bi]) {
      /* All HIR predecessors diverged (e.g. panic/return); skip dead code so SSA reads don't fail. */
      mir_b_unreachable(&b);
      const uint32_t ns = hl_term_succ_count(&bb->term);
      for (uint32_t s = 0; s < ns; s++) {
        const HirBlock sb = hl_term_succ_at(&bb->term, s);
        if (sb < nblocks && mblocks[sb] != MIR_NONE && pred_rem[sb] > 0 && --pred_rem[sb] == 0) {
          mir_b_seal_block(&b, mblocks[sb]);
        }
      }
      continue;
    }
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
        bool self_closer = false;
        if (s.dst < hfn->places.len) {
          const HirLocal root = hfn->places.ptr[s.dst].root;
          if (local_tys[root] == MIR_PTR || borrowed_local[root] != 0) break;
          if (hfn->places.ptr[s.dst].proj_len == 0) {
            if (is_drop && root == 0) {
              if (!stub->closer) break;
              self_closer = true;
            }
            if (root < np && stub->params[root + poff].mode != MM_MOVE &&
                (hfn->locals.ptr[root].flags & HIR_LF_VAR) == 0) break;
            if (res_live[root] != MIR_NONE) mir_b_store(&b, res_live[root], mir_b_bconst(&b, false));
          }
          hl_res_field_mask_update(&hl, s.dst, false);
        }
        const MsTy raw = s.dst < hfn->places.len ? hfn->places.ptr[s.dst].ty : MS_TY_NONE;
        const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count) : MS_TY_NONE;
        MirTy dty_pre = hl_place_mty(cx, subst, hfn, s.dst, recv_mty);
        if (dty_pre == MIR_VOID && s.dst < hfn->places.len && hfn->places.ptr[s.dst].proj_len == 0) {
          dty_pre = local_tys[hfn->places.ptr[s.dst].root];
        }
        if (dty_pre == MIR_NONE || mir_ty_data(cx->module, dty_pre)->kind == MK_REF) break;
        if (ct != MS_TY_NONE && ms_check_holds_resource(cx->program, ct)) {
          const uint32_t closer = self_closer ? lower_resource_parts_closer(cx, ct, dty_pre)
                                              : lower_resource_closer(cx, ct, dty_pre);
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
            (dty == MIR_VOID || local_tys[hfn->places.ptr[s.dst].root] == MIR_PTR)) {
          dty = local_tys[hfn->places.ptr[s.dst].root];
        }
        if (s.rvalue.kind == HRV_REF) {
          const MsRef *ref = ms_facts_ref(hl.facts, s.rvalue.ref_id);
          if (ref != NULL && ref->kind == MS_REF_CASE && dty == MIR_PTR) {
            hl_store_place(&hl, s.dst, mir_b_ptr_null(&b));
            break;
          }
          if (dty == MIR_VOID) break;
        }
        HirRvalue rv = s.rvalue;
        bool borrow_prop = false;
        if (rv.kind == HRV_USE && !rv.flag && rv.a.place < hfn->places.len && s.dst < hfn->places.len &&
            hfn->places.ptr[s.dst].proj_len == 0 &&
            (hfn->locals.ptr[hfn->places.ptr[s.dst].root].flags & HIR_LF_VAR) == 0 &&
            !(def_drop_flags != NULL && hfn->places.ptr[s.dst].root < np && def_drop_flags[hfn->places.ptr[s.dst].root] != MIR_NONE)) {
          const HirPlace sp = hfn->places.ptr[rv.a.place];
          const HirLocal droot = hfn->places.ptr[s.dst].root;
          if (hl_can_borrow_prop(&hl, bi, si, droot, sp, dty, rv.a.mode)) {
            rv.flag = true;
            borrow_prop = true;
          }
        }
        if (rv.kind == HRV_MAKE_MAP && rv.flag) {
          hl_emit_map_insert(&hl, s.dst, &rv, dty);
          continue;
        }
        const MirValue val = hl_emit_rvalue(&hl, &rv, dty, s.ast);
        if (val == MIR_NONE) { ok = false; break; }
        const MirInstList *cur_il = &b.func.blocks.ptr[b.cur].insts;
        const MirOp last_op = cur_il->len > 0 && cur_il->ptr[cur_il->len - 1].res == val ? cur_il->ptr[cur_il->len - 1].op : MOP_Const;
        const bool is_const_view = rv.kind == HRV_REF && last_op == MOP_ConstView;
        const bool is_fresh_box = last_op == MOP_Clone || last_op == MOP_IfaceNew || last_op == MOP_IfaceBorrow || last_op == MOP_IfaceOwn;
        hl_store_place(&hl, s.dst, val);
        if (rv.kind == HRV_ADDR_OF && rv.a.place < hfn->places.len && s.dst < hfn->places.len &&
            hfn->places.ptr[s.dst].proj_len == 0 && hl_place_is_c_view(&hl, rv.a.place)) {
          c_view_local[hfn->places.ptr[s.dst].root] = 1;
        }
        if (def_drop_flags != NULL && s.dst < hfn->places.len && hfn->places.ptr[s.dst].proj_len == 0 &&
            hfn->places.ptr[s.dst].root < np && def_drop_flags[hfn->places.ptr[s.dst].root] != MIR_NONE && !is_const_view) {
          mir_b_store(&b, def_drop_flags[hfn->places.ptr[s.dst].root], mir_b_bconst(&b, true));
        }
        if (is_const_view && s.dst < hfn->places.len && hfn->places.ptr[s.dst].proj_len == 0) {
          borrowed_local[hfn->places.ptr[s.dst].root] = 1;
        } else if (borrow_prop && !is_fresh_box) {
          const HirLocal droot = hfn->places.ptr[s.dst].root;
          borrowed_local[droot] = 1;
          if (res_live[droot] != MIR_NONE) mir_b_store(&b, res_live[droot], mir_b_bconst(&b, false));
        } else if (rv.kind == HRV_USE && rv.a.place < hfn->places.len && s.dst < hfn->places.len &&
                   hfn->places.ptr[s.dst].proj_len == 0) {
          const HirPlace sp = hfn->places.ptr[rv.a.place];
          if ((sp.proj_len == 0 && borrowed_local[sp.root] != 0) ||
              (sp.proj_len > 0 && sp.root < np && stub->params[sp.root + poff].mode != MM_MOVE)) {
            const MsTy raw = hfn->places.ptr[s.dst].ty;
            const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count) : MS_TY_NONE;
            if (ct != MS_TY_NONE && ms_check_holds_resource(cx->program, ct)) borrowed_local[hfn->places.ptr[s.dst].root] = 1;
          }
        }
        break;
      }
      case HS_CLOSE:
        ok = false;
        break;
      }
    }
    if (!ok) break;
    const HirTerm t = bb->term;
    mir_b_set_loc(&b, (MirLoc){.file = b.func.loc.file, .line = t.pos.line, .col = t.pos.column});
    switch ((HirTermKind)t.kind) {
    case HT_GOTO:
      mir_b_jmp(&b, mblocks[t.target]);
      mir_reachable[t.target] = 1;
      break;
    case HT_BRANCH:
      if (t.expr != NULL) { hl_emit_default_branch(&hl, &t, opt_params, mir_reachable); break; }
      if (hl_place_mty(cx, subst, hfn, t.value.place, recv_mty) == MIR_VOID) {
        mir_b_unreachable(&b);
        break;
      }
      mir_b_cond(&b, hl_load_operand(&hl, t.value, false, NULL), mblocks[t.target], mblocks[t.alt]);
      mir_reachable[t.target] = 1;
      mir_reachable[t.alt] = 1;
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
        else {
          MirTy aty = MIR_VOID;
          MirValue addr = hl_place_addr(&hl, src_pid, &aty);
          const MirTyData *ad = aty != MIR_NONE ? mir_ty_data(cx->module, aty) : NULL;
          const MsPlaceResult pr = lower_target_place(cx, &inst->target);
          if (pr == MS_PLACE_NULLABLE && ad != NULL && ad->is_opt) {
            const MirValue some_p = mir_b_emit1(&b, MOP_PtrAlt, addr, mir_imm_altfield(mir_b_opt_alt(&b, aty), MIR_OPT_SOME, 0), MIR_PTR);
            addr = mir_b_select(&b, mir_b_opt_is_some(&b, mir_b_load(&b, addr, aty)), some_p, mir_b_ptr_null(&b));
          }
          mir_b_ret(&b, addr);
        }
        break;
      }
      if (stub->ret == MIR_VOID) {
        hl_emit_default_drops(&hl, def_drop_flags);
        mir_b_ret(&b, MIR_NONE);
      } else if (t.value.place == HIR_NO_PLACE) {
        const MirTyData *dd = mir_ty_data(cx->module, stub->ret);
        if (dd != NULL && dd->kind == MK_ALT && !dd->is_opt && cx->module->alts.ptr[dd->id].ncases >= 1) {
          const MirCaseDef *okc = &cx->module->alts.ptr[dd->id].cases[0];
          const bool ok_void = okc->nfields == 1 && okc->fields[0].ty == MIR_VOID;
          if (okc->nfields == 0 || ok_void) {
            const MirValue u = ok_void ? mir_b_unit(&b) : MIR_NONE;
            const MirValue res = hl_emit_return_with_close_err(
                &hl, mir_b_emit(&b, MOP_AltNew, ok_void ? &u : NULL, ok_void ? 1 : 0, mir_imm_case(dd->id, 0), stub->ret), stub->ret);
            hl_emit_default_drops(&hl, def_drop_flags);
            mir_b_ret(&b, res);
          } else mir_b_unreachable(&b);
        } else if (dd != NULL && dd->is_opt) {
          hl_emit_default_drops(&hl, def_drop_flags);
          mir_b_ret(&b, mir_b_opt_none(&b, stub->ret));
        } else mir_b_unreachable(&b);
      } else {
        const bool val_borrowed = t.value.place < hfn->places.len &&
                                  (hfn->places.ptr[t.value.place].proj_len > 0 ||
                                   borrowed_local[hfn->places.ptr[t.value.place].root] != 0);
        const bool ret_owned = !stub->ret_borrowed && !(stub->ret_view && val_borrowed);
        const MirValue raw_rv = hl_load_operand(&hl, t.value, ret_owned, NULL);
        MirValue rv = hl_coerce_ref(&hl, hl_apply_conv(&hl, t.value.ast, raw_rv, ret_owned), stub->ret, ret_owned);
        const MirTy rty = mir_b_ty(&b, rv);
        if (stub->ret_view && val_borrowed && rv == raw_rv && rty == stub->ret &&
            mir_ty_data(cx->module, rty)->kind == MK_IFACE) {
          rv = mir_b_emit1(&b, MOP_IfaceOwn, rv, mir_imm_none(), rty);
        }
        if (rty != stub->ret) {
          const MirTyData *sd = mir_ty_data(cx->module, rty);
          const MirTyData *dd = mir_ty_data(cx->module, stub->ret);
          if (sd != NULL && dd != NULL && sd->is_opt && dd->is_opt) {
            rv = mir_b_opt_none(&b, stub->ret);
          } else {
            uint32_t ralt = 0;
            if (lower_result_def(cx->module, stub->ret, &ralt) &&
                cx->module->alts.ptr[ralt].cases[0].nfields == 1 &&
                cx->module->alts.ptr[ralt].cases[0].fields[0].ty == rty) {
              rv = mir_b_emit(&b, MOP_AltNew, &rv, 1, mir_imm_case(ralt, 0), stub->ret);
            } else {
              const MirValue conv = hl_convert_result_alt(&hl, rv, stub->ret);
              if (conv != MIR_NONE) rv = conv;
              else ok = false;
            }
          }
        }
        if (ok) {
          const MirValue out = hl_emit_return_with_close_err(&hl, rv, stub->ret);
          if (!stub->ret_borrowed) hl_emit_default_drops(&hl, def_drop_flags);
          mir_b_ret(&b, out);
        }
      }
      break;
    case HT_CALL: {
      bool diverged = false;
      hl.cur_call = &t;
      const bool call_ok = hl_emit_call(&hl, &t, &diverged);
      hl.cur_call = NULL;
      if (!call_ok) { ok = false; break; }
      if (!diverged) {
        mir_b_jmp(&b, mblocks[t.target]);
        mir_reachable[t.target] = 1;
      }
      break;
    }
    case HT_SWITCH:
      if (!hl_emit_switch(&hl, &t)) { ok = false; break; }
      for (uint32_t s = 0; s < hl_term_succ_count(&t); s++) {
        const HirBlock sb = hl_term_succ_at(&t, s);
        if (sb < nblocks) mir_reachable[sb] = 1;
      }
      break;
    case HT_UNREACHABLE:
      mir_b_unreachable(&b);
      break;
    default:
      ok = false;
      break;
    }
    const uint32_t ns = hl_term_succ_count(&t);
    for (uint32_t s = 0; s < ns; s++) {
      const HirBlock sb = hl_term_succ_at(&t, s);
      if (sb < nblocks && mblocks[sb] != MIR_NONE && pred_rem[sb] > 0) {
        if (--pred_rem[sb] == 0) mir_b_seal_block(&b, mblocks[sb]);
      }
    }
  }
  for (uint32_t ri = 1; ri < nrpo; ri++) mir_b_seal_block(&b, mblocks[rpo[ri]]);
  if (ok && hl.unwind_bb != MIR_NONE) {
    mir_b_seal_block(&b, hl.unwind_bb);
    mir_b_switch_to(&b, hl.unwind_bb);
    hl_emit_unwind_body(&hl);
  }

  if (opt_params != NULL && opt_params != opt_params_buf) ms_free(opt_params);
  if (def_drop_flags != NULL && def_drop_flags != def_drop_buf) ms_free(def_drop_flags);
  ms_free(mir_reachable);
  ms_free(res_field_mask);
  ms_free(res_live);
  ms_free(res_closer);
  ms_free(borrowed_local);
  ms_free(c_view_local);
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

bool lower_hir_try_body(Lower *cx, uint32_t index, const MirFunc *stub, const LowerSubst *subst) {
  if (!cx->hir_lower) return false;
  const LowerInstance instance = cx->instances.ptr[index];
  HirProgram *hir = ms_hir_attach(cx->program);
  const HirFunc *hfn = ms_hir_find_func(hir, instance.target.module, instance.target.node);
  const MirTy recv_mty = instance.target.receiver != MS_TY_NONE ? lower_type(cx, subst, instance.target.receiver) : MIR_VOID;
  if (instance.target.receiver != MS_TY_NONE && recv_mty == MIR_NONE) {
    hl_trace_fallback(cx, stub, "recv_mty"); cx->hir_fallback++; return false;
  }
  const char *why = hir_func_ineligible(cx, &instance, stub, subst, hfn, recv_mty);
  if (why != NULL) { hl_trace_fallback(cx, stub, why); cx->hir_fallback++; return false; }
  if (!hl_lower_body_into(cx, &instance, stub, instance.func, subst, hfn, recv_mty, false)) {
    hl_trace_fallback(cx, stub, "body_failed"); cx->hir_fallback++; return false;
  }
  cx->instances.ptr[index].lowered = true;
  cx->hir_lowered++;
  return true;
}

uint32_t lower_hir_try_test(Lower *cx, uint32_t module_index, const MsDecl *decl, MirTy test_fn) {
  if (!cx->hir_lower) return MIR_NONE;
  HirProgram *hir = ms_hir_attach(cx->program);
  const HirFunc *hfn = ms_hir_find_func(hir, module_index, decl->id);
  const LowerSubst empty = {0};
  const uint32_t slot = lower_closure_func(cx, test_fn, NULL, 0);
  const MirFunc stub = cx->module->funcs.ptr[slot];
  const char *why = hir_func_ineligible(cx, NULL, &stub, &empty, hfn, MIR_VOID);
  if (why != NULL) { hl_trace_fallback(cx, &stub, why); cx->hir_fallback++; return MIR_NONE; }
  if (!hl_lower_body_into(cx, NULL, &stub, slot, &empty, hfn, MIR_VOID, true)) {
    hl_trace_fallback(cx, &stub, "body_failed"); cx->hir_fallback++; return MIR_NONE;
  }
  cx->module->funcs.ptr[slot].runs_once = !decl->u.test.bench;
  cx->module->funcs.ptr[slot].display = lower_fmt_name(cx, decl->u.test.bench ? "bench %.*s" : "test %.*s",
                                                       (int)decl->u.test.name.len, (const char *)decl->u.test.name.ptr);
  cx->hir_lowered++;
  return slot;
}
