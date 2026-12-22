/* compiler/verify/verify_lean_loop.c: symbolic Lean 4 lifting for counted loops (`runLoop`)
 * and early-exit counted loops (`runLoopBreak`), including step != 1, multi-accumulator, and
 * collection-length header expressions. */
#include "compiler/verify/verify_internal.h"

#include <stdio.h>

static bool can_reach_block(const MirFunc *fn, uint32_t start, uint32_t target, MsArena *arena) {
  const size_t nb = fn->blocks.len;
  uint8_t *vis = MS_ARENA_NEW_ARRAY(arena, uint8_t, nb);
  uint32_t *q = MS_ARENA_NEW_ARRAY(arena, uint32_t, nb);
  size_t qh = 0, qt = 0;
  if (start < nb) { vis[start] = 1; q[qt++] = start; }
  while (qh < qt) {
    const uint32_t b = q[qh++];
    if (b == target) return true;
    const MirTerm *t = &fn->blocks.ptr[b].term;
    uint32_t succs[2];
    uint32_t ns = 0;
    if (t->kind == MT_BR) { succs[ns++] = t->a.block; }
    else if (t->kind == MT_CONDBR) { succs[ns++] = t->a.block; succs[ns++] = t->b.block; }
    for (uint32_t i = 0; i < ns; i++) {
      if (succs[i] == target) return true;
      if (succs[i] < nb && !vis[succs[i]]) { vis[succs[i]] = 1; q[qt++] = succs[i]; }
    }
    if (t->kind == MT_SWITCH) {
      if (t->b.block == target) return true;
      if (t->b.block < nb && !vis[t->b.block]) { vis[t->b.block] = 1; q[qt++] = t->b.block; }
      for (uint32_t ci = 0; ci < t->ncases; ci++) {
        const uint32_t dst = t->cases[ci].target.block;
        if (dst == target) return true;
        if (dst < nb && !vis[dst]) { vis[dst] = 1; q[qt++] = dst; }
      }
    }
  }
  return false;
}

static bool body_has_early_return(const MirModule *m, const MirFunc *fn, uint32_t body_blk, uint32_t hdr_id,
                                  MsArena *arena) {
  const size_t nb = fn->blocks.len;
  const uint32_t nvals = (uint32_t)fn->values.len;
  uint8_t *is_unw = MS_ARENA_NEW_ARRAY(arena, uint8_t, nvals + 1);
  uint8_t *is_undef = MS_ARENA_NEW_ARRAY(arena, uint8_t, nvals + 1);
  for (size_t bi = 0; bi < nb; bi++) {
    const MirBlockData *blk = &fn->blocks.ptr[bi];
    for (size_t ii = 0; ii < blk->insts.len; ii++) {
      const MirInst *in = &blk->insts.ptr[ii];
      if (in->res == MIR_NONE || in->res >= nvals) continue;
      if (in->op == MOP_FaultSite ||
          (mir_call_ext(in) &&
           (ms_span_is_text(ms_names_span(&m->names, m->externs.ptr[in->imm.a].name), "msrt_unwinding") ||
            ms_span_is_text(ms_names_span(&m->names, m->externs.ptr[in->imm.a].name), "msrt_fault_posted")))) {
        is_unw[in->res] = 1;
      } else if (in->op == MOP_Const && mir_const_is_undef(in)) {
        is_undef[in->res] = 1;
      }
    }
  }
  uint8_t *vis = MS_ARENA_NEW_ARRAY(arena, uint8_t, nb);
  uint32_t *q = MS_ARENA_NEW_ARRAY(arena, uint32_t, nb);
  size_t qh = 0, qt = 0;
  if (body_blk < nb && body_blk != hdr_id) { vis[body_blk] = 1; q[qt++] = body_blk; }
  while (qh < qt) {
    const uint32_t b = q[qh++];
    const MirBlockData *blk = &fn->blocks.ptr[b];
    if (blk->cold) continue;
    const MirTerm *t = &blk->term;
    if (t->kind == MT_RET) {
      if (t->value != MIR_NONE && t->value < nvals && is_undef[t->value] != 0) continue;
      return true;
    }
    uint32_t succs[2];
    uint32_t ns = 0;
    if (t->kind == MT_BR) {
      succs[ns++] = t->a.block;
    } else if (t->kind == MT_CONDBR) {
      if (t->value < nvals && is_unw[t->value] != 0) {
        succs[ns++] = t->b.block;
      } else {
        succs[ns++] = t->a.block;
        succs[ns++] = t->b.block;
      }
    }
    for (uint32_t i = 0; i < ns; i++) {
      if (succs[i] < nb && succs[i] != hdr_id && !vis[succs[i]]) {
        vis[succs[i]] = 1;
        q[qt++] = succs[i];
      }
    }
    if (t->kind == MT_SWITCH) {
      if (t->b.block < nb && t->b.block != hdr_id && !vis[t->b.block]) {
        vis[t->b.block] = 1;
        q[qt++] = t->b.block;
      }
      for (uint32_t ci = 0; ci < t->ncases; ci++) {
        const uint32_t dst = t->cases[ci].target.block;
        if (dst < nb && dst != hdr_id && !vis[dst]) {
          vis[dst] = 1;
          q[qt++] = dst;
        }
      }
    }
  }
  return false;
}

