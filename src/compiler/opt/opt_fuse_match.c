/* Matching and soundness validation for the `fuse` pass (see opt_fuse_internal.h). */
#include "compiler/opt/opt_fuse_internal.h"

static bool const_int_is(const FuseCtx *c, MirValue v, int64_t want) {
  const MirInst *d = fuse_def_inst(c, v);
  return d != NULL && fuse_is_op(d, MOP_IConst) && d->imm.i == want;
}

/* Peels `ptr.field` projections back to a `MOP_Slot`, or MIR_NONE when the pointer is not one. */
static MirValue peel_slot(const FuseCtx *c, MirValue v) {
  const MirInst *d = fuse_def_inst(c, v);
  while (d != NULL && fuse_is_op(d, MOP_PtrField)) {
    v = d->args[0];
    d = fuse_def_inst(c, v);
  }
  return d != NULL && fuse_is_op(d, MOP_Slot) ? v : MIR_NONE;
}

static bool is_unwinding_hook(const FuseCtx *c, const MirInst *inst) {
  if (!fuse_is_op(inst, MOP_CallRt) || inst->imm.tag != MI_EXT) {
    return false;
  }
  const MsName name = c->m->externs.ptr[inst->imm.a].name;
  return (c->pause_name != MS_NAME_EMPTY && name == c->pause_name) ||
         (c->resume_name != MS_NAME_EMPTY && name == c->resume_name);
}

static bool is_unwind_op(const FuseCtx *c, const MirInst *inst) {
  switch ((MirOp)inst->op) {
  case MOP_Undef:
  case MOP_Forget:
  case MOP_Drop:
  case MOP_DropIf:
  case MOP_Take:
  case MOP_Load:
  case MOP_IConst:
  case MOP_BConst:
    return true;
  case MOP_CallRt:
    return is_unwinding_hook(c, inst);
  default:
    return false;
  }
}

/* True when every block in `region` only branches within `region` or ends on an unwind/fault exit. */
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
      if (term->value != MIR_NONE) {
        const MirInst *ret = fuse_def_inst(c, term->value);
        if (ret == NULL || !fuse_is_op(ret, MOP_Undef)) {
          return false;
        }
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
  if (mir_op_info[inst->op].effects != 0) {
    return false;
  }
  MirMode unused = MM_BORROW;
  if (mir_result_mode(c->m, c->f, inst, &unused)) {
    return false;
  }
  if (inst->nargs == 0) {
    return true;
  }
  MirMode modes[16];
  if (inst->nargs > MS_COUNT_OF(modes)) {
    return false;
  }
  mir_arg_modes(c->m, c->f, inst, modes);
  for (uint32_t a = 0; a < inst->nargs; a++) {
    if (modes[a] == MM_MOVE) {
      return false;
    }
  }
  return true;
}

/* Collects read/written `MOP_Slot` sets and verifies every instruction in `blocks` can run inside a fused loop. */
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
      if (fuse_is_op(inst, MOP_Load)) {
        const MirValue base = peel_slot(c, inst->args[0]);
        if (base == MIR_NONE) {
          return false;
        }
        if (!(is_builder && base == fu->slot)) {
          mir_bits_set(reads, base);
        }
        continue;
      }
      if (fuse_is_op(inst, MOP_Put) || fuse_is_op(inst, MOP_Take)) {
        const MirValue base = peel_slot(c, inst->args[0]);
        if (base == MIR_NONE) {
          return false;
        }
        if (!(is_builder && base == fu->slot)) {
          if (fuse_is_op(inst, MOP_Take)) {
            mir_bits_set(reads, base);
          }
          mir_bits_set(writes, base);
        }
        continue;
      }
      if (fuse_is_op(inst, MOP_ListPush)) {
        if (is_builder && b == fu->site && i == fu->push_at) {
          continue;
        }
        const MirInst *take = fuse_def_inst(c, inst->args[0]);
        if (take == NULL || !fuse_is_op(take, MOP_Take) || peel_slot(c, take->args[0]) == MIR_NONE ||
            peel_slot(c, take->args[0]) == fu->slot) {
          return false;
        }
        continue;
      }
      if (fuse_is_op(inst, MOP_Drop)) {
        if (!is_builder && inst->args[0] == fu->list) {
          return false;
        }
        const FuseDef d = c->defs[inst->args[0]];
        if (d.block == MIR_NONE || !mir_bits_test(blocks, d.block)) {
          return false;
        }
        continue;
      }
      if ((fx & MIR_E_WRITES) != 0) {
        return false;
      }
    }
  }
  return true;
}

