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
  if (map->hidden || (l.line == 0 && l.scope == 0)) return call;
  l.scope += map->scope_base + 1;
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
  const bool hidden = callee->glue || callee->loc.file == MIR_NONE;
  if (!hidden) {
    mir_scope_list_push(&f->scopes, (MirScope){callee->display != MS_NAME_EMPTY ? callee->display : callee->name, callee->loc.file,
                                               call.loc.scope, call.loc.line});
    for (uint32_t k = 0; k < callee->scopes.len; k++) {
      MirScope s = callee->scopes.ptr[k];
      s.parent += scope_base + 1;
      mir_scope_list_push(&f->scopes, s);
    }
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

/* A leaf: a body with no call of its own, no loop, and few enough instructions that a copy costs about a call. */
static bool is_leaf(const MirFunc *f) {
  /* A closure's body reads the environment of its own frame, which a caller does not have; a function that keeps a
   * scoped closure is allowed to only as a call. */
  if (f->blocks.len == 0 || f->linkage == ML_IMPORT || f->inline_hint == MINL_NEVER || f->kind == MFK_CLOSURE || f->keeps_scoped) return false;
  size_t count = 0;
  for (size_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    count += blk->insts.len;
    for (size_t i = 0; i < blk->insts.len; i++) {
      const MirOp op = (MirOp)blk->insts.ptr[i].op;
      if (op == MOP_Call || op == MOP_CallInd || op == MOP_CallMethod || op == MOP_Slot) return false;
    }
    for (uint32_t k = 0; k < mir_term_ntargets(&blk->term); k++) {
      if (mir_term_target_const(&blk->term, k)->block <= b) return false;
    }
  }
  return count <= LEAF_MAX_INSTS;
}

bool opt_leafinline(MirModule *m) {
  if (!m->inline_leaves) return false;
  const uint32_t nfuncs = (uint32_t)m->funcs.len;
  bool *leaf = MS_ARENA_NEW_ARRAY(&m->arena, bool, (size_t)nfuncs + 1);
  for (uint32_t fi = 0; fi < nfuncs; fi++) leaf[fi] = is_leaf(&m->funcs.ptr[fi]);
  bool changed = false;
  for (uint32_t fi = 0; fi < nfuncs; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
        if (inst->op != MOP_Call || inst->imm.tag != MI_FUNC || inst->imm.a >= nfuncs || !leaf[inst->imm.a]) continue;
        (void)inline_at(m, f, bi, ii, &m->funcs.ptr[inst->imm.a]);
        changed = true;
        break; /* the rest of this block moved to a later block, which the walk reaches */
      }
    }
  }
  return changed;
}
