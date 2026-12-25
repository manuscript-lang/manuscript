/* compiler/lower/hir_lower.c: direct polymorphic HIR -> monomorphized SSA MIR driver (no MOP_Scope / mir_elab). */
#include "base/alloc.h"
#include "compiler/lower/hir_lower_internal.h"

bool hl_place_is_c_view(const HirLowerCtx *hl, HirPlaceId pid) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  if (hl->c_view_local != NULL && hl->c_view_local[p.root] != 0) return true;
  MirTy rty = hl->local_tys[p.root];
  const MirTyData *rd = rty != MIR_NONE ? mir_ty_data(hl->cx->module, rty) : NULL;
  if (rd != NULL && rd->kind == MK_REF) {
    if (mir_is_c_struct(hl->cx->module, rd->elem)) return true;
    rty = rd->elem;
  }
  if (p.proj_len == 0) return false;
  if (hl_c_memory_elem(hl->cx, rty, NULL)) return true;
  MirTy cur = rty == MIR_PTR ? hl_local_mty(hl->cx, hl->subst, &hl->hfn->locals.ptr[p.root], hl->receiver_mty) : rty;
  uint32_t cur_case = UINT32_MAX;
  for (uint32_t k = 0; k < p.proj_len && cur != MIR_NONE; k++) {
    const HirProj pr = hl->hfn->projs.ptr[p.proj_at + k];
    const MirTyData *d = mir_ty_data(hl->cx->module, cur);
    if (d->kind == MK_REF && cur_case == UINT32_MAX) {
      cur = d->elem;
      if (mir_is_c_struct(hl->cx->module, cur)) return true;
      d = mir_ty_data(hl->cx->module, cur);
    }
    if (d->is_opt && cur_case == UINT32_MAX && pr.kind != HP_CASE) { cur = d->elem; d = mir_ty_data(hl->cx->module, cur); }
    if (pr.kind == HP_CASE) cur_case = pr.idx;
    else if (pr.kind == HP_FIELD || pr.kind == HP_SET_FIELD) {
      const uint32_t fi = pr.kind == HP_SET_FIELD ? hl_member_field_index(hl->cx, cur, pr.idx) : pr.idx;
      if (cur_case != UINT32_MAX) {
        cur = d->is_opt ? d->elem : hl->cx->module->alts.ptr[d->id].cases[cur_case].fields[fi].ty;
        cur_case = UINT32_MAX;
      } else if (d->kind == MK_TYPE) {
        const MirTypeDef *td = &hl->cx->module->type_defs.ptr[d->id];
        if (td->c_union || td->c_packed) return true;
        cur = fi < td->nfields ? td->fields[fi].ty : MIR_NONE;
      } else {
        cur = MIR_NONE;
      }
    } else if (pr.kind == HP_INDEX || pr.kind == HP_CONST_INDEX) {
      MirTy elem = MIR_NONE;
      if (hl_c_memory_elem(hl->cx, cur, &elem)) return true;
      if (hl_array_info(hl->cx, cur, NULL, &elem) || mir_ty_is_list(hl->cx->module, cur, &elem) ||
          mir_ty_is_map(hl->cx->module, cur, NULL, &elem)) cur = elem;
      else cur = MIR_NONE;
    }
  }
  return false;
}

MirValue hl_checked_elem_ptr(HirLowerCtx *hl, MirValue base, MirValue idx, MirValue len, int64_t stride) {
  const MirValue ok = mir_b_emit2(hl->b, MOP_BoundsChk, idx, len, mir_imm_none(), MIR_INT);
  hl_emit_fault_site(hl, ok);
  return hl_strided_ptr(hl->b, base, ok, stride);
}

