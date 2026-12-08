/* compiler/mir/mir_elab.c: drop elaboration: scope markers, move-state dataflow driver, and flag params. */
#include "compiler/mir/mir_elab.h"
#include "compiler/mir/mir_print.h"
#include <stdio.h>

#include "base/env.h"
#include "base/fatal.h"
#include "base/parallel.h"
#include "base/sort.h"

/* ---- implicit owners (formerly mir_elab_implicit.c) ---- */

static MirBits named_values(MsArena *ma, const MirFunc *func) {
  MirBits named = mir_bits_new(ma, (uint32_t)func->values.len + 1);
  uint32_t *here = MS_ARENA_NEW_ARRAY(ma, uint32_t, (size_t)func->values.len + 1);
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    const uint32_t stamp = (uint32_t)b + 1;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *inst = &insts->ptr[i];
      const bool marker = inst->op == MOP_ScopeOwn || inst->op == MOP_ScopeMark || inst->op == MOP_ScopeUnpin ||
                          inst->op == MOP_OptView || inst->op == MOP_AltPlain;
      for (uint32_t a = 0; a < inst->nargs; a++) {
        if (inst->op == MOP_ScopeDisown) {
          here[inst->args[a]] = stamp;
        }
        if (marker || (inst->op == MOP_Put && here[inst->args[a]] != stamp)) {
          mir_bits_set(&named, inst->args[a]);
        }
      }
    }
    MirTerm *term = &func->blocks.ptr[b].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirTarget *edge = mir_term_target_const(term, t);
      for (uint32_t a = 0; a < edge->nargs; a++) {
        if (here[edge->args[a]] != stamp) {
          mir_bits_set(&named, edge->args[a]);
        }
      }
    }
    if (term->value != MIR_NONE && term->kind == MT_RET && here[term->value] != stamp) {
      mir_bits_set(&named, term->value);
    }
  }
  return named;
}

static void own_implicit(const ElCx *cx, MirModule *module, MirFunc *func, const MirBlock *order, uint32_t norder,
                         const MirPreds *preds) {
  if (cx->nscopes == 0) {
    return;
  }
  MirBits named = named_values(cx->ma, func);
  int64_t *exit_scope = MS_ARENA_NEW_ARRAY(cx->ma, int64_t, func->blocks.len + 1);
  bool *seen = MS_ARENA_NEW_ARRAY(cx->ma, bool, func->blocks.len + 1);
  for (uint32_t k = 0; k < norder; k++) {
    const MirBlock b = order[k];
    int64_t current = -1;
    for (uint32_t p = 0; b != 0 && p < mir_preds_count(preds, b); p++) {
      const MirBlock from = mir_pred(preds, b, p);
      if (seen[from]) {
        current = exit_scope[from];
        break;
      }
    }
    MirInstList old = func->blocks.ptr[b].insts;
    MirInstList fresh = {0};
    for (size_t i = 0; i < old.len; i++) {
      const MirInst inst = old.ptr[i];
      mir_inst_list_push(&fresh, inst);
      if (inst.op == MOP_ScopeBegin) {
        current = (int64_t)inst.imm.a;
      } else if (inst.op == MOP_ScopeEnd) {
        current = inst.imm.a < cx->nscopes && cx->has_parent[inst.imm.a] ? cx->parent[inst.imm.a] : -1;
      }
      MirMode mode = MM_BORROW;
      if (current < 0 || inst.res == MIR_NONE || mir_bits_test(&named, inst.res) ||
          !mir_needs_drop(module, mir_value_ty(func, inst.res)) || !mir_result_mode(module, func, &old.ptr[i], &mode) ||
          mode != MM_MOVE) {
        continue;
      }
      const MirValue arg = inst.res;
      const MirImm own = {.tag = MI_SCOPE, .a = (uint32_t)current, .b = 0};
      mir_inst_list_push(&fresh, mir_inst(MOP_ScopeOwn, own, MIR_NONE, inst.loc, mir_args_copy(module, &arg, 1), 1));
    }
    mir_block_set_insts(&func->blocks.ptr[b], &fresh);
    exit_scope[b] = current;
    seen[b] = true;
  }
}

