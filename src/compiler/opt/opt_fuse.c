/* opt_fuse.c: fuses a producer list-builder loop directly into its adjacent consumer loop. */
#include "compiler/opt/opt_internal.h"
#include "base/safe.h"

#define FUSE_MAX_ACC 16

typedef struct FuseDef {
  MirBlock block;
  uint32_t index; /* MIR_NONE for a block parameter */
} FuseDef;

typedef struct Fusion {
  MirBlock reader, entry, body0, exit, header, pre, site;
  uint32_t take_at, push_at, put_at;
  MirValue list, count, slot, element;
  uint32_t nacc;
  MirValue acc[FUSE_MAX_ACC], init[FUSE_MAX_ACC];
  MirTy acc_ty[FUSE_MAX_ACC];
  bool elem_drops;
} Fusion;

typedef struct FuseCtx {
  const MirModule *m;
  const MirFunc *f;
  MsName pause_name, resume_name;
  FuseDef *defs;
  uint32_t *uses;
  MirPreds preds;
  MirBlock *idom, *stack;
  MirBits owned, body, leave, loop, exit_blocks;
  MirBits loop_reads, loop_writes, body_reads, body_writes;
  bool loop_faults;
} FuseCtx;

static inline bool fuse_is_list_get(const MirInst *i) { return i->op == MOP_ListGet || i->op == MOP_ListGetU; }

static inline const MirInst *fuse_def_inst(const FuseCtx *c, MirValue v) {
  if (v == MIR_NONE || v >= c->f->values.len) {
    return NULL;
  }
  const FuseDef d = c->defs[v];
  return d.index == MIR_NONE ? NULL : &c->f->blocks.ptr[d.block].insts.ptr[d.index];
}

static inline bool fuse_exit_take(const FuseCtx *c, const Fusion *fu, const MirInst *take) {
  return take->op == MOP_Take && take->args[0] == fu->slot && mir_bits_test(&c->exit_blocks, c->defs[take->res].block);
}

/* ---- matching and soundness validation ---- */

static bool const_int_is(const FuseCtx *c, MirValue v, int64_t want) {
  const MirInst *d = fuse_def_inst(c, v);
  return d != NULL && d->op == MOP_IConst && d->imm.i == want;
}

static MirValue peel_slot(const FuseCtx *c, MirValue v) {
  const MirInst *d = fuse_def_inst(c, v);
  while (d != NULL && d->op == MOP_PtrField) {
    v = d->args[0];
    d = fuse_def_inst(c, v);
  }
  return d != NULL && d->op == MOP_Slot ? v : MIR_NONE;
}

static bool is_unwind_op(const FuseCtx *c, const MirInst *inst) {
  switch ((MirOp)inst->op) {
  case MOP_Undef: case MOP_Forget: case MOP_Drop: case MOP_DropIf:
  case MOP_Take: case MOP_Load: case MOP_IConst: case MOP_BConst:
    return true;
  case MOP_CallRt: {
    if (inst->imm.tag != MI_EXT) {
      return false;
    }
    const MsName name = c->m->externs.ptr[inst->imm.a].name;
    return (c->pause_name != MS_NAME_EMPTY && name == c->pause_name) ||
           (c->resume_name != MS_NAME_EMPTY && name == c->resume_name);
  }
  default: return false;
  }
}

static bool is_unwind_region(const FuseCtx *c, const MirBits *region) {
  for (uint32_t b = 0; b < c->f->blocks.len; b++) {
    if (!mir_bits_test(region, b)) {
      continue;
    }
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      if (!is_unwind_op(c, &blk->insts.ptr[i])) {
        return false;
      }
    }
    const MirTerm *term = &blk->term;
    if (term->kind == MT_FAULT || term->kind == MT_UNREACHABLE) {
      continue;
    }
    if (term->kind == MT_RET) {
      const MirInst *ret = term->value != MIR_NONE ? fuse_def_inst(c, term->value) : NULL;
      if (term->value != MIR_NONE && (ret == NULL || ret->op != MOP_Undef)) {
        return false;
      }
      continue;
    }
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      if (!mir_bits_test(region, mir_term_target_const(term, t)->block)) {
        return false;
      }
    }
  }
  return true;
}

static bool is_pure_non_owning(const FuseCtx *c, const MirInst *inst) {
  MirMode modes[16], unused = MM_BORROW;
  if (mir_op_info[inst->op].effects != 0 || mir_result_mode(c->m, c->f, inst, &unused) ||
      inst->nargs > MS_COUNT_OF(modes)) {
    return false;
  }
  if (inst->nargs > 0) {
    mir_arg_modes(c->m, c->f, inst, modes);
    for (uint32_t a = 0; a < inst->nargs; a++) {
      if (modes[a] == MM_MOVE) {
        return false;
      }
    }
  }
  return true;
}

