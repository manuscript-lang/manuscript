/* compiler/mir/mir_elab_emit.c: drop elaboration emission (blocks, edges, shared unwind chains, cleanup). */
#include "base/sort.h"
#include "compiler/mir/mir_elab.h"

#define EM_NO_RESULT MIR_NONE

typedef struct ElTail {
  MirImm resume, undef_imm;
  bool has_undef;
  MirTy undef_ty;
  MirLoc loc;
} ElTail;

typedef struct ByPosition {
  MirValue v;
  ElSt s;
  uint32_t pos;
} ByPosition;

typedef struct ElEm {
  ElCx *cx;
  MirModule *m;
  MirFunc *f;
  MirHash flagged, ckeys, flags, chain;
  MirValue pending, root;
  const ElTail *tail;
  bool exited;
  ElTail root_tail;
  ByPosition *owners;
  uint32_t nowners;
} ElEm;

/* ---- emission primitives ---- */

static MirBlock em_new_block(ElEm *em) {
  const MirBlock block = mir_new_block(em->f);
  em->f->blocks.ptr[block].term_loc = MIR_LOC_NONE;
  return block;
}

static MirValue em_push(ElEm *em, uint32_t at, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty) {
  const MirValue res = ty == EM_NO_RESULT ? MIR_NONE : mir_new_value(em->f, ty);
  mir_inst_list_push(&em->f->blocks.ptr[at].insts,
                     mir_inst(op, imm, res, MIR_LOC_NONE, mir_args_copy(em->m, args, nargs), nargs));
  return res;
}

static MirValue em_bconst(ElEm *em, uint32_t at, bool value) {
  return em_push(em, at, MOP_BConst, NULL, 0, (MirImm){.tag = MI_BOOL, .a = value ? 1 : 0}, MIR_BOOL);
}

static void em_br(ElEm *em, uint32_t at, MirBlock to, const MirValue *args, uint32_t nargs) {
  em->f->blocks.ptr[at].term =
      (MirTerm){.kind = MT_BR, .a = {to, mir_args_copy(em->m, args, nargs), nargs}};
}

static void em_condbr(ElEm *em, uint32_t at, MirValue cond, MirBlock then, MirBlock otherwise) {
  em->f->blocks.ptr[at].term = (MirTerm){.kind = MT_CONDBR, .value = cond, .a = {then, NULL, 0}, .b = {otherwise, NULL, 0}};
}

static MirValue finish_join(ElEm *em, uint32_t yes, uint32_t no, MirBlock join, MirValue yes_val, MirValue no_val,
                            MirTy ty) {
  em_br(em, yes, join, &yes_val, 1);
  em_br(em, no, join, &no_val, 1);
  const MirValue param = mir_new_value(em->f, ty);
  mir_block_param_list_push(&em->f->blocks.ptr[join].params, (MirBlockParam){param, (uint8_t)MM_MOVE});
  return param;
}

static void split(ElEm *em, uint32_t at, MirValue flag, MirBlock *yes, MirBlock *no, MirBlock *join) {
  *yes = em_new_block(em);
  *no = em_new_block(em);
  *join = em_new_block(em);
  em_condbr(em, at, flag, *yes, *no);
}

static bool em_flag_of(const MirHash *map, MirValue key, MirValue *out) {
  uint64_t value = 0;
  if (!mh_get(map, key, &value)) {
    return false;
  }
  *out = (MirValue)value;
  return true;
}

static void em_drop_owned(ElEm *em, uint32_t at, MirValue value) {
  if (mir_needs_drop(em->m, mir_value_ty(em->f, value))) {
    em_push(em, at, MOP_Drop, &value, 1, mir_imm_none(), EM_NO_RESULT);
  }
}

static void em_set_held(ElEm *em, uint32_t at, MirValue value) {
  if (mh_has(&em->flagged, value)) {
    (void)mh_put(em->cx->ma, &em->flags, value, em_bconst(em, at, true));
  }
}

static MirValue em_move_arg(ElEm *em, uint32_t at, MirValue arg) {
  if (!mh_has(&em->flagged, arg)) {
    return arg;
  }
  const MirValue moved = em_push(em, at, MOP_MoveOut, &arg, 1, mir_imm_none(), mir_value_ty(em->f, arg));
  (void)mh_put(em->cx->ma, &em->flags, arg, em_bconst(em, at, false));
  return moved;
}

/* ---- shielded close helpers ---- */

static bool em_closer(ElEm *em, MirValue value, uint32_t *close) {
  const int64_t kind = em->cx->tag_kind[value];
  if (kind < 2) {
    return el_fail(em->cx, "a closing owner needs a `close` function");
  }
  *close = (uint32_t)(kind - 2);
  return true;
}

