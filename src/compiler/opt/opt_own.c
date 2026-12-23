/* compiler/opt/opt_own.c: copy/clone elimination (`opt_copyelim_func`, `opt_copyelim_takes`) and last-use drop hoisting (`opt_lastuse_func`). */
#include "compiler/opt/opt_internal.h"
#include "base/sort.h"

/* ---- copy / clone elimination ---- */

typedef struct CpePos { uint32_t block, index; } CpePos;
typedef struct CpeTaken { uint32_t get, copy, field; } CpeTaken;

static bool cpe_first_after(const MirBlockData *b, MirValue v, uint32_t from, MirOp op, uint32_t *out) {
  for (uint32_t k = from + 1; k < b->insts.len; k++) {
    if (b->insts.ptr[k].op == op && opt_inst_uses(&b->insts.ptr[k], v)) { *out = k; return true; }
  }
  return false;
}

static bool cpe_any_after(const MirBlockData *b, MirValue v, uint32_t from) {
  for (uint32_t k = from + 1; k < b->insts.len; k++) if (opt_inst_uses(&b->insts.ptr[k], v)) return true;
  return false;
}

static bool opt_inst_borrows_inputs(const MirModule *m, const MirFunc *f, const MirInst *inst) {
  if (inst->res == MIR_NONE || inst->nargs == 0) return false;
  MirMode mode = MM_BORROW;
  const MirTy rty = mir_value_ty(f, inst->res);
  if (rty == MIR_PTR || (mir_ty_data(m, rty)->is_opt && mir_opt_elem(m, rty) == MIR_PTR)) return true;
  if (mir_result_mode(m, f, inst, &mode) && (mode == MM_BORROW || mir_result_views(m, f, inst))) return true;
  if (inst->op == MOP_TypeNew && inst->imm.tag == MI_TYPE) {
    const MirTypeDef *td = &m->type_defs.ptr[inst->imm.a];
    for (uint32_t fi = 0; fi < td->nfields; fi++) if (td->fields[fi].borrowed) return true;
  }
  if (inst->op == MOP_AltNew && inst->imm.tag == MI_CASE && inst->imm.a < m->alts.len &&
      inst->imm.b < m->alts.ptr[inst->imm.a].ncases) {
    const MirCaseDef *c = &m->alts.ptr[inst->imm.a].cases[inst->imm.b];
    for (uint32_t fi = 0; fi < c->nfields; fi++) if (c->fields[fi].borrowed) return true;
  }
  return inst->op == MOP_ClosureNew && inst->imm.tag == MI_FUNC && m->funcs.ptr[inst->imm.a].scoped;
}

OptBorrows opt_borrows_of(MsArena *arena, const MirModule *m, const MirFunc *f) {
  OptBorrows br = {MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->values.len + 2), NULL};
  uint32_t *fill = NULL;
  for (uint32_t pass = 0; pass < 2; pass++) {
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirBlockData *blk = &f->blocks.ptr[b];
      for (uint32_t i = 0; i < blk->insts.len; i++) {
        const MirInst *inst = &blk->insts.ptr[i];
        if (inst->op == MOP_Store && inst->nargs >= 2) {
          if (pass == 0) br.start[inst->args[1] + 1]++; else br.list[fill[inst->args[1]]++] = inst->args[0];
          continue;
        }
        if (mir_op_is_call(inst->op) && !(inst->imm.tag == MI_EXT && m->externs.ptr[inst->imm.a].fresh)) {
          for (uint32_t p = 0; p < inst->nargs; p++) {
            const MirTy pty = f->values.ptr[inst->args[p]];
            if (pty != MIR_PTR && mir_ty_data(m, pty)->kind != MK_REF) continue;
            for (uint32_t k = 0; k < inst->nargs; k++)
              if (k != p) { if (pass == 0) br.start[inst->args[k] + 1]++; else br.list[fill[inst->args[k]]++] = inst->args[p]; }
          }
        }
        if (!opt_inst_borrows_inputs(m, f, inst)) continue;
        for (uint32_t k = 0; k < inst->nargs; k++)
          if (pass == 0) br.start[inst->args[k] + 1]++; else br.list[fill[inst->args[k]]++] = inst->res;
      }
      for (uint32_t t = 0; t < mir_term_ntargets(&blk->term); t++) {
        const MirTarget *tg = mir_term_target_const(&blk->term, t);
        const MirBlockData *dest = &f->blocks.ptr[tg->block];
        for (uint32_t k = 0; k < tg->nargs && k < dest->params.len; k++) {
          if (pass == 0) br.start[tg->args[k] + 1]++;
          else br.list[fill[tg->args[k]]++] = dest->params.ptr[k].value;
        }
      }
    }
    if (pass == 0) {
      fill = opt_csr_prefix(arena, br.start, (uint32_t)f->values.len + 1);
      if (br.start[f->values.len + 1] == 0) return br;
      br.list = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirValue, (size_t)br.start[f->values.len + 1] + 1);
    }
  }
  return br;
}

void opt_borrow_hold(const OptBorrows *br, MirValue v, uint32_t nvalues, bool *held, MirValue *stack) {
  __builtin_memset(held, 0, sizeof(bool) * ((size_t)nvalues + 1));
  uint32_t top = 0;
  stack[top++] = v;
  while (top > 0) {
    const MirValue x = stack[--top];
    if (held[x]) continue;
    held[x] = true;
    for (uint32_t k = br->start[x]; k < br->start[x + 1]; k++) stack[top++] = br->list[k];
  }
}

static bool *cpe_view_tainted(MsArena *arena, const MirModule *m, const MirFunc *f) {
  bool *tainted = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)f->values.len + 1), any = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (opt_ext_role(m, inst) == MR_VIEW_RESULT) {
        for (uint32_t k = 0; k < inst->nargs; k++) if (mir_value_ty(f, inst->args[k]) == MIR_PTR) { tainted[inst->args[k]] = any = true; }
      }
      if (inst->res != MIR_NONE && mir_result_views(m, f, inst)) { tainted[inst->res] = any = true; }
    }
  }
  if (!any) return tainted;
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirBlockData *blk = &f->blocks.ptr[b];
      for (uint32_t i = 0; i < blk->insts.len; i++) {
        const MirInst *inst = &blk->insts.ptr[i];
        if (inst->op == MOP_Store && inst->nargs >= 2) {
          if (tainted[inst->args[1]] && !tainted[inst->args[0]]) tainted[inst->args[0]] = changed = true;
          if (tainted[inst->args[0]] && !tainted[inst->args[1]]) tainted[inst->args[1]] = changed = true;
        }
        if (inst->res != MIR_NONE && !tainted[inst->res] && inst->op != MOP_Clone && !mir_op_is_call((MirOp)inst->op)) {
          for (uint32_t k = 0; k < inst->nargs; k++) if (tainted[inst->args[k]]) { tainted[inst->res] = changed = true; break; }
        }
      }
      for (uint32_t t = 0; t < mir_term_ntargets(&blk->term); t++) {
        const MirTarget *tg = mir_term_target_const(&blk->term, t);
        const MirBlockData *dest = &f->blocks.ptr[tg->block];
        for (uint32_t k = 0; k < tg->nargs && k < dest->params.len; k++) {
          if (tainted[tg->args[k]] && !tainted[dest->params.ptr[k].value]) { tainted[dest->params.ptr[k].value] = changed = true; }
        }
      }
    }
  }
  return tainted;
}

static void cpe_clear_alias_cb(void *ctx, MirValue v) { ((MirValue *)ctx)[v] = MIR_NONE; }
static void cpe_clear_bool_cb(void *ctx, MirValue v) { ((bool *)ctx)[v] = false; }

static bool cpe_term_uses_held(const MirTerm *term, const bool *held) {
  if (opt_term_has_val(term) && held[term->value]) return true;
  for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
    const MirTarget *tg = mir_term_target_const(term, t);
    for (uint32_t k = 0; k < tg->nargs; k++) if (held[tg->args[k]]) return true;
  }
  return false;
}

static bool cpe_inst_uses_held(const MirInst *inst, MirValue clone_v, const bool *held) {
  if (mir_drop_plain(inst) && inst->args[0] == clone_v) return false;
  for (uint32_t a = 0; a < inst->nargs; a++) if (held[inst->args[a]]) return true;
  return false;
}