/* Computes the element address for an HP_INDEX projection on `cur` (using `cont_val` if non-NONE, else loading `addr`). */
static MirValue hl_index_addr(HirLowerCtx *hl, MirValue addr, MirValue cont_val, MirTy cur, HirLocal idx_loc,
                              bool *c_view, MirTy *elem_out) {
  const MirTyData *d = mir_ty_data(hl->cx->module, cur);
  uint32_t alen = 0;
  MirTy aelem = MIR_NONE;
  if (hl_array_info(hl->cx, cur, &alen, &aelem)) {
    MirValue base = addr;
    if (cont_val != MIR_NONE) base = mir_b_slot_with(hl->b, cur, cont_val, false);
    else if (d->kind == MK_ARRAY && !*c_view) base = mir_b_load(hl->b, addr, cur);
    const int64_t stride = (int64_t)(*c_view ? lower_c_mem(hl->cx->module, aelem).size : lower_type_mem(hl->cx->module, aelem).size);
    *elem_out = aelem;
    return hl_checked_elem_ptr(hl, base, hl_load_index(hl, idx_loc), mir_b_iconst(hl->b, (int64_t)alen), stride);
  }
  if (hl_c_memory_elem(hl->cx, cur, &aelem)) {
    const MirValue cont = cont_val != MIR_NONE ? cont_val : mir_b_load(hl->b, addr, cur);
    *elem_out = aelem;
    *c_view = true;
    return hl_c_memory_at(hl, cont, hl_load_index(hl, idx_loc), aelem);
  }
  if (mir_ty_is_map(hl->cx->module, cur, NULL, NULL)) {
    const MirValue cont = cont_val != MIR_NONE ? cont_val : mir_b_load(hl->b, addr, cur);
    return hl_map_slot(hl, cont, cur, idx_loc, elem_out);
  }
  if (mir_ty_is_list(hl->cx->module, cur, NULL) ||
      (d->kind == MK_TYPE && hl->cx->module->type_defs.ptr[d->id].bytes)) {
    const MirValue cont = cont_val != MIR_NONE ? cont_val : mir_b_load(hl->b, addr, cur);
    return hl_buf_slot(hl, cont, cur, hl_load_index(hl, idx_loc), elem_out);
  }
  const MirValue slot = hl_emit_indexed_slot(hl, addr, cur, idx_loc, elem_out);
  *c_view = mir_is_c_struct(hl->cx->module, *elem_out);
  return slot;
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
    if (cd != NULL && cd->kind == MK_REF) { cur = cd->elem; cd = mir_ty_data(hl->cx->module, cur); }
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
      if (addr == MIR_NONE) addr = mir_b_slot_with(hl->b, cur, mir_b_use_var(hl->b, hl->vars[p.root]), false);
      if (!ptr_is_opt_elem) {
        addr = mir_b_emit1(hl->b, MOP_PtrField, addr, mir_imm_altfield(mir_b_opt_alt(hl->b, cur), MIR_OPT_SOME, 0), MIR_PTR);
      }
      ptr_is_opt_elem = false;
      cur = d->elem;
      d = mir_ty_data(hl->cx->module, cur);
    }
    if (pr.kind == HP_CASE) {
      cur_case = pr.idx;
    } else if (pr.kind == HP_FIELD || pr.kind == HP_SET_FIELD) {
      const uint32_t fi = pr.kind == HP_SET_FIELD ? hl_member_field_index(hl->cx, cur, pr.idx) : pr.idx;
      if (addr == MIR_NONE) addr = mir_b_slot_with(hl->b, cur, mir_b_use_var(hl->b, hl->vars[p.root]), false);
      if (cur_case != UINT32_MAX) {
        if (d->is_opt) {
          if (!ptr_is_opt_elem) {
            addr = mir_b_emit1(hl->b, MOP_PtrField, addr, mir_imm_altfield(mir_b_opt_alt(hl->b, cur), MIR_OPT_SOME, 0), MIR_PTR);
          }
          ptr_is_opt_elem = false;
          cur = d->elem;
        } else {
          addr = mir_b_emit1(hl->b, MOP_PtrField, addr, mir_imm_altfield(d->id, cur_case, fi), MIR_PTR);
          cur = hl->cx->module->alts.ptr[d->id].cases[cur_case].fields[fi].ty;
        }
        cur_case = UINT32_MAX;
      } else if (hl->cx->module->type_defs.ptr[d->id].c_union) {
        cur = hl_c_union_field_ty(hl->cx, cur, fi);
        c_view = true;
      } else {
        if (hl->cx->module->type_defs.ptr[d->id].c_packed) c_view = true;
        if (c_view && mir_is_c_struct(hl->cx->module, cur)) {
          const uint32_t off = hl_c_field_offset(hl->cx->module, cur, fi);
          if (off != 0) addr = mir_b_emit2(hl->b, MOP_PtrAdd, addr, mir_b_iconst(hl->b, (int64_t)off), mir_imm_none(), MIR_PTR);
        } else {
          addr = mir_b_ptr_field(hl->b, addr, d->id, fi);
        }
        cur = hl->cx->module->type_defs.ptr[d->id].fields[fi].ty;
      }
    } else if (pr.kind == HP_INDEX) {
      const MirValue cont_val = addr == MIR_NONE ? mir_b_use_var(hl->b, hl->vars[p.root]) : MIR_NONE;
      addr = hl_index_addr(hl, addr, cont_val, cur, pr.idx, &c_view, &cur);
    } else if (pr.kind == HP_CONST_INDEX) {
      const MirValue cont = addr != MIR_NONE ? mir_b_load(hl->b, addr, cur) : mir_b_use_var(hl->b, hl->vars[p.root]);
      addr = hl_buf_slot(hl, cont, cur, mir_b_iconst(hl->b, (int64_t)pr.idx), &cur);
    }
  }
  if (out_ty != NULL) *out_ty = cur;
  return addr;
}