/* Calls `call_fn` inside shield hooks, returning its result (if `result != NULL`), then drops `slot_close`. */
static bool emit_shielded_close(ElEm *em, uint32_t at, MirValue value, uint32_t call_fn, uint32_t closer_fn,
                                MirValue *result) {
  if (em->cx->shield_enter == MIR_NONE) {
    return el_fail(em->cx, "a closing owner needs the shield calls");
  }
  em_push(em, at, MOP_CallRt, NULL, 0, mir_imm_ext(em->cx->shield_enter), MIR_VOID);
  const MirTy ret = result != NULL ? em->m->funcs.ptr[call_fn].ret : MIR_VOID;
  const MirValue res = em_push(em, at, MOP_Call, &value, 1, mir_imm_func(call_fn), ret);
  if (result != NULL) {
    *result = res;
  }
  em_push(em, at, MOP_CallRt, NULL, 0, mir_imm_ext(em->cx->shield_exit), MIR_VOID);
  const MirFunc *closer = &em->m->funcs.ptr[closer_fn];
  if (closer->has_slot_close) {
    const MirValue left = em_push(em, at, MOP_Take, &value, 1,
                                  (MirImm){.tag = MI_TY, .a = closer->slot_close}, closer->slot_close);
    em_push(em, at, MOP_Drop, &left, 1, mir_imm_none(), EM_NO_RESULT);
  }
  return true;
}

static bool close_slot(ElEm *em, uint32_t at, MirValue value) {
  uint32_t close = 0;
  return em_closer(em, value, &close) && emit_shielded_close(em, at, value, close, close, NULL);
}

static bool em_close_result(ElEm *em, uint32_t at, MirValue value, uint32_t close, MirValue *result) {
  uint32_t closer = 0;
  return emit_shielded_close(em, at, value, close, em_closer(em, value, &closer) ? closer : 0, result);
}

static bool close_replaced(ElEm *em, uint32_t at, MirValue value) {
  uint32_t close = 0;
  if (!em_closer(em, value, &close)) {
    return false;
  }
  const MirFunc *closer = &em->m->funcs.ptr[close];
  if (!closer->has_slot_result) {
    return emit_shielded_close(em, at, value, close, close, NULL);
  }
  MirValue result = MIR_NONE;
  if (!emit_shielded_close(em, at, value, closer->slot_result, close, &result)) {
    return false;
  }
  em_drop_owned(em, at, result);
  return true;
}

static bool emit_flagged_slot_close(ElEm *em, uint32_t *at, MirValue value, MirValue flag, bool refill) {
  if (flag == MIR_NONE) {
    return el_fail(em->cx, "a moved slot owner without a drop flag");
  }
  MirBlock yes = 0, no = 0, join = 0;
  split(em, *at, flag, &yes, &no, &join);
  if (!(refill ? close_replaced(em, yes, value) : close_slot(em, yes, value))) {
    return false;
  }
  em_br(em, yes, join, NULL, 0);
  em_br(em, no, join, NULL, 0);
  if (refill) {
    em_set_held(em, join, value);
  }
  *at = join;
  return true;
}

static bool em_refill(ElEm *em, uint32_t *at, MirValue value, bool has_state, ElSt was) {
  MirValue flag = MIR_NONE;
  (void)em_flag_of(&em->flags, value, &flag);
  if (has_state && was == EL_MOVED) {
    em_set_held(em, *at, value);
    return true;
  }
  if (!has_state || (was != EL_MAYBE && was != EL_CLOSED_OR_MOVED)) {
    return close_replaced(em, *at, value);
  }
  return emit_flagged_slot_close(em, at, value, flag, true);
}

/* ---- shared unwind drop chains (formerly mir_elab_chain.c) ---- */

static bool el_exit_tail(const ElEm *em, const MirBlockData *old, size_t at, ElTail *tail) {
  const MirInstList *insts = &old->insts;
  const size_t rest = insts->len - at - 1;
  if (!old->cold || old->term.kind != MT_RET || rest == 0 || rest > 2) {
    return false;
  }
  const MirInst *resume = &insts->ptr[at + 1];
  if (resume->op != MOP_CallRt || resume->nargs != 0 || resume->imm.tag != MI_EXT) {
    return false;
  }
  *tail = (ElTail){.resume = resume->imm, .loc = old->term_loc};
  if (rest == 1) {
    return old->term.value == MIR_NONE;
  }
  const MirInst *undef = &insts->ptr[at + 2];
  if (undef->op != MOP_Undef || undef->res == MIR_NONE || old->term.value != undef->res) {
    return false;
  }
  tail->has_undef = true;
  tail->undef_imm = undef->imm;
  tail->undef_ty = mir_value_ty(em->f, undef->res);
  return true;
}

static bool same_tail(const ElTail *x, const ElTail *y) {
  return x->resume.a == y->resume.a && x->has_undef == y->has_undef &&
         (!x->has_undef || (x->undef_ty == y->undef_ty && x->undef_imm.tag == y->undef_imm.tag &&
                            x->undef_imm.i == y->undef_imm.i));
}

static MirBlock new_cold_block(ElEm *em) {
  const MirBlock block = em_new_block(em);
  em->f->blocks.ptr[block].cold = true;
  return block;
}