static bool collect_loop_effects(const FuseCtx *c, const Fusion *fu, const MirBits *blocks, bool is_builder,
                                 MirBits *reads, MirBits *writes, bool *has_faults) {
  for (uint32_t b = 0; b < c->f->blocks.len; b++) {
    if (!mir_bits_test(blocks, b)) {
      continue;
    }
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      const uint8_t fx = mir_op_info[inst->op].effects;
      if ((fx & MIR_E_FAULTS) != 0 && (fx & MIR_E_OOM) == 0) {
        *has_faults = true;
      }
      if ((fx & MIR_E_IO) != 0) {
        return false;
      }
      if (inst->op == MOP_Load || inst->op == MOP_Put || inst->op == MOP_Take) {
        const MirValue base = peel_slot(c, inst->args[0]);
        if (base == MIR_NONE) {
          return false;
        }
        if (!(is_builder && base == fu->slot)) {
          if (inst->op != MOP_Put) {
            mir_bits_set(reads, base);
          }
          if (inst->op != MOP_Load) {
            mir_bits_set(writes, base);
          }
        }
      } else if (inst->op == MOP_ListPush) {
        if (is_builder && b == fu->site && i == fu->push_at) {
          continue;
        }
        const MirInst *take = fuse_def_inst(c, inst->args[0]);
        const MirValue ps = take != NULL && take->op == MOP_Take ? peel_slot(c, take->args[0]) : MIR_NONE;
        if (ps == MIR_NONE || ps == fu->slot) {
          return false;
        }
      } else if (inst->op == MOP_Drop) {
        const FuseDef d = c->defs[inst->args[0]];
        if ((!is_builder && inst->args[0] == fu->list) || d.block == MIR_NONE || !mir_bits_test(blocks, d.block)) {
          return false;
        }
      } else if ((fx & MIR_E_WRITES) != 0) {
        return false;
      }
    }
  }
  return true;
}

static bool slots_disjoint(const FuseCtx *c) {
  const uint32_t nw = (c->loop_writes.nbits + 63u) >> 6;
  for (uint32_t w = 0; w < nw; w++) {
    const uint64_t lw = c->loop_writes.words[w], lr = c->loop_reads.words[w];
    const uint64_t bw = c->body_writes.words[w], br = c->body_reads.words[w];
    if ((lw & (br | bw)) != 0 || (bw & (lr | lw)) != 0) {
      return false;
    }
  }
  return true;
}

static bool fuse_dfs_step(const FuseCtx *c, uint32_t top, MirBits *seen, const MirBits *mask, const MirBits *forbid,
                          MirBlock skip, bool forward, bool require_preds) {
  while (top > 0) {
    const MirBlock b = c->stack[--top];
    if (forbid != NULL && mir_bits_test(forbid, b)) {
      return false;
    }
    if (mask != NULL && !forward && !mir_bits_test(mask, b)) {
      continue;
    }
    const MirTerm *term = &c->f->blocks.ptr[b].term;
    const uint32_t n = forward ? mir_term_ntargets(term) : mir_preds_count(&c->preds, b);
    for (uint32_t t = 0; t < n; t++) {
      const MirBlock to = forward ? mir_term_target_const(term, t)->block : mir_pred(&c->preds, b, t);
      if (to == skip) {
        continue;
      }
      if ((mask != NULL && !mir_bits_test(mask, to)) || mir_bits_test(seen, to)) {
        continue;
      }
      if (require_preds && (to == 0 || c->preds.start[to + 1] - c->preds.start[to] == 0)) {
        return false;
      }
      mir_bits_set(seen, to);
      c->stack[top++] = to;
    }
  }
  return true;
}