MirValue hl_load_place(HirLowerCtx *hl, HirPlaceId pid, MirTy *out_ty) {
  const HirPlace p = hl->hfn->places.ptr[pid];
  MirTy cur = hl->local_tys[p.root];
  if (p.proj_len > 0 && (cur == MIR_PTR || hl_place_is_c_view(hl, pid))) {
    MirTy fty = MIR_VOID;
    const MirValue addr = hl_place_addr(hl, pid, &fty);
    if (out_ty != NULL) *out_ty = fty;
    return hl_place_is_c_view(hl, pid) ? hl_c_load_val(hl, addr, fty) : mir_b_load(hl->b, addr, fty);
  }
  if (hl->slots[p.root] == MIR_NONE) {
    if (cur == MIR_VOID) {
      if (out_ty != NULL) *out_ty = MIR_VOID;
      return mir_b_emit0(hl->b, MOP_Const, mir_imm_none(), MIR_VOID);
    }
    MirValue val = (hl->single_def_ok != NULL && hl->single_def_ok[p.root] != 0 &&
                    hl->single_def_val[p.root] != MIR_NONE)
                       ? hl->single_def_val[p.root]
                       : mir_b_use_var(hl->b, hl->vars[p.root]);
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
      } else if (pr.kind == HP_FIELD || pr.kind == HP_SET_FIELD) {
        const uint32_t fi = pr.kind == HP_SET_FIELD ? hl_member_field_index(hl->cx, cur, pr.idx) : pr.idx;
        if (cur_case != UINT32_MAX) {
          cur = d->is_opt ? d->elem : hl->cx->module->alts.ptr[d->id].cases[cur_case].fields[fi].ty;
          val = d->is_opt ? mir_b_opt_get(hl->b, val, cur) : mir_b_alt_get(hl->b, val, d->id, cur_case, fi, cur);
          cur_case = UINT32_MAX;
        } else if (hl->cx->module->type_defs.ptr[d->id].c_union) {
          const MirTy fty = hl_c_union_field_ty(hl->cx, cur, fi);
          val = hl_c_load_val(hl, mir_b_slot_with(hl->b, cur, val, false), fty);
          cur = fty;
        } else {
          cur = hl->cx->module->type_defs.ptr[d->id].fields[fi].ty;
          val = mir_b_type_get(hl->b, val, d->id, fi, cur);
        }
      } else if (pr.kind == HP_INDEX) {
        uint32_t alen = 0;
        MirTy aelem = MIR_NONE;
        if (d->kind == MK_ARRAY && hl_array_info(hl->cx, cur, &alen, &aelem)) {
          const MirValue ok = mir_b_emit2(hl->b, MOP_BoundsChk, hl_load_index(hl, pr.idx),
                                          mir_b_iconst(hl->b, (int64_t)alen), mir_imm_none(), MIR_INT);
          hl_emit_fault_site(hl, ok);
          cur = aelem;
          val = mir_b_array_get(hl->b, val, ok, cur);
        } else if (hl_array_info(hl->cx, cur, NULL, NULL) || hl_c_memory_elem(hl->cx, cur, NULL) ||
                   mir_ty_is_map(hl->cx->module, cur, NULL, NULL) || mir_ty_is_list(hl->cx->module, cur, NULL) ||
                   (d->kind == MK_TYPE && hl->cx->module->type_defs.ptr[d->id].bytes)) {
          bool is_c = false;
          const MirValue slot = hl_index_addr(hl, MIR_NONE, val, cur, pr.idx, &is_c, &cur);
          val = is_c ? hl_c_load_val(hl, slot, cur) : mir_b_load(hl->b, slot, cur);
        } else {
          val = hl_emit_indexed_at(hl, val, MIR_NONE, cur, pr.idx, &cur);
        }
      } else if (pr.kind == HP_CONST_INDEX) {
        const MirValue slot = hl_buf_slot(hl, val, cur, mir_b_iconst(hl->b, (int64_t)pr.idx), &cur);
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
      const MirValue ptr = hl_read_local(hl, p.root);
      if (mir_is_c_struct(hl->cx->module, ld->elem)) {
        hl_c_store_val(hl, mir_b_emit1(hl->b, MOP_Conv, ptr, mir_imm_none(), MIR_PTR), val, ld->elem);
        return;
      }
      const bool owns = mir_needs_drop(hl->cx->module, ld->elem);
      const MirValue old = owns ? mir_b_take(hl->b, ptr, ld->elem) : MIR_NONE;
      mir_b_store_or_put(hl->b, ptr, val, owns);
      if (owns) { mir_b_drop(hl->b, old); hl_emit_unwind_check(hl); }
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
      if (hl->single_def_ok != NULL && hl->single_def_ok[p.root] != 0) {
        if (hl->single_def_val[p.root] == MIR_NONE) hl->single_def_val[p.root] = val;
        else { hl->single_def_ok[p.root] = 0; hl->single_def_val[p.root] = MIR_NONE; }
      }
    }
    return;
  }
  MirTy ty = MIR_VOID;
  const MirValue addr = hl_place_addr(hl, pid, &ty);
  if (ty == MIR_VOID || addr == MIR_NONE) return;
  const bool owns = mir_needs_drop(hl->cx->module, ty) &&
                    (p.proj_len > 0 || hl->borrowed_local == NULL || hl->borrowed_local[p.root] == 0 ||
                     hl->borrowed_local[p.root] == 3 || hl->borrowed_local[p.root] == 4);
  mir_b_store_or_put(hl->b, addr, val, owns);
}

static void hl_seal_succs(MirBuilder *b, size_t nblocks, const HirTerm *t, const MirBlock *mblocks,
                          uint32_t *pred_rem) {
  const uint32_t ns = hir_term_succ_count(t);
  for (uint32_t s = 0; s < ns; s++) {
    const HirBlock sb = hir_term_succ_at(t, s);
    if (sb < nblocks && mblocks[sb] != MIR_NONE && pred_rem[sb] > 0 && --pred_rem[sb] == 0) {
      mir_b_seal_block(b, mblocks[sb]);
    }
  }
}