static bool cpe_drop_reaches_use(const MirFunc *f, MirValue root_v, MirValue clone_v,
                                 const bool *held, bool *seen, MirBlock *queue) {
  const uint32_t nb = (uint32_t)f->blocks.len;
  uint32_t head = 0, tail = 0;
  __builtin_memset(seen, 0, sizeof(bool) * ((size_t)nb + 1));
  for (uint32_t b = 0; b < nb; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      const bool drops_root =
          (inst->op == MOP_Drop && inst->nargs > 0 && inst->args[inst->nargs > 1 ? 1u : 0u] == root_v) ||
          (mir_release_is_mask(inst) && inst->nargs > 0 && inst->args[0] == root_v);
      if (!drops_root) continue;
      for (uint32_t k = i + 1; k < blk->insts.len; k++) {
        if (cpe_inst_uses_held(&blk->insts.ptr[k], clone_v, held)) return true;
      }
      if (cpe_term_uses_held(&blk->term, held)) return true;
      for (uint32_t t = 0; t < mir_term_ntargets(&blk->term); t++) {
        const MirBlock s = mir_term_target_const(&blk->term, t)->block;
        if (!seen[s]) { seen[s] = true; queue[tail++] = s; }
      }
    }
  }
  while (head < tail) {
    const MirBlockData *blk = &f->blocks.ptr[queue[head++]];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      if (cpe_inst_uses_held(&blk->insts.ptr[i], clone_v, held)) return true;
    }
    if (cpe_term_uses_held(&blk->term, held)) return true;
    for (uint32_t t = 0; t < mir_term_ntargets(&blk->term); t++) {
      const MirBlock s = mir_term_target_const(&blk->term, t)->block;
      if (!seen[s]) { seen[s] = true; queue[tail++] = s; }
    }
  }
  return false;
}

static bool cpe_alias_stable(MsArena *arena, const MirModule *m, MirFunc *f) {
  const size_t nv = (size_t)f->values.len + 1;
  const MirValue CPE_PERM = UINT32_MAX - 1;
  MirValue *root = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirValue, nv);
  for (size_t v = 0; v < nv; v++) root[v] = MIR_NONE;
  for (uint32_t p = 0; p < f->blocks.ptr[0].params.len; p++) {
    const MirBlockParam bp = f->blocks.ptr[0].params.ptr[p];
    if (bp.mode == MM_BORROW && mir_value_ty(f, bp.value) != MIR_PTR) root[bp.value] = CPE_PERM;
  }
  const MirBits owned = mir_owned_values(arena, m, f, true);
  const bool *tainted = cpe_view_tainted(arena, m, f);
  bool *imm_local = MS_ARENA_NEW_ARRAY(arena, bool, nv);
  MirMode *modes = MS_ARENA_NEW_ARRAY(arena, MirMode, (size_t)opt_max_nargs(f) + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (inst->res == MIR_NONE) continue;
      if (mir_lit_view(inst)) { root[inst->res] = CPE_PERM; continue; }
      const MirTy rty = mir_value_ty(f, inst->res);
      const bool ptr_like = rty == MIR_PTR || (mir_ty_data(m, rty)->is_opt && mir_opt_elem(m, rty) == MIR_PTR);
      if (!(inst->op == MOP_Load && !mir_load_is_take(inst)) && mir_bits_test(&owned, inst->res) && !tainted[inst->res] && !ptr_like) {
        imm_local[inst->res] = true;
      }
    }
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      mir_arg_modes(m, f, inst, modes);
      for (uint32_t k = 0; k < inst->nargs; k++) {
        const MirValue a = inst->args[k];
        if (imm_local[a] &&
            ((modes[k] != MM_BORROW && !mir_drop_plain(inst)) || inst->op == MOP_PtrOf || mir_drop_cond(inst))) {
          imm_local[a] = false;
        }
        if (root[a] == CPE_PERM && (modes[k] != MM_BORROW || inst->op == MOP_Drop || inst->op == MOP_Release)) {
          root[a] = MIR_NONE;
        }
      }
    }
    mir_term_each_value(&blk->term, cpe_clear_bool_cb, imm_local);
  }
  for (uint32_t v = 0; v < f->values.len; v++) if (imm_local[v] && root[v] == MIR_NONE) root[v] = v;
  MirBlock *order = NULL;
  const uint32_t n = mir_rpo(arena, f, &order);
  for (uint32_t k = 0; k < n; k++) {
    const MirBlockData *b = &f->blocks.ptr[order[k]];
    for (uint32_t i = 0; i < b->insts.len; i++) {
      const MirInst *inst = &b->insts.ptr[i];
      if ((inst->op == MOP_TypeGet || (inst->op == MOP_AltGet && !mir_alt_is_tag(inst) && !mir_alt_is_take(inst)) || inst->op == MOP_PtrAdd || (inst->op == MOP_Load && !mir_load_is_take(inst))) &&
          inst->res != MIR_NONE && root[inst->args[0]] != MIR_NONE) {
        root[inst->res] = root[inst->args[0]];
      }
    }
  }
  OptSubst alias = opt_subst_new(arena, (uint32_t)nv);
  for (uint32_t b = 0; b < f->blocks.len; b++)
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      if (inst->op == MOP_Clone && inst->res != MIR_NONE && root[inst->args[0]] != MIR_NONE &&
          mir_is_plain_memory(m, mir_value_ty(f, inst->res), false) &&
          mir_clone_is_pure(m, mir_value_ty(f, inst->res)))
        opt_subst_set(&alias, inst->res, inst->args[0]);
    }
  if (alias.count == 0) return false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      mir_arg_modes(m, f, inst, modes);
      for (uint32_t k = 0; k < inst->nargs; k++) if (alias.to[inst->args[k]] != MIR_NONE && modes[k] != MM_BORROW && !mir_drop_plain(inst)) alias.to[inst->args[k]] = MIR_NONE;
      if (mir_drop_cond(inst)) alias.to[inst->args[1]] = MIR_NONE;
    }
    mir_term_each_value(&f->blocks.ptr[b].term, cpe_clear_alias_cb, alias.to);
  }
  bool *seen = NULL, *held = NULL; MirBlock *queue = NULL; MirValue *stack = NULL; OptBorrows borrows = {0};
  for (bool again = true; again;) {
    again = false;
    for (uint32_t v = 0; v < f->values.len; v++) {
      if (alias.to[v] == MIR_NONE) continue;
      const MirValue src = opt_subst_resolve(&alias, v);
      if (root[src] == CPE_PERM) continue;
      if (seen == NULL) {
        seen = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)f->blocks.len + 1);
        queue = MS_ARENA_NEW_ARRAY_UNINIT(arena, MirBlock, (size_t)f->blocks.len + 1);
        borrows = opt_borrows_of(arena, m, f);
        held = MS_ARENA_NEW_ARRAY(arena, bool, nv);
        stack = MS_ARENA_NEW_ARRAY(arena, MirValue, nv + borrows.start[f->values.len + 1] + 1);
      }
      opt_borrow_hold(&borrows, v, (uint32_t)f->values.len, held, stack);
      if (cpe_drop_reaches_use(f, root[src], v, held, seen, queue)) { alias.to[v] = MIR_NONE; again = true; }
    }
  }
  bool changed = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    MirBlockData *blk = &f->blocks.ptr[b]; uint32_t kept = 0;
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      const bool gone = (inst->op == MOP_Clone && inst->res != MIR_NONE && alias.to[inst->res] != MIR_NONE) || (mir_drop_plain(inst) && alias.to[inst->args[0]] != MIR_NONE);
      changed |= gone;
      if (!gone) blk->insts.ptr[kept++] = *inst;
    }
    blk->insts.len = kept;
  }
  if (changed) opt_subst_apply(f, &alias);
  return changed;
}

typedef struct CpeFlow { MirBits owned; bool *tainted; uint32_t *home; OptBorrows borrows; MirPreds preds; } CpeFlow;