static MirBlock chain_root(ElEm *em) {
  if (em->root != MIR_NONE) {
    return same_tail(&em->root_tail, em->tail) ? em->root : MIR_NONE;
  }
  const ElTail *tail = em->tail;
  const MirBlock root = new_cold_block(em);
  em_push(em, root, MOP_CallRt, NULL, 0, tail->resume, MIR_VOID);
  em->f->blocks.ptr[root].insts.ptr[0].loc = tail->loc;
  MirValue result = MIR_NONE;
  if (tail->has_undef) {
    result = em_push(em, root, MOP_Undef, NULL, 0, tail->undef_imm, tail->undef_ty);
    em->f->blocks.ptr[root].insts.ptr[1].loc = tail->loc;
  }
  em->f->blocks.ptr[root].term = (MirTerm){.kind = MT_RET, .value = result};
  em->f->blocks.ptr[root].term_loc = tail->loc;
  em->root = root;
  em->root_tail = *tail;
  return root;
}

static MirBlock chain_link(ElEm *em, MirBlock next, MirValue owner) {
  const uint64_t key = (uint64_t)next << 32 | owner;
  uint64_t found = 0;
  if (mh_get(&em->chain, key, &found)) {
    return (MirBlock)found;
  }
  const MirBlock drop = new_cold_block(em);
  em_push(em, drop, MOP_Drop, &owner, 1, mir_imm_none(), EM_NO_RESULT);
  em->f->blocks.ptr[drop].insts.ptr[0].loc = em->tail->loc;
  em_br(em, drop, next, NULL, 0);
  em->f->blocks.ptr[drop].term_loc = em->tail->loc;
  (void)mh_put(em->cx->ma, &em->chain, key, drop);
  return drop;
}

static void leave_by(ElEm *em, uint32_t at, MirBlock chain) {
  em_br(em, at, chain, NULL, 0);
  em->f->blocks.ptr[at].term_loc = em->tail->loc;
  em->exited = true;
}

static bool el_share_drops(ElEm *em, uint32_t at, const MirValue *owners, uint32_t count) {
  MirBlock next = chain_root(em);
  if (next == MIR_NONE) {
    return false;
  }
  for (uint32_t i = count; i-- > 0;) {
    next = chain_link(em, next, owners[i]);
  }
  leave_by(em, at, next);
  return true;
}

static bool el_share_list(ElEm *em, uint32_t at, ElNode *tip) {
  const MirBlock root = chain_root(em);
  if (root == MIR_NONE) {
    return false;
  }
  uint32_t fresh = 0;
  const ElNode *base = tip;
  while (base != NULL && base->block == MIR_NONE) {
    if (mh_has(&em->flagged, base->v)) {
      return false;
    }
    fresh++;
    base = base->next;
  }
  if (fresh > 0) {
    ElNode **nodes = MS_ARENA_NEW_ARRAY(em->cx->ma, ElNode *, (size_t)fresh + 1);
    ElNode *node = tip;
    for (uint32_t i = fresh; i-- > 0; node = (ElNode *)(uintptr_t)node->next) {
      nodes[i] = node;
    }
    MirBlock next = base != NULL ? base->block : root;
    for (uint32_t i = 0; i < fresh; i++) {
      next = chain_link(em, next, nodes[i]->v);
      nodes[i]->block = next;
    }
  }
  leave_by(em, at, tip->block);
  return true;
}

/* ---- cleanup at scope end (formerly mir_elab_close.c) ---- */

static MirValue em_is_error(ElEm *em, uint32_t at, MirValue result) {
  const MirValue tag = em_push(em, at, MOP_AltTag, &result, 1, mir_imm_none(), MIR_INT);
  const MirValue err = em_push(em, at, MOP_IConst, NULL, 0, mir_imm_int(1), MIR_INT);
  const MirValue pair[2] = {tag, err};
  return em_push(em, at, MOP_ICmp, pair, 2, mir_imm_cc(MCC_EQ), MIR_BOOL);
}

static bool ok_unit(ElEm *em, uint32_t at, MirTy rty, MirValue *out) {
  const MirTyData *data = mir_ty_data(em->m, rty);
  if (data->kind != MK_ALT) {
    return el_fail(em->cx, "a fallible close returns a Result");
  }
  if (em->m->alts.ptr[data->id].cases[0].fields[0].ty != MIR_VOID) {
    return el_fail(em->cx, "a moved slot owner whose close succeeds with a value");
  }
  const MirValue unit = em_push(em, at, MOP_VoidConst, NULL, 0, mir_imm_none(), MIR_VOID);
  *out = em_push(em, at, MOP_AltNew, &unit, 1, (MirImm){.tag = MI_CASE, .a = data->id, .b = 0}, rty);
  return true;
}

static bool close_maybe_closed(ElEm *em, uint32_t *at, MirValue value, uint32_t close, MirValue *out) {
  const MirTy rty = em->m->funcs.ptr[close].ret;
  MirValue key = MIR_NONE, flag = MIR_NONE;
  if (!em_flag_of(&em->ckeys, value, &key) || !em_flag_of(&em->flags, key, &flag)) {
    return el_fail(em->cx, "a maybe-closed owner without a flag");
  }
  MirBlock yes = 0, no = 0, join = 0;
  split(em, *at, flag, &yes, &no, &join);
  MirValue again = MIR_NONE, none = MIR_NONE, real = MIR_NONE;
  if (!em_close_result(em, yes, value, close, &again)) {
    return false;
  }
  em_drop_owned(em, yes, again);
  if (!ok_unit(em, yes, rty, &none) || !em_close_result(em, no, value, close, &real)) {
    return false;
  }
  *out = finish_join(em, yes, no, join, none, real, rty);
  *at = join;
  return true;
}