static void emit_tuple_type(const MirModule *m, const MirFunc *fn, const MirBlockData *hdr, size_t idx, MsStrBuild *out) {
  const MirTy ty = mir_value_ty(fn, hdr->params.ptr[idx].value);
  if (idx + 1 == hdr->params.len) {
    ms_verify_emit_lean_type(m, ty, out);
    return;
  }
  ms_verify_emit_lean_type(m, ty, out);
  ms_strbuild_append_text(out, " × ");
  if (idx + 2 < hdr->params.len) ms_strbuild_append_byte(out, '(');
  emit_tuple_type(m, fn, hdr, idx + 1, out);
  if (idx + 2 < hdr->params.len) ms_strbuild_append_byte(out, ')');
}

static void emit_tuple_exprs(const MsSpan *elems, uint32_t n, uint32_t idx, MsStrBuild *out) {
  if (idx + 1 == n) {
    ms_strbuild_append(out, elems[idx]);
    return;
  }
  ms_strbuild_append_byte(out, '(');
  ms_strbuild_append(out, elems[idx]);
  ms_strbuild_append_text(out, ", ");
  emit_tuple_exprs(elems, n, idx + 1, out);
  ms_strbuild_append_byte(out, ')');
}

static void emit_tuple_pat(uint32_t base_tmp, uint32_t n, uint32_t idx, MsStrBuild *out) {
  if (idx + 1 == n) {
    ms_strbuild_printf(out, "lv_%u_%u", base_tmp, idx);
    return;
  }
  ms_strbuild_printf(out, "(lv_%u_%u, ", base_tmp, idx);
  emit_tuple_pat(base_tmp, n, idx + 1, out);
  ms_strbuild_append_byte(out, ')');
}

void ms_verify_lift_loop_backedge(LiftCx *c, const MirTarget *edge, uint32_t indent, MsStrBuild *out) {
  const MirBlockData *hdr = &c->fn->blocks.ptr[c->loop_hdr];
  if (edge->nargs != hdr->params.len) { c->failed = true; return; }
  MsSpan *nexts = MS_ARENA_NEW_ARRAY(&c->scratch, MsSpan, edge->nargs);
  for (uint32_t i = 0; i < edge->nargs; i++) nexts[i] = ms_verify_lift_val_expr(c, edge->args[i]);
  ms_verify_lift_indent(out, indent);
  if (c->loop_early_ret) ms_strbuild_append_text(out, "return (.inr ");
  else ms_strbuild_append_text(out, "return ");
  emit_tuple_exprs(nexts, edge->nargs, 0, out);
  if (c->loop_early_ret) ms_strbuild_append_text(out, ")\n");
  else ms_strbuild_append_byte(out, '\n');
}