static bool slots_disjoint(const FuseCtx *c) {
  for (uint32_t v = 0; v < c->f->values.len; v++) {
    const bool lw = mir_bits_test(&c->loop_writes, v);
    const bool lr = mir_bits_test(&c->loop_reads, v);
    const bool bw = mir_bits_test(&c->body_writes, v);
    const bool br = mir_bits_test(&c->body_reads, v);
    if ((lw && (br || bw)) || (bw && (lr || lw))) {
      return false;
    }
  }
  return true;
}

/* ---- the reader ---- */

/* Fills the body and leave sets of reader header `r`. The blocks its true edge reaches without passing `r` split in two:
 * those that lead back to `r` are the body, the rest are exits. */
static bool reader_body(MsArena *arena, FuseCtx *c, MirBlock r, MirBlock first, MirBlock exit_block) {
  const uint32_t count = (uint32_t)c->f->blocks.len;
  MirBits seen = mir_bits_new(arena, count);
  MirBlock *stack = MS_ARENA_NEW_ARRAY(arena, MirBlock, (size_t)count + 1);
  uint32_t top = 0;
  stack[top++] = first;
  mir_bits_set(&seen, first);
  while (top > 0) {
    const MirBlock b = stack[--top];
    const MirTerm *term = &c->f->blocks.ptr[b].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirBlock to = mir_term_target_const(term, t)->block;
      if (to == r || mir_bits_test(&seen, to)) {
        continue;
      }
      if (to == 0 || c->preds.start[to + 1] - c->preds.start[to] == 0) {
        return false;
      }
      mir_bits_set(&seen, to);
      stack[top++] = to;
    }
  }
  c->body = mir_bits_new(arena, count);
  c->leave = mir_bits_new(arena, count);
  for (uint32_t p = 0; p < mir_preds_count(&c->preds, r); p++) {
    const MirBlock from = mir_pred(&c->preds, r, p);
    if (mir_bits_test(&seen, from) && !mir_bits_test(&c->body, from)) {
      mir_bits_set(&c->body, from);
      stack[top++] = from;
    }
  }
  while (top > 0) {
    const MirBlock b = stack[--top];
    for (uint32_t p = 0; p < mir_preds_count(&c->preds, b); p++) {
      const MirBlock from = mir_pred(&c->preds, b, p);
      if (mir_bits_test(&seen, from) && !mir_bits_test(&c->body, from)) {
        mir_bits_set(&c->body, from);
        stack[top++] = from;
      }
    }
  }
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

typedef struct LeaveCheck {
  const Fusion *fu;
  bool ok;
} LeaveCheck;

static void check_leave_val(void *context, MirValue v) {
  LeaveCheck *lc = context;
  for (uint32_t k = 0; k < lc->fu->nacc; k++) {
    if (v == lc->fu->acc[k]) {
      lc->ok = false;
    }
  }
}

/* Verifies `c->leave` contains only unwind exits and no undominated accumulator/list uses. */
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
      for (uint32_t a = 0; a < inst->nargs; a++) {
        const MirValue v = inst->args[a];
        for (uint32_t k = 0; k < fu->nacc; k++) {
          if (v == fu->acc[k]) {
            return false;
          }
        }
        if (v == fu->list && !fuse_is_op(inst, MOP_Drop)) {
          return false;
        }
      }
    }
    LeaveCheck lc = {.fu = fu, .ok = true};
    mir_term_each_value(&blk->term, check_leave_val, &lc);
    if (!lc.ok) {
      return false;
    }
  }
  return true;
}

