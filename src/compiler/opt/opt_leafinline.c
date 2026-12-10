/* compiler/opt/opt_leafinline.c: copies the body of a small function that calls no other function into its callers.
 *
 * A Debug build's back end compiles one function at a time and inlines nothing, so a collection written in
 * Manuscript would pay a call for every `length()` and `at(i)`. A leaf has no call of its own to expand, so one
 * walk over the module is the whole pass. Each copied body gets a scope, so a fault inside it still reports the
 * callee as its own frame, called from the call's line. */
#include "compiler/opt/opt_internal.h"

/* Measured 2026-12-09 on seven Debug programs (design/proposals/leaf-inlining-for-debug.md): 16 leaves one of
 * them 2.6% slower, and no larger limit made any faster while each cost more compile work. */
enum { LEAF_MAX_INSTS = 24 };

typedef struct LeafMap {
  const MirValue *value;
  const MirBlock *block;
  uint32_t scope_base;
  bool hidden; /* a compiler-made body has no frame in a fault trace: its instructions sit at the call */
} LeafMap;

static MirTarget map_target(MirModule *m, const LeafMap *map, const MirTarget *t) {
  MirTarget out = {.block = map->block[t->block], .nargs = t->nargs};
  out.args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)t->nargs + 1);
  for (uint32_t i = 0; i < t->nargs; i++) out.args[i] = map->value[t->args[i]];
  return out;
}

static MirLoc map_loc(const LeafMap *map, MirLoc l, MirLoc call) {
  if (l.scope == 0 && (map->hidden || l.line == 0)) return call;
  l.scope += map->scope_base + (map->hidden ? 0 : 1);
  return l;
}

static MirTerm map_term(MirModule *m, MirFunc *f, const LeafMap *map, const MirBlockData *cb, MirBlock cont,
                        MirLoc call_loc, MirBlockData *dst) {
  MirTerm t = cb->term;
  switch (cb->term.kind) {
  case MT_BR: t.a = map_target(m, map, &cb->term.a); break;
  case MT_CONDBR:
    t.value = map->value[cb->term.value];
    t.a = map_target(m, map, &cb->term.a);
    t.b = map_target(m, map, &cb->term.b);
    break;
  case MT_SWITCH:
    t.value = map->value[cb->term.value];
    t.b = map_target(m, map, &cb->term.b);
    t.cases = MS_ARENA_NEW_ARRAY(&m->arena, MirCase, (size_t)cb->term.ncases + 1);
    for (uint32_t c = 0; c < cb->term.ncases; c++) {
      t.cases[c] = (MirCase){cb->term.cases[c].value, map_target(m, map, &cb->term.cases[c].target)};
    }
    break;
  case MT_RET: {
    MirValue arg = cb->term.value == MIR_NONE ? MIR_NONE : map->value[cb->term.value];
    if (arg == MIR_NONE) {
      arg = mir_new_value(f, MIR_VOID);
      mir_inst_list_push(&dst->insts, opt_inst_make(m, MOP_VoidConst, NULL, 0, (MirImm){0}, arg, map_loc(map, cb->term_loc, call_loc)));
    }
    opt_term_set_br(&t, (MirTarget){.block = cont, .args = mir_args_copy(m, &arg, 1), .nargs = 1});
    break;
  }
  default: break;
  }
  return t;
}

static void copy_block(MirModule *m, MirFunc *f, const LeafMap *map, const MirBlockData *cb, MirBlock at, MirBlock cont,
                       const MirInst *call) {
  MirBlockData blk = mir_block_empty();
  blk.cold = cb->cold;
  for (uint32_t i = 0; i < cb->params.len; i++) {
    mir_block_param_list_push(&blk.params, (MirBlockParam){map->value[cb->params.ptr[i].value], cb->params.ptr[i].mode});
  }
  for (uint32_t i = 0; i < cb->insts.len; i++) {
    MirInst in = cb->insts.ptr[i];
    if (in.op == MOP_DepthEnter) continue;
    MirValue *args = MS_ARENA_NEW_ARRAY(&m->arena, MirValue, (size_t)in.nargs + 1);
    for (uint32_t a = 0; a < in.nargs; a++) args[a] = map->value[in.args[a]];
    in.args = args;
    in.res = in.res == MIR_NONE ? MIR_NONE : map->value[in.res];
    in.loc = map_loc(map, in.loc, call->loc);
    mir_inst_list_push(&blk.insts, in);
  }
  blk.term = map_term(m, f, map, cb, cont, call->loc, &blk);
  blk.term_loc = map_loc(map, cb->term_loc, call->loc);
  f->blocks.ptr[at] = blk;
}

