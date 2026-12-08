/* The `fuse` pass: rewrites a matched builder/reader loop pair (see opt_fuse_internal.h). */
#include "compiler/opt/opt_fuse_internal.h"
#include "compiler/opt/opt_internal.h"

static MirInst make_inst(MirModule *m, MirOp op, const MirValue *args, uint32_t n, MirImm imm, MirValue res,
                         MirLoc loc) {
  return mir_inst(op, imm, res, loc, mir_args_copy(m, args, n), n);
}

static MirImm ty_imm(MirTy ty) {
  MirImm imm = {0};
  imm.tag = MI_TY;
  imm.a = ty;
  return imm;
}

static void use_replace(void *context, MirValue *value) {
  const struct {
    MirValue from, to;
  } *pair = context;
  if (*value == pair->from) {
    *value = pair->to;
  }
}

/* Replaces uses of `from` by `to` in the blocks of `set`. */
static void replace_in(MirFunc *f, const MirBits *set, MirValue from, MirValue to) {
  struct {
    MirValue from, to;
  } pair = {from, to};
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    if (!mir_bits_test(set, b)) {
      continue;
    }
    MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      for (uint32_t a = 0; a < blk->insts.ptr[i].nargs; a++) {
        if (blk->insts.ptr[i].args[a] == from) {
          blk->insts.ptr[i].args[a] = to;
        }
      }
    }
    mir_term_each_use(&blk->term, use_replace, &pair);
  }
}

/* Marks every instruction the fusion deletes. */
static void mark_dead(const MirFunc *f, const FuseCtx *c, const Fusion *fu, bool *const *dead) {
  const MirBlockData *e = &f->blocks.ptr[fu->entry];
  for (uint32_t i = 0; i < e->insts.len; i++) {
    dead[fu->entry][i] = true;
  }
  const MirValue counter = f->blocks.ptr[fu->reader].params.ptr[0].value;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      const bool made = fuse_is_op(inst, MOP_Slot) && inst->res == fu->slot;
      const bool initial = fuse_is_op(inst, MOP_Put) && inst->args[0] == fu->slot && !mir_bits_test(&c->loop, b);
      const bool read = mir_bits_test(&c->body, b) &&
                        ((fuse_is_list_get(inst) && inst->args[0] == fu->list) ||
                         (fuse_is_op(inst, MOP_IAdd) && inst->args[0] == counter));
      const MirInst *owner = fuse_is_op(inst, MOP_Drop) ? fuse_def_inst(c, inst->args[0]) : NULL;
      const bool exit_pair = fuse_exit_take(c, fu, inst) || (owner != NULL && fuse_exit_take(c, fu, owner));
      dead[b][i] = dead[b][i] || made || initial || read || exit_pair ||
                   (fuse_is_op(inst, MOP_Drop) && inst->args[0] == fu->list);
      if (initial) {
        const MirInst *first = fuse_def_inst(c, inst->args[1]);
        dead[c->defs[inst->args[1]].block][c->defs[inst->args[1]].index] = first != NULL;
      }
    }
  }
}

/* Each edge back to the reader stores the next values and returns to the builder. */
static void rewire_back_edges(MirModule *m, MirFunc *f, const FuseCtx *c, const Fusion *fu, const MirValue *slots,
                              MirBlock cont, MirLoc loc) {
  const uint32_t nblocks = (uint32_t)f->blocks.len;
  for (uint32_t b = 0; b < nblocks; b++) {
    if (!mir_bits_test(&c->body, b)) {
      continue;
    }
    for (uint32_t t = 0; t < mir_term_ntargets(&f->blocks.ptr[b].term); t++) {
      if (mir_term_target(&f->blocks.ptr[b].term, t)->block != fu->reader) {
        continue;
      }
      const MirTarget old = *mir_term_target(&f->blocks.ptr[b].term, t);
      const MirBlock edge = mir_new_block(f);
      for (uint32_t k = 0; k < fu->nacc; k++) {
        const MirValue args[2] = {slots[k], old.args[k + 1]};
        const MirInst put = make_inst(m, MOP_Put, args, 2, mir_imm_none(), MIR_NONE, loc);
        mir_block_insert(&f->blocks.ptr[edge], (uint32_t)f->blocks.ptr[edge].insts.len, &put);
      }
      opt_term_set_br(&f->blocks.ptr[edge].term, (MirTarget){cont, NULL, 0});
      f->blocks.ptr[edge].term_loc = loc;
      MirTarget *target = mir_term_target(&f->blocks.ptr[b].term, t);
      *target = (MirTarget){edge, NULL, 0};
    }
  }
}