static bool reader_body(MsArena *arena, FuseCtx *c, MirBlock r, MirBlock first, MirBlock exit_block) {
  const uint32_t count = (uint32_t)c->f->blocks.len;
  MirBits seen = mir_bits_new(arena, count);
  c->stack[0] = first;
  mir_bits_set(&seen, first);
  if (!fuse_dfs_step(c, 1, &seen, NULL, NULL, r, true, true)) {
    return false;
  }
  c->body = mir_bits_new(arena, count);
  c->leave = mir_bits_new(arena, count);
  uint32_t top = 0;
  for (uint32_t p = 0; p < mir_preds_count(&c->preds, r); p++) {
    const MirBlock from = mir_pred(&c->preds, r, p);
    if (mir_bits_test(&seen, from) && !mir_bits_test(&c->body, from)) {
      mir_bits_set(&c->body, from);
      c->stack[top++] = from;
    }
  }
  (void)fuse_dfs_step(c, top, &c->body, &seen, NULL, MIR_NONE, false, false);
  if (!mir_bits_test(&c->body, first)) {
    return false;
  }
  for (uint32_t b = 0; b < count; b++) {
    if (mir_bits_test(&seen, b) && !mir_bits_test(&c->body, b)) {
      mir_bits_set(&c->leave, b);
    }
  }
  if (mir_bits_test(&c->leave, exit_block)) {
    return false;
  }
  for (uint32_t b = 0; b < count; b++) {
    if (!mir_bits_test(&c->body, b) || b == first) {
      continue;
    }
    for (uint32_t p = 0; p < mir_preds_count(&c->preds, b); p++) {
      if (!mir_bits_test(&c->body, mir_pred(&c->preds, b, p))) {
        return false;
      }
    }
  }
  return true;
}

static bool reader_exits_safe(const FuseCtx *c, const Fusion *fu) {
  if (!is_unwind_region(c, &c->leave)) {
    return false;
  }
  for (uint32_t b = 0; b < c->f->blocks.len; b++) {
    if (!mir_bits_test(&c->leave, b)) {
      continue;
    }
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      for (uint32_t k = 0; k < fu->nacc; k++) {
        if (opt_inst_uses(inst, fu->acc[k])) {
          return false;
        }
      }
      if (opt_inst_uses(inst, fu->list) && inst->op != MOP_Drop) {
        return false;
      }
    }
    for (uint32_t k = 0; k < fu->nacc; k++) {
      if (opt_term_uses(&blk->term, fu->acc[k])) {
        return false;
      }
    }
  }
  return true;
}

static bool builder_leak_free_on_reader_fault(MsArena *arena, const FuseCtx *c, const Fusion *fu) {
  bool any_leave = false;
  const uint32_t lw = (c->leave.nbits + 63u) >> 6;
  for (uint32_t w = 0; w < lw && !any_leave; w++) {
    any_leave = c->leave.words[w] != 0;
  }
  if (!any_leave) {
    return true;
  }
  const MirBlockData *hdr = &c->f->blocks.ptr[fu->header];
  for (uint32_t p = 0; p < hdr->params.len; p++) {
    if (hdr->params.ptr[p].mode == MM_MOVE || mir_bits_test(&c->owned, hdr->params.ptr[p].value)) {
      return false;
    }
  }
  for (uint32_t v = 0; v < c->f->values.len; v++) {
    if (mir_bits_test(&c->loop_writes, v)) {
      const MirInst *slot = fuse_def_inst(c, v);
      if (slot == NULL || slot->op != MOP_Slot || slot->imm.tag != MI_TY || !mir_is_scalar(c->m, slot->imm.a)) {
        return false;
      }
    }
  }
  const uint32_t count = (uint32_t)c->f->blocks.len;
  MirBits after_site = mir_bits_new(arena, count);
  uint32_t top = 0;
  const MirTerm *st = &c->f->blocks.ptr[fu->site].term;
  for (uint32_t t = 0; t < mir_term_ntargets(st); t++) {
    const MirBlock to = mir_term_target_const(st, t)->block;
    if (mir_bits_test(&c->loop, to) && !mir_bits_test(&after_site, to)) {
      mir_bits_set(&after_site, to);
      c->stack[top++] = to;
    }
  }
  (void)fuse_dfs_step(c, top, &after_site, &c->loop, NULL, MIR_NONE, true, false);
  for (uint32_t b = 0; b < count; b++) {
    if (!mir_bits_test(&c->loop, b)) {
      continue;
    }
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirValue v = blk->insts.ptr[i].res;
      if (v == MIR_NONE || !mir_bits_test(&c->owned, v) ||
          (b == fu->site && (i == fu->take_at || i == fu->push_at || i > fu->put_at))) {
        continue;
      }
      for (uint32_t ub = 0; ub < count; ub++) {
        if (!mir_bits_test(&after_site, ub) && ub != fu->site) {
          continue;
        }
        const MirBlockData *ublk = &c->f->blocks.ptr[ub];
        for (uint32_t ui = ub == fu->site ? fu->take_at : 0; ui < ublk->insts.len; ui++) {
          if (fu->elem_drops && ub == fu->site && ui == fu->push_at && v == fu->element) {
            continue;
          }
          if (opt_inst_uses(&ublk->insts.ptr[ui], v)) {
            return false;
          }
        }
        if (opt_term_uses(&ublk->term, v)) {
          return false;
        }
      }
    }
  }
  return true;
}

