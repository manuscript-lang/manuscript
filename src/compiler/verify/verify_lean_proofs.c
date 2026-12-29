/* compiler/verify/verify_lean_proofs.c: emits topological lifted functions, `verify` /
 * `invariant` / `transition` / `constructor` / `faultFree` / `precondSafe` theorems, and `verifyReport`. */
#include "compiler/verify/verify_internal.h"

#include <stdio.h>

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
      if ((mir_call_fn(in) || (in->op == MOP_ClosureNew && in->imm.tag == MI_FUNC)) &&
          in->imm.a < m->funcs.len && vis[in->imm.a] == 0) {
        topo_dfs(m, in->imm.a, vis, order, count);
      }
    }
  }
  vis[fi] = 2;
  order[(*count)++] = fi;
}

bool ms_verify_emit_inv_hyps(const MsVerifyLeanMeta *meta, const bool *lifted_fn, uint32_t self_fid,
                             MirTy ty, const char *expr, const char *hyp_prefix, uint32_t idx, MsStrBuild *out) {
  const MsVerifyLowered *low = meta->lowered;
  if (low == NULL) return false;
  const MirTy uty = mir_ty_unscoped(ty);
  for (uint32_t li = 0; li < low->nlaws; li++) {
    const MsVerifyLawMir *plaw = &low->laws[li];
    if (plaw->invariant_fn == MIR_NONE || !lifted_fn[plaw->invariant_fn]) continue;
    if (self_fid == plaw->invariant_fn || self_fid == plaw->transition_fn) continue;
    if (mir_ty_unscoped(plaw->mir_ty) == uty) {
      ms_strbuild_printf(out, " (%s_%u : ms_fn_%u %s = .ok true)", hyp_prefix, idx, plaw->invariant_fn, expr);
      return true;
    }
  }
  return false;
}

static bool emit_method_params_and_ranges(const MsVerifyLeanMeta *meta, const bool *lifted_fn, uint32_t mid,
                                          const MirFunc *mf, MirTy self_ty, MsStrBuild *out) {
  const MirModule *m = meta->module;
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
  bool any_inv = false;
  for (uint32_t p = 1; p < mf->nparams; p++) {
    char pn[32];
    snprintf(pn, sizeof pn, "p_%u", p);
    ms_strbuild_printf(out, " (hp_%u : ", p);
    ms_verify_emit_range_prop(m, mf->params[p].ty, pn, out);
    ms_strbuild_append_byte(out, ')');
    if (ms_verify_emit_inv_hyps(meta, lifted_fn, mid, mf->params[p].ty, pn, "hInv", p, out)) any_inv = true;
  }
  return any_inv;
}

static void emit_proof_tactic(const MirModule *m, const MirFunc *fn, uint32_t fid, uint32_t norder,
                              const uint32_t *order, const bool *lifted_fn, const bool *is_vb,
                              const bool *iface_m_lifted, uint32_t max_iface_methods, bool at_all,
                              MsStrBuild *out) {
  bool any_iface = false;
  for (uint32_t p = 0; p < fn->nparams; p++) {
    if (mir_ty_data(m, mir_ty_unscoped(fn->params[p].ty))->kind == MK_IFACE) {
      ms_strbuild_printf(out, "  %scases p_%u\n", any_iface ? "all_goals " : "", p);
      any_iface = true;
    }
  }
  ms_strbuild_printf(out, "  %ssimp only [ms_fn_%u", any_iface ? "all_goals " : "", fid);
  for (uint32_t cj = 0; cj < norder; cj++) {
    const uint32_t cfid = order[cj];
    if (cfid != fid && lifted_fn[cfid] && !is_vb[cfid]) ms_strbuild_printf(out, ", ms_fn_%u", cfid);
  }
  for (uint32_t iid = 0; iid < m->ifaces.len; iid++) {
    if (ms_verify_is_liftable_iface(m, iid)) ms_strbuild_printf(out, ", MsIface_%u.inRange", iid);
    for (uint32_t slot = 0; slot < max_iface_methods; slot++) {
      if (iface_m_lifted[iid * max_iface_methods + slot]) ms_strbuild_printf(out, ", ms_iface_%u_m_%u", iid, slot);
    }
  }
  ms_strbuild_printf(out, "]%s\n  %sms_prove\n\n", (any_iface || at_all) ? " at *" : "", any_iface ? "all_goals " : "");
}