/* The old entry block now only leaves the loop: it reads the accumulators and goes to the exit. */
static void leave_by_exit(MirModule *m, MirFunc *f, const Fusion *fu, const MirValue *slots, MirLoc loc) {
  MirBlockData *entry = &f->blocks.ptr[fu->entry];
  MirTarget exit_target = opt_target_clone(m, &f->blocks.ptr[fu->reader].term.b);
  for (uint32_t k = 0; k < fu->nacc; k++) {
    const MirValue loaded = mir_new_value(f, fu->acc_ty[k]);
    const MirInst load = make_inst(m, MOP_Load, &slots[k], 1, ty_imm(fu->acc_ty[k]), loaded, loc);
    mir_block_insert(entry, (uint32_t)entry->insts.len, &load);
    mir_func_replace_uses(f, fu->acc[k], loaded);
    for (uint32_t a = 0; a < exit_target.nargs; a++) {
      if (exit_target.args[a] == fu->acc[k]) {
        exit_target.args[a] = loaded;
      }
    }
  }
  opt_term_set_br(&entry->term, exit_target);
}

/* Splits a conditional/switch edge from `pre` to `header` so hoisted setup runs only when entering the builder. */
static MirBlock ensure_br_preheader(MirModule *m, MirFunc *f, MirBlock pre, MirBlock header) {
  if (f->blocks.ptr[pre].term.kind == MT_BR) {
    return pre;
  }
  const MirBlock split = mir_new_block(f);
  MirTerm *term = &f->blocks.ptr[pre].term;
  for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
    MirTarget *target = mir_term_target(term, t);
    if (target->block == header) {
      opt_term_set_br(&f->blocks.ptr[split].term, opt_target_clone(m, target));
      f->blocks.ptr[split].term_loc = f->blocks.ptr[pre].term_loc;
      target->block = split;
      target->args = NULL;
      target->nargs = 0;
      break;
    }
  }
  return split;
}

static void apply(MirModule *m, MirFunc *f, MsArena *arena, const FuseCtx *c, const Fusion *fu) {
  const MirLoc loc = f->blocks.ptr[fu->entry].term_loc;

  MirInst *hoisted = MS_ARENA_NEW_ARRAY(arena, MirInst, (size_t)f->blocks.ptr[fu->entry].insts.len + 1);
  uint32_t nhoisted = 0;
  const MirBlockData *e = &f->blocks.ptr[fu->entry];
  for (uint32_t i = 0; i < e->insts.len; i++) {
    const MirInst *inst = &e->insts.ptr[i];
    if ((fuse_is_op(inst, MOP_Take) && inst->res == fu->list) || inst->res == fu->count) {
      continue;
    }
    hoisted[nhoisted++] = *inst;
  }

  /* The tail of the push block after `put S` moves to a new block that the reader's body returns to. */
  const MirBlock cont = mir_new_block(f);
  MirBlockData *site = &f->blocks.ptr[fu->site];
  const uint32_t tail_from = fu->put_at + 1;
  {
    const uint32_t ntail = (uint32_t)site->insts.len - tail_from;
    MirInst *tail = MS_ARENA_NEW_ARRAY(arena, MirInst, (size_t)ntail + 1);
    for (uint32_t i = 0; i < ntail; i++) {
      tail[i] = site->insts.ptr[tail_from + i];
    }
    opt_block_set_insts(&f->blocks.ptr[cont], tail, ntail);
    f->blocks.ptr[cont].term = site->term;
    f->blocks.ptr[cont].term_loc = site->term_loc;
    f->blocks.ptr[cont].cold = site->cold;
  }
  bool **marks = opt_dead_flags(arena, f);
  mark_dead(f, c, fu, marks);
  marks[fu->site][fu->take_at] = true;
  marks[fu->site][fu->push_at] = true;
  marks[fu->site][fu->put_at] = true;
  for (uint32_t i = tail_from; i < site->insts.len; i++) {
    marks[fu->site][i] = true;
  }

  const MirValue element = fu->element;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    if (!mir_bits_test(&c->body, b)) {
      continue;
    }
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (fuse_is_list_get(inst) && inst->args[0] == fu->list) {
        mir_func_replace_uses(f, inst->res, element);
      }
    }
  }

  opt_sweep_dead(f, marks, arena);

  site = &f->blocks.ptr[fu->site];
  opt_term_set_br(&site->term, (MirTarget){fu->body0, NULL, 0});

  MirValue slots[FUSE_MAX_ACC];
  for (uint32_t k = 0; k < fu->nacc; k++) {
    slots[k] = mir_new_value(f, MIR_PTR);
  }
  const MirBlock pre_block = ensure_br_preheader(m, f, fu->pre, fu->header);
  MirBlockData *pre = &f->blocks.ptr[pre_block];
  for (uint32_t i = 0; i < nhoisted; i++) {
    mir_block_insert(pre, (uint32_t)pre->insts.len, &hoisted[i]);
  }
  for (uint32_t k = 0; k < fu->nacc; k++) {
    const MirValue args[2] = {slots[k], fu->init[k]};
    const MirInst put = make_inst(m, MOP_Put, args, 2, mir_imm_none(), MIR_NONE, loc);
    mir_block_insert(pre, (uint32_t)pre->insts.len, &put);
  }

  MirBlockData *body0 = &f->blocks.ptr[fu->body0];
  for (uint32_t k = fu->nacc; k-- > 0;) {
    const MirValue loaded = mir_new_value(f, fu->acc_ty[k]);
    const MirInst load = make_inst(m, MOP_Load, &slots[k], 1, ty_imm(fu->acc_ty[k]), loaded, loc);
    mir_block_insert(body0, 0, &load);
    replace_in(f, &c->body, fu->acc[k], loaded);
  }

  if (fu->elem_drops) {
    const MirInst drop = make_inst(m, MOP_Drop, &element, 1, mir_imm_none(), MIR_NONE, loc);
    mir_block_insert(&f->blocks.ptr[cont], 0, &drop);
    const uint32_t nblocks = (uint32_t)f->blocks.len;
    for (uint32_t b = 0; b < nblocks; b++) {
      if (!mir_bits_test(&c->body, b)) {
        continue;
      }
      for (uint32_t t = 0; t < mir_term_ntargets(&f->blocks.ptr[b].term); t++) {
        const MirBlock to = mir_term_target(&f->blocks.ptr[b].term, t)->block;
        if (!mir_bits_test(&c->leave, to)) {
          continue;
        }
        const MirTarget old = *mir_term_target(&f->blocks.ptr[b].term, t);
        const MirBlock edge = mir_new_block(f);
        const MirInst exit_drop = make_inst(m, MOP_Drop, &element, 1, mir_imm_none(), MIR_NONE, loc);
        mir_block_insert(&f->blocks.ptr[edge], 0, &exit_drop);
        opt_term_set_br(&f->blocks.ptr[edge].term, old);
        f->blocks.ptr[edge].term_loc = loc;
        f->blocks.ptr[edge].cold = true;
        MirTarget *target = mir_term_target(&f->blocks.ptr[b].term, t);
        *target = (MirTarget){edge, NULL, 0};
      }
    }
  }

  rewire_back_edges(m, f, c, fu, slots, cont, loc);
  leave_by_exit(m, f, fu, slots, loc);

  for (uint32_t k = 0; k < fu->nacc; k++) {
    const MirInst slot = make_inst(m, MOP_Slot, NULL, 0, ty_imm(fu->acc_ty[k]), slots[k], loc);
    mir_block_insert(&f->blocks.ptr[0], mir_entry_insert_at(f), &slot);
  }
  mir_func_compact_blocks(f);
}

