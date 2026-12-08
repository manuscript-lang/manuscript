/* The `simplify` pass, in-place mutators: shields and put-takes. */
#include "compiler/opt/opt_simplify.h"

/* ---- in-place mutators ---- */

static bool sm_has_arg(const MirInst *i, MirValue v) {
  for (uint32_t k = 0; k < i->nargs; k++) {
    if (i->args[k] == v) {
      return true;
    }
  }
  return false;
}

static uint8_t sm_role(const MirModule *m, const MirInst *inst) {
  return inst->op == MOP_CallRt && inst->imm.tag == MI_EXT ? m->externs.ptr[inst->imm.a].role
                               : (uint8_t)MR_NONE;
}

/* Whether no stop request can arrive inside `inst`: plain operations and leaf runtime calls. */
static bool sm_quiet(const MirModule *m, const MirInst *inst) {
  switch ((MirOp)inst->op) {
  case MOP_CallInd: case MOP_CallMethod: case MOP_Call:
    return false;
  case MOP_CallRt:
    if (inst->imm.tag == MI_EXT) {
      const MirExtern *d = &m->externs.ptr[inst->imm.a];
      return d->leaf || d->noreturn;
    }
    return true;
  default:
    return true;
  }
}

/* A shield pair around code that cannot reach a cancellation point shields nothing: the
 * instructions between `shield_enter` and the next `shield_exit` of a block are plain operations
 * and leaf runtime calls, so no stop request can arrive inside. Both calls go. */
bool opt_simplify_shields(MirModule *m, MirFunc *f) {
  MsArena arena = ms_arena_new();
  bool changed = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    MirBlockData *b = &f->blocks.ptr[bi];
    bool *removed = MS_ARENA_NEW_ARRAY(&arena, bool, b->insts.len);
    bool is_open = false;
    uint32_t at = 0, count = 0;
    for (uint32_t i = 0; i < b->insts.len; i++) {
      const uint8_t role = sm_role(m, &b->insts.ptr[i]);
      if (role == MR_SHIELD_ENTER) {
        is_open = true;
        at = i;
      } else if (role == MR_SHIELD_EXIT && is_open) {
        removed[at] = removed[i] = true;
        count += 2;
        is_open = false;
        changed = true;
      } else if (is_open && !sm_quiet(m, &b->insts.ptr[i])) {
        is_open = false;
      }
    }
    if (count > 0) {
      uint32_t *list = MS_ARENA_NEW_ARRAY(&arena, uint32_t, (size_t)count + 1);
      uint32_t n = 0;
      for (uint32_t k = 0; k < b->insts.len; k++) {
        if (removed[k]) {
          list[n++] = k;
        }
      }
      mir_block_remove(b, list, n);
    }
  }
  ms_arena_free(&arena);
  return changed;
}

static void sm_mark_term_non_private(void *ctx, MirValue v) {
  bool *non_private = ctx;
  non_private[v] = true;
}

/* Marks every value named anywhere outside arg 0 of `put`/`take`: unmarked slots are private to `put`/`take`. */
static bool *sm_non_private_slots(MsArena *arena, const MirFunc *f) {
  bool *non_private = MS_ARENA_NEW_ARRAY(arena, bool, f->values.len + 1);
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t k = 0; k < b->insts.len; k++) {
      const MirInst *i = &b->insts.ptr[k];
      for (uint32_t a = 0; a < i->nargs; a++) {
        if (!((i->op == MOP_Put || i->op == MOP_Take) && a == 0)) {
          non_private[i->args[a]] = true;
        }
      }
    }
    mir_term_each_value(&b->term, sm_mark_term_non_private, non_private);
  }
  return non_private;
}

/* A value put into a slot and taken straight back out (inlining a callee that receives its
 * argument through a slot leaves `put S, v; r = take S`) is `v` itself: the pair is deleted and `r`
 * renamed to `v`. Only pure instructions may sit between the two, unless the slot is private. */
bool opt_simplify_put_takes(MirFunc *f) {
  MsArena arena = ms_arena_new();
  OptSubst subst = opt_subst_new(&arena, (uint32_t)f->values.len);
  bool **dead = opt_dead_flags(&arena, f);
  const bool *non_private = NULL;
  bool any = false;
  for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
    const MirBlockData *b = &f->blocks.ptr[bi];
    for (uint32_t pi = 0; pi < b->insts.len; pi++) {
      const MirInst *put = &b->insts.ptr[pi];
      if (put->op != MOP_Put) {
        continue;
      }
      const MirValue slot = put->args[0], v = put->args[1];
      for (uint32_t ti = pi + 1; ti < b->insts.len; ti++) {
        const MirInst *take = &b->insts.ptr[ti];
        if (take->op == MOP_Take && take->args[0] == slot) {
          if (take->res != MIR_NONE && f->values.ptr[take->res] == f->values.ptr[v]) {
            opt_subst_set(&subst, take->res, v);
            dead[bi][pi] = dead[bi][ti] = true;
            any = true;
          }
          break;
        }
        if (sm_has_arg(take, slot)) {
          break;
        }
        if (mir_op_info[take->op].effects != 0) {
          if (non_private == NULL) {
            non_private = sm_non_private_slots(&arena, f);
          }
          if (non_private[slot]) {
            break;
          }
        }
      }
    }
  }
  if (any) {
    opt_sweep_dead(f, (bool *const *)dead, &arena);
    opt_subst_apply(f, &subst);
  }
  ms_arena_free(&arena);
  return any;
}