typedef struct ValUseCheck {
  MirValue val;
  bool ok;
} ValUseCheck;

static void check_owned_term_use(void *context, MirValue v) {
  ValUseCheck *uc = context;
  if (v == uc->val) {
    uc->ok = false;
  }
}

/* When `c->leave` is non-empty, a reader fault must not leak an owned value kept live across `fu->site`'s push. */
static bool builder_leak_free_on_reader_fault(MsArena *arena, const FuseCtx *c, const Fusion *fu) {
  bool any_leave = false;
  for (uint32_t b = 0; b < c->f->blocks.len; b++) {
    if (mir_bits_test(&c->leave, b)) {
      any_leave = true;
      break;
    }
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
      if (slot == NULL || !fuse_is_op(slot, MOP_Slot) || !mir_is_scalar(c->m, slot->imm.a)) {
        return false;
      }
    }
  }
  const uint32_t count = (uint32_t)c->f->blocks.len;
  MirBits after_site = mir_bits_new(arena, count);
  MirBlock *stack = MS_ARENA_NEW_ARRAY(arena, MirBlock, (size_t)count + 1);
  uint32_t top = 0;
  const MirTerm *st = &c->f->blocks.ptr[fu->site].term;
  for (uint32_t t = 0; t < mir_term_ntargets(st); t++) {
    const MirBlock to = mir_term_target_const(st, t)->block;
    if (mir_bits_test(&c->loop, to) && !mir_bits_test(&after_site, to)) {
      mir_bits_set(&after_site, to);
      stack[top++] = to;
    }
  }
  while (top > 0) {
    const MirBlock b = stack[--top];
    const MirTerm *term = &c->f->blocks.ptr[b].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirBlock to = mir_term_target_const(term, t)->block;
      if (mir_bits_test(&c->loop, to) && !mir_bits_test(&after_site, to)) {
        mir_bits_set(&after_site, to);
        stack[top++] = to;
      }
    }
  }
  for (uint32_t b = 0; b < count; b++) {
    if (!mir_bits_test(&c->loop, b)) {
      continue;
    }
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirValue v = blk->insts.ptr[i].res;
      if (v == MIR_NONE || !mir_bits_test(&c->owned, v)) {
        continue;
      }
      if (b == fu->site && (i == fu->take_at || i == fu->push_at || i > fu->put_at)) {
        continue;
      }
      for (uint32_t ub = 0; ub < count; ub++) {
        if (!mir_bits_test(&after_site, ub) && ub != fu->site) {
          continue;
        }
        const MirBlockData *ublk = &c->f->blocks.ptr[ub];
        const uint32_t start_i = ub == fu->site ? fu->take_at : 0;
        for (uint32_t ui = start_i; ui < ublk->insts.len; ui++) {
          if (fu->elem_drops && ub == fu->site && ui == fu->push_at && v == fu->element) {
            continue; /* element moves into the fused loop and drops on cont / reader exits */
          }
          for (uint32_t a = 0; a < ublk->insts.ptr[ui].nargs; a++) {
            if (ublk->insts.ptr[ui].args[a] == v) {
              return false;
            }
          }
        }
        ValUseCheck uc = {.val = v, .ok = true};
        mir_term_each_value(&ublk->term, check_owned_term_use, &uc);
        if (!uc.ok) {
          return false;
        }
      }
    }
  }
  return true;
}

/* Whether the body reads `list` only as `list.get[..] list, counter` and steps the counter by one on every
 * edge to `r`, with nothing else using the counter or step results, and the list has no other use than its
 * length and drops. */