static bool cpe_paths(MsArena *arena, const MirFunc *f, const CpeFlow *fl, uint32_t bc, uint32_t i, MirValue v,
                      const bool *held, bool *seen, CpePos *work, uint32_t *visited, uint32_t *nvisited,
                      CpePos **drops, uint32_t *ndrops, uint32_t *cdrops) {
  uint32_t top = 0; *nvisited = 0;
  work[top++] = (CpePos){bc, i + 1};
  while (top > 0) {
    const CpePos w = work[--top];
    const MirBlockData *blk = &f->blocks.ptr[w.block];
    int scan = 0; uint32_t drop_at = 0;
    for (uint32_t k = w.index; k < blk->insts.len; k++) {
      const MirInst *n = &blk->insts.ptr[k];
      if (mir_drop_plain(n) && n->args[0] == v) { drop_at = k; scan = 1; break; }
      for (uint32_t a = 0; a < n->nargs; a++) if (held[n->args[a]]) { scan = 2; break; }
      if (scan != 0) break;
    }
    if (scan == 2) return false;
    if (scan == 1) { OPT_PUSH(arena, *drops, *ndrops, *cdrops, CpePos, ((CpePos){w.block, drop_at})); continue; }
    bool used = blk->term.kind == MT_RET || (opt_term_has_val(&blk->term) && held[blk->term.value]);
    for (uint32_t t = 0; !used && t < mir_term_ntargets(&blk->term); t++) {
      const MirTarget *tg = mir_term_target_const(&blk->term, t);
      for (uint32_t k = 0; k < tg->nargs && !used; k++) used = held[tg->args[k]];
    }
    if (used) return false;
    for (uint32_t t = 0; t < mir_term_ntargets(&blk->term); t++) {
      const uint32_t s = mir_term_target_const(&blk->term, t)->block;
      if (s == bc || s == fl->home[v]) return false;
      if (!seen[s]) { seen[s] = true; visited[(*nvisited)++] = s; work[top++] = (CpePos){s, 0}; }
    }
  }
  return true;
}

static bool cpe_move_across(MsArena *arena, const MirModule *m, MirFunc *f) {
  const CpeFlow fl = {mir_owned_values(arena, m, f, true), cpe_view_tainted(arena, m, f), opt_def_blocks(arena, f),
                      opt_borrows_of(arena, m, f), mir_preds(arena, f)};
  const size_t nv = (size_t)f->values.len + 1;
  bool *touched = MS_ARENA_NEW_ARRAY(arena, bool, nv), *held = MS_ARENA_NEW_ARRAY(arena, bool, nv);
  OptSubst rename = opt_subst_new(arena, (uint32_t)nv);
  MirValue *stack = MS_ARENA_NEW_ARRAY(arena, MirValue, nv + fl.borrows.start[f->values.len + 1] + 1);
  bool *seen = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)f->blocks.len + 1);
  CpePos *work = MS_ARENA_NEW_ARRAY(arena, CpePos, (size_t)f->blocks.len * 2 + 2);
  uint32_t *visited = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)f->blocks.len + 1);
  bool **dead = opt_dead_flags(arena, f);
  for (uint32_t bc = 0; bc < f->blocks.len; bc++) {
    for (uint32_t i = 0; i < f->blocks.ptr[bc].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[bc].insts.ptr[i];
      if (inst->op != MOP_Clone || inst->res == MIR_NONE || !mir_clone_is_pure(m, mir_value_ty(f, inst->res))) continue;
      const MirValue c = inst->res, v = inst->args[0];
      if (!mir_bits_test(&fl.owned, v) || fl.tainted[v] || touched[v] || touched[c]) continue;
      opt_borrow_hold(&fl.borrows, v, (uint32_t)f->values.len, held, stack);
      uint32_t nvisited = 0, ndrops = 0, cdrops = 0; CpePos *drops = NULL;
      bool ok = cpe_paths(arena, f, &fl, bc, i, v, held, seen, work, visited, &nvisited, &drops, &ndrops, &cdrops) && ndrops != 0;
      for (uint32_t vi = 0; ok && vi < nvisited; vi++)
        for (uint32_t k = 0; ok && k < mir_preds_count(&fl.preds, visited[vi]); k++) {
          const MirBlock p = mir_pred(&fl.preds, visited[vi], k);
          if (p != bc && !seen[p]) ok = false;
        }
      for (uint32_t k = 0; k < nvisited; k++) seen[visited[k]] = false;
      if (!ok) continue;
      touched[v] = touched[c] = true; opt_subst_set(&rename, c, v); dead[bc][i] = true;
      for (uint32_t k = 0; k < ndrops; k++) dead[drops[k].block][drops[k].index] = true;
    }
  }
  if (rename.count == 0) return false;
  opt_sweep_dead(f, dead); opt_subst_apply(f, &rename);
  return true;
}

static bool cpe_unbox_dead_sources(MsArena *arena, MirModule *m, MirFunc *f) {
  if (!opt_func_has_op(f, MOP_AltGet)) return false;
  const bool *tainted = cpe_view_tainted(arena, m, f);
  const uint32_t *uses = mir_use_counts(arena, f);
  const size_t nv = (size_t)f->values.len + 1;
  bool *nd = MS_ARENA_NEW_ARRAY(arena, bool, nv);
  for (uint32_t v = 0; v < f->values.len; v++) nd[v] = mir_needs_drop(m, f->values.ptr[v]);
  const OptBorrows borrows = opt_borrows_of(arena, m, f);
  bool *held = MS_ARENA_NEW_ARRAY(arena, bool, nv);
  MirValue *stack = MS_ARENA_NEW_ARRAY(arena, MirValue, nv + borrows.start[f->values.len + 1] + 1);
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    bool again = true;
    while (again) {
      again = false;
      for (uint32_t gi = 0; gi < b->insts.len && !again; gi++) {
        const MirInst *get = &b->insts.ptr[gi];
        if (get->op != MOP_AltGet || mir_alt_is_tag(get) || mir_alt_is_take(get) || get->res == MIR_NONE) continue;
        const MirAltDef *alt_def = &m->alts.ptr[get->imm.a];
        if (get->imm.c >= 32 || mir_owns(alt_def->borrowed, get->imm.b) ||
            alt_def->cases[get->imm.b].fields[get->imm.c].borrowed) continue;
        const MirValue p = get->res, v = get->args[0];
        if (mir_ty_data(m, f->values.ptr[p])->kind == MK_ARRAY || !mir_clone_is_pure(m, f->values.ptr[p])) continue;
        uint32_t ci = 0, di = 0;
        if (uses[p] != 1 || !nd[p] || tainted[v] || !cpe_first_after(b, p, gi, MOP_Clone, &ci) ||
            !cpe_first_after(b, v, ci, MOP_Drop, &di) || !mir_drop_plain(&b->insts.ptr[di]) ||
            b->insts.ptr[di].args[0] != v) continue;
        OptIdList hoist = {0}; bool ok = true;
        for (uint32_t k = gi + 1; k < b->insts.len && ok; k++) {
          if (!opt_inst_uses(&b->insts.ptr[k], v)) continue;
          if (k > di) { ok = false; break; }
          if (k == ci || k == di) continue;
          const MirInst *n = &b->insts.ptr[k];
          if (n->op == MOP_AltGet && !mir_alt_is_tag(n) && !mir_alt_is_take(n) && n->res != MIR_NONE && !nd[n->res]) opt_id_push(arena, &hoist, k);
          else ok = false;
        }
        if (!ok) continue;
        opt_borrow_hold(&borrows, v, (uint32_t)f->values.len, held, stack);
        held[p] = false;
        if (cpe_term_uses_held(&b->term, held)) ok = false;
        const bool plain_v = mir_is_plain_memory(m, f->values.ptr[v], false);
        for (uint32_t k = ci + 1; k < b->insts.len && ok; k++) {
          if (k == di) continue;
          bool hoisted = false;
          for (uint32_t h = 0; h < hoist.n; h++) hoisted |= hoist.v[h] == k;
          if (hoisted) continue;
          const MirInst *n = &b->insts.ptr[k];
          if (k < di) {
            const uint32_t eff = mir_inst_effects(n);
            if ((eff & MIR_E_FAULTS) != 0 || (!plain_v && (eff & (MIR_E_WRITES | MIR_E_IO | MIR_E_OWNERSHIP)) != 0)) {
              ok = false;
              break;
            }
          }
          for (uint32_t a = 0; a < n->nargs; a++) if (held[n->args[a]]) { ok = false; break; }
        }
        if (!ok) continue;
        const MirImm get_imm = get->imm;
        MirImm take_imm = get_imm; take_imm.i = 1;
        b->insts.ptr[ci].op = MOP_AltGet; b->insts.ptr[ci].imm = take_imm;
        b->insts.ptr[ci].args = mir_args_copy(m, &v, 1); b->insts.ptr[ci].nargs = 1;
        MirInst *out = MS_ARENA_NEW_ARRAY(arena, MirInst, (size_t)b->insts.len + 2);
        uint32_t n = 0;
        for (uint32_t k = 0; k < b->insts.len; k++) {
          bool hoisted = false; for (uint32_t h = 0; h < hoist.n; h++) hoisted |= hoist.v[h] == k;
          if (k == gi) for (uint32_t h = 0; h < hoist.n; h++) out[n++] = b->insts.ptr[hoist.v[h]];
          else if (k == ci) {
            out[n++] = b->insts.ptr[k];
            out[n++] = opt_inst_make(m, MOP_Release, &v, 1, mir_imm_altmask(get_imm.a, get_imm.b, 1u << get_imm.c), MIR_NONE, b->insts.ptr[k].loc);
          } else if (k != di && !hoisted) out[n++] = b->insts.ptr[k];
        }
        opt_block_set_insts(b, out, n);
        changed = again = true;
      }
    }
  }
  return changed;
}