/* A compiler-made body has no source of its own and no frame in a fault trace. */
static bool is_hidden(const MirFunc *f) { return f->glue || f->loc.file == MIR_NONE; }

/* Replaces the call at `f.blocks[bi].insts[ii]` with a copy of `callee`'s body; returns the block that continues after it. */
static MirBlock inline_at(MirModule *m, MirFunc *f, uint32_t bi, uint32_t ii, const MirFunc *callee) {
  const MirInst call = f->blocks.ptr[bi].insts.ptr[ii];
  MirBlockData *head = &f->blocks.ptr[bi];
  MirBlockData rest = mir_block_empty();
  mir_block_param_list_push(&rest.params, (MirBlockParam){call.res, callee->ret_borrowed ? MM_BORROW : MM_MOVE});
  for (size_t k = ii + 1; k < head->insts.len; k++) mir_inst_list_push(&rest.insts, head->insts.ptr[k]);
  rest.term = head->term;
  rest.term_loc = head->term_loc;
  rest.cold = head->cold;
  head->insts.len = ii;
  const MirBlock cont = mir_new_block(f);
  f->blocks.ptr[cont] = rest;
  MsArena scratch = ms_arena_new();
  const uint32_t scope_base = (uint32_t)f->scopes.len;
  const bool hidden = is_hidden(callee);
  if (!hidden) {
    mir_scope_list_push(&f->scopes, (MirScope){callee->display != MS_NAME_EMPTY ? callee->display : callee->name, callee->loc.file,
                                               call.loc.scope, call.loc.line});
  }
  /* The frames of what was copied into the callee earlier. A hidden callee has no frame of its own, so those are
   * called from the call's line. */
  for (uint32_t k = 0; k < callee->scopes.len; k++) {
    MirScope s = callee->scopes.ptr[k];
    if (!hidden) s.parent += scope_base + 1;
    else if (s.parent != 0) s.parent += scope_base;
    else { s.parent = call.loc.scope; s.call_line = call.loc.line; }
    mir_scope_list_push(&f->scopes, s);
  }
  MirValue *values = MS_ARENA_NEW_ARRAY(&scratch, MirValue, (size_t)callee->values.len + 1);
  for (uint32_t v = 0; v < callee->values.len; v++) values[v] = mir_new_value(f, callee->values.ptr[v]);
  MirBlock *blocks = MS_ARENA_NEW_ARRAY(&scratch, MirBlock, (size_t)callee->blocks.len + 1);
  for (uint32_t k = 0; k < callee->blocks.len; k++) blocks[k] = mir_new_block(f);
  const LeafMap map = {values, blocks, scope_base, hidden};
  for (uint32_t k = 0; k < callee->blocks.len; k++) copy_block(m, f, &map, &callee->blocks.ptr[k], blocks[k], cont, &call);
  head = &f->blocks.ptr[bi];
  opt_term_set_br(&head->term, (MirTarget){.block = blocks[0], .args = call.args, .nargs = call.nargs});
  head->term_loc = call.loc;
  ms_arena_free(&scratch);
  return cont;
}