/* ---- scope tags (formerly mir_elab_tags.c) ---- */

static void list_remove(MirIdList *list, MirValue value) {
  size_t kept = 0;
  for (size_t index = 0; index < list->len; index++) {
    if (list->ptr[index] != value) {
      list->ptr[kept++] = list->ptr[index];
    }
  }
  mir_idlist_truncate(list, kept);
}

static void read_scopes(ElCx *cx, const MirFunc *func) {
  uint32_t top = 0;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *inst = &insts->ptr[i];
      const bool s = inst->op == MOP_ScopeBegin || inst->op == MOP_ScopeOwn || inst->op == MOP_ScopeEnd;
      if (s && inst->imm.a + 1 > top) {
        top = inst->imm.a + 1;
      }
    }
  }
  cx->nscopes = top;
  cx->owners = MS_ARENA_NEW_ARRAY(cx->ma, MirIdList, (size_t)top + 1);
  cx->parent = MS_ARENA_NEW_ARRAY(cx->ma, int64_t, (size_t)top + 1);
  cx->has_parent = MS_ARENA_NEW_ARRAY(cx->ma, bool, (size_t)top + 1);
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      if (insts->ptr[i].op == MOP_ScopeBegin) {
        cx->parent[insts->ptr[i].imm.a] = (int64_t)insts->ptr[i].imm.b - 1;
        cx->has_parent[insts->ptr[i].imm.a] = true;
      }
    }
  }
}

static void el_tags_free(ElCx *cx) {
  for (uint32_t scope = 0; scope < cx->nscopes; scope++) {
    mir_idlist_free(&cx->owners[scope]);
  }
}

static bool is_ancestor(const ElCx *cx, int64_t outer, int64_t inner) {
  int64_t current = (uint64_t)inner < cx->nscopes && cx->has_parent[inner] ? cx->parent[inner] : -1;
  while (current >= 0) {
    if (current == outer) {
      return true;
    }
    current = (uint64_t)current < cx->nscopes && cx->has_parent[current] ? cx->parent[current] : -1;
  }
  return false;
}

static const MirBlock *ensure_def_blocks(ElCx *cx, const MirBlock **def_blocks) {
  if (*def_blocks != NULL) {
    return *def_blocks;
  }
  const MirFunc *func = cx->f;
  const size_t nvalues = func->values.len;
  MirBlock *defs = MS_ARENA_NEW_ARRAY(cx->ma, MirBlock, nvalues + 1);
  __builtin_memset(defs, 0xFF, (nvalues + 1) * sizeof *defs);
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *block = &func->blocks.ptr[b];
    for (size_t i = 0; i < block->params.len; i++) {
      defs[block->params.ptr[i].value] = (MirBlock)b;
    }
    for (size_t i = 0; i < block->insts.len; i++) {
      if (block->insts.ptr[i].res != MIR_NONE) {
        defs[block->insts.ptr[i].res] = (MirBlock)b;
      }
    }
  }
  *def_blocks = defs;
  return defs;
}

static bool block_ends_scope(const MirBlockData *block, int64_t scope) {
  for (size_t i = 0; i < block->insts.len; i++) {
    if (block->insts.ptr[i].op == MOP_ScopeEnd && (int64_t)block->insts.ptr[i].imm.a == scope) {
      return true;
    }
  }
  return false;
}

static void ensure_idom(ElCx *cx, const MirBlock *order, uint32_t norder, const MirPreds *preds,
                        const MirBlock **idom) {
  if (*idom == NULL) {
    *idom = mir_dominators(cx->ma, cx->f, order, norder, preds);
  }
}