static bool cpe_take_type_fields(MsArena *arena, MirModule *m, MirFunc *f, const bool *tainted, const bool *nd) {
  const uint32_t *uses = mir_use_counts(arena, f);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    uint32_t *gets = NULL; CpeTaken *taken = NULL;
    for (uint32_t di = 0; di < b->insts.len; di++) {
      const MirInst *drop = &b->insts.ptr[di];
      if (!mir_drop_plain(drop)) continue;
      const MirValue v = drop->args[0];
      const MirTyData *vd = mir_ty_data(m, mir_value_ty(f, v));
      if (vd->kind != MK_TYPE || m->type_defs.ptr[vd->id].drop_fn1 != 0 || tainted[v] || cpe_any_after(b, v, di)) continue;
      const MirTypeDef *td = &m->type_defs.ptr[vd->id];
      if (gets == NULL) {
        gets = MS_ARENA_NEW_ARRAY(arena, uint32_t, (size_t)b->insts.len + 1);
        taken = MS_ARENA_NEW_ARRAY(arena, CpeTaken, (size_t)b->insts.len + 1);
      }
      uint32_t ngets = 0; bool ok = true;
      for (uint32_t k = 0; k < di && ok; k++) {
        if (!opt_inst_uses(&b->insts.ptr[k], v)) continue;
        if (b->insts.ptr[k].op != MOP_TypeGet) ok = false; else gets[ngets++] = k;
      }
      if (!ok || ngets == 0) continue;
      for (uint32_t k = gets[0]; k < di && ok; k++) ok = b->insts.ptr[k].op == MOP_TypeGet || b->insts.ptr[k].op == MOP_Clone;
      if (!ok) continue;
      uint32_t n = 0;
      for (uint32_t g = 0; g < ngets; g++) {
        const uint32_t gi = gets[g]; const MirInst *get = &b->insts.ptr[gi]; const MirValue p = get->res; uint32_t ci = 0;
        if (p == MIR_NONE || uses[p] != 1 || !nd[p] || !mir_clone_is_pure(m, f->values.ptr[p]) ||
            !cpe_first_after(b, p, gi, MOP_Clone, &ci) || ci >= di || get->imm.tag != MI_FIELD) continue;
        if (get->imm.b >= td->nfields || td->fields[get->imm.b].borrowed || mir_ty_data(m, f->values.ptr[p])->kind == MK_ARRAY) continue;
        uint32_t same = 0;
        for (uint32_t h = 0; h < ngets; h++) same += b->insts.ptr[gets[h]].imm.tag == MI_FIELD && b->insts.ptr[gets[h]].imm.b == get->imm.b;
        if (same == 1) taken[n++] = (CpeTaken){gi, ci, get->imm.b};
      }
      if (n == 0) continue;
      const uint32_t type = b->insts.ptr[taken[0].get].imm.a, nwords = (m->type_defs.ptr[type].nfields + 31u) / 32u;
      uint32_t inline_word = 0, *words = nwords <= 1 ? &inline_word : MS_ARENA_NEW_ARRAY(arena, uint32_t, nwords);
      for (uint32_t k = 0; k < n; k++) { b->insts.ptr[taken[k].copy].op = MOP_MoveOut; words[taken[k].field / 32u] |= UINT32_C(1) << (taken[k].field % 32u); }
      b->insts.ptr[di].op = MOP_Release; b->insts.ptr[di].imm = mir_type_mask_make(m, type, words, nwords);
      return true;
    }
  }
  return false;
}

bool opt_copyelim_func(MirModule *m, MirFunc *f) {
  if (!opt_func_has_op(f, MOP_Clone)) return false;
  MsArena arena = ms_arena_new();
  bool changed = cpe_alias_stable(&arena, m, f);
  changed |= cpe_move_across(&arena, m, f);
  changed |= cpe_unbox_dead_sources(&arena, m, f);
  ms_arena_free(&arena);
  return changed;
}

bool opt_copyelim_takes(MirModule *m) {
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    if (!opt_func_has_op(f, MOP_Drop)) continue;
    MsArena prep = ms_arena_new();
    const bool *tainted = cpe_view_tainted(&prep, m, f);
    bool *nd = MS_ARENA_NEW_ARRAY(&prep, bool, (size_t)f->values.len + 1);
    for (uint32_t v = 0; v < f->values.len; v++) nd[v] = mir_needs_drop(m, f->values.ptr[v]);
    for (;;) {
      MsArena arena = ms_arena_new();
      const bool took = cpe_take_type_fields(&arena, m, f, tainted, nd);
      ms_arena_free(&arena);
      if (!took) break;
      changed = true;
    }
    ms_arena_free(&prep);
  }
  return changed;
}

/* ---- last-use drop hoisting ---- */

typedef struct LuList { uint64_t *v; uint32_t n, cap; } LuList;
typedef struct LuPos { uint64_t idx; uint32_t after; } LuPos;
typedef struct LuGroup { uint64_t anchor; MirValue *v; uint32_t n, cap; } LuGroup;
typedef struct LuPending { LuGroup *g; uint32_t n, cap; } LuPending;
typedef struct LuVal { LuList uses, term_uses, pending_blocks; bool slot; uint32_t fam_gen; } LuVal;
typedef struct LuBlk { bool *removed; LuPending pending; LuList preds; uint32_t lid_gen, lid, drop_gen, drop_at, cons_gen, cons_at; } LuBlk;
typedef struct LuCtx { MirModule *m; MirFunc *f; MsArena *arena; MirMode *modes; uint32_t nvcap, nbcap, gen; LuVal *val; LuBlk *blk; } LuCtx;
typedef struct LuFamily { MsArena *arena; MirValue *v, *work; uint32_t n, vcap, nwork, wcap; } LuFamily;
typedef struct LuPlace { uint32_t block; LuPos pos; } LuPlace;
typedef struct LuRegBlk { LuPos end, lo, last; bool any, has_last; } LuRegBlk;
typedef struct LuRegion { uint32_t nb, *order; LuRegBlk *rb; } LuRegion;
enum { LU_LIVE_IN = 1, LU_LIVE_OUT = 2, LU_OWNED_IN = 4, LU_OWNED_OUT = 8, LU_CONSUMED = 16 };
typedef struct LuRun { LuCtx *x; MsArena *ca; MirValue v; uint32_t db, di, nexisting, dl; LuFamily fam; uint64_t *existing; LuRegion r; uint8_t *st; } LuRun;
typedef struct LuCand { MirValue v; uint32_t block, inst; } LuCand;