/* The instructions of a body with no loop and no slot of its own, or 0 when it has either or cannot be copied. */
static size_t straight_size(const MirFunc *f) {
  /* A closure's body reads the environment of its own frame, which a caller does not have; a function that keeps a
   * scoped closure is allowed to only as a call. */
  if (f->blocks.len == 0 || f->linkage == ML_IMPORT || f->inline_hint == MINL_NEVER || f->kind == MFK_CLOSURE || f->keeps_scoped) return 0;
  size_t count = 1;
  for (size_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    count += blk->insts.len;
    for (size_t i = 0; i < blk->insts.len; i++) {
      if (blk->insts.ptr[i].op == MOP_Slot) return 0;
    }
    for (uint32_t k = 0; k < mir_term_ntargets(&blk->term); k++) {
      if (mir_term_target_const(&blk->term, k)->block <= b) return 0;
    }
  }
  return count;
}

/* The size of a body with no call of its own, or 0. */
static size_t leaf_size(const MirFunc *f) {
  const size_t count = straight_size(f);
  for (size_t b = 0; count != 0 && b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (size_t i = 0; i < blk->insts.len; i++) {
      if (blk->insts.ptr[i].op == MOP_Call && !mir_call_ext(&blk->insts.ptr[i])) return 0;
    }
  }
  return count;
}

static bool small(const MirFunc *f) {
  const size_t size = straight_size(f);
  return size != 0 && size <= LEAF_MAX_INSTS + 1;
}

static bool calls_marked(const MirFunc *f, const bool *marked, uint32_t nfuncs) {
  for (size_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (size_t i = 0; i < blk->insts.len; i++) {
      if (mir_call_fn(&blk->insts.ptr[i]) && blk->insts.ptr[i].imm.a < nfuncs && marked[blk->insts.ptr[i].imm.a]) return true;
    }
  }
  return false;
}

/* Copies every marked function called in `f` into it. */
static bool inline_leaves(MirModule *m, MirFunc *f, const bool *leaf, uint32_t nfuncs) {
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
      const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
      if (!mir_call_fn(inst) || inst->imm.a >= nfuncs || !leaf[inst->imm.a]) continue;
      (void)inline_at(m, f, bi, ii, &m->funcs.ptr[inst->imm.a]);
      changed = true;
      break; /* the rest of this block moved to a later block, which the walk reaches */
    }
  }
  return changed;
}

/* A leaf is a body with no call of its own, no loop, and few enough instructions that a copy costs about a call.
 * A compiler-made adapter that small (the reader of a `&T` function: the address of each argument, the call, a
 * load) is copied too, whatever it calls: left as a call it would put a second call in front of every one it
 * adapts. Its leaves are copied into it first, and what that leaves behind is folded, so an adapter around a leaf
 * is the leaf again. */
bool opt_leafinline(MirModule *m) {
  if (!m->inline_leaves) return false;
  const uint32_t nfuncs = (uint32_t)m->funcs.len;
  bool *leaf = MS_ARENA_NEW_ARRAY(&m->arena, bool, (size_t)nfuncs + 1);
  bool *adapter = MS_ARENA_NEW_ARRAY(&m->arena, bool, (size_t)nfuncs + 1);
  bool *expanded = MS_ARENA_NEW_ARRAY(&m->arena, bool, (size_t)nfuncs + 1);
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    const size_t size = leaf_size(&m->funcs.ptr[fi]);
    leaf[fi] = size != 0 && size <= LEAF_MAX_INSTS + 1;
  }
  bool changed = false;
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    if (leaf[fi] || !is_hidden(f) || !small(f)) continue;
    adapter[fi] = expanded[fi] = true;
    if (inline_leaves(m, f, leaf, nfuncs)) {
      (void)opt_simplify_func(m, f);
      changed = true;
    }
  }
  /* A copy must hold no call that would be copied in turn, or two adapters that call each other would never end:
   * an adapter is copied only when what it still calls is not. */
  for (uint32_t fi = 0; fi < nfuncs; fi++) adapter[fi] = adapter[fi] && small(&m->funcs.ptr[fi]);
  for (uint32_t fi = 0; fi < nfuncs; fi++) leaf[fi] |= adapter[fi] && !calls_marked(&m->funcs.ptr[fi], adapter, nfuncs);
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    if (!expanded[fi]) changed |= inline_leaves(m, &m->funcs.ptr[fi], leaf, nfuncs);
  }
  return changed;
}