static bool defined_before_every_end(ElCx *cx, const MirBlock *order, uint32_t norder, const MirPreds *preds,
                                     const MirBlock **idom, const MirBlock **def_blocks, MirValue value,
                                     int64_t scope) {
  const MirFunc *func = cx->f;
  const MirBlock *defs = ensure_def_blocks(cx, def_blocks);
  const MirBlock def = value < func->values.len ? defs[value] : MIR_NONE;
  if (def == MIR_NONE) {
    return true;
  }
  ensure_idom(cx, order, norder, preds, idom);
  for (size_t b = 0; b < func->blocks.len; b++) {
    if (block_ends_scope(&func->blocks.ptr[b], scope) && !mir_dominates(*idom, def, (MirBlock)b)) {
      return false;
    }
  }
  return true;
}

static void tag_owner(ElCx *cx, const MirBlock *order, uint32_t norder, const MirPreds *preds, const MirBlock **idom,
                      const MirBlock **def_blocks, const MirBits *disowned, const MirInst *inst) {
  const MirValue value = inst->args[0];
  const int64_t scope = inst->imm.a, kind = inst->imm.b;
  if (el_tagged(cx, value)) {
    const int64_t old = cx->tag_scope[value];
    if (old != scope && is_ancestor(cx, old, scope) &&
        (!mir_bits_test(disowned, value) ||
         defined_before_every_end(cx, order, norder, preds, idom, def_blocks, value, old))) {
      return;
    }
    list_remove(&cx->owners[old], value);
  }
  cx->tag_scope[value] = scope;
  cx->tag_kind[value] = kind;
  mir_idlist_push(&cx->owners[scope], value);
}

typedef struct DisownAt {
  MirBlock block;
  const struct DisownAt *next;
} DisownAt;

static bool disowned_before(ElCx *cx, const MirBlock *order, uint32_t norder, const MirPreds *preds, MirBits *seen,
                            const MirBlock **idom, const DisownAt *const *disowns, MirBlock block, MirValue value) {
  if (disowns[value] == NULL) {
    return false;
  }
  const MirFunc *func = cx->f;
  __builtin_memset(seen->words, 0, sizeof(uint64_t) * (((size_t)seen->nbits + 63) / 64));
  MirBlock current = block;
  while (!mir_bits_test(seen, current)) {
    mir_bits_set(seen, current);
    const MirInstList *insts = &func->blocks.ptr[current].insts;
    for (size_t i = 0; i < insts->len; i++) {
      if ((insts->ptr[i].op == MOP_ScopeDisown || insts->ptr[i].op == MOP_ScopeUnpin) &&
          insts->ptr[i].args[0] == value) {
        return true;
      }
    }
    if (mir_preds_count(preds, current) != 1) {
      break;
    }
    current = mir_pred(preds, current, 0);
  }
  /* A join between the disown and `block` hides it from the single-pred walk; dominance catches it. */
  ensure_idom(cx, order, norder, preds, idom);
  for (const DisownAt *at = disowns[value]; at != NULL; at = at->next) {
    if (mir_dominates(*idom, at->block, block)) {
      return true;
    }
  }
  return false;
}