static void emit_law_theorems(const MsVerifyLeanMeta *meta, uint32_t norder, const uint32_t *order,
                              const bool *lifted_fn, const bool *is_vb, const bool *mut_recv_fn,
                              const MirTy *mut_recv_ty, const bool *iface_m_lifted, uint32_t max_iface_methods,
                              MsStrBuild *out) {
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
      const MirFunc *mf = &m->funcs.ptr[mid];
      if (!matches_filter(m, mf, meta->only_filter)) continue;
      const MsSpan file = mf->loc.file < m->files.len ? m->files.ptr[mf->loc.file] : (MsSpan){0};
      const MsSpan mname = ms_names_span(&m->names, mf->name);
      const uint32_t line = ms_verify_func_line(mf);
      if (!lifted_fn[mid] || !mut_recv_fn[mid]) {
        if (law->invariant_fn != MIR_NONE) {
          ms_strbuild_printf(out, "-- @ms-verify-unverified %.*s:%u invariant %.*s\n\n",
                             (int)file.len, file.ptr, line, (int)mname.len, mname.ptr);
        }
        if (law->transition_fn != MIR_NONE) {
          ms_strbuild_printf(out, "-- @ms-verify-unverified %.*s:%u transition %.*s\n\n",
                             (int)file.len, file.ptr, line, (int)mname.len, mname.ptr);
        }
        continue;
      }
      if (law->invariant_fn != MIR_NONE && !has_inv) {
        ms_strbuild_printf(out, "-- @ms-verify-unverified %.*s:%u invariant %.*s\n\n",
                           (int)file.len, file.ptr, line, (int)mname.len, mname.ptr);
      }
      if (law->transition_fn != MIR_NONE && !has_tr) {
        ms_strbuild_printf(out, "-- @ms-verify-unverified %.*s:%u transition %.*s\n\n",
                           (int)file.len, file.ptr, line, (int)mname.len, mname.ptr);
      }
      if (has_inv) {
        ms_strbuild_printf(out, "-- @ms-verify-site %.*s:%u invariant %.*s\n", (int)file.len, file.ptr, line, (int)mname.len, mname.ptr);
        ms_strbuild_append_text(out, "theorem invariant_");
        ms_lean_ident(out, tname);
        ms_strbuild_append_byte(out, '_');
        ms_lean_ident(out, mname);
        ms_strbuild_printf(out, "_%u", mid);
        (void)emit_method_params_and_ranges(meta, lifted_fn, mid, mf, law->mir_ty, out);
        ms_strbuild_printf(out, " (hInv : ms_fn_%u p_0 = .ok true) :\n    lawOk (ms_fn_%u p_0", law->invariant_fn, mid);
        for (uint32_t p = 1; p < mf->nparams; p++) ms_strbuild_printf(out, " p_%u", p);
        ms_strbuild_printf(out, ") (fun s' => ms_fn_%u s' = .ok true) := by\n", law->invariant_fn);
        emit_proof_tactic(m, mf, mid, norder, order, lifted_fn, is_vb, iface_m_lifted, max_iface_methods, true, out);
      }
      if (has_tr) {
        ms_strbuild_printf(out, "-- @ms-verify-site %.*s:%u transition %.*s\n", (int)file.len, file.ptr, line, (int)mname.len, mname.ptr);
        ms_strbuild_append_text(out, "theorem transition_");
        ms_lean_ident(out, tname);
        ms_strbuild_append_byte(out, '_');
        ms_lean_ident(out, mname);
        ms_strbuild_printf(out, "_%u", mid);
        (void)emit_method_params_and_ranges(meta, lifted_fn, mid, mf, law->mir_ty, out);
        if (has_inv) ms_strbuild_printf(out, " (hInv : ms_fn_%u p_0 = .ok true)", law->invariant_fn);
        ms_strbuild_printf(out, " :\n    lawOk (ms_fn_%u p_0", mid);
        for (uint32_t p = 1; p < mf->nparams; p++) ms_strbuild_printf(out, " p_%u", p);
        ms_strbuild_printf(out, ") (fun s' => ms_fn_%u p_0 s' = .ok true) := by\n", law->transition_fn);
        emit_proof_tactic(m, mf, mid, norder, order, lifted_fn, is_vb, iface_m_lifted, max_iface_methods, true, out);
      }
    }
    if (law->invariant_fn == MIR_NONE) continue;
    for (uint32_t k = 0; k < law->nconstructors; k++) {
      const uint32_t cid = law->constructors[k];
      const MirFunc *cf = &m->funcs.ptr[cid];
      if (!matches_filter(m, cf, meta->only_filter)) continue;
      const MsSpan file = cf->loc.file < m->files.len ? m->files.ptr[cf->loc.file] : (MsSpan){0};
      const MsSpan cname = ms_names_span(&m->names, cf->name);
      const MirTyData *rd = mir_ty_data(m, mir_ty_unscoped(cf->ret));
      const bool ret_direct = cf->ret == law->mir_ty;
      const bool ret_alt = rd->kind == MK_ALTERNATIVE &&
                           (m->alts.ptr[rd->id].std == MSTD_OPTION || m->alts.ptr[rd->id].std == MSTD_RESULT);
      if (!has_inv || !lifted_fn[cid] || (!ret_direct && !ret_alt)) {
        ms_strbuild_printf(out, "-- @ms-verify-unverified %.*s:%u constructor %.*s\n\n",
                           (int)file.len, file.ptr, ms_verify_func_line(cf), (int)cname.len, cname.ptr);
        continue;
      }
      ms_strbuild_printf(out, "-- @ms-verify-site %.*s:%u constructor %.*s\n", (int)file.len, file.ptr, ms_verify_func_line(cf), (int)cname.len, cname.ptr);
      ms_strbuild_append_text(out, "theorem constructor_");
      ms_lean_ident(out, tname);
      ms_strbuild_append_byte(out, '_');
      ms_lean_ident(out, cname);
      ms_strbuild_printf(out, "_%u", cid);
      for (uint32_t p = 0; p < cf->nparams; p++) {
        const MirTy raw_pty = (p == 0 && mut_recv_fn[cid]) ? mut_recv_ty[cid] : cf->params[p].ty;
        ms_strbuild_printf(out, " (p_%u : ", p);
        ms_verify_emit_lean_type(m, raw_pty, out);
        ms_strbuild_append_byte(out, ')');
      }
      for (uint32_t p = 0; p < cf->nparams; p++) {
        const MirTy raw_pty = (p == 0 && mut_recv_fn[cid]) ? mut_recv_ty[cid] : cf->params[p].ty;
        char pn[32];
        snprintf(pn, sizeof pn, "p_%u", p);
        ms_strbuild_printf(out, " (hp_%u : ", p);
        ms_verify_emit_range_prop(m, raw_pty, pn, out);
        ms_strbuild_append_byte(out, ')');
        (void)ms_verify_emit_inv_hyps(meta, lifted_fn, cid, raw_pty, pn, "hInv", p, out);
      }
      ms_strbuild_printf(out, " :\n    match ms_fn_%u", cid);
      for (uint32_t p = 0; p < cf->nparams; p++) ms_strbuild_printf(out, " p_%u", p);
      if (ret_direct) {
        ms_strbuild_printf(out, mut_recv_fn[cid]
                                    ? " with\n    | .ok (_, v) => ms_fn_%u v = .ok true\n    | .error msg => msg = \"require() precondition failed\" := by\n"
                                    : " with\n    | .ok v => ms_fn_%u v = .ok true\n    | .error msg => msg = \"require() precondition failed\" := by\n",
                           law->invariant_fn);
      } else {
        const uint32_t ok_case = m->alts.ptr[rd->id].std == MSTD_OPTION ? 1u : 0u;
        ms_strbuild_printf(out, mut_recv_fn[cid]
                                    ? " with\n    | .ok (_, .c_%u v) => ms_fn_%u v = .ok true\n    | .ok _ => True\n    | .error msg => msg = \"require() precondition failed\" := by\n"
                                    : " with\n    | .ok (.c_%u v) => ms_fn_%u v = .ok true\n    | .ok _ => True\n    | .error msg => msg = \"require() precondition failed\" := by\n",
                           ok_case, law->invariant_fn);
      }
      emit_proof_tactic(m, cf, cid, norder, order, lifted_fn, is_vb, iface_m_lifted, max_iface_methods, true, out);
    }
  }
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
  bool any_inv = false;
  for (uint32_t g = 0; g < c.ngivens; g++) {
    char gname[32];
    snprintf(gname, sizeof gname, "g_%u", g);
    ms_strbuild_printf(out, " (hg_%u : ", g);
    ms_verify_emit_range_prop(m, c.givens[g].ty, gname, out);
    ms_strbuild_append_byte(out, ')');
    if (ms_verify_emit_inv_hyps(meta, lifted_fn, vb->func, c.givens[g].ty, gname, "hInv", g, out)) any_inv = true;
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
  ms_strbuild_printf(out, "]%s\n  %sms_prove\n\n", (any_iface || any_inv) ? " at *" : "", any_iface ? "all_goals " : "");

  ms_strbuild_free(&body);
  mir_layouts_free(&c.layouts);
  ms_arena_free(&c.scratch);
  return true;
}