static inline LuPos lu_at(uint32_t i) { return (LuPos){(uint64_t)i + 1, 0}; }
static inline LuPos lu_start(void) { return (LuPos){0, 0}; }
static inline uint32_t lu_blk(uint64_t u) { return (uint32_t)(u >> 32); }
static inline uint32_t lu_idx(uint64_t u) { return (uint32_t)u; }
static inline bool lu_live(const LuCtx *x, uint32_t bi, uint32_t ii) { return !x->blk[bi].removed[ii]; }
static inline uint32_t lu_local(const LuCtx *x, uint32_t b) { return x->blk[b].lid_gen == x->gen ? x->blk[b].lid : MIR_NONE; }
static inline bool lu_is_scalar(const MirModule *m, MirTy t) { return mir_ty_data(m, t)->kind == MK_VOID || mir_is_scalar(m, t); }
static inline bool lu_ret_of(const MirFunc *f, uint32_t bi, MirValue v) { return f->blocks.ptr[bi].term.kind == MT_RET && f->blocks.ptr[bi].term.value == v; }
static inline bool lu_store_view(const LuCtx *x, const MirInst *i, MirValue w) { return i->op == MOP_Store && !mir_store_is_put(i) && i->nargs > 1 && i->args[1] == w && x->val[i->args[0]].slot; }
static inline MirInst lu_drop_inst(MirModule *m, MirValue v, MirLoc loc) { return opt_inst_make(m, MOP_Drop, &v, 1, mir_imm_none(), MIR_NONE, loc); }
static int lu_cmp(LuPos a, LuPos b) { return a.idx != b.idx ? (a.idx < b.idx ? -1 : 1) : (a.after != b.after ? (a.after < b.after ? -1 : 1) : 0); }
static void lu_push(MsArena *a, LuList *l, uint64_t x) { OPT_PUSH(a, l->v, l->n, l->cap, uint64_t, x); }

static void lu_fit(LuCtx *x) {
  if (x->f->values.len > x->nvcap) {
    const uint32_t cap = (uint32_t)(x->f->values.len + x->f->values.len / 2 + 8);
    LuVal *p = ms_arena_alloc_zeroed(x->arena, sizeof(LuVal) * ((size_t)cap + 1), 16);
    if (x->nvcap > 0) __builtin_memcpy(p, x->val, sizeof(LuVal) * x->nvcap);
    x->val = p; x->nvcap = cap;
  }
  if (x->f->blocks.len > x->nbcap) {
    const uint32_t cap = (uint32_t)(x->f->blocks.len + x->f->blocks.len / 2 + 8);
    LuBlk *p = ms_arena_alloc_zeroed(x->arena, sizeof(LuBlk) * ((size_t)cap + 1), 16);
    if (x->nbcap > 0) __builtin_memcpy(p, x->blk, sizeof(LuBlk) * x->nbcap);
    x->blk = p; x->nbcap = cap;
  }
}

static void lu_index(LuCtx *x) {
  MirFunc *f = x->f;
  lu_fit(x);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    x->blk[bi].removed = MS_ARENA_NEW_ARRAY(x->arena, bool, (size_t)b->insts.len + 1);
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *inst = &b->insts.ptr[ii];
      if (inst->op == MOP_Slot && inst->res != MIR_NONE) x->val[inst->res].slot = true;
      for (uint32_t k = 0; k < inst->nargs; k++) lu_push(x->arena, &x->val[inst->args[k]].uses, ((uint64_t)bi << 32) | ii);
    }
    const MirTerm *t = &b->term;
    if (opt_term_has_val(t)) lu_push(x->arena, &x->val[t->value].term_uses, bi);
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      const MirTarget *tg = mir_term_target_const(t, s);
      for (uint32_t a = 0; a < tg->nargs; a++) lu_push(x->arena, &x->val[tg->args[a]].term_uses, bi);
      lu_push(x->arena, &x->blk[tg->block].preds, bi);
    }
  }
  x->modes = MS_ARENA_NEW_ARRAY(x->arena, MirMode, (size_t)opt_max_nargs(f) + 1);
}

static void lu_insert_pending(LuCtx *x, uint32_t bi, LuPos pos, MirValue v) {
  LuPending *p = &x->blk[bi].pending;
  uint32_t lo = 0, hi = p->n;
  while (lo < hi) { const uint32_t m = lo + (hi - lo) / 2; if (p->g[m].anchor < pos.idx) lo = m + 1; else hi = m; }
  if (lo == p->n || p->g[lo].anchor != pos.idx) {
    if (p->n == p->cap) p->g = opt_grow(x->arena, p->g, p->n, &p->cap, sizeof(LuGroup));
    __builtin_memmove(&p->g[lo + 1], &p->g[lo], sizeof(LuGroup) * (p->n - lo));
    p->g[lo] = (LuGroup){pos.idx, NULL, 0, 0}; p->n++;
  }
  LuGroup *g = &p->g[lo];
  if (g->n == g->cap) g->v = opt_grow(x->arena, g->v, g->n, &g->cap, sizeof(MirValue));
  const uint32_t at = pos.after < g->n ? pos.after : g->n;
  __builtin_memmove(&g->v[at + 1], &g->v[at], sizeof(MirValue) * (g->n - at));
  g->v[at] = v; g->n++;
  LuList *pb = &x->val[v].pending_blocks;
  for (uint32_t i = 0; i < pb->n; i++) if (pb->v[i] == bi) return;
  lu_push(x->arena, pb, bi);
}

static void lu_apply(LuCtx *x) {
  for (uint32_t bi = 0; bi < x->f->blocks.len; bi++) {
    MirBlockData *b = &x->f->blocks.ptr[bi]; const LuPending *p = &x->blk[bi].pending;
    bool any_rem = false; for (uint32_t k = 0; k < b->insts.len; k++) any_rem |= x->blk[bi].removed[k];
    if (p->n == 0 && !any_rem) continue;
    uint32_t total = (uint32_t)b->insts.len; for (uint32_t gi = 0; gi < p->n; gi++) total += p->g[gi].n;
    MirInst *out = MS_ARENA_NEW_ARRAY(x->arena, MirInst, total);
    const uint32_t lead = bi == 0 ? mir_entry_insert_at(x->f) : 0;
    uint32_t n = 0, gi = 0;
    if (lead != 0) out[n++] = b->insts.ptr[0];
    for (; gi < p->n && p->g[gi].anchor <= lead; gi++)
      for (uint32_t d = 0; d < p->g[gi].n; d++) out[n++] = lu_drop_inst(x->m, p->g[gi].v[d], b->term_loc);
    for (uint32_t k = lead; k < b->insts.len; k++) {
      const MirInst inst = b->insts.ptr[k];
      if (!x->blk[bi].removed[k]) out[n++] = inst;
      if (gi < p->n && p->g[gi].anchor == (uint64_t)k + 1) {
        for (uint32_t d = 0; d < p->g[gi].n; d++) out[n++] = lu_drop_inst(x->m, p->g[gi].v[d], inst.loc);
        gi++;
      }
    }
    opt_block_set_insts(b, out, n);
  }
}

static void lu_add(LuCtx *x, LuFamily *fam, MirValue r) {
  if (x->val[r].fam_gen == x->gen) return;
  x->val[r].fam_gen = x->gen;
  OPT_PUSH(fam->arena, fam->v, fam->n, fam->vcap, MirValue, r);
  OPT_PUSH(fam->arena, fam->work, fam->nwork, fam->wcap, MirValue, r);
}