static void el_tags(ElCx *cx, const MirBlock *order, uint32_t norder, const MirPreds *preds) {
  const MirFunc *func = cx->f;
  const size_t nvalues = func->values.len;
  cx->tag_scope = MS_ARENA_NEW_ARRAY(cx->ma, int64_t, nvalues + 1);
  cx->tag_kind = MS_ARENA_NEW_ARRAY(cx->ma, int64_t, nvalues + 1);
  const DisownAt **disowns = MS_ARENA_NEW_ARRAY(cx->ma, const DisownAt *, nvalues + 1);
  __builtin_memset(cx->tag_scope, 0xFF, (nvalues + 1) * sizeof *cx->tag_scope);
  __builtin_memset(cx->tag_kind, 0xFF, (nvalues + 1) * sizeof *cx->tag_kind);
  cx->nvalues0 = (uint32_t)nvalues;
  MirBits disowned = mir_bits_new(cx->ma, (uint32_t)nvalues);
  const MirBlock *idom = NULL, *def_blocks = NULL;
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *inst = &insts->ptr[i];
      if (inst->op == MOP_ScopeDisown || inst->op == MOP_ScopeUnpin) {
        mir_bits_set(&disowned, inst->args[0]);
        const DisownAt *seen_here = disowns[inst->args[0]];
        if (seen_here == NULL || seen_here->block != (MirBlock)b) {
          DisownAt *entry = MS_ARENA_NEW(cx->ma, DisownAt);
          *entry = (DisownAt){.block = (MirBlock)b, .next = seen_here};
          disowns[inst->args[0]] = entry;
        }
      }
      if (inst->op == MOP_ScopeOwn) {
        tag_owner(cx, order, norder, preds, &idom, &def_blocks, &disowned, inst);
      }
    }
  }
  MirBits seen = mir_bits_new(cx->ma, (uint32_t)func->blocks.len);
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t b = 0; b < func->blocks.len; b++) {
      const MirTerm *term = &func->blocks.ptr[b].term;
      for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
        const MirTarget *target = mir_term_target_const(term, t);
        const MirBlockData *dest = &func->blocks.ptr[target->block];
        for (size_t k = 0; k < target->nargs && k < dest->params.len; k++) {
          const MirBlockParam *param = &dest->params.ptr[k];
          const MirValue arg = target->args[k];
          if (param->mode != MM_MOVE || !el_tagged(cx, arg) ||
              disowned_before(cx, order, norder, preds, &seen, &idom, disowns, (MirBlock)b, arg)) {
            continue;
          }
          const bool fresh = !el_tagged(cx, param->value);
          const int64_t next_scope = cx->tag_scope[arg];
          if (!fresh && cx->tag_scope[param->value] != next_scope) {
            list_remove(&cx->owners[cx->tag_scope[param->value]], param->value);
            mir_idlist_push(&cx->owners[next_scope], param->value);
          }
          cx->tag_scope[param->value] = next_scope;
          cx->tag_kind[param->value] = cx->tag_kind[arg];
          if (fresh) {
            mir_idlist_push(&cx->owners[next_scope], param->value);
            changed = true;
          }
        }
      }
    }
  }
}

/* Recomputes dominators/defs on the post-emission CFG to remove `drop.if` not dominated by its owner. */
static void prune_undominated_drops(ElCx *cx) {
  const MirFunc *func = cx->f;
  const MirBlock *idom = NULL, *def_blocks = NULL;
  for (size_t b = 0; b < func->blocks.len; b++) {
    MirInstList *insts = &((MirBlockData *)(uintptr_t)&func->blocks.ptr[b])->insts;
    size_t kept = 0;
    for (size_t i = 0; i < insts->len; i++) {
      const MirInst *inst = &insts->ptr[i];
      bool drop = false;
      if (inst->op == MOP_DropIf && inst->nargs == 2) {
        const MirBlock *defs = ensure_def_blocks(cx, &def_blocks);
        const MirBlock def = inst->args[1] < func->values.len ? defs[inst->args[1]] : MIR_NONE;
        if (def != MIR_NONE && def != (MirBlock)b) {
          if (idom == NULL) {
            MirBlock *order = NULL;
            const uint32_t count = mir_rpo(cx->ma, func, &order);
            const MirPreds preds = mir_preds(cx->ma, func);
            idom = mir_dominators(cx->ma, func, order, count, &preds);
          }
          drop = !mir_dominates(idom, def, (MirBlock)b);
        }
      }
      if (!drop) {
        insts->ptr[kept++] = insts->ptr[i];
      }
    }
    insts->len = kept;
  }
}

/* ---- flags ---- */