static void lift_hdr_insts(LiftCx *c, const MirBlockData *blk, uint8_t *hdr_dep, uint32_t indent,
                           const MirInst **cond_cmp, MirValue *unw_val) {
  for (size_t ii = 0; !c->failed && ii < blk->insts.len; ii++) {
    const MirInst *in = &blk->insts.ptr[ii];
    const MirTy rty = in->res != MIR_NONE ? mir_value_ty(c->fn, in->res) : MIR_VOID;
    MsStrBuild expr = ms_strbuild_new();
    bool set_res = in->res != MIR_NONE;
    if (in->op == MOP_Cmp) {
      ms_verify_lift_cmp(c, in, &expr);
      if (in->res == blk->term.value) *cond_cmp = in;
    } else if (in->op == MOP_Const && in->imm.tag == MI_INT && in->imm.a == 0) {
      ms_strbuild_append_byte(&expr, '(');
      if (mir_ty_data(c->m, mir_ty_unscoped(rty))->kind == MK_UINT64) {
        ms_strbuild_printf(&expr, "%llu", (unsigned long long)(uint64_t)in->imm.i);
      } else {
        ms_strbuild_append_i64(&expr, in->imm.i);
      }
      ms_strbuild_append_text(&expr, " : Int)");
    } else if (in->op == MOP_Bin) {
      ms_verify_lift_bin(c, in, rty, &expr);
    } else if (in->op == MOP_Unary && in->imm.a == MU_NOT && rty == MIR_BOOL) {
      const MsSpan a = ms_verify_lift_val_expr(c, in->args[0]);
      ms_strbuild_printf(&expr, "(!(%.*s))", (int)a.len, a.ptr);
    } else if (in->op == MOP_Load && in->nargs >= 1 && in->args[0] < c->fn->values.len &&
               c->vals[in->args[0]].valid && c->vals[in->args[0]].is_slot) {
      const SymVal ptr = c->vals[in->args[0]];
      if (ptr.path_len > 0) ms_verify_lift_emit_field_read(c->slot_exprs[ptr.slot_id], ptr.field_path, ptr.path_len, &expr);
      else ms_strbuild_append(&expr, c->slot_exprs[ptr.slot_id]);
    } else if (in->op == MOP_TypeGet) {
      if (!ms_verify_lift_coll_type_get(c, in, rty, &expr, &set_res)) {
        const MsSpan a = ms_verify_lift_val_expr(c, in->args[0]);
        ms_strbuild_printf(&expr, "((%.*s).f_%u)", (int)a.len, a.ptr, in->imm.b);
      }
    } else if (in->op == MOP_Call && mir_call_ext(in) &&
               ms_span_is_text(ms_names_span(&c->m->names, c->m->externs.ptr[in->imm.a].name), "msrt_unwinding")) {
      ms_strbuild_append_text(&expr, "false");
      if (in->res != MIR_NONE) *unw_val = in->res;
    } else if (in->op == MOP_Call) {
      MsStrBuild hdr_side = ms_strbuild_new();
      uint32_t hdr_ind = indent;
      bool coll_set = false;
      if (!ms_verify_lift_coll_call(c, in, rty, &hdr_ind, &hdr_side, &expr, &coll_set) ||
          ms_strbuild_span(&hdr_side).len != 0) {
        c->failed = true;
      }
      set_res = coll_set;
      ms_strbuild_free(&hdr_side);
    } else if (in->op == MOP_Clone) {
      ms_strbuild_append(&expr, ms_verify_lift_val_expr(c, in->args[0]));
    } else if (in->op == MOP_Drop || in->op == MOP_Release) {
      set_res = false;
    } else {
      c->failed = true;
    }
    if (!c->failed && set_res) {
      for (uint32_t ai = 0; ai < in->nargs; ai++) {
        if (in->args[ai] < c->fn->values.len && hdr_dep[in->args[ai]] != 0) hdr_dep[in->res] = 1;
      }
      c->vals[in->res] = (SymVal){.valid = true, .ty = rty, .expr = ms_verify_lift_copy_sb(c, &expr)};
    } else {
      ms_strbuild_free(&expr);
    }
  }
}