static void lu_family(LuCtx *x, MsArena *ca, LuFamily *fam, MirValue v, uint32_t param_of) {
  const MirModule *m = x->m; const MirFunc *f = x->f;
  *fam = (LuFamily){.arena = ca};
  lu_add(x, fam, v);
  if (param_of != MIR_NONE) {
    const MirBlockData *pb = &f->blocks.ptr[param_of];
    for (uint32_t k = 0; k < pb->params.len; k++) if (pb->params.ptr[k].value != v && !lu_is_scalar(m, f->values.ptr[pb->params.ptr[k].value])) lu_add(x, fam, pb->params.ptr[k].value);
  }
  while (fam->nwork > 0) {
    const MirValue w = fam->work[--fam->nwork]; const LuVal *vw = &x->val[w];
    for (uint32_t k = 0; k < vw->uses.n; k++) {
      const uint32_t bi = lu_blk(vw->uses.v[k]), ii = lu_idx(vw->uses.v[k]);
      if (!lu_live(x, bi, ii)) continue;
      const MirInst *i = &f->blocks.ptr[bi].insts.ptr[ii];
      if (i->op == MOP_Drop || i->op == MOP_Clone) continue;
      if (mir_op_is_call(i->op)) {
        const bool fresh = i->imm.tag == MI_EXT && m->externs.ptr[i->imm.a].fresh;
        if (!fresh) for (uint32_t a = 0; a < i->nargs; a++) if (x->val[i->args[a]].slot) lu_add(x, fam, i->args[a]);
        MirMode mode = MM_MOVE;
        const bool borrowed = (mir_result_mode(m, f, i, &mode) && mode == MM_BORROW && (mir_call_fn(i) || mir_call_method(i) || mir_call_ind(i))) || mir_result_views(m, f, i);
        if (((mir_call_ext(i) && !fresh) || borrowed) && i->res != MIR_NONE && !lu_is_scalar(m, f->values.ptr[i->res])) lu_add(x, fam, i->res);
        const MirTy rty = i->res != MIR_NONE ? f->values.ptr[i->res] : MIR_VOID;
        const bool is_ptr_res = rty == MIR_PTR || (mir_ty_data(m, rty)->is_opt && mir_opt_elem(m, rty) == MIR_PTR);
        if ((mir_call_fn(i) || mir_call_method(i) || mir_call_ind(i)) && is_ptr_res) lu_add(x, fam, i->res);
      } else if (lu_store_view(x, i, w)) lu_add(x, fam, i->args[0]);
      else if (i->res != MIR_NONE && (!lu_is_scalar(m, f->values.ptr[i->res]) || f->values.ptr[i->res] == MIR_PTR || (mir_ty_data(m, f->values.ptr[i->res])->is_opt && mir_opt_elem(m, f->values.ptr[i->res]) == MIR_PTR) || i->op == MOP_PtrOf || i->op == MOP_PtrField || i->op == MOP_PtrAdd)) lu_add(x, fam, i->res);
    }
    for (uint32_t k = 0; k < vw->term_uses.n; k++) {
      const MirTerm *t = &f->blocks.ptr[vw->term_uses.v[k]].term;
      for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
        const MirTarget *tg = mir_term_target_const(t, s);
        for (uint32_t a = 0; a < tg->nargs; a++) if (tg->args[a] == w) lu_add(x, fam, f->blocks.ptr[tg->block].params.ptr[a].value);
      }
    }
  }
}

static bool lu_edge_consumes(const MirFunc *f, uint32_t bi, uint32_t slot, MirValue v) {
  const MirTarget *tg = mir_term_target_const(&f->blocks.ptr[bi].term, slot);
  for (uint32_t k = 0; k < tg->nargs; k++) if (tg->args[k] == v && f->blocks.ptr[tg->block].params.ptr[k].mode == MM_MOVE) return true;
  return false;
}

static void lu_add_edge(LuCtx *x, MirValue v, uint32_t pred, uint32_t slot) {
  MirModule *m = x->m; MirFunc *f = x->f;
  const MirBlock dest = mir_term_target(&f->blocks.ptr[pred].term, slot)->block;
  const MirLoc loc = f->blocks.ptr[pred].term_loc;
  const uint32_t np = (uint32_t)f->blocks.ptr[dest].params.len;
  MirTy *tys = MS_ARENA_NEW_ARRAY(x->arena, MirTy, np + 1);
  uint8_t *modes = MS_ARENA_NEW_ARRAY(x->arena, uint8_t, np + 1);
  for (uint32_t k = 0; k < np; k++) { tys[k] = f->values.ptr[f->blocks.ptr[dest].params.ptr[k].value]; modes[k] = f->blocks.ptr[dest].params.ptr[k].mode; }
  const MirBlock nbk = mir_new_block(f); lu_fit(x);
  lu_push(x->arena, &x->blk[nbk].preds, pred);
  for (uint32_t k = 0; k < x->blk[dest].preds.n; k++) if (x->blk[dest].preds.v[k] == pred) { x->blk[dest].preds.v[k] = nbk; break; }
  MirValue *fwd = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, np + 1);
  for (uint32_t k = 0; k < np; k++) {
    const MirValue val = mir_new_value(f, tys[k]); lu_fit(x);
    lu_push(x->arena, &x->val[val].term_uses, nbk);
    mir_block_param_list_push(&f->blocks.ptr[nbk].params, (MirBlockParam){val, modes[k]});
    fwd[k] = val;
  }
  MirBlockData *nb = &f->blocks.ptr[nbk];
  mir_inst_list_push(&nb->insts, lu_drop_inst(m, v, loc));
  x->blk[nbk].removed = MS_ARENA_NEW_ARRAY(x->arena, bool, 1);
  lu_push(x->arena, &x->val[v].uses, ((uint64_t)nbk << 32) | 0);
  opt_term_set_br(&nb->term, (MirTarget){dest, fwd, np}); nb->term_loc = loc;
  mir_term_target(&f->blocks.ptr[pred].term, slot)->block = nbk;
}

static void lu_note_use(LuRegion *r, uint32_t l, LuPos p) {
  LuRegBlk *rb = &r->rb[l];
  if (lu_cmp(p, rb->end) >= 0) return;
  rb->any = true;
  if (lu_cmp(p, rb->lo) >= 0 && (!rb->has_last || lu_cmp(p, rb->last) > 0)) { rb->last = p; rb->has_last = true; }
}

static void lu_enter(LuRun *run, uint32_t *stack, uint32_t *nstack, uint32_t b) {
  if (run->x->blk[b].lid_gen != run->x->gen) { run->x->blk[b].lid_gen = run->x->gen; run->r.order[run->r.nb++] = b; stack[(*nstack)++] = b; }
}