static void collect_flags(ElCx *cx, const ElState *entry, const bool *has, uint32_t nblocks, bool make_ckeys,
                          MirHash *flagged, MirHash *ckeys) {
  *flagged = (MirHash){0};
  if (make_ckeys) {
    *ckeys = (MirHash){0};
  }
  for (uint32_t b = 0; b < nblocks; b++) {
    uint32_t count = 0;
    const ElOwner *odd = has[b] ? el_odd(cx, &entry[b], &count) : NULL;
    for (uint32_t i = 0; odd != NULL && i < count; i++) {
      if (odd[i].st == EL_MAYBE || odd[i].st == EL_CLOSED_OR_MOVED) {
        (void)mh_put(cx->ma, flagged, odd[i].v, 0);
      }
      if (make_ckeys && (odd[i].st == EL_MAYBE_CLOSED || odd[i].st == EL_CLOSED_OR_MOVED) && !mh_has(ckeys, odd[i].v)) {
        (void)mh_put(cx->ma, ckeys, odd[i].v, mir_new_value((MirFunc *)(uintptr_t)cx->f, MIR_BOOL));
      }
    }
  }
}

static void add_flag_param(MirFunc *func, uint32_t block, ElFparams *out, MirValue key) {
  const MirValue param = mir_new_value(func, MIR_BOOL);
  mir_block_param_list_push(&func->blocks.ptr[block].params, (MirBlockParam){param, MM_BORROW});
  mir_idlist_push(&out->key, key);
  mir_idlist_push(&out->param, param);
}

static void build_flag_params(ElCx *cx, MirFunc *func, const MirHash *flagged, const MirHash *ckeys,
                              const MirBlock *order, uint32_t norder, const ElState *entry, const bool *has,
                              ElFparams *out) {
  MirHash all = {0};
  const MirHash *sets[2] = {flagged, ckeys};
  for (uint32_t s = 0; s < 2; s++) {
    const uint64_t *keys = mh_keys(cx->ma, sets[s]);
    for (uint32_t i = 0; i < sets[s]->n; i++) {
      (void)mh_put(cx->ma, &all, keys[i], 0);
    }
  }
  const uint64_t *candidates = mh_keys(cx->ma, &all);
  ElOwner *live = MS_ARENA_NEW_ARRAY(cx->ma, ElOwner, (size_t)all.n + 1);
  for (uint32_t k = 0; k < norder; k++) {
    const MirBlock block = order[k];
    if (!has[block]) {
      continue;
    }
    uint32_t found = 0;
    for (uint32_t i = 0; i < all.n; i++) {
      ElOwner owner = {0, (MirValue)candidates[i], 0};
      if (el_position_of(&entry[block], owner.v, &owner.pos) && el_get(&entry[block], owner.v, &owner.st)) {
        live[found++] = owner;
      }
    }
    if (found > 1) {
      ms_sort((uint8_t *)live, found, sizeof *live, el_owner_by_position, NULL);
    }
    for (uint32_t i = 0; i < found; i++) {
      uint64_t key = 0;
      if (mh_has(flagged, live[i].v)) {
        add_flag_param(func, block, &out[block], live[i].v);
      }
      if ((live[i].st == EL_MAYBE_CLOSED || live[i].st == EL_CLOSED_OR_MOVED) && mh_get(ckeys, live[i].v, &key)) {
        add_flag_param(func, block, &out[block], (MirValue)key);
      }
    }
  }
}

/* ---- one function ---- */