void ms_verify_emit_lean_proofs(const MsVerifyLeanMeta *meta, MsStrBuild *out) {
  const MirModule *m = meta->module;
  const MsVerifyLowered *low = meta->lowered;
  MsArena scratch = ms_arena_new();

  ms_verify_emit_lean_types(m, &scratch, out);

  const size_t nf = m->funcs.len;
  bool *lifted_fn = MS_ARENA_NEW_ARRAY(&scratch, bool, nf + 1);
  bool *mut_recv_fn = MS_ARENA_NEW_ARRAY(&scratch, bool, nf + 1);
  bool *is_closure_fn = MS_ARENA_NEW_ARRAY(&scratch, bool, nf + 1);
  MirTy *mut_recv_ty = MS_ARENA_NEW_ARRAY(&scratch, MirTy, nf + 1);
  ms_verify_collect_closures(m, is_closure_fn);

  uint32_t max_iface_methods = 0;
  for (uint32_t iid = 0; iid < m->ifaces.len; iid++) {
    if (m->ifaces.ptr[iid].nmethods > max_iface_methods) max_iface_methods = m->ifaces.ptr[iid].nmethods;
  }
  bool *iface_m_lifted = MS_ARENA_NEW_ARRAY(&scratch, bool, (size_t)m->ifaces.len * max_iface_methods + 1);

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
  for (uint32_t fid = 0; fid < nf; fid++) {
    if (mut_recv_fn[fid] || is_closure_fn[fid]) continue;
    const MirFunc *fn = &m->funcs.ptr[fid];
    if (fn->glue || fn->blocks.len == 0 || fn->nparams == 0 || fn->params[0].ty != MIR_PTR ||
        fn->params[0].mode != MM_VAR || fn->blocks.ptr[0].params.len == 0) continue;
    const MirValue p0 = fn->blocks.ptr[0].params.ptr[0].value;
    uint32_t recv_tid = MIR_NONE;
    for (size_t bi = 0; recv_tid == MIR_NONE && bi < fn->blocks.len; bi++) {
      const MirBlockData *blk = &fn->blocks.ptr[bi];
      for (size_t ii = 0; ii < blk->insts.len; ii++) {
        const MirInst *in = &blk->insts.ptr[ii];
        if (in->op == MOP_PtrField && in->imm.tag == MI_FIELD && in->nargs >= 1 && in->args[0] == p0) {
          recv_tid = in->imm.a;
          break;
        }
      }
    }
    if (recv_tid == MIR_NONE || !ms_verify_is_liftable_record(m, recv_tid) ||
        ms_verify_coll_kind(m, recv_tid) != MS_VC_NONE) continue;
    for (uint32_t ti = 0; ti < m->types.kinds.len; ti++) {
      const MirTyData *td = m->types.kinds.ptr[ti];
      if (td != NULL && td->kind == MK_TYPE && td->id == recv_tid) {
        mut_recv_fn[fid] = true;
        mut_recv_ty[fid] = ti;
        break;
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

  /* Fixpoint lifting interleaving regular/closure functions with closed-world interface dispatchers. */
  bool progress = true;
  while (progress) {
    progress = false;
    for (uint32_t oi = 0; oi < norder; oi++) {
      const uint32_t fid = order[oi];
      if (is_vb[fid] || lifted_fn[fid]) continue;
      if (ms_verify_lift_func(meta, fid, mut_recv_fn[fid], mut_recv_ty[fid], is_closure_fn[fid], lifted_fn,
                              mut_recv_fn, is_closure_fn, iface_m_lifted, max_iface_methods, out)) {
        lifted_fn[fid] = true;
        progress = true;
      }
    }
    if (ms_verify_emit_iface_dispatchers(m, lifted_fn, mut_recv_fn, iface_m_lifted, max_iface_methods, out)) {
      progress = true;
    }
  }

  if (low != NULL) {
    for (uint32_t i = 0; i < low->nblocks; i++) {
      const MsVerifyBlockMir *vb = &low->blocks[i];
      if (!matches_filter(m, &m->funcs.ptr[vb->func], meta->only_filter)) continue;
      if (!ms_verify_lift_verify_block(meta, vb, i, lifted_fn, mut_recv_fn, is_closure_fn, iface_m_lifted,
                                       max_iface_methods, out)) {
        const MsSpan file = m->funcs.ptr[vb->func].loc.file < m->files.len ? m->files.ptr[m->funcs.ptr[vb->func].loc.file] : (MsSpan){0};
        ms_strbuild_printf(out, "-- @ms-verify-unverified %.*s:%u verify \"", (int)file.len, file.ptr, vb->pos.line);
        ms_lean_comment_span(out, vb->name);
        ms_strbuild_append_text(out, "\"\n\n");
      }
    }
  }

  emit_law_theorems(meta, norder, order, lifted_fn, is_vb, mut_recv_fn, mut_recv_ty, iface_m_lifted,
                    max_iface_methods, out);

  for (uint32_t oi = 0; oi < norder; oi++) {
    const uint32_t fid = order[oi];
    if (!lifted_fn[fid] || is_vb[fid] || is_closure_fn[fid]) continue;
    const MirFunc *fn = &m->funcs.ptr[fid];
    if (!matches_filter(m, fn, meta->only_filter)) continue;
    bool takes_fn_param = false;
    for (uint32_t p = 0; p < fn->nparams; p++) {
      if (ms_verify_ty_has_fn(m, (p == 0 && mut_recv_fn[fid]) ? mut_recv_ty[fid] : fn->params[p].ty)) {
        takes_fn_param = true;
        break;
      }
    }
    if (takes_fn_param) continue;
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
    if ((meta->finfo[fid].trans_has_fault_sites || meta->finfo[fid].trans_has_indirect) && !has_req) continue;
    const MsSpan file = fn->loc.file < m->files.len ? m->files.ptr[fn->loc.file] : (MsSpan){0};
    const MsSpan fname = ms_names_span(&m->names, fn->name);
    if (!meta->finfo[fid].trans_has_fault_sites && !meta->finfo[fid].trans_has_indirect && !has_req) {
      ms_strbuild_printf(out, "-- @ms-verify-site %.*s:%u fault_free %.*s\n", (int)file.len, file.ptr, ms_verify_func_line(fn), (int)fname.len, fname.ptr);
      ms_strbuild_append_text(out, "theorem faultFree_");
      ms_lean_ident(out, fname);
      ms_strbuild_printf(out, "_%u", fid);
      for (uint32_t p = 0; p < fn->nparams; p++) {
        ms_strbuild_printf(out, " (p_%u : ", p);
        ms_verify_emit_lean_type(m, (p == 0 && mut_recv_fn[fid]) ? mut_recv_ty[fid] : fn->params[p].ty, out);
        ms_strbuild_append_byte(out, ')');
      }
      bool any_inv = false;
      for (uint32_t p = 0; p < fn->nparams; p++) {
        const MirTy raw_pty = (p == 0 && mut_recv_fn[fid]) ? mut_recv_ty[fid] : fn->params[p].ty;
        char pn[32];
        snprintf(pn, sizeof pn, "p_%u", p);
        ms_strbuild_printf(out, " (hp_%u : ", p);
        ms_verify_emit_range_prop(m, raw_pty, pn, out);
        ms_strbuild_append_byte(out, ')');
        if (ms_verify_emit_inv_hyps(meta, lifted_fn, fid, raw_pty, pn, "hInv", p, out)) any_inv = true;
      }
      ms_strbuild_printf(out, " : (ms_fn_%u", fid);
      for (uint32_t p = 0; p < fn->nparams; p++) ms_strbuild_printf(out, " p_%u", p);
      ms_strbuild_append_text(out, ").isOk = true := by\n");
      emit_proof_tactic(m, fn, fid, norder, order, lifted_fn, is_vb, iface_m_lifted, max_iface_methods, any_inv, out);
    } else {
      ms_strbuild_printf(out, "-- @ms-verify-site %.*s:%u precond_safe %.*s\n", (int)file.len, file.ptr, ms_verify_func_line(fn), (int)fname.len, fname.ptr);
      ms_strbuild_append_text(out, "theorem precondSafe_");
      ms_lean_ident(out, fname);
      ms_strbuild_printf(out, "_%u", fid);
      for (uint32_t p = 0; p < fn->nparams; p++) {
        const MirTy raw_pty = (p == 0 && mut_recv_fn[fid]) ? mut_recv_ty[fid] : fn->params[p].ty;
        ms_strbuild_printf(out, " (p_%u : ", p);
        ms_verify_emit_lean_type(m, raw_pty, out);
        ms_strbuild_append_byte(out, ')');
      }
      bool any_inv = false;
      for (uint32_t p = 0; p < fn->nparams; p++) {
        const MirTy raw_pty = (p == 0 && mut_recv_fn[fid]) ? mut_recv_ty[fid] : fn->params[p].ty;
        char pn[32];
        snprintf(pn, sizeof pn, "p_%u", p);
        ms_strbuild_printf(out, " (hp_%u : ", p);
        ms_verify_emit_range_prop(m, raw_pty, pn, out);
        ms_strbuild_append_byte(out, ')');
        if (ms_verify_emit_inv_hyps(meta, lifted_fn, fid, raw_pty, pn, "hInv", p, out)) any_inv = true;
      }
      ms_strbuild_printf(out, " :\n    match ms_fn_%u", fid);
      for (uint32_t p = 0; p < fn->nparams; p++) ms_strbuild_printf(out, " p_%u", p);
      ms_strbuild_append_text(out, " with\n    | .ok _ => True\n    | .error msg => msg = \"require() precondition failed\" := by\n");
      emit_proof_tactic(m, fn, fid, norder, order, lifted_fn, is_vb, iface_m_lifted, max_iface_methods, any_inv, out);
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
    } else if (fi_info->unmodeled_extern_count > 0 || fi_info->trust == MS_VT_UNVERIFIED) {
      detail = "calls unmodeled external/FFI function";
    } else if (fi_info->trans_has_indirect) {
      detail = "calls unresolved indirect closure or dynamic interface";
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