static bool fuse_function(MirModule *m, MirFunc *f, MsName pause_name, MsName resume_name) {
  MsArena arena = ms_arena_new();
  FuseCtx c = {.m = m, .f = f, .pause_name = pause_name, .resume_name = resume_name};
  c.defs = MS_ARENA_NEW_ARRAY(&arena, FuseDef, (size_t)f->values.len + 1);
  for (uint32_t v = 0; v < f->values.len; v++) {
    c.defs[v] = (FuseDef){MIR_NONE, MIR_NONE};
  }
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    for (uint32_t p = 0; p < f->blocks.ptr[b].params.len; p++) {
      c.defs[f->blocks.ptr[b].params.ptr[p].value] = (FuseDef){b, MIR_NONE};
    }
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      if (f->blocks.ptr[b].insts.ptr[i].res != MIR_NONE) {
        c.defs[f->blocks.ptr[b].insts.ptr[i].res] = (FuseDef){b, i};
      }
    }
  }
  c.uses = mir_use_counts(&arena, f);
  c.preds = mir_preds(&arena, f);
  MirBlock *order = NULL;
  const uint32_t count = mir_rpo(&arena, f, &order);
  c.idom = mir_dominators(&arena, f, order, count, &c.preds);
  c.owned = mir_owned_values(&arena, m, f, false);
  bool done = false;
  for (MirBlock r = 1; r < f->blocks.len && !done; r++) {
    Fusion fu = {0};
    if (opt_fuse_match(&arena, &c, r, &fu)) {
      apply(m, f, &arena, &c, &fu);
      done = true;
    }
  }
  ms_arena_free(&arena);
  return done;
}

typedef struct FuseNames {
  MsName pause_name, resume_name;
} FuseNames;

/* Fuses one function until nothing matches, simplifying after each fusion: a fusion leaves dead values and merge blocks,
 * and the next match needs the plain shapes. */
static bool fuse_one(MirModule *view, MirFunc *f, void *context) {
  const FuseNames *names = context;
  bool changed = false;
  while (fuse_function(view, f, names->pause_name, names->resume_name)) {
    changed = true;
    (void)opt_simplify_func(view, f);
  }
  return changed;
}

bool opt_fuse(MirModule *m) {
  FuseNames names = {MS_NAME_EMPTY, MS_NAME_EMPTY};
  (void)ms_names_find(&m->names, ms_span_of_text("msrt_unwinding_pause"), &names.pause_name);
  (void)ms_names_find(&m->names, ms_span_of_text("msrt_unwinding_resume"), &names.resume_name);
  return opt_for_each_func(m, fuse_one, &names);
}