static bool block_states(ElCx *cx, const MirBlock *order, uint32_t norder, ElState *entry, bool *has,
                         MirHash *flagged) {
  MirHash seen = {0}, unpinned = {0};
  for (size_t b = 0; b < cx->f->blocks.len; b++) {
    uint32_t nparams = 0;
    const MirValue *params = el_own_params(cx, (uint32_t)b, &nparams);
    for (uint32_t i = 0; i < nparams; i++) {
      (void)mh_put(cx->ma, &cx->param_owned, params[i], 0);
    }
    const MirInstList *insts = &cx->f->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      if (insts->ptr[i].op == MOP_ScopeOwn && !mh_put(cx->ma, &seen, insts->ptr[i].args[0], 0)) {
        (void)mh_put(cx->ma, &cx->reowned, insts->ptr[i].args[0], 0);
      } else if (insts->ptr[i].op == MOP_ScopeUnpin) {
        (void)mh_put(cx->ma, &unpinned, insts->ptr[i].args[0], 0);
      }
    }
  }
  for (size_t b = 0; unpinned.n > 0 && b < cx->f->blocks.len; b++) {
    const MirInstList *insts = &cx->f->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      MirMode mode = MM_BORROW;
      if (insts->ptr[i].res != MIR_NONE && mh_has(&unpinned, insts->ptr[i].res) &&
          mir_result_mode(cx->m, cx->f, &insts->ptr[i], &mode) && mode == MM_MOVE) {
        (void)mh_put(cx->ma, &cx->unpin_live, insts->ptr[i].res, 0);
      }
    }
  }
  if (!el_analyze(cx, order, norder, entry, has)) {
    return false;
  }
  MirHash ckeys_unused = {0};
  collect_flags(cx, entry, has, (uint32_t)cx->f->blocks.len, false, flagged, &ckeys_unused);
  const uint64_t *keys = mh_keys(cx->ma, flagged);
  for (uint32_t i = 0; i < flagged->n; i++) {
    (void)mh_put(cx->ma, &cx->disown_moves, keys[i], 0);
  }
  if (cx->disown_moves.n > 0) {
    if (!el_analyze(cx, order, norder, entry, has)) {
      return false;
    }
    collect_flags(cx, entry, has, (uint32_t)cx->f->blocks.len, false, flagged, &ckeys_unused);
  }
  return true;
}

static bool function_blocks(ElCx *cx, MirModule *module, MirFunc *func, const MirBlock *order, uint32_t norder) {
  const size_t nblocks = func->blocks.len;
  ElState *entry = MS_ARENA_NEW_ARRAY(cx->ma, ElState, nblocks + 1);
  bool *has = MS_ARENA_NEW_ARRAY(cx->ma, bool, nblocks + 1);
  MirHash flagged = {0}, ckeys = {0};
  if (!block_states(cx, order, norder, entry, has, &flagged)) {
    return false;
  }
  collect_flags(cx, entry, has, (uint32_t)nblocks, true, &flagged, &ckeys);
  ElFparams *fparams = MS_ARENA_NEW_ARRAY(cx->ma, ElFparams, nblocks + 1);
  build_flag_params(cx, func, &flagged, &ckeys, order, norder, entry, has, fparams);
  const bool ok = el_emit_blocks(cx, module, func, order, norder, entry, has, flagged, ckeys, fparams);
  for (size_t i = 0; i < nblocks + 1; i++) {
    mir_idlist_free(&fparams[i].key);
    mir_idlist_free(&fparams[i].param);
  }
  return ok;
}

static bool elaborate_function(ElCx *cx, MirModule *module, MirFunc *func) {
  cx->f = func;
  read_scopes(cx, func);
  MirBlock *order = NULL;
  const uint32_t norder = mir_rpo(cx->ma, func, &order);
  const MirPreds preds = mir_preds(cx->ma, func);
  own_implicit(cx, module, func, order, norder, &preds);
  el_tags(cx, order, norder, &preds);
  const bool ok = function_blocks(cx, module, func, order, norder);
  if (ok) {
    prune_undominated_drops(cx);
  }
  el_tags_free(cx);
  return ok;
}

/* ---- the pass ---- */