static bool reader_uses(MsArena *arena, const FuseCtx *c, MirBlock r, MirValue counter, MirValue list) {
  uint32_t gets = 0, incs = 0, edges = 0, drops = 0;
  uint32_t *step_edge_uses = MS_ARENA_NEW_ARRAY(arena, uint32_t, c->f->values.len + 1);
  for (uint32_t b = 0; b < c->f->blocks.len; b++) {
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    const bool in_body = mir_bits_test(&c->body, b);
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (!in_body) {
        drops += inst->op == MOP_Drop && inst->args[0] == list ? 1u : 0u;
      } else if (fuse_is_list_get(inst) && inst->args[0] == list) {
        if (inst->args[1] != counter) {
          return false;
        }
        gets++;
      } else if (inst->op == MOP_IAdd && inst->args[0] == counter && const_int_is(c, inst->args[1], 1)) {
        incs++;
      } else if (inst->op == MOP_Drop && inst->args[0] == list) {
        drops++;
      }
    }
    for (uint32_t t = 0; in_body && t < mir_term_ntargets(&blk->term); t++) {
      const MirTarget *target = mir_term_target_const(&blk->term, t);
      if (target->block != r) {
        continue;
      }
      const MirInst *step = fuse_def_inst(c, target->args[0]);
      if (step == NULL || step->op != MOP_IAdd || step->args[0] != counter || !const_int_is(c, step->args[1], 1)) {
        return false;
      }
      step_edge_uses[step->res]++;
      edges++;
    }
  }
  for (uint32_t b = 0; b < c->f->blocks.len; b++) {
    if (!mir_bits_test(&c->body, b)) {
      continue;
    }
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (inst->op == MOP_IAdd && inst->args[0] == counter && const_int_is(c, inst->args[1], 1) &&
          c->uses[inst->res] != step_edge_uses[inst->res]) {
        return false;
      }
    }
  }
  return edges > 0 && c->uses[counter] == 1 + incs + gets && c->uses[list] == 1 + gets + drops;
}

static bool builder_loop(MsArena *arena, FuseCtx *c, MirBlock header, MirBlock *pre) {
  c->loop = mir_bits_new(arena, (uint32_t)c->f->blocks.len);
  uint32_t top = 0, outside = 0;
  mir_bits_set(&c->loop, header);
  for (uint32_t p = 0; p < mir_preds_count(&c->preds, header); p++) {
    const MirBlock from = mir_pred(&c->preds, header, p);
    if (mir_dominates(c->idom, header, from)) {
      if (!mir_bits_test(&c->loop, from)) {
        mir_bits_set(&c->loop, from);
        c->stack[top++] = from;
      }
    } else {
      outside++;
      *pre = from;
    }
  }
  if (outside != 1 || top == 0) {
    return false;
  }
  uint32_t pre_slots = 0;
  const MirTerm *pt = &c->f->blocks.ptr[*pre].term;
  for (uint32_t t = 0; t < mir_term_ntargets(pt); t++) {
    pre_slots += mir_term_target_const(pt, t)->block == header ? 1u : 0u;
  }
  if (pre_slots != 1) {
    return false;
  }
  (void)fuse_dfs_step(c, top, &c->loop, NULL, NULL, MIR_NONE, false, false);
  return true;
}

static bool valid_builder_exit(MsArena *arena, const FuseCtx *c, MirBlock start, const MirBits *loop) {
  MirBits sub = mir_bits_new(arena, (uint32_t)c->f->blocks.len);
  c->stack[0] = start;
  mir_bits_set(&sub, start);
  return fuse_dfs_step(c, 1, &sub, NULL, loop, MIR_NONE, true, false) && is_unwind_region(c, &sub);
}