bool hl_lower_body_into(Lower *cx, const LowerInstance *inst, const MirFunc *stub, uint32_t func_slot,
                        const LowerSubst *subst, const HirFunc *hfn_in, MirTy recv_mty, bool is_closure) {
  const HirFunc hfn_snap = *hfn_in;
  const HirFunc *hfn = &hfn_snap;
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
    b.func.deny_clone = stub->deny_clone;
  }

  const size_t nblocks = hfn->blocks.len;
  const size_t nlocals = hfn->locals.len;
  MsArena scratch = ms_arena_new();
  HirBlock *rpo = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, HirBlock, nblocks + 1);
  const uint32_t nrpo = hir_compute_rpo(hfn, rpo);
  MirBlock *mblocks = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirBlock, nblocks + 1);
  uint32_t *pred_rem = MS_ARENA_NEW_ARRAY(&scratch, uint32_t, nblocks + 1);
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
  uint8_t *needs_slot = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, nlocals + 1);
  const bool fn_has_call =
      hl_compute_needs_slot(cx, inst, stub, facts, subst, hfn, recv_mty, is_closure, needs_slot);

  MirValue *slots = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirValue, nlocals + 1);
  MirVar *vars = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirVar, nlocals + 1);
  MirTy *local_tys = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirTy, nlocals + 1);
  MirValue *pvals = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirValue, stub->nparams + 1);
  mir_b_params(&b, pvals, stub->nparams);

  const bool is_drop_hook = !stub->closer && inst != NULL && inst->target.receiver != MS_TY_NONE &&
                            ms_check_drops(cx->program, inst->target.receiver) &&
                            ms_span_is_text(ms_names_span(cx->program->names, hfn->name), ms_hook_name(MS_HOOK_DROP)) &&
                            stub->nparams == 1 && stub->params[0].mode == MM_MOVE && stub->ret == MIR_VOID;
  const bool is_drop = stub->closer || is_drop_hook;
  if (is_drop && nlocals > 0) needs_slot[0] = 1;

  const uint32_t poff = is_closure ? 1u : 0u;
  const uint32_t np = hfn->nparams;
  for (size_t i = 0; i < nlocals; i++) {
    local_tys[i] = hl_local_mty(cx, subst, &hfn->locals.ptr[i], recv_mty);
    if (local_tys[i] == MIR_NONE && i < np && i + poff < stub->nparams) local_tys[i] = stub->params[i + poff].ty;
  }
  uint32_t view_ret_alt = 0;
  const bool ret_view_res =
      lower_result_def(cx->module, stub->ret, &view_ret_alt) && mir_owns(cx->module->alts.ptr[view_ret_alt].borrowed, 0);
  if (ret_view_res) {
    const MirAltDef *va = &cx->module->alts.ptr[view_ret_alt];
    for (size_t bi = 0; bi < nblocks; bi++) {
      const HirTerm ct = hfn->blocks.ptr[bi].term;
      if (ct.kind != HT_CALL || ct.dst >= hfn->places.len || hfn->places.ptr[ct.dst].proj_len != 0 ||
          ct.target >= nblocks) continue;
      const HirLocal d = hfn->places.ptr[ct.dst].root;
      if ((hfn->locals.ptr[d].flags & HIR_LF_TEMP) == 0 || local_tys[d] == stub->ret) continue;
      const MsCall *cc = ms_facts_call(facts, ct.ast);
      if (cc == NULL || cc->callee.kind != MS_REF_CASE) continue;
      uint32_t dalt = 0;
      if (!lower_result_def(cx->module, local_tys[d], &dalt)) continue;
      const MirAltDef *da = &cx->module->alts.ptr[dalt];
      if (da->cases[0].nfields != va->cases[0].nfields ||
          (da->cases[0].nfields == 1 && da->cases[0].fields[0].ty != va->cases[0].fields[0].ty) ||
          da->cases[1].nfields != va->cases[1].nfields ||
          (da->cases[1].nfields == 1 && da->cases[1].fields[0].ty != va->cases[1].fields[0].ty)) continue;
      const HirTerm rt = hfn->blocks.ptr[ct.target].term;
      if (rt.kind == HT_RETURN && rt.value.place == ct.dst) local_tys[d] = stub->ret;
    }
  }
  uint8_t *borrowed_local = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, nlocals + 1);
  hl_resolve_iter_locals(cx, &scratch, inst, stub, facts, subst, hfn, recv_mty, local_tys, needs_slot, borrowed_local);
  MirValue *opt_params = is_closure && np > 0 ? MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirValue, np) : NULL;
  MirValue *def_drop_flags = is_closure && np > 0 ? MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirValue, np) : NULL;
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
          def_drop_flags[i] = mir_b_slot_with(&b, MIR_BOOL, mir_b_bconst(&b, false), false);
        }
      } else if (lifted_opt) {
        const LowerPick pk = lower_pick_begin(&b, mir_b_opt_is_some(&b, pv), local_tys[i], stub->params[i + poff].mode);
        lower_pick_else(&b, &pk, stub->params[i + poff].mode == MM_MOVE ? mir_b_opt_unbox(&b, pv, local_tys[i])
                                                                        : mir_b_opt_get(&b, pv, local_tys[i]));
        pv = lower_pick_end(&b, &pk, mir_b_opt_none(&b, local_tys[i]));
      }
      if (needs_slot[i] || (def_opt && def_drop_flags != NULL && def_drop_flags[i] != MIR_NONE)) {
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
  uint8_t *c_view_local = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, nlocals + 1);
  for (uint32_t i = 0; i < np; i++) {
    if (stub->params[i + poff].mode != MM_MOVE && (hfn->locals.ptr[i].flags & HIR_LF_VAR) == 0) {
      borrowed_local[i] = 1;
    }
  }
  if (is_closure) {
    for (uint32_t k = 0; k < hfn->captures.len; k++) {
      const HirLocal il = hfn->captures.ptr[k].inner_local;
      if (il >= nlocals || local_tys[il] == MIR_VOID) continue;
      if (k < stub->ncaptures && stub->captures[k] == MIR_PTR && local_tys[il] != MIR_PTR) {
        slots[il] = mir_b_closure_cap(&b, pvals[0], k, MIR_PTR);
        vars[il] = MIR_NONE;
        borrowed_local[il] = (hfn->locals.ptr[il].flags & HIR_LF_VAR) != 0 ? 3 : 1;
      } else {
        borrowed_local[il] = (hfn->locals.ptr[il].flags & HIR_LF_VAR) != 0 ? 3 : 1;
        if (slots[il] != MIR_NONE) {
          slots[il] = mir_b_emit1(&b, MOP_PtrField, pvals[0], mir_imm_idx(k), MIR_PTR);
        } else if (vars[il] != MIR_NONE) {
          mir_b_def_var(&b, vars[il], mir_b_closure_cap(&b, pvals[0], k, local_tys[il]));
        }
      }
    }
  }

  uint32_t *res_closer = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, uint32_t, nlocals + 1);
  MirValue *res_live = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirValue, nlocals + 1);
  MirValue *res_field_mask = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirValue, nlocals + 1);
  HlUnwindPlan **res_field_plans = MS_ARENA_NEW_ARRAY(&scratch, HlUnwindPlan *, nlocals + 1);
  bool has_res_unwind = false;
  bool has_drop_unwind = false;
  for (uint32_t i = 0; def_drop_flags != NULL && i < np; i++) {
    if (def_drop_flags[i] != MIR_NONE) has_drop_unwind = true;
  }
  for (uint32_t i = 0; i < nlocals; i++) {
    res_closer[i] = MIR_NONE;
    res_live[i] = MIR_NONE;
    res_field_mask[i] = MIR_NONE;
    if ((hfn->locals.ptr[i].flags & (HIR_LF_ALIAS | HIR_LF_VAR)) == HIR_LF_ALIAS) {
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
      const uint32_t cl = (stub->closer && i == 0) ? lower_resource_parts_closer(cx, ct, local_tys[i])
                                                   : lower_resource_closer(cx, ct, local_tys[i]);
      if (cl != MIR_NONE) {
        res_closer[i] = cl;
        res_live[i] = mir_b_slot_with(&b, MIR_BOOL, mir_b_bconst(&b, i < np), false);
        has_res_unwind = true;
        continue;
      }
    }
    if (fn_has_call && mir_needs_drop(cx->module, local_tys[i])) {
      res_live[i] = mir_b_slot_with(&b, MIR_BOOL, mir_b_bconst(&b, i < np), false);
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
    close_err_slot = mir_b_slot_with(&b, opt_err_ty, mir_b_opt_none(&b, opt_err_ty), false);
  }
  uint8_t *single_def_ok = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, nlocals + 1);
  MirValue *single_def_val = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, MirValue, nlocals + 1);
  uint32_t *unwind_pad_head = MS_ARENA_NEW_ARRAY_UNINIT(&scratch, uint32_t, nlocals + 1);
  uint8_t *def_cnt = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, nlocals + 1);
  for (uint32_t i = 0; i < nlocals; i++) {
    single_def_val[i] = MIR_NONE;
    unwind_pad_head[i] = UINT32_MAX;
    if (i < np) {
      def_cnt[i] = 1;
      if (slots[i] == MIR_NONE && vars[i] != MIR_NONE && (opt_params == NULL || opt_params[i] == MIR_NONE)) {
        single_def_val[i] = mir_b_use_var(&b, vars[i]);
      }
    }
  }
  if (is_closure) {
    for (uint32_t k = 0; k < hfn->captures.len; k++) {
      const HirLocal il = hfn->captures.ptr[k].inner_local;
      if (il < nlocals && def_cnt[il] < 2) def_cnt[il]++;
      if (il < nlocals && slots[il] == MIR_NONE && vars[il] != MIR_NONE) {
        single_def_val[il] = mir_b_use_var(&b, vars[il]);
      }
    }
  }
  for (uint32_t ri = 0; ri < nrpo; ri++) {
    const HirBlockData *bb = &hfn->blocks.ptr[rpo[ri]];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind == HS_ASSIGN && s.dst < hfn->places.len) {
        const HirLocal r = hfn->places.ptr[s.dst].root;
        if (r < nlocals && def_cnt[r] < 2) def_cnt[r]++;
      }
    }
    if (bb->term.kind == HT_CALL && bb->term.dst < hfn->places.len) {
      const HirLocal r = hfn->places.ptr[bb->term.dst].root;
      if (r < nlocals && def_cnt[r] < 2) def_cnt[r]++;
    }
  }
  for (uint32_t i = 0; i < nlocals; i++) {
    if (def_cnt[i] == 1 && slots[i] == MIR_NONE && vars[i] != MIR_NONE &&
        (hfn->locals.ptr[i].flags & (HIR_LF_VAR | HIR_LF_DEFAULTED)) == 0) {
      single_def_ok[i] = 1;
    }
  }
  const MsFacts *fn_facts = &cx->program->modules.ptr[hfn->module].facts;
  uint8_t *non_owning_local = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, nlocals + 1);
  hl_premark_borrowed(cx, fn_facts, subst, hfn, recv_mty, slots, local_tys, def_cnt, borrowed_local, non_owning_local);
  uint8_t *owned_written = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, nlocals + 1);
  HirLowerCtx hl = {.cx = cx, .facts = fn_facts, .subst = subst,
                    .hfn = hfn, .b = &b, .slots = slots, .vars = vars, .local_tys = local_tys,
                    .borrowed_local = borrowed_local, .non_owning_local = non_owning_local,
                    .owned_written = owned_written, .c_view_local = c_view_local,
                    .res_closer = res_closer, .res_live = res_live, .res_field_mask = res_field_mask,
                    .res_field_plans = res_field_plans, .has_res_unwind = has_res_unwind,
                    .has_drop_unwind = has_drop_unwind, .mblocks = mblocks,
                    .receiver_ty = inst != NULL ? inst->target.receiver : MS_TY_NONE, .receiver_mty = recv_mty,
                    .close_err_slot = close_err_slot, .ret_alt_id = ret_alt_id, .err_ty = err_ty,
                    .opt_err_ty = opt_err_ty, .stub = stub, .poff = poff, .is_drop = is_drop, .unwind_bb = MIR_NONE,
                    .scratch = &scratch, .single_def_ok = single_def_ok, .single_def_val = single_def_val,
                    .unwind_pad_head = unwind_pad_head, .def_drop_flags = def_drop_flags};
  if (has_res_unwind || has_drop_unwind) hl_res_field_mask_init(&hl);
  uint8_t *mir_reachable = MS_ARENA_NEW_ARRAY(&scratch, uint8_t, nblocks + 1);
  mblocks[rpo[0]] = b.cur; mir_reachable[0] = 1;
  bool ok = true;
  for (uint32_t ri = 0; ri < nrpo && ok; ri++) {
    const HirBlock bi = rpo[ri];
    mir_b_switch_to(&b, mblocks[bi]);
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    if (!mir_reachable[bi]) {
      /* All HIR predecessors diverged (e.g. panic/return); skip dead code so SSA reads don't fail. */
      mir_b_unreachable(&b);
      hl_seal_succs(&b, nblocks, &bb->term, mblocks, pred_rem);
      continue;
    }
    for (size_t si = 0; si < bb->stmts.len && ok; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      mir_b_set_loc(&b, (MirLoc){.file = b.func.loc.file, .line = s.pos.line, .col = s.pos.column});
      hl.cur_unwind_drops = s.unwind_drops;
      hl.cur_nunwind_drops = s.nunwind_drops;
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
          if ((hfn->places.ptr[s.dst].proj_len == 0 || (hfn->locals.ptr[root].flags & HIR_LF_VAR) == 0) &&
              (local_tys[root] == MIR_PTR ||
               (borrowed_local[root] != 0 && borrowed_local[root] != 3 && borrowed_local[root] != 4))) break;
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
        bool has_case_proj = false;
        if (s.local != HIR_NO_LOCAL && s.dst < hfn->places.len) {
          const HirPlace dp = hfn->places.ptr[s.dst];
          for (uint32_t pk = 0; pk < dp.proj_len; pk++) {
            if (hfn->projs.ptr[dp.proj_at + pk].kind == HP_CASE) { has_case_proj = true; break; }
          }
        }
        if (has_case_proj) {
          const MirValue f = slots[s.local] != MIR_NONE ? mir_b_load(&b, slots[s.local], MIR_BOOL) : mir_b_use_var(&b, vars[s.local]);
          const MirBlock do_b = mir_b_new_block(&b), after_b = mir_b_new_block(&b);
          mir_b_br_if(&b, f, do_b, NULL, 0, after_b, NULL, 0);
          mir_b_seal_block(&b, do_b);
          mir_b_switch_to(&b, do_b);
          MirTy dty = MIR_VOID;
          const MirValue v = hl_load_place(&hl, s.dst, &dty);
          if (mir_needs_drop(cx->module, dty)) mir_b_drop(&b, v);
          mir_b_jmp(&b, after_b);
          mir_b_seal_block(&b, after_b);
          mir_b_switch_to(&b, after_b);
        } else {
          MirTy dty = MIR_VOID;
          const MirValue v = hl_load_place(&hl, s.dst, &dty);
          if (mir_needs_drop(cx->module, dty)) {
            if (s.local != HIR_NO_LOCAL) {
              const MirValue f = slots[s.local] != MIR_NONE ? mir_b_load(&b, slots[s.local], MIR_BOOL) : mir_b_use_var(&b, vars[s.local]);
              (void)mir_b_emit2(&b, MOP_Drop, f, v, mir_imm_none(), MIR_NONE);
            } else {
              mir_b_drop(&b, v);
            }
          }
        }
        break;
      }
      case HS_RELEASE_BOX: {
        if (s.dst < hfn->places.len) {
          const HirLocal root = hfn->places.ptr[s.dst].root;
          if ((hfn->places.ptr[s.dst].proj_len == 0 || (hfn->locals.ptr[root].flags & HIR_LF_VAR) == 0) &&
              (local_tys[root] == MIR_PTR ||
               (borrowed_local[root] != 0 && borrowed_local[root] != 3 && borrowed_local[root] != 4))) break;
          if (hfn->places.ptr[s.dst].proj_len == 0 && root < np && stub->params[root + poff].mode != MM_MOVE &&
              (hfn->locals.ptr[root].flags & HIR_LF_VAR) == 0) break;
        }
        MirBlock after_b = MIR_NONE;
        if (s.local != HIR_NO_LOCAL) {
          const MirValue f = slots[s.local] != MIR_NONE ? mir_b_load(&b, slots[s.local], MIR_BOOL) : mir_b_use_var(&b, vars[s.local]);
          const MirBlock do_b = mir_b_new_block(&b);
          after_b = mir_b_new_block(&b);
          mir_b_br_if(&b, f, do_b, NULL, 0, after_b, NULL, 0);
          mir_b_seal_block(&b, do_b);
          mir_b_switch_to(&b, do_b);
        }
        if (s.dst < hfn->places.len) {
          const HirLocal root = hfn->places.ptr[s.dst].root;
          if (hfn->places.ptr[s.dst].proj_len == 0 && res_live[root] != MIR_NONE) {
            mir_b_store(&b, res_live[root], mir_b_bconst(&b, false));
          }
          hl_res_field_mask_update(&hl, s.dst, false);
        }
        MirTy dty = MIR_VOID;
        const MirValue v = hl_load_place(&hl, s.dst, &dty);
        const MirTyData *sd = dty != MIR_NONE ? mir_ty_data(cx->module, dty) : NULL;
        if (sd != NULL && sd->kind == MK_ALTERNATIVE &&
            s.rvalue.ref_id < cx->module->alts.ptr[sd->id].ncases &&
            cx->module->alts.ptr[sd->id].cases[s.rvalue.ref_id].nfields > 0) {
          if (sd->is_opt) {
            const MirBlock rel_b = mir_b_new_block(&b), skip_b = mir_b_new_block(&b);
            mir_b_br_if(&b, mir_b_opt_is_some(&b, v), rel_b, NULL, 0, skip_b, NULL, 0);
            mir_b_seal_block(&b, rel_b);
            mir_b_switch_to(&b, rel_b);
            mir_b_alt_release(&b, v, sd->id, s.rvalue.ref_id, UINT32_MAX);
            mir_b_jmp(&b, skip_b);
            mir_b_seal_block(&b, skip_b);
            mir_b_switch_to(&b, skip_b);
          } else {
            mir_b_alt_release(&b, v, sd->id, s.rvalue.ref_id, UINT32_MAX);
          }
        }
        if (after_b != MIR_NONE) {
          mir_b_jmp(&b, after_b);
          mir_b_seal_block(&b, after_b);
          mir_b_switch_to(&b, after_b);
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
          break;
        }
        const MirValue val = hl_emit_rvalue(&hl, &rv, dty, s.ast);
        if (val == MIR_NONE) { ok = false; break; }
        const MirInstList *cur_il = &b.func.blocks.ptr[b.cur].insts;
        const MirInst *last_inst = cur_il->len > 0 && cur_il->ptr[cur_il->len - 1].res == val ? &cur_il->ptr[cur_il->len - 1] : NULL;
        const MirOp last_op = last_inst != NULL ? (MirOp)last_inst->op : MOP_Const;
        const bool is_const_view = rv.kind == HRV_REF && last_inst != NULL &&
                                   (mir_lit_view(last_inst) || last_op == MOP_TypeGet ||
                                    (last_op == MOP_AltNew && last_inst->imm.c == 1));
        const bool is_fresh_box = last_op == MOP_Clone ||
                                  (last_op == MOP_IfaceNew && !mir_iface_is_is(last_inst) && !mir_iface_is_view(last_inst));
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
          hl_clear_res_live(&hl, hfn->places.ptr[s.dst].root);
        } else if (borrow_prop && !is_fresh_box) {
          const HirLocal droot = hfn->places.ptr[s.dst].root;
          borrowed_local[droot] = 1;
          hl_clear_res_live(&hl, droot);
        } else if (s.dst < hfn->places.len && hfn->places.ptr[s.dst].proj_len == 0) {
          bool res_borrow = false;
          if (rv.kind == HRV_USE && rv.a.place < hfn->places.len &&
              owned_written[hfn->places.ptr[s.dst].root] == 0) {
            const HirPlace sp = hfn->places.ptr[rv.a.place];
            if ((sp.proj_len == 0 && borrowed_local[sp.root] != 0 && non_owning_local[sp.root] != 1) ||
                (sp.proj_len > 0 && sp.root < np && stub->params[sp.root + poff].mode != MM_MOVE &&
                 !(rv.a.mode == HIR_MOVE && (hfn->locals.ptr[sp.root].flags & HIR_LF_VAR) != 0))) {
              const MsTy raw = hfn->places.ptr[s.dst].ty;
              const MsTy ct = raw != MS_TY_NONE ? ms_ty_subst(&cx->program->types, raw, subst->vars, subst->args, subst->count) : MS_TY_NONE;
              if (ct != MS_TY_NONE && ms_check_holds_resource(cx->program, ct)) {
                borrowed_local[hfn->places.ptr[s.dst].root] = 1;
                res_borrow = true;
              }
            }
          }
          const MirTyData *dd = dty != MIR_NONE ? mir_ty_data(cx->module, dty) : NULL;
          const bool boxed_opt = dd != NULL && dd->is_opt && mir_ty_opt_boxed(cx->module, dd->elem);
          const MsRef *nv_ref = rv.kind == HRV_REF ? ms_facts_ref(hl.facts, rv.ref_id) : NULL;
          const bool non_alloc = hl_conv_is_non_allocating(hl.facts, s.ast);
          const bool non_owning_use =
              non_alloc && rv.kind == HRV_USE && rv.a.place < hfn->places.len &&
              hfn->places.ptr[rv.a.place].proj_len == 0 && non_owning_local[hfn->places.ptr[rv.a.place].root] == 1 &&
              hl_conv_is_non_allocating(hl.facts, rv.a.ast) &&
              (!boxed_opt || hl_place_mty(cx, subst, hfn, rv.a.place, recv_mty) == dty);
          const bool non_owning_rv =
              non_owning_use ||
              (non_alloc && !boxed_opt &&
               (rv.kind == HRV_CONST_INT || rv.kind == HRV_CONST_BOOL || rv.kind == HRV_CONST_VOID ||
                rv.kind == HRV_CONST_TEXT)) ||
              (non_alloc && nv_ref != NULL && nv_ref->kind == MS_REF_CASE && dd != NULL && dd->is_opt);
          if (!res_borrow && !non_owning_rv && borrowed_local[hfn->places.ptr[s.dst].root] == 0) {
            owned_written[hfn->places.ptr[s.dst].root] = 1;
          }
        }
        break;
      }
      }
      hl.cur_unwind_drops = NULL;
      hl.cur_nunwind_drops = 0;
    }
    if (!ok) break;
    const HirTerm t = bb->term;
    mir_b_set_loc(&b, (MirLoc){.file = b.func.loc.file, .line = t.pos.line, .col = t.pos.column});
    hl.cur_unwind_drops = t.unwind_drops;
    hl.cur_nunwind_drops = t.nunwind_drops;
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
        const HirPlaceId src_pid = hl_place_ret_src(hl.facts, hfn, bb, t.value.place, &is_null);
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
          const HirPlaceResult pr = lower_target_place(cx, &inst->target);
          if (pr == HIR_PLACE_NULLABLE && ad != NULL && ad->is_opt) {
            const MirValue some_p = mir_b_emit1(&b, MOP_PtrField, addr, mir_imm_altfield(mir_b_opt_alt(&b, aty), MIR_OPT_SOME, 0), MIR_PTR);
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
        if (dd != NULL && dd->kind == MK_ALTERNATIVE && !dd->is_opt && cx->module->alts.ptr[dd->id].ncases >= 1) {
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
        const bool moved_iface_view = t.value.place < hfn->places.len && hfn->places.ptr[t.value.place].proj_len == 0 &&
                                      t.value.mode == HIR_MOVE && borrowed_local[hfn->places.ptr[t.value.place].root] == 4;
        const bool val_borrowed = t.value.place < hfn->places.len &&
                                  (hfn->places.ptr[t.value.place].proj_len > 0 ||
                                   borrowed_local[hfn->places.ptr[t.value.place].root] != 0);
        const bool ret_owned = !stub->ret_borrowed &&
                               !(ret_view_res && val_borrowed) &&
                               !(stub->ret_view && val_borrowed && lower_is_iface_or_opt(cx->module, stub->ret));
        const MirValue raw_rv = hl_load_operand(&hl, t.value, ret_owned, NULL);
        MirValue rv = hl_coerce_ref(&hl, hl_apply_conv(&hl, t.value.ast, raw_rv, ret_owned || moved_iface_view),
                                    stub->ret, ret_owned || moved_iface_view);
        const MirTy rty = mir_b_ty(&b, rv);
        if (stub->ret_view && val_borrowed && !moved_iface_view && rty == stub->ret &&
            lower_is_iface_or_opt(cx->module, rty)) {
          rv = hl_box_borrowed_ret_view(&hl, raw_rv, rv, rty);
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
              const MirValue conv = hl_convert_result_alt(&hl, rv, stub->ret, ret_owned);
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
      const bool call_ok = hl_emit_call(&hl, &t, &diverged);
      if (!call_ok) { ok = false; break; }
      if (!diverged) {
        mir_b_jmp(&b, mblocks[t.target]);
        mir_reachable[t.target] = 1;
      }
      break;
    }
    case HT_SWITCH:
      if (!hl_emit_switch(&hl, &t)) { ok = false; break; }
      for (uint32_t s = 0; s < hir_term_succ_count(&t); s++) {
        const HirBlock sb = hir_term_succ_at(&t, s);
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
    hl.cur_unwind_drops = NULL;
    hl.cur_nunwind_drops = 0;
    hl_seal_succs(&b, nblocks, &t, mblocks, pred_rem);
  }
  for (uint32_t ri = 1; ri < nrpo; ri++) mir_b_seal_block(&b, mblocks[rpo[ri]]);
  if (ok) hl_emit_unwind_pads(&hl);
  if (ok && hl.unwind_bb != MIR_NONE) {
    mir_b_seal_block(&b, hl.unwind_bb);
    mir_b_switch_to(&b, hl.unwind_bb);
    hl_emit_unwind_body(&hl);
  }

  ms_arena_free(&scratch);
  const MirFuncKind fk = is_closure ? MFK_CLOSURE : MFK_NORMAL;
  const MirLinkage lk = is_closure ? ML_INTERNAL : (MirLinkage)cx->module->funcs.ptr[func_slot].linkage;
  return lower_install_built(cx, func_slot, &b, ok, fk, lk);
}

bool lower_hir_try_body(Lower *cx, uint32_t index, const MirFunc *stub, const LowerSubst *subst) {
  const LowerInstance instance = cx->instances.ptr[index];
  HirProgram *hir = ms_hir_attach(cx->program);
  const HirFunc *hfn = ms_hir_find_func(hir, instance.target.module, instance.target.node);
  const MirTy recv_mty = instance.target.receiver != MS_TY_NONE ? lower_type(cx, subst, instance.target.receiver) : MIR_VOID;
  if (hfn == NULL || hfn->blocks.len == 0 || (instance.target.receiver != MS_TY_NONE && recv_mty == MIR_NONE)) return false;
  if (!hl_lower_body_into(cx, &instance, stub, instance.func, subst, hfn, recv_mty, false)) return false;
  cx->instances.ptr[index].lowered = true;
  return true;
}

uint32_t lower_hir_try_test(Lower *cx, uint32_t module_index, const MsDecl *decl, MirTy test_fn) {
  HirProgram *hir = ms_hir_attach(cx->program);
  const HirFunc *hfn = ms_hir_find_func(hir, module_index, decl->id);
  if (hfn == NULL || hfn->blocks.len == 0) return MIR_NONE;
  const LowerSubst empty = {0};
  const uint32_t slot = lower_closure_func(cx, test_fn, NULL, 0);
  const MirFunc stub = cx->module->funcs.ptr[slot];
  if (!hl_lower_body_into(cx, NULL, &stub, slot, &empty, hfn, MIR_VOID, true)) return MIR_NONE;
  cx->module->funcs.ptr[slot].display = lower_fmt_name(cx, decl->u.test.verify ? "verify %.*s" : decl->u.test.bench ? "bench %.*s" : "test %.*s",
                                                       (int)decl->u.test.name.len, (const char *)decl->u.test.name.ptr);
  return slot;
}