static bool lu_candidate(LuCtx *x, MirValue v, uint32_t db, uint32_t di) {
  MsArena ca = ms_arena_new();
  LuRun run = {.x = x, .ca = &ca, .v = v, .db = db, .di = di};
  x->gen++; lu_fit(x);
  lu_family(x, &ca, &run.fam, v, di == MIR_NONE ? db : MIR_NONE);
  bool leaks = false;
  for (uint32_t fi = 0; !leaks && fi < run.fam.n; fi++) {
    const MirValue w = run.fam.v[fi]; const LuList *u = &x->val[w].uses;
    for (uint32_t k = 0; k < u->n; k++) {
      const uint32_t bi = lu_blk(u->v[k]), ii = lu_idx(u->v[k]);
      if (!lu_live(x, bi, ii)) continue;
      const MirInst *i = &x->f->blocks.ptr[bi].insts.ptr[ii];
      if (i->op == MOP_Store && (w == v || !lu_store_view(x, i, w)) && i->nargs > 1 && i->args[1] == w && (w != v || !mir_store_is_put(i))) { leaks = true; break; }
      if (mir_drop_cond(i) || i->op == MOP_ClosureNew || (i->op == MOP_IfaceNew && !mir_iface_is_borrow(i) && !mir_iface_is_own(i) && !mir_iface_is_is(i))) { leaks = true; break; }
    }
  }
  if (!leaks) {
    const LuList *u = &x->val[v].uses;
    run.existing = MS_ARENA_NEW_ARRAY(&ca, uint64_t, u->n + 1);
    for (uint32_t k = 0; k < u->n; k++) {
      const uint32_t bi = lu_blk(u->v[k]), ii = lu_idx(u->v[k]);
      if (!lu_live(x, bi, ii)) continue;
      const MirInst *i = &x->f->blocks.ptr[bi].insts.ptr[ii]; LuBlk *b = &x->blk[bi];
      if (mir_drop_plain(i)) { run.existing[run.nexisting++] = u->v[k]; if (b->drop_gen != x->gen || ii < b->drop_at) { b->drop_gen = x->gen; b->drop_at = ii; } continue; }
      mir_arg_modes(x->m, x->f, i, x->modes);
      bool cons = false; for (uint32_t a = 0; a < i->nargs; a++) cons |= i->args[a] == v && x->modes[a] == MM_MOVE;
      if (cons && (b->cons_gen != x->gen || ii < b->cons_at)) { b->cons_gen = x->gen; b->cons_at = ii; }
    }
  }
  if (run.nexisting == 0) { ms_arena_free(&ca); return false; }
  /* walk region */
  run.r.order = MS_ARENA_NEW_ARRAY_UNINIT(&ca, uint32_t, x->f->blocks.len + 1);
  uint32_t *stack = MS_ARENA_NEW_ARRAY_UNINIT(&ca, uint32_t, x->f->blocks.len + 1), nstack = 0;
  run.r.order[run.r.nb++] = db; x->blk[db].lid_gen = x->gen;
  for (uint32_t fi = 0; fi < run.fam.n; fi++) {
    const LuVal *vw = &x->val[run.fam.v[fi]];
    for (uint32_t k = 0; k < vw->uses.n; k++) {
      const uint32_t bi = lu_blk(vw->uses.v[k]), ii = lu_idx(vw->uses.v[k]);
      const MirInst *i = &x->f->blocks.ptr[bi].insts.ptr[ii];
      if (lu_live(x, bi, ii) && !(mir_drop_plain(i) && i->args[0] == v)) lu_enter(&run, stack, &nstack, bi);
    }
    for (uint32_t k = 0; k < vw->pending_blocks.n; k++) lu_enter(&run, stack, &nstack, (uint32_t)vw->pending_blocks.v[k]);
    for (uint32_t k = 0; k < vw->term_uses.n; k++) lu_enter(&run, stack, &nstack, (uint32_t)vw->term_uses.v[k]);
  }
  while (nstack > 0) {
    const LuList *preds = &x->blk[stack[--nstack]].preds;
    for (uint32_t k = 0; k < preds->n; k++) {
      const uint32_t p = (uint32_t)preds->v[k];
      if (p == 0 && db != 0) { ms_arena_free(&ca); return false; }
      if (p != db && x->blk[p].drop_gen != x->gen && x->blk[p].cons_gen != x->gen) lu_enter(&run, stack, &nstack, p);
    }
  }
  ms_sort((uint8_t *)run.r.order, run.r.nb, sizeof(uint32_t), opt_cmp_u32, NULL);
  const uint32_t nb = run.r.nb;
  for (uint32_t l = 0; l < nb; l++) x->blk[run.r.order[l]].lid = l;
  run.dl = x->blk[db].lid;
  /* fill uses */
  run.r.rb = MS_ARENA_NEW_ARRAY(&ca, LuRegBlk, nb);
  for (uint32_t l = 0; l < nb; l++) {
    const uint32_t bi = run.r.order[l];
    run.r.rb[l].end = x->blk[bi].drop_gen == x->gen ? lu_at(x->blk[bi].drop_at) : (LuPos){UINT64_MAX, UINT32_MAX};
    run.r.rb[l].lo = bi == db ? lu_at(di == MIR_NONE ? 0 : di + 1) : lu_start();
    run.r.rb[l].last = lu_start();
  }
  for (uint32_t fi = 0; fi < run.fam.n; fi++) {
    const MirValue w = run.fam.v[fi]; const LuVal *vw = &x->val[w];
    for (uint32_t k = 0; k < vw->uses.n; k++) {
      const uint32_t bi = lu_blk(vw->uses.v[k]), ii = lu_idx(vw->uses.v[k]), l = lu_local(x, bi);
      if (lu_live(x, bi, ii) && l != MIR_NONE && !(mir_drop_plain(&x->f->blocks.ptr[bi].insts.ptr[ii]) && x->f->blocks.ptr[bi].insts.ptr[ii].args[0] == v)) lu_note_use(&run.r, l, lu_at(ii));
    }
    for (uint32_t k = 0; k < vw->pending_blocks.n; k++) {
      const uint32_t bi = (uint32_t)vw->pending_blocks.v[k], l = lu_local(x, bi); const LuPending *p = &x->blk[bi].pending;
      for (uint32_t gi = 0; l != MIR_NONE && gi < p->n; gi++)
        for (uint32_t d = 0; d < p->g[gi].n; d++) if (p->g[gi].v[d] == w) lu_note_use(&run.r, l, (LuPos){p->g[gi].anchor, d + 1});
    }
  }
  /* liveness */
  run.st = MS_ARENA_NEW_ARRAY(&ca, uint8_t, nb);
  for (bool again = true; again;) {
    again = false;
    for (uint32_t l = nb; l-- > 0;) {
      const uint32_t bi = run.r.order[l]; bool out = false;
      if (x->blk[bi].drop_gen != x->gen) {
        const MirTerm *t = &x->f->blocks.ptr[bi].term;
        for (uint32_t s = 0; s < mir_term_ntargets(t) && !out; s++) {
          const MirTarget *tg = mir_term_target_const(t, s);
          for (uint32_t a = 0; a < tg->nargs && !out; a++) out = x->val[tg->args[a]].fam_gen == x->gen;
          const uint32_t sl = lu_local(x, tg->block);
          out |= sl != MIR_NONE && (run.st[sl] & LU_LIVE_IN) != 0;
        }
      }
      const bool inn = l != run.dl && (out || run.r.rb[l].any || lu_ret_of(x->f, bi, v));
      const uint8_t bits = (uint8_t)((inn ? LU_LIVE_IN : 0) | (out ? LU_LIVE_OUT : 0));
      if ((run.st[l] & (LU_LIVE_IN | LU_LIVE_OUT)) != bits) { run.st[l] = (uint8_t)((run.st[l] & ~(LU_LIVE_IN | LU_LIVE_OUT)) | bits); again = true; }
    }
  }
  /* ownership */
  for (uint32_t l = 0; l < nb; l++) if (x->blk[run.r.order[l]].cons_gen == x->gen || lu_ret_of(x->f, run.r.order[l], v)) run.st[l] |= LU_CONSUMED;
  if (!(run.st[run.dl] & LU_CONSUMED) && x->blk[db].drop_gen != x->gen) run.st[run.dl] |= LU_OWNED_OUT;
  for (bool again = true; again;) {
    again = false;
    for (uint32_t l = 0; l < nb; l++) {
      const uint32_t bi = run.r.order[l]; bool inn = false;
      const LuList *preds = &x->blk[bi].preds;
      for (uint32_t k = 0; l != run.dl && !inn && k < preds->n; k++) {
        const uint32_t pb = (uint32_t)preds->v[k], pl = lu_local(x, pb);
        if (pl == MIR_NONE || !(run.st[pl] & LU_OWNED_OUT)) continue;
        const MirTerm *pt = &x->f->blocks.ptr[pb].term;
        for (uint32_t s = 0; !inn && s < mir_term_ntargets(pt); s++) {
          if (mir_term_target_const(pt, s)->block == bi && !lu_edge_consumes(x->f, pb, s, v)) inn = true;
        }
      }
      const bool out = (inn || l == run.dl) && !(run.st[l] & LU_CONSUMED) && x->blk[bi].drop_gen != x->gen;
      const uint8_t bits = (uint8_t)((inn ? LU_OWNED_IN : 0) | (out ? LU_OWNED_OUT : 0));
      if ((run.st[l] & (LU_OWNED_IN | LU_OWNED_OUT)) != bits) { run.st[l] = (uint8_t)((run.st[l] & ~(LU_OWNED_IN | LU_OWNED_OUT)) | bits); again = true; }
    }
  }
  for (uint32_t l = 0; l < nb; l++) {
    if (l == run.dl || !(run.st[l] & LU_OWNED_IN)) continue;
    const uint32_t bi = run.r.order[l];
    const LuList *preds = &x->blk[bi].preds;
    for (uint32_t k = 0; k < preds->n; k++) {
      const uint32_t pb = (uint32_t)preds->v[k], pl = lu_local(x, pb);
      if (pl == MIR_NONE || !(run.st[pl] & LU_OWNED_OUT)) { ms_arena_free(&ca); return false; }
      const MirTerm *pt = &x->f->blocks.ptr[pb].term;
      for (uint32_t s = 0; s < mir_term_ntargets(pt); s++) {
        if (mir_term_target_const(pt, s)->block == bi && lu_edge_consumes(x->f, pb, s, v)) { ms_arena_free(&ca); return false; }
      }
    }
  }
  /* plan & commit */
  uint32_t total_succ = 0, nplace = 0, nedges = 0;
  for (uint32_t l = 0; l < nb; l++) total_succ += mir_term_ntargets(&x->f->blocks.ptr[run.r.order[l]].term);
  LuPlace *place = MS_ARENA_NEW_ARRAY(&ca, LuPlace, (size_t)nb + 1);
  uint64_t *edges = MS_ARENA_NEW_ARRAY(&ca, uint64_t, (size_t)total_succ + 1);
  for (uint32_t l = 0; l < nb; l++) {
    const uint32_t bi = run.r.order[l];
    if (!(l == run.dl || (run.st[l] & (LU_OWNED_IN | LU_LIVE_IN)) == (LU_OWNED_IN | LU_LIVE_IN)) || (run.st[l] & LU_CONSUMED)) continue;
    if (!(run.st[l] & LU_LIVE_OUT)) {
      const uint8_t tk = x->f->blocks.ptr[bi].term.kind;
      if (tk != MT_FAULT && tk != MT_UNREACHABLE) {
        if (run.r.rb[l].has_last) place[nplace++] = (LuPlace){bi, run.r.rb[l].last};
        else if (bi == db) place[nplace++] = (LuPlace){bi, di == MIR_NONE ? lu_start() : lu_at(di)};
      }
      continue;
    }
    const MirTerm *t = &x->f->blocks.ptr[bi].term;
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      const uint32_t sl = lu_local(x, mir_term_target_const(t, s)->block);
      if (!(sl != MIR_NONE && (run.st[sl] & LU_LIVE_IN)) && !lu_edge_consumes(x->f, bi, s, v)) edges[nedges++] = ((uint64_t)bi << 32) | s;
    }
  }
  for (uint32_t k = 0; k < run.nexisting; k++) x->blk[lu_blk(run.existing[k])].removed[lu_idx(run.existing[k])] = true;
  for (uint32_t k = 0; k < nplace; k++) lu_insert_pending(x, place[k].block, place[k].pos, v);
  for (uint32_t k = 0; k < nedges; k++) lu_add_edge(x, v, lu_blk(edges[k]), lu_idx(edges[k]));
  ms_arena_free(&ca);
  return true;
}