static bool builder_slot(MsArena *arena, FuseCtx *c, Fusion *fu, MirValue s) {
  uint32_t triples = 0, initial = 0, finals = 0, others = 0;
  c->exit_blocks = mir_bits_new(arena, (uint32_t)c->f->blocks.len);
  for (uint32_t b = 0; b < c->f->blocks.len; b++) {
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    const bool in_loop = mir_bits_test(&c->loop, b);
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (!opt_inst_uses(inst, s)) {
        continue;
      }
      if (inst->op == MOP_Take && inst->args[0] == s && in_loop && c->uses[inst->res] == 1) {
        uint32_t push_idx = UINT32_MAX, put_idx = UINT32_MAX;
        bool clean = true;
        for (uint32_t j = i + 1; j < blk->insts.len && clean; j++) {
          const MirInst *cand = &blk->insts.ptr[j];
          if (push_idx == UINT32_MAX) {
            if (cand->op == MOP_ListPush && cand->args[0] == inst->res && c->uses[cand->res] == 1) {
              push_idx = j;
              continue;
            }
          } else if (cand->op == MOP_Put && cand->args[0] == s && cand->args[1] == blk->insts.ptr[push_idx].res) {
            put_idx = j;
            break;
          }
          if ((mir_op_info[cand->op].effects & (MIR_E_WRITES | MIR_E_FAULTS | MIR_E_IO | MIR_E_OWNERSHIP)) != 0 ||
              opt_inst_uses(cand, s)) {
            clean = false;
          }
        }
        if (clean && put_idx != UINT32_MAX) {
          fu->site = b;
          fu->take_at = i;
          fu->push_at = push_idx;
          fu->put_at = put_idx;
          fu->element = blk->insts.ptr[push_idx].args[1];
          triples++;
          i = put_idx;
          continue;
        }
        others++;
      } else if (inst->op == MOP_Take && inst->args[0] == s && b == fu->entry) {
        finals++;
      } else if (inst->op == MOP_Take && inst->args[0] == s && !in_loop && b != fu->entry && c->uses[inst->res] == 1) {
        bool dropped = false;
        for (uint32_t j = i + 1; j < blk->insts.len; j++) {
          if (blk->insts.ptr[j].op == MOP_Drop && blk->insts.ptr[j].args[0] == inst->res) {
            dropped = valid_builder_exit(arena, c, b, &c->loop);
            break;
          }
        }
        if (!dropped) {
          return false;
        }
        mir_bits_set(&c->exit_blocks, b);
      } else if (inst->op == MOP_Put && inst->args[0] == s && !in_loop) {
        const MirInst *made = fuse_def_inst(c, inst->args[1]);
        if (made == NULL || made->op != MOP_ListNew || c->uses[inst->args[1]] != 1) {
          return false;
        }
        initial++;
      } else {
        others++;
      }
    }
  }
  return triples == 1 && initial == 1 && finals == 1 && others == 0;
}

static bool setup_hoistable(const FuseCtx *c, const Fusion *fu) {
  const MirBlockData *e = &c->f->blocks.ptr[fu->entry];
  for (uint32_t i = 0; i < e->insts.len; i++) {
    const MirInst *inst = &e->insts.ptr[i];
    if ((inst->op == MOP_Take && inst->res == fu->list) || inst->res == fu->count) {
      continue;
    }
    if (inst->op == MOP_Slot) {
    } else if (inst->op == MOP_ListNew) {
      if ((!const_int_is(c, inst->args[0], 0) && c->loop_faults) || c->uses[inst->res] != 1) {
        return false;
      }
      bool put_in_entry = false;
      for (uint32_t j = i + 1; j < e->insts.len; j++) {
        const MirInst *cand = &e->insts.ptr[j];
        if (cand->op == MOP_Put && cand->args[1] == inst->res) {
          const MirInst *slot = fuse_def_inst(c, cand->args[0]);
          put_in_entry = slot != NULL && slot->op == MOP_Slot && c->defs[cand->args[0]].block == fu->entry;
          break;
        }
      }
      if (!put_in_entry) {
        return false;
      }
    } else if (inst->op == MOP_Put) {
      const MirValue slot_v = inst->args[0];
      const MirInst *slot = fuse_def_inst(c, slot_v);
      if (slot == NULL || slot->op != MOP_Slot ||
          (c->defs[slot_v].block != fu->entry &&
           (slot->imm.tag != MI_TY || !mir_is_scalar(c->m, slot->imm.a) || mir_bits_test(&c->loop_reads, slot_v) ||
            mir_bits_test(&c->loop_writes, slot_v)))) {
        return false;
      }
    } else if (!is_pure_non_owning(c, inst)) {
      return false;
    }
    for (uint32_t a = 0; a < inst->nargs; a++) {
      const FuseDef d = c->defs[inst->args[a]];
      if (inst->args[a] == fu->list || inst->args[a] == fu->count ||
          (d.block != MIR_NONE && mir_bits_test(&c->loop, d.block))) {
        return false;
      }
    }
  }
  for (uint32_t k = 1; k < e->term.a.nargs; k++) {
    const FuseDef d = c->defs[e->term.a.args[k]];
    if (d.block != MIR_NONE && mir_bits_test(&c->loop, d.block)) {
      return false;
    }
  }
  return true;
}