static bool close_flagged(ElEm *em, uint32_t *at, MirValue value, ElSt kind, uint32_t close, MirValue *out) {
  const MirTy rty = em->m->funcs.ptr[close].ret;
  MirValue flag = MIR_NONE, closed = MIR_NONE, none = MIR_NONE;
  if (!em_flag_of(&em->flags, value, &flag)) {
    return el_fail(em->cx, "a moved slot owner without a drop flag");
  }
  MirBlock yes = 0, no = 0, join = 0;
  split(em, *at, flag, &yes, &no, &join);
  uint32_t yes_end = yes;
  if (!(kind == EL_CLOSED_OR_MOVED ? close_maybe_closed(em, &yes_end, value, close, &closed)
                                    : em_close_result(em, yes, value, close, &closed)) ||
      !ok_unit(em, no, rty, &none)) {
    return false;
  }
  *out = finish_join(em, yes_end, no, join, closed, none, rty);
  *at = join;
  return true;
}

static bool cleanup_fallible(ElEm *em, uint32_t *at, MirValue value, ElSt kind, uint32_t close, MirValue *outcome) {
  if (el_is_part(kind)) {
    return el_fail(em->cx, "a partially moved slot owner");
  }
  MirValue result = MIR_NONE;
  if (kind == EL_CLOSED) {
    const bool ok = em_close_result(em, *at, value, close, &result);
    if (ok) {
      em_drop_owned(em, *at, result);
    }
    return ok;
  }
  const bool ok = kind == EL_MAYBE_CLOSED ? close_maybe_closed(em, at, value, close, &result)
                  : kind == EL_LIVE       ? em_close_result(em, *at, value, close, &result)
                                          : close_flagged(em, at, value, kind, close, &result);
  if (!ok) {
    return false;
  }
  if (*outcome == MIR_NONE) {
    *outcome = result;
  } else {
    const MirValue first = *outcome;
    const MirValue failed = em_is_error(em, *at, first);
    MirBlock keep = 0, replace = 0, join = 0;
    split(em, *at, failed, &keep, &replace, &join);
    em_drop_owned(em, keep, result);
    em_drop_owned(em, replace, first);
    *outcome = finish_join(em, keep, replace, join, first, result, em->m->funcs.ptr[close].ret);
    *at = join;
  }
  return true;
}

static bool cleanup_one(ElEm *em, uint32_t *at, MirValue value, ElSt kind, MirValue *outcome) {
  MirValue flag = MIR_NONE;
  (void)em_flag_of(&em->flags, value, &flag);
  if (em->cx->tag_kind[value] >= 2) {
    if (mir_value_ty(em->f, value) != MIR_PTR) {
      return el_fail(em->cx, "only a memory slot owner has a close function");
    }
    uint32_t close = 0;
    if (!em_closer(em, value, &close)) {
      return false;
    }
    if (em->m->funcs.ptr[close].has_slot_result) {
      return cleanup_fallible(em, at, value, kind, em->m->funcs.ptr[close].slot_result, outcome);
    }
    if (el_is_part(kind)) {
      return el_fail(em->cx, "a partially moved closing owner");
    }
    if (kind == EL_LIVE || kind == EL_CLOSED || kind == EL_MAYBE_CLOSED) {
      return close_slot(em, *at, value);
    }
    return emit_flagged_slot_close(em, at, value, flag, false);
  }
  if (el_is_part(kind)) {
    const ElPart *part = el_part_of(em->cx, kind);
    em_push(em, *at, MOP_AltRelease, &value, 1, (MirImm){.tag = MI_ALTMASK, .a = part->alt, .b = part->cs, .c = part->mask},
            EM_NO_RESULT);
    return true;
  }
  if (kind == EL_CLOSED || kind == EL_MAYBE_CLOSED || kind == EL_CLOSED_OR_MOVED) {
    return el_fail(em->cx, "only a memory slot owner is closed by hand");
  }
  if (kind == EL_LIVE) {
    em_push(em, *at, MOP_Drop, &value, 1, mir_imm_none(), EM_NO_RESULT);
    return true;
  }
  if (flag == MIR_NONE) {
    return el_fail(em->cx, "a moved owner without a drop flag");
  }
  const MirValue args[2] = {flag, value};
  em_push(em, *at, MOP_DropIf, args, 2, mir_imm_none(), EM_NO_RESULT);
  return true;
}

static int64_t latest_first(uint8_t *env, const uint8_t *x, const uint8_t *y) {
  (void)env;
  ByPosition a, b;
  __builtin_memcpy(&a, x, sizeof a);
  __builtin_memcpy(&b, y, sizeof b);
  return (int64_t)b.pos - (int64_t)a.pos;
}