static bool lu_unw_reaches_drop(const LuCtx *x, MirValue v, uint32_t db, uint32_t start) {
  const uint32_t nb = (uint32_t)x->f->blocks.len;
  const LuList *u = &x->val[v].uses;
  bool any_drop = false;
  for (uint32_t k = 0; k < u->n; k++) {
    const uint32_t bi = lu_blk(u->v[k]), ii = lu_idx(u->v[k]);
    if (lu_live(x, bi, ii) && mir_drop_plain(&x->f->blocks.ptr[bi].insts.ptr[ii])) { any_drop = true; break; }
  }
  if (!any_drop || start == db) return false;
  MsArena tmp = ms_arena_new();
  bool *vis = MS_ARENA_NEW_ARRAY(&tmp, bool, nb + 1);
  uint32_t *stk = MS_ARENA_NEW_ARRAY_UNINIT(&tmp, uint32_t, nb + 1), top = 0;
  vis[db] = true; vis[start] = true; stk[top++] = start;
  while (top > 0) {
    const uint32_t bi = stk[--top];
    const MirTerm *t = &x->f->blocks.ptr[bi].term;
    for (uint32_t s = 0; s < mir_term_ntargets(t); s++) {
      const uint32_t to = mir_term_target_const(t, s)->block;
      if (to < nb && !vis[to]) { vis[to] = true; stk[top++] = to; }
    }
  }
  bool reaches = false;
  for (uint32_t k = 0; k < u->n && !reaches; k++) {
    const uint32_t bi = lu_blk(u->v[k]), ii = lu_idx(u->v[k]);
    if (bi < nb && vis[bi] && bi != db && lu_live(x, bi, ii) && mir_drop_plain(&x->f->blocks.ptr[bi].insts.ptr[ii])) {
      reaches = true;
    }
  }
  ms_arena_free(&tmp);
  return reaches;
}

static bool lu_inst_may_unwind(const MirModule *m, const MirFunc *f, const MirInst *in) {
  if (in->op == MOP_Chk) return true;
  if (in->op == MOP_Clone) return in->res != MIR_NONE && mir_clone_can_unwind(m, f->values.ptr[in->res]);
  if (in->op != MOP_Call) return false;
  if (mir_call_ext(in)) {
    const MirExtern *e = &m->externs.ptr[in->imm.a];
    return e->role != MR_UNWINDING && !e->leaf && !e->noreturn;
  }
  return true;
}

static bool lu_adjust_unwind_cand(const LuCtx *x, MirValue v, uint32_t *db, uint32_t *di) {
  const MirBlockData *b = &x->f->blocks.ptr[*db];
  if (*di == MIR_NONE) {
    /* An inlined call's join block carries its return value in a block param
     * before checking msrt_unwinding(); skip if undef on the unwind branch. */
    for (uint32_t k = 0; k < b->insts.len; k++) {
      const MirInst *in = &b->insts.ptr[k];
      if ((mir_call_ext(in) && x->m->externs.ptr[in->imm.a].role == MR_UNWINDING) || in->op == MOP_FaultSite) {
        if (b->term.kind == MT_CONDBR && b->term.value == in->res && lu_unw_reaches_drop(x, v, *db, b->term.a.block)) {
          return true;
        }
        return false;
      }
      if (lu_inst_may_unwind(x->m, x->f, in)) break;
    }
    return true;
  }
  bool saw_unw = false, matches_term = false, used_in_blk = false;
  for (uint32_t k = *di + 1; k < b->insts.len; k++) {
    const MirInst *in = &b->insts.ptr[k];
    if ((mir_call_ext(in) && x->m->externs.ptr[in->imm.a].role == MR_UNWINDING) || in->op == MOP_FaultSite) {
      saw_unw = true;
      if (b->term.kind == MT_CONDBR && b->term.value == in->res) matches_term = true;
    } else if (!saw_unw && lu_inst_may_unwind(x->m, x->f, in)) {
      return true;
    }
    for (uint32_t a = 0; a < in->nargs; a++) used_in_blk |= in->args[a] == v;
  }
  if (!saw_unw) return true;
  if (matches_term && lu_unw_reaches_drop(x, v, *db, b->term.a.block)) return true;
  if (!matches_term || used_in_blk) return false;
  if (b->term.value == v) return false;
  for (uint32_t s = 0; s < mir_term_ntargets(&b->term); s++) {
    const MirTarget *tg = mir_term_target_const(&b->term, s);
    for (uint32_t a = 0; a < tg->nargs; a++) if (tg->args[a] == v) return false;
  }
  const uint32_t ok_blk = b->term.b.block;
  if (ok_blk == *db || x->blk[ok_blk].preds.n != 1 || x->f->blocks.ptr[ok_blk].params.len != 0) return false;
  *db = ok_blk;
  *di = MIR_NONE;
  return true;
}

bool opt_lastuse_func(MirModule *m, MirFunc *f) {
  if (f->blocks.len == 0) return false;
  MsArena arena = ms_arena_new();
  bool *dropped = MS_ARENA_NEW_ARRAY(&arena, bool, (size_t)f->values.len + 1), changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++)
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) if (mir_drop_plain(&f->blocks.ptr[bi].insts.ptr[ii])) dropped[f->blocks.ptr[bi].insts.ptr[ii].args[0]] = true;
  LuCand *cands = NULL; uint32_t n = 0, cap = 0;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t k = 0; k < b->params.len; k++) {
      const MirValue p = b->params.ptr[k].value; const MirTy t = f->values.ptr[p];
      if (b->params.ptr[k].mode == MM_MOVE && dropped[p] && mir_is_plain_memory(m, t, false) && mir_needs_drop(m, t)) OPT_PUSH(&arena, cands, n, cap, LuCand, ((LuCand){p, bi, MIR_NONE}));
    }
    for (uint32_t ii = 0; ii < b->insts.len; ii++) {
      const MirInst *inst = &b->insts.ptr[ii]; MirMode mode = MM_BORROW;
      if (inst->res == MIR_NONE || !dropped[inst->res] ||
          (inst->op == MOP_Const && inst->imm.tag == MI_NONE && inst->imm.a != 0) ||
          !mir_result_mode(m, f, inst, &mode) || mode != MM_MOVE) continue;
      const MirTy t = f->values.ptr[inst->res];
      if (mir_is_plain_memory(m, t, false) && mir_needs_drop(m, t)) OPT_PUSH(&arena, cands, n, cap, LuCand, ((LuCand){inst->res, bi, ii}));
    }
  }
  if (n > 0) {
    LuCtx x = {.m = m, .f = f, .arena = &arena};
    lu_index(&x);
    for (uint32_t k = n; k-- > 0;) {
      uint32_t db = cands[k].block, di = cands[k].inst;
      if (lu_adjust_unwind_cand(&x, cands[k].v, &db, &di)) changed |= lu_candidate(&x, cands[k].v, db, di);
    }
    lu_apply(&x);
  }
  ms_arena_free(&arena);
  return changed;
}