static bool match_loop(MsArena *arena, FuseCtx *c, MirBlock r, Fusion *fu) {
  const MirFunc *f = c->f;
  const MirBlockData *hr = &f->blocks.ptr[r];
  if (hr->params.len < 1 || hr->params.len > 1 + FUSE_MAX_ACC || hr->insts.len != 1 || hr->term.kind != MT_CONDBR ||
      mir_value_ty(f, hr->params.ptr[0].value) != MIR_INT) {
    return false;
  }
  const MirInst *cmp = &hr->insts.ptr[0];
  const MirValue counter = hr->params.ptr[0].value;
  if (cmp->op != MOP_ICmp || cmp->imm.a != MCC_LT || cmp->args[0] != counter || hr->term.value != cmp->res ||
      c->uses[cmp->res] != 1 || hr->term.a.nargs != 0) {
    return false;
  }
  const MirInst *len = fuse_def_inst(c, cmp->args[1]);
  if (len == NULL || len->op != MOP_ListLen || c->uses[len->res] != 1 || c->defs[len->res].index == MIR_NONE) {
    return false;
  }
  fu->reader = r;
  fu->count = len->res;
  fu->list = len->args[0];
  fu->body0 = hr->term.a.block;
  fu->exit = hr->term.b.block;
  const MirTyData *td = mir_ty_data(c->m, mir_value_ty(f, fu->list));
  if (td->kind != MK_LIST) {
    return false;
  }
  fu->elem_drops = mir_needs_drop(c->m, td->elem);
  fu->nacc = (uint32_t)hr->params.len - 1;
  for (uint32_t k = 0; k < fu->nacc; k++) {
    fu->acc[k] = hr->params.ptr[k + 1].value;
    fu->acc_ty[k] = mir_value_ty(f, fu->acc[k]);
    if (!mir_is_scalar(c->m, fu->acc_ty[k]) || hr->params.ptr[k + 1].mode == MM_MOVE) {
      return false;
    }
  }
  fu->entry = c->defs[len->res].block;
  const MirBlockData *e = &f->blocks.ptr[fu->entry];
  if (e->params.len != 0 || e->term.kind != MT_BR || e->term.a.block != r || e->term.a.nargs != hr->params.len ||
      !const_int_is(c, e->term.a.args[0], 0)) {
    return false;
  }
  for (uint32_t k = 0; k < fu->nacc; k++) {
    fu->init[k] = e->term.a.args[k + 1];
  }
  if (!reader_body(arena, c, r, fu->body0, fu->exit) || f->blocks.ptr[fu->body0].params.len != 0 ||
      mir_bits_test(&c->body, fu->entry) || !reader_uses(arena, c, r, counter, fu->list) ||
      !reader_exits_safe(c, fu) || mir_preds_count(&c->preds, fu->entry) != 1) {
    return false;
  }
  fu->header = mir_pred(&c->preds, fu->entry, 0);
  for (uint32_t p = 0; p < mir_preds_count(&c->preds, r); p++) {
    const MirBlock from = mir_pred(&c->preds, r, p);
    if (from != fu->entry && !mir_bits_test(&c->body, from)) {
      return false;
    }
  }
  const MirInst *take = fuse_def_inst(c, fu->list);
  if (!builder_loop(arena, c, fu->header, &fu->pre) || mir_bits_test(&c->loop, fu->entry) || take == NULL ||
      take->op != MOP_Take || c->defs[fu->list].block != fu->entry) {
    return false;
  }
  fu->slot = take->args[0];
  const MirInst *push = fuse_def_inst(c, fu->slot);
  if (push == NULL || push->op != MOP_Slot || !builder_slot(arena, c, fu, fu->slot) ||
      !mir_bits_test(&c->loop, fu->site)) {
    return false;
  }
  const uint32_t nvals = (uint32_t)f->values.len;
  c->loop_reads = mir_bits_new(arena, nvals);
  c->loop_writes = mir_bits_new(arena, nvals);
  c->body_reads = mir_bits_new(arena, nvals);
  c->body_writes = mir_bits_new(arena, nvals);
  c->loop_faults = false;
  bool body_faults = false;
  if (!collect_loop_effects(c, fu, &c->loop, true, &c->loop_reads, &c->loop_writes, &c->loop_faults) ||
      !collect_loop_effects(c, fu, &c->body, false, &c->body_reads, &c->body_writes, &body_faults) ||
      !slots_disjoint(c) || !setup_hoistable(c, fu) || !builder_leak_free_on_reader_fault(arena, c, fu)) {
    return false;
  }
  if (fu->elem_drops) {
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      if (!mir_bits_test(&c->leave, b)) {
        continue;
      }
      const MirBlockData *blk = &f->blocks.ptr[b];
      for (uint32_t i = 0; i < blk->insts.len; i++) {
        for (uint32_t a = 0; a < blk->insts.ptr[i].nargs; a++) {
          const MirInst *d = fuse_def_inst(c, blk->insts.ptr[i].args[a]);
          if (d != NULL && fuse_is_list_get(d) && d->args[0] == fu->list) {
            return false;
          }
        }
      }
    }
  }
  return true;
}