static bool cleanup_scope(ElEm *em, uint32_t *at, ElState *state, int64_t scope, MirValue *outcome, MirValue kept) {
  const ElCx *cx = em->cx;
  if ((uint64_t)scope >= cx->nscopes) {
    return true;
  }
  if (em->tail != NULL && kept == MIR_NONE && *outcome == MIR_NONE && !state->tainted && state->tip != NULL &&
      state->tip->uniform && state->tip->scope == scope && el_share_list(em, *at, state->tip)) {
    return true;
  }
  if (state->seq.len == 0) {
    return true;
  }
  const MirIdList *list = &cx->owners[scope];
  const uint32_t bound = state->seq.len < list->len ? state->seq.len : (uint32_t)list->len;
  if (em->nowners < bound) {
    em->nowners = bound * 2;
    em->owners = MS_ARENA_NEW_ARRAY_UNINIT(cx->ma, ByPosition, em->nowners);
  }
  ByPosition *owners = em->owners;
  uint32_t count = 0;
  if (state->seq.len < list->len) {
    uint64_t stack[64];
    uint64_t *entries = state->seq.len <= MS_COUNT_OF(stack) ? stack : posmap_values(cx->ma, &state->seq);
    const uint32_t nentries = entries == stack ? posmap_values_into(&state->seq, stack) : state->seq.len;
    for (uint32_t i = nentries; i-- > 0;) {
      const MirValue v = (MirValue)(entries[i] >> 32);
      if (el_tagged(cx, v) && cx->tag_scope[v] == scope) {
        owners[count++] = (ByPosition){v, (ElSt)entries[i], i};
      }
    }
  } else {
    bool ascending = true;
    for (size_t i = 0; i < list->len; i++) {
      ByPosition owner = {list->ptr[i], 0, 0};
      if (el_get(state, owner.v, &owner.s) && el_position_of(state, owner.v, &owner.pos)) {
        ascending = ascending && (count == 0 || owners[count - 1].pos < owner.pos);
        owners[count++] = owner;
      }
    }
    if (ascending) {
      for (uint32_t i = 0; i < count / 2; i++) {
        const ByPosition swap = owners[i];
        owners[i] = owners[count - 1 - i];
        owners[count - 1 - i] = swap;
      }
    } else if (count > 1) {
      ms_sort((uint8_t *)owners, count, sizeof *owners, latest_first, NULL);
    }
  }
  uint32_t shared = 0;
  while (em->tail != NULL && shared < count && owners[count - 1 - shared].s == EL_LIVE &&
         cx->tag_kind[owners[count - 1 - shared].v] == 0 && !mh_has(&em->flagged, owners[count - 1 - shared].v)) {
    shared++;
  }
  if (shared < 2) {
    shared = 0;
  }
  for (uint32_t i = 0; i < count; i++) {
    if (i == count - shared && shared > 0 && *outcome == MIR_NONE) {
      MirValue *values = MS_ARENA_NEW_ARRAY(cx->ma, MirValue, (size_t)shared + 1);
      for (uint32_t k = 0; k < shared; k++) {
        values[k] = owners[count - shared + k].v;
      }
      if (el_share_drops(em, *at, values, shared)) {
        return true;
      }
    }
    el_remove(em->cx, state, owners[i].v);
    if (owners[i].v == kept) {
      continue;
    }
    const bool moved_out = owners[i].s == EL_MOVED && !mh_has(&em->flagged, owners[i].v);
    if (!moved_out && !cleanup_one(em, at, owners[i].v, owners[i].s, outcome)) {
      return false;
    }
  }
  return true;
}

static bool error_edge(ElEm *em, uint32_t at, ElState *state, int64_t scope, MirValue first) {
  ElCx *cx = em->cx;
  ElState rest = *state;
  MirValue outcome = first;
  int64_t current = (uint64_t)scope < cx->nscopes && cx->has_parent[scope] ? cx->parent[scope] : -1;
  while (current >= 0) {
    if (!cleanup_scope(em, &at, &rest, current, &outcome, em->pending)) {
      return false;
    }
    current = (uint64_t)current < cx->nscopes && cx->has_parent[current] ? cx->parent[current] : -1;
  }
  uint32_t count = 0;
  const ElOwner *owners = el_owners(em->cx, &rest, &count);
  for (uint32_t i = count; i-- > 0;) {
    const MirValue value = owners[i].v;
    MirValue flag = MIR_NONE;
    if (em->pending == value) {
      continue;
    }
    if (owners[i].st == EL_LIVE) {
      em_push(em, at, MOP_Drop, &value, 1, mir_imm_none(), EM_NO_RESULT);
    } else if (mh_has(&em->flagged, value)) {
      if (!em_flag_of(&em->flags, value, &flag)) {
        return el_fail(em->cx, "no drop flag for %%%u", value);
      }
      const MirValue args[2] = {flag, value};
      em_push(em, at, MOP_DropIf, args, 2, mir_imm_none(), EM_NO_RESULT);
    }
  }
  if (!em->f->has_close_exit) {
    return el_fail(em->cx, "a fallible close needs the function's close exit");
  }
  const MirFunc *func = em->f;
  const MirValue with_pending[2] = {outcome, em->pending};
  const MirValue ret = em->pending != MIR_NONE
                           ? em_push(em, at, MOP_Call, with_pending, 2, mir_imm_func(func->close_exit[1]), func->ret)
                           : em_push(em, at, MOP_Call, &outcome, 1, mir_imm_func(func->close_exit[0]), func->ret);
  em->f->blocks.ptr[at].term = (MirTerm){.kind = MT_RET, .value = ret};
  return true;
}