static bool reader_uses(MsArena *arena, const FuseCtx *c, MirBlock r, MirValue counter, MirValue list) {
  uint32_t gets = 0, incs = 0, edges = 0, drops = 0;
  const uint32_t nvals = (uint32_t)c->f->values.len;
  uint32_t *step_edge_uses = MS_ARENA_NEW_ARRAY(arena, uint32_t, nvals + 1);
  for (uint32_t b = 0; b < c->f->blocks.len; b++) {
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    if (!mir_bits_test(&c->body, b)) {
      for (uint32_t i = 0; i < blk->insts.len; i++) {
        drops += fuse_is_op(&blk->insts.ptr[i], MOP_Drop) && blk->insts.ptr[i].args[0] == list ? 1u : 0u;
      }
      continue;
    }
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      if (fuse_is_list_get(inst) && inst->args[0] == list) {
        if (inst->args[1] != counter) {
          return false;
        }
        gets++;
      } else if (fuse_is_op(inst, MOP_IAdd) && inst->args[0] == counter && const_int_is(c, inst->args[1], 1)) {
        incs++;
      } else if (fuse_is_op(inst, MOP_Drop) && inst->args[0] == list) {
        drops++;
      }
    }
    const MirTerm *term = &blk->term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirTarget *target = mir_term_target_const(term, t);
      if (target->block != r) {
        continue;
      }
      const MirInst *step = fuse_def_inst(c, target->args[0]);
      if (step == NULL || !fuse_is_op(step, MOP_IAdd) || step->args[0] != counter ||
          !const_int_is(c, step->args[1], 1)) {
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
      if (fuse_is_op(inst, MOP_IAdd) && inst->args[0] == counter && const_int_is(c, inst->args[1], 1)) {
        if (c->uses[inst->res] != step_edge_uses[inst->res]) {
          return false;
        }
      }
    }
  }
  if (edges == 0 || c->uses[counter] != 1 + incs + gets) {
    return false;
  }
  return c->uses[list] == 1 + gets + drops;
}

/* ---- the builder ---- */