/* ---- rewriting ---- */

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
      const bool made = inst->op == MOP_Slot && inst->res == fu->slot;
      const bool initial = inst->op == MOP_Put && inst->args[0] == fu->slot && !mir_bits_test(&c->loop, b);
      const bool read = mir_bits_test(&c->body, b) &&
                        ((fuse_is_list_get(inst) && inst->args[0] == fu->list) ||
                         (inst->op == MOP_IAdd && inst->args[0] == counter));
      const MirInst *owner = inst->op == MOP_Drop ? fuse_def_inst(c, inst->args[0]) : NULL;
      const bool exit_pair = fuse_exit_take(c, fu, inst) || (owner != NULL && fuse_exit_take(c, fu, owner));
      dead[b][i] = dead[b][i] || made || initial || read || exit_pair ||
                   (inst->op == MOP_Drop && inst->args[0] == fu->list);
      if (initial && fuse_def_inst(c, inst->args[1]) != NULL) {
        dead[c->defs[inst->args[1]].block][c->defs[inst->args[1]].index] = true;
      }
    }
  }
}

static MirBlock split_edge(MirFunc *f, uint32_t b, uint32_t t, MirTarget to, MirLoc loc, bool cold) {
  const MirBlock edge = mir_new_block(f);
  opt_term_set_br(&f->blocks.ptr[edge].term, to);
  f->blocks.ptr[edge].term_loc = loc;
  f->blocks.ptr[edge].cold = cold;
  *mir_term_target(&f->blocks.ptr[b].term, t) = (MirTarget){edge, NULL, 0};
  return edge;
}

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
      const MirBlock edge = split_edge(f, b, t, (MirTarget){cont, NULL, 0}, loc, false);
      for (uint32_t k = 0; k < fu->nacc; k++) {
        const MirValue args[2] = {slots[k], old.args[k + 1]};
        const MirInst put = opt_inst_make(m, MOP_Put, args, 2, mir_imm_none(), MIR_NONE, loc);
        mir_block_insert(&f->blocks.ptr[edge], (uint32_t)f->blocks.ptr[edge].insts.len, &put);
      }
    }
  }
}