void ms_verify_lift_counted_loop(LiftCx *c, uint32_t hdr_id, const MirTarget *entry_edge, uint32_t indent, MsStrBuild *out) {
  const MirBlockData *hdr = &c->fn->blocks.ptr[hdr_id];
  const uint32_t k = (uint32_t)hdr->params.len;
  if (k == 0 || entry_edge->nargs != k || hdr->term.kind != MT_CONDBR) { c->failed = true; return; }
  for (uint32_t i = 0; i < k; i++) {
    if (!ms_verify_is_liftable_ty(c->m, mir_value_ty(c->fn, hdr->params.ptr[i].value))) { c->failed = true; return; }
  }

  MsSpan *inits = MS_ARENA_NEW_ARRAY(&c->scratch, MsSpan, k);
  for (uint32_t i = 0; i < k; i++) inits[i] = ms_verify_lift_val_expr(c, entry_edge->args[i]);
  if (c->failed) return;

  /* Bind header params to `p` / `p.1` / `p.2` projections for `runLoop` / `runLoopBreak`. */
  for (uint32_t i = 0; i < k; i++) {
    const MirValue pv = hdr->params.ptr[i].value;
    MsStrBuild proj = ms_strbuild_new();
    ms_strbuild_append_text(&proj, "p");
    if (k > 1) {
      for (uint32_t d = 0; d < i; d++) ms_strbuild_append_text(&proj, ".2");
      if (i + 1 < k) ms_strbuild_append_text(&proj, ".1");
    }
    c->vals[pv] = (SymVal){.valid = true, .ty = mir_value_ty(c->fn, pv), .expr = ms_verify_lift_copy_sb(c, &proj)};
  }

  /* Lift pure loop header instructions (including slot reads and collection length queries). */
  uint8_t *hdr_dep = MS_ARENA_NEW_ARRAY(&c->scratch, uint8_t, c->fn->values.len + 1);
  for (uint32_t i = 0; i < k; i++) {
    if (hdr->params.ptr[i].value < c->fn->values.len) hdr_dep[hdr->params.ptr[i].value] = 1;
  }
  const MirInst *cond_cmp = NULL;
  MirValue unw_val = MIR_NONE;
  const MirBlockData *cond_blk = hdr;
  lift_hdr_insts(c, hdr, hdr_dep, indent, &cond_cmp, &unw_val);
  /* Handle 2-block headers where `hdr` checks `msrt_unwinding` after a pure call (e.g. `xs.length()`). */
  if (!c->failed && cond_cmp == NULL && unw_val != MIR_NONE && hdr->term.value == unw_val &&
      hdr->term.b.block < c->fn->blocks.len && hdr->term.b.nargs == 0) {
    const MirBlockData *next_blk = &c->fn->blocks.ptr[hdr->term.b.block];
    if (next_blk->params.len == 0 && next_blk->term.kind == MT_CONDBR) {
      cond_blk = next_blk;
      lift_hdr_insts(c, cond_blk, hdr_dep, indent, &cond_cmp, &unw_val);
    }
  }
  if (c->failed || cond_cmp == NULL) { c->failed = true; return; }

  const uint32_t t_blk = cond_blk->term.a.block, f_blk = cond_blk->term.b.block;
  const bool t_reaches = can_reach_block(c->fn, t_blk, hdr_id, &c->scratch);
  const bool f_reaches = can_reach_block(c->fn, f_blk, hdr_id, &c->scratch);
  if (t_reaches == f_reaches) { c->failed = true; return; }
  const uint32_t body_blk = t_reaches ? t_blk : f_blk;
  const uint32_t exit_blk = t_reaches ? f_blk : t_blk;
  const MirTarget *body_edge = t_reaches ? &cond_blk->term.a : &cond_blk->term.b;
  const MirTarget *exit_edge = t_reaches ? &cond_blk->term.b : &cond_blk->term.a;
  const bool neg_cond = !t_reaches;

  /* Derive exact fuel bound from the counted header comparison against a loop parameter. */
  uint32_t ctr_idx = k;
  for (uint32_t i = 0; i < k; i++) {
    if (cond_cmp->args[0] == hdr->params.ptr[i].value) { ctr_idx = i; break; }
  }
  if (ctr_idx == k) { c->failed = true; return; }
  if (cond_cmp->args[1] >= c->fn->values.len || hdr_dep[cond_cmp->args[1]] != 0) { c->failed = true; return; }
  const MsSpan bound = ms_verify_lift_val_expr(c, cond_cmp->args[1]);
  const MirCc cc = (MirCc)cond_cmp->imm.a;
  const bool asc = (!neg_cond && (cc == MCC_LT || cc == MCC_LE || cc == MCC_ULT || cc == MCC_ULE)) ||
                   (neg_cond && (cc == MCC_GE || cc == MCC_GT || cc == MCC_UGE || cc == MCC_UGT));
  const bool desc = (!neg_cond && (cc == MCC_GT || cc == MCC_GE || cc == MCC_UGT || cc == MCC_UGE)) ||
                    (neg_cond && (cc == MCC_LE || cc == MCC_LT || cc == MCC_ULE || cc == MCC_ULT));
  if (!asc && !desc) { c->failed = true; return; }

  const bool early_ret = !c->is_verify_block && !c->is_mut_method &&
                         body_has_early_return(c->m, c->fn, body_blk, hdr_id, &c->scratch);
  const MsSpan cond_expr = ms_verify_lift_val_expr(c, cond_blk->term.value);
  MsStrBuild step_out = ms_strbuild_new();
  c->in_loop_body = true;
  c->loop_early_ret = early_ret;
  c->slot_mutated_in_loop = false;
  const MirBlockData *bd = &c->fn->blocks.ptr[body_blk];
  for (uint32_t i = 0; i < body_edge->nargs && i < bd->params.len; i++) {
    c->vals[bd->params.ptr[i].value] = c->vals[body_edge->args[i]];
  }
  ms_verify_lift_block(c, body_blk, indent + 1, &step_out);
  c->in_loop_body = false;
  c->loop_early_ret = false;
  if (c->failed || c->slot_mutated_in_loop) {
    ms_strbuild_free(&step_out);
    c->failed = true;
    return;
  }

  const uint32_t ltmp = c->tmp_counter++;
  ms_verify_lift_indent(out, indent);
  if (early_ret) {
    ms_strbuild_printf(out, "let lv_res_%u ← runLoopBreak (fun p : ", ltmp);
  } else {
    ms_strbuild_append_text(out, "let ");
    emit_tuple_pat(ltmp, k, 0, out);
    ms_strbuild_append_text(out, " ← runLoop (fun p : ");
  }
  emit_tuple_type(c->m, c->fn, hdr, 0, out);
  if (neg_cond) ms_strbuild_printf(out, " => !(%.*s)) (fun p : ", (int)cond_expr.len, cond_expr.ptr);
  else ms_strbuild_printf(out, " => %.*s) (fun p : ", (int)cond_expr.len, cond_expr.ptr);
  emit_tuple_type(c->m, c->fn, hdr, 0, out);
  ms_strbuild_append_text(out, " => do\n");
  ms_strbuild_append(out, ms_strbuild_span(&step_out));
  ms_strbuild_free(&step_out);
  ms_verify_lift_indent(out, indent);
  if (asc) {
    ms_strbuild_printf(out, "  ) (((%.*s) - (%.*s) + 1).toNat + 1) ",
                       (int)bound.len, bound.ptr, (int)inits[ctr_idx].len, inits[ctr_idx].ptr);
  } else {
    ms_strbuild_printf(out, "  ) (((%.*s) - (%.*s) + 1).toNat + 1) ",
                       (int)inits[ctr_idx].len, inits[ctr_idx].ptr, (int)bound.len, bound.ptr);
  }
  emit_tuple_exprs(inits, k, 0, out);
  ms_strbuild_append_byte(out, '\n');

  /* Bind header params to post-loop results and continue lifting the exit block. */
  for (uint32_t i = 0; i < k; i++) {
    const MirValue pv = hdr->params.ptr[i].value;
    MsStrBuild vn = ms_strbuild_new();
    ms_strbuild_printf(&vn, "lv_%u_%u", ltmp, i);
    c->vals[pv] = (SymVal){.valid = true, .ty = mir_value_ty(c->fn, pv), .expr = ms_verify_lift_copy_sb(c, &vn)};
  }
  const MirBlockData *ex = &c->fn->blocks.ptr[exit_blk];
  for (uint32_t i = 0; i < exit_edge->nargs && i < ex->params.len; i++) {
    c->vals[ex->params.ptr[i].value] = c->vals[exit_edge->args[i]];
  }
  if (early_ret) {
    ms_verify_lift_indent(out, indent);
    ms_strbuild_printf(out, "match lv_res_%u with\n", ltmp);
    ms_verify_lift_indent(out, indent);
    ms_strbuild_printf(out, "| .inl lv_ret_%u => return lv_ret_%u\n", ltmp, ltmp);
    ms_verify_lift_indent(out, indent);
    ms_strbuild_append_text(out, "| .inr ");
    emit_tuple_pat(ltmp, k, 0, out);
    ms_strbuild_append_text(out, " => do\n");
    ms_verify_lift_block(c, exit_blk, indent + 1, out);
  } else {
    ms_verify_lift_block(c, exit_blk, indent, out);
  }
}