static bool builder_loop(MsArena *arena, FuseCtx *c, MirBlock header, MirBlock *pre) {
  c->loop = mir_bits_new(arena, (uint32_t)c->f->blocks.len);
  MirBlock *stack = MS_ARENA_NEW_ARRAY(arena, MirBlock, (size_t)c->f->blocks.len + 1);
  uint32_t top = 0;
  uint32_t outside = 0;
  mir_bits_set(&c->loop, header);
  for (uint32_t p = 0; p < mir_preds_count(&c->preds, header); p++) {
    const MirBlock from = mir_pred(&c->preds, header, p);
    if (mir_dominates(c->idom, header, from)) {
      if (!mir_bits_test(&c->loop, from)) {
        mir_bits_set(&c->loop, from);
        stack[top++] = from;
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
  while (top > 0) {
    const MirBlock b = stack[--top];
    for (uint32_t p = 0; p < mir_preds_count(&c->preds, b); p++) {
      const MirBlock from = mir_pred(&c->preds, b, p);
      if (!mir_bits_test(&c->loop, from)) {
        mir_bits_set(&c->loop, from);
        stack[top++] = from;
      }
    }
  }
  return true;
}

static bool valid_builder_exit(MsArena *arena, const FuseCtx *c, MirBlock start, const MirBits *loop) {
  const uint32_t count = (uint32_t)c->f->blocks.len;
  MirBits sub = mir_bits_new(arena, count);
  MirBlock *stack = MS_ARENA_NEW_ARRAY(arena, MirBlock, (size_t)count + 1);
  uint32_t top = 0;
  stack[top++] = start;
  mir_bits_set(&sub, start);
  while (top > 0) {
    const MirBlock b = stack[--top];
    if (mir_bits_test(loop, b)) {
      return false;
    }
    const MirTerm *term = &c->f->blocks.ptr[b].term;
    for (uint32_t t = 0; t < mir_term_ntargets(term); t++) {
      const MirBlock to = mir_term_target_const(term, t)->block;
      if (!mir_bits_test(&sub, to)) {
        mir_bits_set(&sub, to);
        stack[top++] = to;
      }
    }
  }
  return is_unwind_region(c, &sub);
}

static bool builder_slot(MsArena *arena, FuseCtx *c, Fusion *fu, MirValue s) {
  uint32_t triples = 0, initial = 0, finals = 0, others = 0;
  c->exit_blocks = mir_bits_new(arena, (uint32_t)c->f->blocks.len);
  for (uint32_t b = 0; b < c->f->blocks.len; b++) {
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    const bool in_loop = mir_bits_test(&c->loop, b);
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      bool touches = false;
      for (uint32_t a = 0; a < inst->nargs; a++) {
        touches = touches || inst->args[a] == s;
      }
      if (!touches) {
        continue;
      }
      if (fuse_is_op(inst, MOP_Take) && inst->args[0] == s && in_loop && c->uses[inst->res] == 1) {
        uint32_t push_idx = UINT32_MAX, put_idx = UINT32_MAX;
        bool clean = true;
        for (uint32_t j = i + 1; j < blk->insts.len && clean; j++) {
          const MirInst *cand = &blk->insts.ptr[j];
          if (push_idx == UINT32_MAX) {
            if (fuse_is_op(cand, MOP_ListPush) && cand->args[0] == inst->res && c->uses[cand->res] == 1) {
              push_idx = j;
              continue;
            }
          } else if (fuse_is_op(cand, MOP_Put) && cand->args[0] == s &&
                     cand->args[1] == blk->insts.ptr[push_idx].res) {
            put_idx = j;
            break;
          }
          if ((mir_op_info[cand->op].effects & (MIR_E_WRITES | MIR_E_FAULTS | MIR_E_IO | MIR_E_OWNERSHIP)) != 0) {
            clean = false;
          }
          for (uint32_t a = 0; a < cand->nargs; a++) {
            if (cand->args[a] == s) {
              clean = false;
            }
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
      } else if (fuse_is_op(inst, MOP_Take) && inst->args[0] == s && b == fu->entry) {
        finals++;
      } else if (fuse_is_op(inst, MOP_Take) && inst->args[0] == s && !in_loop && b != fu->entry &&
                 c->uses[inst->res] == 1) {
        bool dropped = false;
        for (uint32_t j = i + 1; j < blk->insts.len; j++) {
          const MirInst *cand = &blk->insts.ptr[j];
          if (fuse_is_op(cand, MOP_Drop) && cand->args[0] == inst->res) {
            dropped = valid_builder_exit(arena, c, b, &c->loop);
            break;
          }
        }
        if (!dropped) {
          return false;
        }
        mir_bits_set(&c->exit_blocks, b);
      } else if (fuse_is_op(inst, MOP_Put) && inst->args[0] == s && !in_loop) {
        const MirInst *made = fuse_def_inst(c, inst->args[1]);
        if (made == NULL || !fuse_is_op(made, MOP_ListNew) || c->uses[inst->args[1]] != 1) {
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
    if ((fuse_is_op(inst, MOP_Take) && inst->res == fu->list) || inst->res == fu->count) {
      continue;
    }
    if (fuse_is_op(inst, MOP_Slot)) {
      /* allowed */
    } else if (fuse_is_op(inst, MOP_ListNew)) {
      if ((!const_int_is(c, inst->args[0], 0) && c->loop_faults) || c->uses[inst->res] != 1) {
        return false;
      }
      bool put_in_entry = false;
      for (uint32_t j = i + 1; j < e->insts.len; j++) {
        const MirInst *cand = &e->insts.ptr[j];
        if (fuse_is_op(cand, MOP_Put) && cand->args[1] == inst->res) {
          const FuseDef sd = c->defs[cand->args[0]];
          const MirInst *slot = fuse_def_inst(c, cand->args[0]);
          put_in_entry = slot != NULL && fuse_is_op(slot, MOP_Slot) && sd.block == fu->entry;
          break;
        }
      }
      if (!put_in_entry) {
        return false;
      }
    } else if (fuse_is_op(inst, MOP_Put)) {
      const MirValue slot_v = inst->args[0];
      const MirInst *slot = fuse_def_inst(c, slot_v);
      if (slot == NULL || !fuse_is_op(slot, MOP_Slot)) {
        return false;
      }
      if (c->defs[slot_v].block != fu->entry) {
        if (!mir_is_scalar(c->m, slot->imm.a) || mir_bits_test(&c->loop_reads, slot_v) ||
            mir_bits_test(&c->loop_writes, slot_v)) {
          return false;
        }
      }
    } else if (!is_pure_non_owning(c, inst)) {
      return false;
    }
    for (uint32_t a = 0; a < inst->nargs; a++) {
      const MirValue v = inst->args[a];
      if (v == fu->list || v == fu->count) {
        return false;
      }
      const FuseDef d = c->defs[v];
      if (d.block != MIR_NONE && mir_bits_test(&c->loop, d.block)) {
        return false;
      }
    }
  }
  const MirTerm *term = &e->term;
  for (uint32_t k = 1; k < term->a.nargs; k++) {
    const FuseDef d = c->defs[term->a.args[k]];
    if (d.block != MIR_NONE && mir_bits_test(&c->loop, d.block)) {
      return false;
    }
  }
  return true;
}

bool opt_fuse_match(MsArena *arena, FuseCtx *c, MirBlock r, Fusion *fu) {
  const MirFunc *f = c->f;
  const MirBlockData *hr = &f->blocks.ptr[r];
  if (hr->params.len < 1 || hr->params.len > 1 + FUSE_MAX_ACC || hr->insts.len != 1 || hr->term.kind != MT_CONDBR ||
      mir_value_ty(f, hr->params.ptr[0].value) != MIR_INT) {
    return false;
  }
  const MirInst *cmp = &hr->insts.ptr[0];
  const MirValue counter = hr->params.ptr[0].value;
  if (!fuse_is_op(cmp, MOP_ICmp) || cmp->imm.a != MCC_LT || cmp->args[0] != counter || hr->term.value != cmp->res ||
      c->uses[cmp->res] != 1 || hr->term.a.nargs != 0) {
    return false;
  }
  const MirInst *len = fuse_def_inst(c, cmp->args[1]);
  if (len == NULL || !fuse_is_op(len, MOP_ListLen) || c->uses[len->res] != 1) {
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
  if (c->defs[len->res].index == MIR_NONE) {
    return false;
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
      !reader_exits_safe(c, fu)) {
    return false;
  }
  if (mir_preds_count(&c->preds, fu->entry) != 1) {
    return false;
  }
  fu->header = mir_pred(&c->preds, fu->entry, 0);
  for (uint32_t p = 0; p < mir_preds_count(&c->preds, r); p++) {
    const MirBlock from = mir_pred(&c->preds, r, p);
    if (from != fu->entry && !mir_bits_test(&c->body, from)) {
      return false;
    }
  }
  if (!builder_loop(arena, c, fu->header, &fu->pre) || mir_bits_test(&c->loop, fu->entry)) {
    return false;
  }
  const MirInst *take = fuse_def_inst(c, fu->list);
  if (take == NULL || !fuse_is_op(take, MOP_Take) || c->defs[fu->list].block != fu->entry) {
    return false;
  }
  fu->slot = take->args[0];
  const MirInst *push = fuse_def_inst(c, fu->slot);
  if (push == NULL || !fuse_is_op(push, MOP_Slot)) {
    return false;
  }
  if (!builder_slot(arena, c, fu, fu->slot) || !mir_bits_test(&c->loop, fu->site)) {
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
  /* When the fused element is dropped on every body -> leave edge, leave blocks must not still read it. */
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