static void apply(MirModule *m, MirFunc *f, MsArena *arena, const FuseCtx *c, const Fusion *fu) {
  const MirLoc loc = f->blocks.ptr[fu->entry].term_loc;
  const MirBlockData *e = &f->blocks.ptr[fu->entry];
  MirInst *hoisted = MS_ARENA_NEW_ARRAY(arena, MirInst, (size_t)e->insts.len + 1);
  uint32_t nhoisted = 0;
  for (uint32_t i = 0; i < e->insts.len; i++) {
    const MirInst *inst = &e->insts.ptr[i];
    if (!((inst->op == MOP_Take && inst->res == fu->list) || inst->res == fu->count)) {
      hoisted[nhoisted++] = *inst;
    }
  }

  const MirBlock cont = mir_new_block(f);
  MirBlockData *site = &f->blocks.ptr[fu->site];
  const uint32_t tail_from = fu->put_at + 1, ntail = (uint32_t)site->insts.len - tail_from;
  opt_block_set_insts(&f->blocks.ptr[cont], site->insts.ptr + tail_from, ntail);
  f->blocks.ptr[cont].term = site->term;
  f->blocks.ptr[cont].term_loc = site->term_loc;
  f->blocks.ptr[cont].cold = site->cold;
  bool **marks = opt_dead_flags(arena, f);
  mark_dead(f, c, fu, marks);
  marks[fu->site][fu->take_at] = marks[fu->site][fu->push_at] = marks[fu->site][fu->put_at] = true;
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
      if (fuse_is_list_get(&blk->insts.ptr[i]) && blk->insts.ptr[i].args[0] == fu->list) {
        mir_func_replace_uses(f, blk->insts.ptr[i].res, element);
      }
    }
  }
  opt_sweep_dead(f, marks, arena);
  opt_term_set_br(&f->blocks.ptr[fu->site].term, (MirTarget){fu->body0, NULL, 0});
  MirValue slots[FUSE_MAX_ACC];
  for (uint32_t k = 0; k < fu->nacc; k++) {
    slots[k] = mir_new_value(f, MIR_PTR);
  }
  MirBlock pre_block = fu->pre;
  if (f->blocks.ptr[fu->pre].term.kind != MT_BR) {
    MirTerm *term = &f->blocks.ptr[fu->pre].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      if (mir_term_target(term, t)->block == fu->header) {
        const MirTarget cloned = opt_target_clone(m, mir_term_target(term, t));
        pre_block = split_edge(f, fu->pre, t, cloned, f->blocks.ptr[fu->pre].term_loc, false);
        break;
      }
    }
  }
  MirBlockData *pre = &f->blocks.ptr[pre_block];
  for (uint32_t i = 0; i < nhoisted; i++) {
    mir_block_insert(pre, (uint32_t)pre->insts.len, &hoisted[i]);
  }
  for (uint32_t k = 0; k < fu->nacc; k++) {
    const MirValue args[2] = {slots[k], fu->init[k]};
    const MirInst put = opt_inst_make(m, MOP_Put, args, 2, mir_imm_none(), MIR_NONE, loc);
    mir_block_insert(pre, (uint32_t)pre->insts.len, &put);
  }
  MirBlockData *body0 = &f->blocks.ptr[fu->body0];
  for (uint32_t k = fu->nacc; k-- > 0;) {
    const MirValue loaded = mir_new_value(f, fu->acc_ty[k]);
    const MirInst load = opt_inst_make(m, MOP_Load, &slots[k], 1, mir_imm_ty(fu->acc_ty[k]), loaded, loc);
    mir_block_insert(body0, 0, &load);
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      if (mir_bits_test(&c->body, b)) {
        opt_block_replace_val(&f->blocks.ptr[b], fu->acc[k], loaded);
      }
    }
  }
  if (fu->elem_drops) {
    const MirInst drop = opt_inst_make(m, MOP_Drop, &element, 1, mir_imm_none(), MIR_NONE, loc);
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
        const MirBlock edge = split_edge(f, b, t, old, loc, true);
        const MirInst exit_drop = opt_inst_make(m, MOP_Drop, &element, 1, mir_imm_none(), MIR_NONE, loc);
        mir_block_insert(&f->blocks.ptr[edge], 0, &exit_drop);
      }
    }
  }

  rewire_back_edges(m, f, c, fu, slots, cont, loc);
  MirBlockData *entry = &f->blocks.ptr[fu->entry];
  MirTarget exit_target = opt_target_clone(m, &f->blocks.ptr[fu->reader].term.b);
  for (uint32_t k = 0; k < fu->nacc; k++) {
    const MirValue loaded = mir_new_value(f, fu->acc_ty[k]);
    const MirInst load = opt_inst_make(m, MOP_Load, &slots[k], 1, mir_imm_ty(fu->acc_ty[k]), loaded, loc);
    mir_block_insert(entry, (uint32_t)entry->insts.len, &load);
    mir_func_replace_uses(f, fu->acc[k], loaded);
    for (uint32_t a = 0; a < exit_target.nargs; a++) {
      if (exit_target.args[a] == fu->acc[k]) {
        exit_target.args[a] = loaded;
      }
    }
  }
  opt_term_set_br(&entry->term, exit_target);
  for (uint32_t k = 0; k < fu->nacc; k++) {
    const MirInst slot = opt_inst_make(m, MOP_Slot, NULL, 0, mir_imm_ty(fu->acc_ty[k]), slots[k], loc);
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
  c.stack = MS_ARENA_NEW_ARRAY(&arena, MirBlock, (size_t)f->blocks.len + 1);
  MirBlock *order = NULL;
  const uint32_t count = mir_rpo(&arena, f, &order);
  c.idom = mir_dominators(&arena, f, order, count, &c.preds);
  c.owned = mir_owned_values(&arena, m, f, false);
  bool done = false;
  for (MirBlock r = 1; r < f->blocks.len && !done; r++) {
    Fusion fu = {0};
    if (match_loop(&arena, &c, r, &fu)) {
      apply(m, f, &arena, &c, &fu);
      done = true;
    }
  }
  ms_arena_free(&arena);
  return done;
}

static bool fuse_one(MirModule *view, MirFunc *f, void *context) {
  const MsName *names = context;
  bool changed = false;
  while (fuse_function(view, f, names[0], names[1])) {
    changed = true;
    (void)opt_simplify_func(view, f);
  }
  return changed;
}

bool opt_fuse(MirModule *m) {
  MsName names[2] = {MS_NAME_EMPTY, MS_NAME_EMPTY};
  (void)ms_names_find(&m->names, ms_span_of_text("msrt_unwinding_pause"), &names[0]);
  (void)ms_names_find(&m->names, ms_span_of_text("msrt_unwinding_resume"), &names[1]);
  return opt_for_each_func(m, fuse_one, names);
}