static bool em_exit(ElEm *em, uint32_t *cur, ElState *state, int64_t scope) {
  MirValue first = MIR_NONE;
  if (!cleanup_scope(em, cur, state, scope, &first, MIR_NONE)) {
    return false;
  }
  if (first == MIR_NONE) {
    return true;
  }
  const MirValue failed = em_is_error(em, *cur, first);
  const MirBlock err = em_new_block(em), after = em_new_block(em);
  em_drop_owned(em, after, first);
  em_condbr(em, *cur, failed, err, after);
  if (!error_edge(em, err, state, scope, first)) {
    return false;
  }
  *cur = after;
  return true;
}

/* ---- edges (formerly mir_elab_edge.c) ---- */

typedef struct EmEdge {
  MirValue *args;
  uint32_t nargs;
  bool trampoline;
  MirInstList insts;
} EmEdge;

static bool is_flag_param(const ElFparams *fp, MirValue param) {
  for (size_t i = 0; i < fp->param.len; i++) {
    if (fp->param.ptr[i] == param) {
      return true;
    }
  }
  return false;
}

static bool edge_flag(ElEm *em, uint32_t at, MirValue owner, const MirValue *moved, uint32_t nmoved, MirValue *flag) {
  bool was_moved = false;
  for (uint32_t i = 0; i < nmoved; i++) {
    was_moved = was_moved || moved[i] == owner;
  }
  if (was_moved && mh_has(&em->flagged, owner)) {
    *flag = em_bconst(em, at, false);
    return true;
  }
  if (em_flag_of(&em->flags, owner, flag)) {
    return true;
  }
  if (mh_has(&em->flagged, owner)) {
    *flag = em_bconst(em, at, false);
    return true;
  }
  return el_fail(em->cx, "no drop flag for %%%u", owner);
}

static bool edge_build(ElEm *em, uint32_t cur, const ElState *state, const MirTarget *target, const ElFparams *fparams,
                       EmEdge *out) {
  const MirBlockData *dest = &em->f->blocks.ptr[target->block];
  const ElFparams *fp = &fparams[target->block];
  MirValue *args = MS_ARENA_NEW_ARRAY(&em->m->arena, MirValue, (size_t)target->nargs + fp->key.len + 1);
  if (target->nargs > 0) {
    __builtin_memcpy(args, target->args, sizeof(MirValue) * target->nargs);
  }
  MirValue *moved = MS_ARENA_NEW_ARRAY(em->cx->ma, MirValue, (size_t)target->nargs + 1);
  uint32_t nmoved = 0, used = 0;
  bool per_edge = false;
  for (size_t p = 0; p < dest->params.len && used < target->nargs; p++) {
    if (is_flag_param(fp, dest->params.ptr[p].value)) {
      continue;
    }
    const MirValue arg = args[used++];
    if (dest->params.ptr[p].mode == MM_MOVE && mir_needs_drop(em->m, mir_value_ty(em->f, arg))) {
      moved[nmoved++] = arg;
      per_edge = per_edge || mh_has(&em->flagged, arg);
    }
  }
  uint32_t nredefined = 0;
  const MirValue *redefined = el_own_params(em->cx, target->block, &nredefined);
  for (uint32_t i = 0; i < nredefined && !per_edge; i++) {
    MirValue old_flag = MIR_NONE;
    per_edge = mh_has(&em->flagged, redefined[i]) && em_flag_of(&em->flags, redefined[i], &old_flag);
  }
  const uint32_t at = per_edge ? em_new_block(em) : cur;
  used = 0;
  for (size_t p = 0; p < dest->params.len && used < target->nargs; p++) {
    if (is_flag_param(fp, dest->params.ptr[p].value)) {
      continue;
    }
    const MirValue arg = args[used];
    ElSt kind = 0;
    if (dest->params.ptr[p].mode == MM_MOVE && mir_needs_drop(em->m, mir_value_ty(em->f, arg))) {
      if (el_get(state, arg, &kind) && kind == EL_MOVED && !mh_has(&em->cx->disown_moves, arg)) {
        args[used] = em_push(em, at, MOP_Undef, NULL, 0, mir_imm_none(), mir_value_ty(em->f, arg));
      } else {
        args[used] = em_move_arg(em, at, arg);
      }
    }
    used++;
  }
  for (uint32_t i = 0; i < nredefined; i++) {
    MirValue old_flag = MIR_NONE;
    if (mh_has(&em->flagged, redefined[i]) && em_flag_of(&em->flags, redefined[i], &old_flag)) {
      const MirValue settle[2] = {old_flag, redefined[i]};
      em_push(em, at, MOP_DropIf, settle, 2, mir_imm_none(), EM_NO_RESULT);
    }
  }
  uint32_t nargs = target->nargs;
  for (size_t i = 0; i < fp->key.len; i++) {
    if (!edge_flag(em, at, fp->key.ptr[i], moved, nmoved, &args[nargs])) {
      return false;
    }
    nargs++;
  }
  *out = (EmEdge){.args = args, .nargs = nargs, .trampoline = per_edge};
  if (per_edge) {
    out->insts = em->f->blocks.ptr[at].insts;
    mir_block_list_truncate(&em->f->blocks, em->f->blocks.len - 1);
  }
  return true;
}