static void append_elab_error(const MirModule *module, const MirFunc *func, MsStrBuild *message, MsStrBuild *out,
                              bool dump) {
  if (dump) {
    MsStrBuild text = ms_strbuild_new();
    for (size_t b = 0; b < func->blocks.len; b++) {
      for (size_t k = 0; k < func->blocks.ptr[b].params.len; k++) {
        ms_strbuild_printf(&text, "param %u of b%u\n", (unsigned)func->blocks.ptr[b].params.ptr[k].value, (unsigned)b);
      }
      for (size_t i = 0; i < func->blocks.ptr[b].insts.len; i++) {
        const MirInst *in = &func->blocks.ptr[b].insts.ptr[i];
        if (in->res != MIR_NONE) {
          ms_strbuild_printf(&text, "id %u = op %u in b%u\n", (unsigned)in->res, (unsigned)in->op, (unsigned)b);
        }
      }
    }
    mir_print_func(module, func, &text);
    (void)fwrite(ms_strbuild_span(&text).ptr, 1, ms_strbuild_span(&text).len, stderr);
    ms_strbuild_free(&text);
  }
  ms_strbuild_append(out, ms_names_span(&module->names, func->name));
  ms_strbuild_append_text(out, ": ");
  ms_strbuild_append(out, ms_strbuild_span(message));
}

static bool run_one(MirModule *module, uint32_t index, const ElCx *shared, MsArena *scratch, bool dump_on,
                    MsStrBuild *error) {
  MsStrBuild message = ms_strbuild_new();
  ElCx cx = *shared;
  cx.ma = scratch;
  cx.m = module;
  cx.error = &message;
  MirFunc func = module->funcs.ptr[index];
  MirFunc stand_in = mir_func_stand_in(module, &func);
  module->funcs.ptr[index] = stand_in;
  const bool ok = elaborate_function(&cx, module, &func);
  module->funcs.ptr[index] = func;
  mir_func_release(&stand_in);
  if (!ok) {
    append_elab_error(module, &func, &message, error, dump_on);
  }
  ms_strbuild_free(&message);
  ms_arena_reset(scratch);
  return ok;
}

static bool is_raw(const MirFunc *func) {
  for (size_t b = 0; b < func->blocks.len; b++) {
    const MirInstList *insts = &func->blocks.ptr[b].insts;
    for (size_t i = 0; i < insts->len; i++) {
      const MirOp op = (MirOp)insts->ptr[i].op;
      if (op == MOP_ScopeBegin || op == MOP_ScopeOwn || op == MOP_ScopeEnd || op == MOP_ScopeDisown ||
          op == MOP_ScopeUnpin || op == MOP_ScopeMark) {
        return true;
      }
    }
  }
  return false;
}

static uint32_t scan_raw(const MirModule *module, uint32_t *raw_ids, bool *closes) {
  uint32_t nraw = 0;
  for (size_t index = 0; index < module->funcs.len; index++) {
    const MirFunc *func = &module->funcs.ptr[index];
    if (!is_raw(func)) {
      continue;
    }
    raw_ids[nraw++] = (uint32_t)index;
    for (size_t b = 0; !*closes && b < func->blocks.len; b++) {
      const MirInstList *insts = &func->blocks.ptr[b].insts;
      for (size_t i = 0; i < insts->len; i++) {
        if (insts->ptr[i].op == MOP_ScopeOwn && insts->ptr[i].imm.b >= 2) {
          *closes = true;
          break;
        }
      }
    }
  }
  return nraw;
}

typedef struct ElabPool {
  const MirModule *module;
  const ElCx *shared;
  MirFunc *work;
  bool *oks;
  MsStrBuild *errors;
  MirModule views[MS_PARALLEL_MAX_WORKERS];
  MsArena scratches[MS_PARALLEL_MAX_WORKERS];
  bool started[MS_PARALLEL_MAX_WORKERS];
} ElabPool;