static bool em_edges(ElEm *em, uint32_t cur, const ElState *state, MirTerm *term, const ElFparams *fparams) {
  const uint32_t ntargets = mir_term_ntargets(term);
  MirBlock *tramps = MS_ARENA_NEW_ARRAY(em->cx->ma, MirBlock, (size_t)ntargets + 1);
  EmEdge *edges = MS_ARENA_NEW_ARRAY(em->cx->ma, EmEdge, (size_t)ntargets + 1);
  for (uint32_t i = 0; i < ntargets; i++) {
    MirTarget *target = mir_term_target(term, i);
    if (!edge_build(em, cur, state, target, fparams, &edges[i])) {
      return false;
    }
    if (edges[i].trampoline) {
      const MirBlock tramp = em_new_block(em);
      const MirBlock dest = target->block;
      *target = (MirTarget){tramp, NULL, 0};
      em_br(em, tramp, dest, edges[i].args, edges[i].nargs);
      tramps[i] = tramp;
    } else {
      target->args = edges[i].args;
      target->nargs = edges[i].nargs;
    }
  }
  for (uint32_t i = 0; i < ntargets; i++) {
    if (edges[i].trampoline) {
      em->f->blocks.ptr[tramps[i]].insts = edges[i].insts;
    }
  }
  return true;
}

/* ---- block rebuilding (formerly mir_elab_block.c) ---- */

static void known_flags(ElEm *em, uint32_t block, const ElState *state) {
  const uint64_t *owners = mh_keys(em->cx->ma, &em->ckeys);
  for (uint32_t i = 0; i < em->ckeys.n; i++) {
    uint64_t key = 0;
    ElSt kind = 0;
    if (mh_get(&em->ckeys, owners[i], &key) && el_get(state, (MirValue)owners[i], &kind) && !mh_has(&em->flags, key) &&
        (kind == EL_LIVE || kind == EL_CLOSED)) {
      (void)mh_put(em->cx->ma, &em->flags, key, em_bconst(em, block, kind == EL_CLOSED));
    }
  }
}

static bool emit_marker(ElEm *em, uint32_t *cur, ElState *state, const MirInst *inst, bool *done) {
  *done = true;
  ElCx *cx = em->cx;
  const MirValue value = inst->nargs > 0 ? inst->args[0] : MIR_NONE;
  ElSt was = EL_LIVE;
  MirValue key = MIR_NONE;
  switch ((MirOp)inst->op) {
  case MOP_ScopeDisown: {
    const bool had = el_get(state, value, &was);
    if (!el_apply(cx, state, inst)) {
      return false;
    }
    if (el_is_slot_owner(cx, value) && had && (was == EL_LIVE || was == EL_CLOSED) && mh_has(&em->flagged, value)) {
      (void)mh_put(cx->ma, &em->flags, value, em_bconst(em, *cur, false));
    }
    return true;
  }
  case MOP_ScopeUnpin:
    return el_apply(cx, state, inst);
  case MOP_ScopeMark: {
    const bool lend = inst->imm.i == 3, refill = inst->imm.i == 2 || lend;
    const bool had = el_get(state, value, &was);
    const bool moved = had && (was == EL_MOVED || was == EL_MAYBE || was == EL_CLOSED_OR_MOVED);
    if (!el_apply(cx, state, inst) || (refill && (!lend || moved) && !em_refill(em, cur, value, had, was))) {
      return false;
    }
    if (em_flag_of(&em->ckeys, value, &key)) {
      (void)mh_put(cx->ma, &em->flags, key, em_bconst(em, *cur, !refill && inst->imm.i == 1));
    }
    return true;
  }
  case MOP_ScopeBegin:
    return true;
  case MOP_ScopeOwn: {
    const bool had = el_get(state, value, &was);
    if (!el_apply(cx, state, inst)) {
      return false;
    }
    if (had && was == EL_MOVED && el_is_slot_owner(cx, value)) {
      em_set_held(em, *cur, value);
      return true;
    }
    if (mh_has(&em->flagged, value) && el_is_slot_owner(cx, value)) {
      (void)mh_put(cx->ma, &em->flags, value, em_bconst(em, *cur, true));
    }
    if (em_flag_of(&em->ckeys, value, &key)) {
      (void)mh_put(cx->ma, &em->flags, key, em_bconst(em, *cur, false));
    }
    return true;
  }
  case MOP_ScopeEnd:
    return em_exit(em, cur, state, inst->imm.a);
  default:
    *done = false;
    return true;
  }
}

static bool emit_plain(ElEm *em, uint32_t cur, ElState *state, MirInst *inst, MirValue returned) {
  MirMode stack_modes[16];
  MirValue stack_named[16];
  MirMode *modes = inst->nargs <= 16 ? stack_modes : MS_ARENA_NEW_ARRAY(em->cx->ma, MirMode, inst->nargs);
  mir_arg_modes(em->m, em->f, inst, modes);
  /* Move state must follow the instruction's original named owners, not the `move.out` replacements. */
  MirValue *named = inst->nargs <= 16 ? stack_named : MS_ARENA_NEW_ARRAY(em->cx->ma, MirValue, inst->nargs);
  for (uint32_t k = 0; k < inst->nargs; k++) {
    named[k] = inst->args[k];
    if (modes[k] == MM_MOVE && mir_needs_drop(em->m, mir_value_ty(em->f, inst->args[k]))) {
      inst->args[k] = em_move_arg(em, cur, inst->args[k]);
    }
  }
  MirInst applied = *inst;
  applied.args = named;
  if (!el_apply(em->cx, state, &applied)) {
    return false;
  }
  if (inst->res != MIR_NONE && inst->res == returned) {
    em->pending = returned;
  }
  MirMode result = MM_BORROW;
  const bool owned = inst->res != MIR_NONE && mir_result_mode(em->m, em->f, inst, &result) && result == MM_MOVE &&
                     mir_needs_drop(em->m, mir_value_ty(em->f, inst->res));
  mir_inst_list_push(&em->f->blocks.ptr[cur].insts, *inst);
  if (owned) {
    em_set_held(em, cur, inst->res);
  }
  return true;
}

static MirValue pending_return(const MirBlockData *old) {
  const MirValue returned = old->term.kind == MT_RET ? old->term.value : MIR_NONE;
  for (size_t i = 0; i < old->insts.len && returned != MIR_NONE; i++) {
    if (old->insts.ptr[i].res == returned) {
      return MIR_NONE;
    }
  }
  return returned;
}

static bool emit_block(ElEm *em, uint32_t block, const ElState *entry, const ElFparams *fparams) {
  MirFunc *func = em->f;
  MirBlockData old = func->blocks.ptr[block];
  func->blocks.ptr[block] = mir_block_empty();
  func->blocks.ptr[block].params = old.params;
  func->blocks.ptr[block].cold = old.cold;
  em->flags = (MirHash){0};
  for (size_t i = 0; i < fparams[block].key.len; i++) {
    (void)mh_put(em->cx->ma, &em->flags, fparams[block].key.ptr[i], fparams[block].param.ptr[i]);
  }
  const MirValue returned = pending_return(&old), defined = old.term.kind == MT_RET ? old.term.value : MIR_NONE;
  em->pending = returned;
  ElState state = *entry;
  uint32_t cur = block;
  em->exited = false;
  size_t first = 0;
  if (old.insts.len > 0 && old.insts.ptr[0].op == MOP_DepthEnter) {
    mir_inst_list_push(&func->blocks.ptr[cur].insts, old.insts.ptr[0]);
    first = 1;
  }
  known_flags(em, block, &state);
  uint32_t nparams = 0;
  const MirValue *params = el_own_params(em->cx, block, &nparams);
  for (uint32_t i = 0; i < nparams; i++) {
    ElSt kind = 0;
    if (!el_get(&state, params[i], &kind)) {
      el_push(em->cx, &state, params[i], EL_LIVE);
    }
    em_set_held(em, cur, params[i]);
  }
  size_t last_end = old.insts.len;
  for (size_t i = old.insts.len; i-- > first && last_end == old.insts.len;) {
    last_end = old.insts.ptr[i].op == MOP_ScopeEnd ? i : last_end;
  }
  ElTail tail;
  const bool shares = last_end < old.insts.len && el_exit_tail(em, &old, last_end, &tail);
  bool ok = true;
  for (size_t i = first; i < old.insts.len && !em->exited && ok; i++) {
    MirInst inst = old.insts.ptr[i];
    bool done = false;
    em->tail = shares && i == last_end ? &tail : NULL;
    ok = emit_marker(em, &cur, &state, &inst, &done) && (done || emit_plain(em, cur, &state, &inst, defined));
  }
  em->tail = NULL;
  if (ok && em->exited) {
    func->blocks.ptr[cur].term_loc = old.term_loc;
    mir_inst_list_free(&old.insts);
    return true;
  }
  if (ok && returned != MIR_NONE) {
    ok = !mh_has(&em->flagged, returned) || el_fail(em->cx, "a drop-flagged owner is returned directly");
  }
  MirTerm term = old.term;
  ok = ok && em_edges(em, cur, &state, &term, fparams);
  func->blocks.ptr[cur].term = term;
  func->blocks.ptr[cur].term_loc = old.term_loc;
  mir_inst_list_free(&old.insts);
  return ok;
}

bool el_emit_blocks(ElCx *cx, MirModule *m, MirFunc *f, const MirBlock *order, uint32_t norder, const ElState *entry,
                    const bool *has, MirHash flagged, MirHash ckeys, const ElFparams *fparams) {
  ElEm em = {.cx = cx, .m = m, .f = f, .flagged = flagged, .ckeys = ckeys, .pending = MIR_NONE, .root = MIR_NONE};
  bool ok = true;
  for (uint32_t k = 0; k < norder && ok; k++) {
    ok = !has[order[k]] || emit_block(&em, order[k], &entry[order[k]], fparams);
  }
  return ok;
}