static void elab_worker(void *context, size_t worker, size_t idx) {
  ElabPool *pool = context;
  if (!pool->started[worker]) {
    pool->views[worker] = *pool->module;
    pool->views[worker].arena = ms_arena_new();
    pool->scratches[worker] = ms_arena_new();
    pool->started[worker] = true;
  }
  MirModule *view = &pool->views[worker];
  MsArena *scratch = &pool->scratches[worker];
  MsStrBuild message = ms_strbuild_new();
  ElCx cx = *pool->shared;
  cx.ma = scratch;
  cx.m = view;
  cx.error = &message;
  const bool ok = elaborate_function(&cx, view, &pool->work[idx]);
  pool->oks[idx] = ok;
  if (!ok) {
    append_elab_error(view, &pool->work[idx], &message, &pool->errors[idx], false);
  }
  ms_strbuild_free(&message);
  ms_arena_reset(scratch);
}

bool mir_elaborate(MirModule *module, MsStrBuild *error) {
  ElCx shared = {.shield_enter = MIR_NONE, .shield_exit = MIR_NONE};
  MsArena top = ms_arena_new();
  uint32_t *raw_ids = MS_ARENA_NEW_ARRAY(&top, uint32_t, module->funcs.len + 1);
  bool closes = false;
  const uint32_t nraw = scan_raw(module, raw_ids, &closes);
  if (nraw == 0) {
    ms_arena_free(&top);
    return true;
  }
  if (closes) {
    shared.shield_enter = mir_extern_get(module, ms_span_of_text("msrt_shield_enter"), NULL, 0, MIR_VOID, true,
                                         MR_SHIELD_ENTER);
    shared.shield_exit = mir_extern_get(module, ms_span_of_text("msrt_shield_exit"), NULL, 0, MIR_VOID, true,
                                        MR_SHIELD_EXIT);
  }
  MsString dump = ms_string_empty();
  const bool dump_on = ms_env_get("MS_ELAB_DUMP", &dump) && ms_string_span(&dump).len != 0;
  ms_string_release(&dump);
  bool ok = true;
  if (nraw < 8 || dump_on) {
    MsArena scratch = ms_arena_new();
    for (uint32_t k = 0; k < nraw && ok; k++) {
      ok = run_one(module, raw_ids[k], &shared, &scratch, dump_on, error);
    }
    ms_arena_free(&scratch);
  } else {
    ElabPool *pool = MS_ARENA_NEW(&top, ElabPool);
    pool->module = module;
    pool->shared = &shared;
    pool->work = MS_ARENA_NEW_ARRAY(&top, MirFunc, nraw);
    pool->oks = MS_ARENA_NEW_ARRAY(&top, bool, nraw);
    pool->errors = MS_ARENA_NEW_ARRAY(&top, MsStrBuild, nraw);
    for (uint32_t k = 0; k < nraw; k++) {
      pool->work[k] = module->funcs.ptr[raw_ids[k]];
      pool->errors[k] = ms_strbuild_new();
    }
    (void)ms_parallel_for(nraw, 8, elab_worker, pool);
    for (size_t w = 0; w < MS_PARALLEL_MAX_WORKERS; w++) {
      if (!pool->started[w]) {
        continue;
      }
      ms_arena_free(&pool->scratches[w]);
      ms_arena_absorb(&module->arena, &pool->views[w].arena);
      MirModule expected = *module;
      expected.arena = pool->views[w].arena;
      if (!ms_span_equal(ms_span_of((const uint8_t *)&expected, sizeof expected),
                         ms_span_of((const uint8_t *)&pool->views[w], sizeof pool->views[w]))) {
        ms_fatal(MS_FATAL_INVARIANT, "mir_elaborate changed the module");
      }
    }
    for (uint32_t k = 0; k < nraw; k++) {
      module->funcs.ptr[raw_ids[k]] = pool->work[k];
      if (!pool->oks[k] && ok) {
        ok = false;
        ms_strbuild_append(error, ms_strbuild_span(&pool->errors[k]));
      }
      ms_strbuild_free(&pool->errors[k]);
    }
  }
  ms_arena_free(&top);
  for (size_t index = 0; ok && index < module->funcs.len; index++) {
    module->funcs.ptr[index].has_slot_result = false;
    module->funcs.ptr[index].has_close_exit = false;
  }
  return ok;
}
