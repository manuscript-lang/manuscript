/* compiler/mirpass/mir_elab_emit.c: drop elaboration emission (blocks, edges, shared unwind chains, cleanup). */
#include "base/map.h"
#include "base/sort.h"
#include "compiler/mirpass/pass_internal.h"
#include "compiler/mirpass/mir_pipeline.h"
#include "base/strbuild.h"

MS_MAP_DEFINE(ElChainMap, el_chain_map, uint64_t, uint32_t, ms_hash_u64_key, ms_equal_u64_key)

typedef struct ElTail { MirImm resume, undef_imm; bool has_undef; MirTy undef_ty; MirLoc loc; } ElTail;
typedef struct ElEm {
  ElCx *cx; MirModule *m; MirFunc *f;
  const bool *flagged; const MirValue *ckeys, *ckey_owners;
  uint32_t nckeys, nflags; MirValue *flags; ElChainMap chain;
  MirValue pending, root; const ElTail *tail; bool exited; ElTail root_tail;
  ElOwner *owners; uint32_t nowners;
} ElEm;

static MirBlock em_new_block(ElEm *em) { const MirBlock b = mir_new_block(em->f); em->f->blocks.ptr[b].term_loc = MIR_LOC_NONE; return b; }
static MirValue em_push(ElEm *em, uint32_t at, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty) {
  return mir_block_emit(em->m, em->f, &em->f->blocks.ptr[at], op, args, nargs, imm, ty, MIR_LOC_NONE);
}
static void em_drop_if(ElEm *em, uint32_t at, MirValue flag, MirValue value) { const MirValue args[2] = {flag, value}; em_push(em, at, MOP_DropIf, args, 2, mir_imm_none(), MIR_NONE); }
static MirValue em_bconst(ElEm *em, uint32_t at, bool value) { return em_push(em, at, MOP_Const, NULL, 0, (MirImm){.tag = MI_BOOL, .a = value ? 1 : 0}, MIR_BOOL); }
static void em_br(ElEm *em, uint32_t at, MirBlock to, const MirValue *args, uint32_t nargs) { em->f->blocks.ptr[at].term = (MirTerm){.kind = MT_BR, .a = {to, mir_args_copy(em->m, args, nargs), nargs}}; }
static void em_condbr(ElEm *em, uint32_t at, MirValue cond, MirBlock then, MirBlock otherwise) { em->f->blocks.ptr[at].term = (MirTerm){.kind = MT_CONDBR, .value = cond, .a = {then, NULL, 0}, .b = {otherwise, NULL, 0}}; }

static MirValue finish_join(ElEm *em, uint32_t yes, uint32_t no, MirBlock join, MirValue yes_val, MirValue no_val, MirTy ty) {
  em_br(em, yes, join, &yes_val, 1); em_br(em, no, join, &no_val, 1);
  const MirValue param = mir_new_value(em->f, ty);
  mir_block_param_list_push(&em->f->blocks.ptr[join].params, (MirBlockParam){param, (uint8_t)MM_MOVE});
  return param;
}

static void split(ElEm *em, uint32_t at, MirValue flag, MirBlock *yes, MirBlock *no, MirBlock *join) {
  *yes = em_new_block(em); *no = em_new_block(em); *join = em_new_block(em); em_condbr(em, at, flag, *yes, *no);
}

static bool em_flagged(const ElEm *em, MirValue v) { return v < em->cx->nvalues0 && em->flagged[v]; }
static bool em_ckey_of(const ElEm *em, MirValue v, MirValue *out) { if (v >= em->cx->nvalues0 || em->ckeys[v] == MIR_NONE) return false; *out = em->ckeys[v]; return true; }
static bool em_flag_of(const ElEm *em, MirValue key, MirValue *out) { if (key >= em->nflags || em->flags[key] == MIR_NONE) return false; *out = em->flags[key]; return true; }
static void em_flag_set(ElEm *em, MirValue key, MirValue val) { if (key < em->nflags) em->flags[key] = val; }
static void em_drop_owned(ElEm *em, uint32_t at, MirValue value) { if (mir_needs_drop(em->m, mir_value_ty(em->f, value))) em_push(em, at, MOP_Drop, &value, 1, mir_imm_none(), MIR_NONE); }
static void em_set_held(ElEm *em, uint32_t at, MirValue value) { if (em_flagged(em, value)) em_flag_set(em, value, em_bconst(em, at, true)); }

static MirValue em_move_arg(ElEm *em, uint32_t at, MirValue arg) {
  if (!em_flagged(em, arg)) return arg;
  const MirValue moved = em_push(em, at, MOP_MoveOut, &arg, 1, mir_imm_none(), mir_value_ty(em->f, arg));
  em_flag_set(em, arg, em_bconst(em, at, false)); return moved;
}

/* ---- shielded close ---- */

static bool em_closer(ElEm *em, MirValue value, uint32_t *close) {
  const int64_t kind = em->cx->tag_kind[value];
  if (kind < 2) return el_fail(em->cx, "a closing owner needs a `close` function");
  *close = (uint32_t)(kind - 2); return true;
}

static bool emit_shielded_close(ElEm *em, uint32_t at, MirValue value, uint32_t call_fn, uint32_t closer_fn, MirValue *result) {
  if (em->cx->shield_enter == MIR_NONE) return el_fail(em->cx, "a closing owner needs the shield calls");
  em_push(em, at, MOP_Call, NULL, 0, mir_imm_ext(em->cx->shield_enter), MIR_VOID);
  const MirTy ret = result != NULL ? em->m->funcs.ptr[call_fn].ret : MIR_VOID;
  const MirValue res = em_push(em, at, MOP_Call, &value, 1, mir_imm_func(call_fn), ret);
  if (result != NULL) *result = res;
  em_push(em, at, MOP_Call, NULL, 0, mir_imm_ext(em->cx->shield_exit), MIR_VOID);
  const MirFunc *closer = &em->m->funcs.ptr[closer_fn];
  if (closer->has_slot_close) {
    const MirValue left = em_push(em, at, MOP_Take, &value, 1, (MirImm){.tag = MI_TY, .a = closer->slot_close}, closer->slot_close);
    em_push(em, at, MOP_Drop, &left, 1, mir_imm_none(), MIR_NONE);
  }
  return true;
}

static bool close_slot(ElEm *em, uint32_t at, MirValue value) { uint32_t c = 0; return em_closer(em, value, &c) && emit_shielded_close(em, at, value, c, c, NULL); }
static bool em_close_result(ElEm *em, uint32_t at, MirValue value, uint32_t close, MirValue *result) { uint32_t c = 0; return em_closer(em, value, &c) && emit_shielded_close(em, at, value, close, c, result); }

static bool close_replaced(ElEm *em, uint32_t at, MirValue value) {
  uint32_t close = 0; if (!em_closer(em, value, &close)) return false;
  const MirFunc *closer = &em->m->funcs.ptr[close];
  if (!closer->has_slot_result) return emit_shielded_close(em, at, value, close, close, NULL);
  MirValue result = MIR_NONE;
  if (!emit_shielded_close(em, at, value, closer->slot_result, close, &result)) return false;
  em_drop_owned(em, at, result); return true;
}

static bool emit_flagged_slot_close(ElEm *em, uint32_t *at, MirValue value, MirValue flag, bool refill) {
  if (flag == MIR_NONE) return el_fail(em->cx, "a moved slot owner without a drop flag");
  MirBlock yes = 0, no = 0, join = 0; split(em, *at, flag, &yes, &no, &join);
  if (!(refill ? close_replaced(em, yes, value) : close_slot(em, yes, value))) return false;
  em_br(em, yes, join, NULL, 0); em_br(em, no, join, NULL, 0);
  if (refill) em_set_held(em, join, value);
  *at = join; return true;
}

static bool em_refill(ElEm *em, uint32_t *at, MirValue value, bool has_state, ElSt was) {
  MirValue flag = MIR_NONE; (void)em_flag_of(em, value, &flag);
  if (has_state && was == EL_MOVED) { em_set_held(em, *at, value); return true; }
  if (!has_state || (was != EL_MAYBE && was != EL_CLOSED_OR_MOVED)) return close_replaced(em, *at, value);
  return emit_flagged_slot_close(em, at, value, flag, true);
}

/* ---- shared unwind drop chains ---- */

static bool el_exit_tail(const ElEm *em, const MirBlockData *old, size_t at, ElTail *tail) {
  const MirInstList *insts = &old->insts; const size_t rest = insts->len - at - 1;
  if (!old->cold || old->term.kind != MT_RET || rest == 0 || rest > 2) return false;
  const MirInst *resume = &insts->ptr[at + 1];
  if (!mir_call_ext(resume) || resume->nargs != 0) return false;
  *tail = (ElTail){.resume = resume->imm, .loc = old->term_loc};
  if (rest == 1) return old->term.value == MIR_NONE;
  const MirInst *undef = &insts->ptr[at + 2];
  if (undef->op != MOP_Undef || undef->res == MIR_NONE || old->term.value != undef->res) return false;
  tail->has_undef = true; tail->undef_imm = undef->imm; tail->undef_ty = mir_value_ty(em->f, undef->res); return true;
}

static MirBlock new_cold_block(ElEm *em) { const MirBlock b = em_new_block(em); em->f->blocks.ptr[b].cold = true; return b; }

static MirBlock chain_root(ElEm *em) {
  if (em->root != MIR_NONE) {
    const ElTail *x = &em->root_tail, *y = em->tail;
    const bool same = x->resume.a == y->resume.a && x->has_undef == y->has_undef &&
                      (!x->has_undef || (x->undef_ty == y->undef_ty && x->undef_imm.tag == y->undef_imm.tag && x->undef_imm.i == y->undef_imm.i));
    return same ? em->root : MIR_NONE;
  }
  const ElTail *tail = em->tail; const MirBlock root = new_cold_block(em);
  em_push(em, root, MOP_Call, NULL, 0, tail->resume, MIR_VOID);
  em->f->blocks.ptr[root].insts.ptr[0].loc = tail->loc;
  MirValue result = MIR_NONE;
  if (tail->has_undef) { result = em_push(em, root, MOP_Undef, NULL, 0, tail->undef_imm, tail->undef_ty); em->f->blocks.ptr[root].insts.ptr[1].loc = tail->loc; }
  em->f->blocks.ptr[root].term = (MirTerm){.kind = MT_RET, .value = result}; em->f->blocks.ptr[root].term_loc = tail->loc;
  em->root = root; em->root_tail = *tail; return root;
}

static MirBlock chain_link(ElEm *em, MirBlock next, MirValue owner) {
  const uint64_t key = (uint64_t)next << 32 | owner;
  const uint32_t *found = el_chain_map_get(&em->chain, key);
  if (found != NULL) return *found;
  const MirBlock drop = new_cold_block(em);
  em_push(em, drop, MOP_Drop, &owner, 1, mir_imm_none(), MIR_NONE);
  em->f->blocks.ptr[drop].insts.ptr[0].loc = em->tail->loc;
  em_br(em, drop, next, NULL, 0); em->f->blocks.ptr[drop].term_loc = em->tail->loc;
  el_chain_map_put(&em->chain, key, drop); return drop;
}

static void leave_by(ElEm *em, uint32_t at, MirBlock chain) { em_br(em, at, chain, NULL, 0); em->f->blocks.ptr[at].term_loc = em->tail->loc; em->exited = true; }

static bool el_share_list(ElEm *em, uint32_t at, ElNode *tip) {
  const MirBlock root = chain_root(em); if (root == MIR_NONE) return false;
  uint32_t fresh = 0; const ElNode *base = tip;
  while (base != NULL && base->block == MIR_NONE) { if (em_flagged(em, base->v)) return false; fresh++; base = base->next; }
  if (fresh > 0) {
    ElNode **nodes = MS_ARENA_NEW_ARRAY(em->cx->ma, ElNode *, (size_t)fresh + 1); ElNode *node = tip;
    for (uint32_t i = fresh; i-- > 0; node = (ElNode *)(uintptr_t)node->next) nodes[i] = node;
    MirBlock next = base != NULL ? base->block : root;
    for (uint32_t i = 0; i < fresh; i++) { next = chain_link(em, next, nodes[i]->v); nodes[i]->block = next; }
  }
  leave_by(em, at, tip->block); return true;
}

/* ---- cleanup at scope end ---- */

static MirValue em_is_error(ElEm *em, uint32_t at, MirValue result) {
  const MirValue pair[2] = {em_push(em, at, MOP_AltTag, &result, 1, mir_imm_none(), MIR_INT), em_push(em, at, MOP_Const, NULL, 0, mir_imm_int(1), MIR_INT)};
  return em_push(em, at, MOP_ICmp, pair, 2, mir_imm_cc(MCC_EQ), MIR_BOOL);
}

static bool ok_unit(ElEm *em, uint32_t at, MirTy rty, MirValue *out) {
  const MirTyData *data = mir_ty_data(em->m, rty);
  if (data->kind != MK_ALT) return el_fail(em->cx, "a fallible close returns a Result");
  if (em->m->alts.ptr[data->id].cases[0].fields[0].ty != MIR_VOID) return el_fail(em->cx, "a moved slot owner whose close succeeds with a value");
  const MirValue unit = em_push(em, at, MOP_Const, NULL, 0, mir_imm_none(), MIR_VOID);
  *out = em_push(em, at, MOP_AltNew, &unit, 1, (MirImm){.tag = MI_CASE, .a = data->id, .b = 0}, rty); return true;
}

static bool close_maybe_closed(ElEm *em, uint32_t *at, MirValue value, uint32_t close, MirValue *out) {
  const MirTy rty = em->m->funcs.ptr[close].ret; MirValue key = MIR_NONE, flag = MIR_NONE, again = MIR_NONE, none = MIR_NONE, real = MIR_NONE;
  if (!em_ckey_of(em, value, &key) || !em_flag_of(em, key, &flag)) return el_fail(em->cx, "a maybe-closed owner without a flag");
  MirBlock yes = 0, no = 0, join = 0; split(em, *at, flag, &yes, &no, &join);
  if (!em_close_result(em, yes, value, close, &again)) return false;
  em_drop_owned(em, yes, again);
  if (!ok_unit(em, yes, rty, &none) || !em_close_result(em, no, value, close, &real)) return false;
  *out = finish_join(em, yes, no, join, none, real, rty); *at = join; return true;
}

static bool close_flagged(ElEm *em, uint32_t *at, MirValue value, ElSt kind, uint32_t close, MirValue *out) {
  const MirTy rty = em->m->funcs.ptr[close].ret; MirValue flag = MIR_NONE, closed = MIR_NONE, none = MIR_NONE;
  if (!em_flag_of(em, value, &flag)) return el_fail(em->cx, "a moved slot owner without a drop flag");
  MirBlock yes = 0, no = 0, join = 0; split(em, *at, flag, &yes, &no, &join); uint32_t yes_end = yes;
  if (!(kind == EL_CLOSED_OR_MOVED ? close_maybe_closed(em, &yes_end, value, close, &closed) : em_close_result(em, yes, value, close, &closed)) ||
      !ok_unit(em, no, rty, &none)) return false;
  *out = finish_join(em, yes_end, no, join, closed, none, rty); *at = join; return true;
}

static bool cleanup_fallible(ElEm *em, uint32_t *at, MirValue value, ElSt kind, uint32_t close, MirValue *outcome) {
  if (el_is_part(kind)) return el_fail(em->cx, "a partially moved slot owner");
  MirValue result = MIR_NONE;
  if (kind == EL_CLOSED) { const bool ok = em_close_result(em, *at, value, close, &result); if (ok) em_drop_owned(em, *at, result); return ok; }
  const bool ok = kind == EL_MAYBE_CLOSED ? close_maybe_closed(em, at, value, close, &result)
                  : kind == EL_LIVE       ? em_close_result(em, *at, value, close, &result)
                                          : close_flagged(em, at, value, kind, close, &result);
  if (!ok) return false;
  if (*outcome == MIR_NONE) { *outcome = result; return true; }
  const MirValue first = *outcome; MirBlock keep = 0, replace = 0, join = 0;
  split(em, *at, em_is_error(em, *at, first), &keep, &replace, &join);
  em_drop_owned(em, keep, result); em_drop_owned(em, replace, first);
  *outcome = finish_join(em, keep, replace, join, first, result, em->m->funcs.ptr[close].ret); *at = join; return true;
}

static bool cleanup_one(ElEm *em, uint32_t *at, MirValue value, ElSt kind, MirValue *outcome) {
  MirValue flag = MIR_NONE; (void)em_flag_of(em, value, &flag);
  if (em->cx->tag_kind[value] >= 2) {
    if (mir_value_ty(em->f, value) != MIR_PTR) return el_fail(em->cx, "only a memory slot owner has a close function");
    uint32_t close = 0; if (!em_closer(em, value, &close)) return false;
    if (em->m->funcs.ptr[close].has_slot_result) return cleanup_fallible(em, at, value, kind, em->m->funcs.ptr[close].slot_result, outcome);
    if (el_is_part(kind)) return el_fail(em->cx, "a partially moved closing owner");
    if (kind == EL_LIVE || kind == EL_CLOSED || kind == EL_MAYBE_CLOSED) return close_slot(em, *at, value);
    return emit_flagged_slot_close(em, at, value, flag, false);
  }
  if (el_is_part(kind)) { const ElPart *p = el_part_of(em->cx, kind); em_push(em, *at, MOP_Release, &value, 1, (MirImm){.tag = MI_ALTMASK, .a = p->alt, .b = p->cs, .c = p->mask}, MIR_NONE); return true; }
  if (kind == EL_CLOSED || kind == EL_MAYBE_CLOSED || kind == EL_CLOSED_OR_MOVED) return el_fail(em->cx, "only a memory slot owner is closed by hand");
  if (kind == EL_LIVE) { em_push(em, *at, MOP_Drop, &value, 1, mir_imm_none(), MIR_NONE); return true; }
  if (flag == MIR_NONE) return el_fail(em->cx, "a moved owner without a drop flag");
  em_drop_if(em, *at, flag, value); return true;
}

static bool cleanup_scope(ElEm *em, uint32_t *at, ElState *state, int64_t scope, MirValue *outcome, MirValue kept) {
  const ElCx *cx = em->cx; if ((uint64_t)scope >= cx->nscopes) return true;
  if (em->tail != NULL && kept == MIR_NONE && *outcome == MIR_NONE && !state->tainted && state->tip != NULL &&
      state->tip->uniform && state->tip->scope == scope && el_share_list(em, *at, state->tip)) return true;
  if (state->seq.len == 0) return true;
  const MirIdList *list = &cx->owners[scope];
  const uint32_t bound = state->seq.len < list->len ? state->seq.len : (uint32_t)list->len;
  if (em->nowners < bound) { em->nowners = bound * 2; em->owners = MS_ARENA_NEW_ARRAY_UNINIT(cx->ma, ElOwner, em->nowners); }
  ElOwner *owners = em->owners; uint32_t count = 0;
  if (state->seq.len < list->len) {
    uint64_t stack[64], *entries = NULL; const uint32_t nentries = el_seq_entries(em->cx, state, stack, MS_COUNT_OF(stack), &entries);
    for (uint32_t i = nentries; i-- > 0;) { const MirValue v = (MirValue)(entries[i] >> 32); if (el_tagged(cx, v) && cx->tag_scope[v] == scope) owners[count++] = (ElOwner){i, v, (ElSt)entries[i]}; }
  } else {
    bool ascending = true;
    for (size_t i = 0; i < list->len; i++) {
      ElOwner owner = {.v = list->ptr[i]};
      if (el_lookup(state, owner.v, &owner.pos, &owner.st)) { ascending = ascending && (count == 0 || owners[count - 1].pos < owner.pos); owners[count++] = owner; }
    }
    if (ascending) { for (uint32_t i = 0; i < count / 2; i++) { const ElOwner s = owners[i]; owners[i] = owners[count - 1 - i]; owners[count - 1 - i] = s; } }
    else if (count > 1) ms_sort((uint8_t *)owners, count, sizeof *owners, el_owner_by_position, (uint8_t *)1);
  }
  uint32_t shared = 0;
  while (em->tail != NULL && shared < count && owners[count - 1 - shared].st == EL_LIVE && cx->tag_kind[owners[count - 1 - shared].v] == 0 && !em_flagged(em, owners[count - 1 - shared].v)) shared++;
  if (shared < 2) shared = 0;
  for (uint32_t i = 0; i < count; i++) {
    if (i == count - shared && shared > 0 && *outcome == MIR_NONE) {
      MirBlock next = chain_root(em);
      if (next != MIR_NONE) { for (uint32_t k = shared; k-- > 0;) next = chain_link(em, next, owners[count - shared + k].v); leave_by(em, *at, next); return true; }
    }
    el_remove(em->cx, state, owners[i].v);
    if (owners[i].v == kept) continue;
    if (!(owners[i].st == EL_MOVED && !em_flagged(em, owners[i].v)) && !cleanup_one(em, at, owners[i].v, owners[i].st, outcome)) return false;
  }
  return true;
}

static bool error_edge(ElEm *em, uint32_t at, ElState *state, int64_t scope, MirValue first) {
  ElState rest = *state; MirValue outcome = first;
  for (int64_t cur = el_parent_scope(em->cx, scope); cur >= 0; cur = el_parent_scope(em->cx, cur))
    if (!cleanup_scope(em, &at, &rest, cur, &outcome, em->pending)) return false;
  uint32_t count = 0; const ElOwner *owners = el_owners(em->cx, &rest, &count);
  for (uint32_t i = count; i-- > 0;) {
    const MirValue value = owners[i].v; MirValue flag = MIR_NONE; if (em->pending == value) continue;
    if (owners[i].st == EL_LIVE) em_push(em, at, MOP_Drop, &value, 1, mir_imm_none(), MIR_NONE);
    else if (em_flagged(em, value)) { if (!em_flag_of(em, value, &flag)) return el_fail(em->cx, "no drop flag for %%%u", value); em_drop_if(em, at, flag, value); }
  }
  if (!em->f->has_close_exit) return el_fail(em->cx, "a fallible close needs the function's close exit");
  const MirFunc *func = em->f; const MirValue with_pending[2] = {outcome, em->pending};
  const MirValue ret = em->pending != MIR_NONE ? em_push(em, at, MOP_Call, with_pending, 2, mir_imm_func(func->close_exit[1]), func->ret)
                                               : em_push(em, at, MOP_Call, &outcome, 1, mir_imm_func(func->close_exit[0]), func->ret);
  em->f->blocks.ptr[at].term = (MirTerm){.kind = MT_RET, .value = ret}; return true;
}

/* ---- edges & block rebuilding ---- */

static bool is_flag_param(const ElFparams *fp, MirValue param) {
  for (size_t i = 0; i < fp->param.len; i++) if (fp->param.ptr[i] == param) return true;
  return false;
}

static bool em_edge(ElEm *em, uint32_t cur, const ElState *state, MirTarget *target, const ElFparams *fparams) {
  const MirBlock dest_blk = target->block; const MirBlockData *dest = &em->f->blocks.ptr[dest_blk]; const ElFparams *fp = &fparams[dest_blk];
  MirValue *args = MS_ARENA_NEW_ARRAY(&em->m->arena, MirValue, (size_t)target->nargs + fp->key.len + 1);
  if (target->nargs > 0) __builtin_memcpy(args, target->args, sizeof(MirValue) * target->nargs);
  MirValue *moved = MS_ARENA_NEW_ARRAY(em->cx->ma, MirValue, (size_t)target->nargs + 1);
  uint32_t nmoved = 0, used = 0; bool per_edge = false;
  for (size_t p = 0; p < dest->params.len && used < target->nargs; p++) {
    if (is_flag_param(fp, dest->params.ptr[p].value)) continue;
    const MirValue arg = args[used++];
    if (dest->params.ptr[p].mode == MM_MOVE && mir_needs_drop(em->m, mir_value_ty(em->f, arg))) { moved[nmoved++] = arg; per_edge = per_edge || em_flagged(em, arg); }
  }
  uint32_t nredefined = 0; const MirValue *redefined = el_own_params(em->cx, dest_blk, &nredefined);
  for (uint32_t i = 0; i < nredefined && !per_edge; i++) { MirValue old_flag = MIR_NONE; per_edge = em_flagged(em, redefined[i]) && em_flag_of(em, redefined[i], &old_flag); }
  const uint32_t at = per_edge ? em_new_block(em) : cur; dest = &em->f->blocks.ptr[dest_blk]; used = 0;
  for (size_t p = 0; p < dest->params.len && used < target->nargs; p++) {
    if (is_flag_param(fp, dest->params.ptr[p].value)) continue;
    const MirValue arg = args[used]; ElSt kind = 0;
    if (dest->params.ptr[p].mode == MM_MOVE && mir_needs_drop(em->m, mir_value_ty(em->f, arg)))
      args[used] = (el_get(state, arg, &kind) && kind == EL_MOVED && !el_vflag(em->cx, arg, EL_F_DISOWN_MOVE))
                       ? em_push(em, at, MOP_Undef, NULL, 0, mir_imm_none(), mir_value_ty(em->f, arg)) : em_move_arg(em, at, arg);
    used++;
  }
  for (uint32_t i = 0; i < nredefined; i++) { MirValue f = MIR_NONE; if (em_flagged(em, redefined[i]) && em_flag_of(em, redefined[i], &f)) em_drop_if(em, at, f, redefined[i]); }
  uint32_t nargs = target->nargs;
  for (size_t i = 0; i < fp->key.len; i++) {
    const MirValue owner = fp->key.ptr[i]; bool was_moved = false; MirValue flag = MIR_NONE;
    for (uint32_t k = 0; k < nmoved; k++) was_moved = was_moved || moved[k] == owner;
    if ((!was_moved || !em_flagged(em, owner)) && em_flag_of(em, owner, &flag)) args[nargs++] = flag;
    else if (em_flagged(em, owner)) args[nargs++] = em_bconst(em, at, false);
    else return el_fail(em->cx, "no drop flag for %%%u", owner);
  }
  if (per_edge) { *target = (MirTarget){at, NULL, 0}; em_br(em, at, dest_blk, args, nargs); }
  else { target->args = args; target->nargs = nargs; }
  return true;
}

static bool emit_marker(ElEm *em, uint32_t *cur, ElState *state, const MirInst *inst, bool *done) {
  *done = true; ElCx *cx = em->cx; const MirValue value = inst->nargs > 0 ? inst->args[0] : MIR_NONE; ElSt was = EL_LIVE; MirValue key = MIR_NONE;
  if (inst->op == MOP_ScopeMark) {
    if (mir_is_scope_mark(inst, MSM_UNPIN)) return el_apply(cx, state, inst);
    const bool had = el_get(state, value, &was);
    if (mir_is_scope_mark(inst, MSM_DISOWN)) {
      if (!el_apply(cx, state, inst)) return false;
      if (el_is_slot_owner(cx, value) && had && (was == EL_LIVE || was == EL_CLOSED) && em_flagged(em, value)) em_flag_set(em, value, em_bconst(em, *cur, false));
      return true;
    }
    const bool lend = inst->imm.i == MSM_LEND, refill = inst->imm.i == MSM_REFILL || lend, moved = had && (was == EL_MOVED || was == EL_MAYBE || was == EL_CLOSED_OR_MOVED);
    if (!el_apply(cx, state, inst) || (refill && (!lend || moved) && !em_refill(em, cur, value, had, was))) return false;
    if (em_ckey_of(em, value, &key)) em_flag_set(em, key, em_bconst(em, *cur, !refill && inst->imm.i == MSM_CLOSE));
    return true;
  }
  if (inst->op == MOP_Scope) {
    if (mir_is_scope_op(inst, MSO_BEGIN)) return true;
    if (mir_is_scope_op(inst, MSO_END)) {
      MirValue first = MIR_NONE;
      if (!cleanup_scope(em, cur, state, inst->imm.a, &first, MIR_NONE)) return false;
      if (first == MIR_NONE) return true;
      const MirBlock err = em_new_block(em), after = em_new_block(em);
      em_drop_owned(em, after, first); em_condbr(em, *cur, em_is_error(em, *cur, first), err, after);
      if (!error_edge(em, err, state, inst->imm.a, first)) return false;
      *cur = after; return true;
    }
    const bool had = el_get(state, value, &was);
    if (!el_apply(cx, state, inst)) return false;
    if (el_is_slot_owner(cx, value)) { em_set_held(em, *cur, value); if (had && was == EL_MOVED) return true; }
    if (em_ckey_of(em, value, &key)) em_flag_set(em, key, em_bconst(em, *cur, false));
    return true;
  }
  *done = false; return true;
}

static bool emit_plain(ElEm *em, uint32_t cur, ElState *state, MirInst *inst, MirValue returned) {
  MirMode stack_modes[16], *modes = inst->nargs <= 16 ? stack_modes : MS_ARENA_NEW_ARRAY(em->cx->ma, MirMode, inst->nargs);
  MirValue stack_named[16], *named = inst->nargs <= 16 ? stack_named : MS_ARENA_NEW_ARRAY(em->cx->ma, MirValue, inst->nargs);
  mir_arg_modes(em->m, em->f, inst, modes);
  for (uint32_t k = 0; k < inst->nargs; k++) {
    named[k] = inst->args[k];
    if (modes[k] == MM_MOVE && mir_needs_drop(em->m, mir_value_ty(em->f, inst->args[k]))) inst->args[k] = em_move_arg(em, cur, inst->args[k]);
  }
  MirInst applied = *inst; applied.args = named;
  if (!el_apply(em->cx, state, &applied)) return false;
  if (inst->res != MIR_NONE && inst->res == returned) em->pending = returned;
  MirMode result = MM_BORROW;
  const bool owned = inst->res != MIR_NONE && mir_result_mode(em->m, em->f, inst, &result) && result == MM_MOVE && mir_needs_drop(em->m, mir_value_ty(em->f, inst->res));
  mir_inst_list_push(&em->f->blocks.ptr[cur].insts, *inst);
  if (owned) em_set_held(em, cur, inst->res);
  return true;
}

static bool emit_block(ElEm *em, uint32_t block, const ElState *entry, const ElFparams *fparams) {
  MirFunc *func = em->f; MirBlockData old = func->blocks.ptr[block];
  func->blocks.ptr[block] = mir_block_empty(); func->blocks.ptr[block].params = old.params; func->blocks.ptr[block].cold = old.cold;
  __builtin_memset(em->flags, 0xFF, (size_t)em->nflags * sizeof *em->flags);
  for (size_t i = 0; i < fparams[block].key.len; i++) em_flag_set(em, fparams[block].key.ptr[i], fparams[block].param.ptr[i]);
  const MirValue defined = old.term.kind == MT_RET ? old.term.value : MIR_NONE; MirValue returned = defined;
  for (size_t i = 0; i < old.insts.len && returned != MIR_NONE; i++) if (old.insts.ptr[i].res == returned) returned = MIR_NONE;
  em->pending = returned; ElState state = *entry; uint32_t cur = block; em->exited = false; size_t first = 0;
  if (old.insts.len > 0 && old.insts.ptr[0].op == MOP_DepthEnter) { mir_inst_list_push(&func->blocks.ptr[cur].insts, old.insts.ptr[0]); first = 1; }
  for (uint32_t i = 0; i < em->nckeys; i++) {
    const MirValue owner = em->ckey_owners[i], key = em->ckeys[owner]; ElSt kind = 0;
    if (el_get(&state, owner, &kind) && key < em->nflags && em->flags[key] == MIR_NONE && (kind == EL_LIVE || kind == EL_CLOSED)) em_flag_set(em, key, em_bconst(em, block, kind == EL_CLOSED));
  }
  uint32_t nparams = 0; const MirValue *params = el_own_params(em->cx, block, &nparams);
  for (uint32_t i = 0; i < nparams; i++) { ElSt k = 0; if (!el_get(&state, params[i], &k)) el_push(em->cx, &state, params[i], EL_LIVE); em_set_held(em, cur, params[i]); }
  size_t last_end = old.insts.len;
  for (size_t i = old.insts.len; i-- > first && last_end == old.insts.len;) last_end = mir_is_scope_op(&old.insts.ptr[i], MSO_END) ? i : last_end;
  ElTail tail; const bool shares = last_end < old.insts.len && el_exit_tail(em, &old, last_end, &tail);
  bool ok = true;
  for (size_t i = first; i < old.insts.len && !em->exited && ok; i++) {
    MirInst inst = old.insts.ptr[i]; bool done = false; em->tail = shares && i == last_end ? &tail : NULL;
    ok = emit_marker(em, &cur, &state, &inst, &done) && (done || emit_plain(em, cur, &state, &inst, defined));
  }
  em->tail = NULL;
  if (ok && em->exited) { func->blocks.ptr[cur].term_loc = old.term_loc; mir_inst_list_free(&old.insts); return true; }
  if (ok && returned != MIR_NONE) ok = !em_flagged(em, returned) || el_fail(em->cx, "a drop-flagged owner is returned directly");
  MirTerm term = old.term;
  for (uint32_t i = 0; ok && i < mir_term_ntargets(&term); i++) ok = em_edge(em, cur, &state, mir_term_target(&term, i), fparams);
  func->blocks.ptr[cur].term = term; func->blocks.ptr[cur].term_loc = old.term_loc; mir_inst_list_free(&old.insts); return ok;
}

bool el_emit_blocks(ElCx *cx, MirModule *m, MirFunc *f, const MirBlock *order, uint32_t norder, const ElState *entry,
                    const bool *has, const bool *flagged, const MirValue *ckeys, const MirValue *ckey_owners, uint32_t nckeys, const ElFparams *fparams) {
  const uint32_t nflags = (uint32_t)f->values.len;
  ElEm em = {.cx = cx, .m = m, .f = f, .flagged = flagged, .ckeys = ckeys, .ckey_owners = ckey_owners, .nckeys = nckeys,
             .nflags = nflags, .flags = MS_ARENA_NEW_ARRAY_UNINIT(cx->ma, MirValue, (size_t)nflags + 1), .pending = MIR_NONE, .root = MIR_NONE};
  bool ok = true;
  for (uint32_t k = 0; k < norder && ok; k++) ok = !has[order[k]] || emit_block(&em, order[k], &entry[order[k]], fparams);
  el_chain_map_free(&em.chain); return ok;
}

/* ---- pipeline driver and clone/drop/container lowering (formerly mir_lower_ops.c) ---- */

typedef enum LowerKind { LK_PLAIN, LK_STR, LK_OBJ, LK_GLUE } LowerKind;
typedef struct LowerCx {
  MirModule *module; const MirGlue *glue; MirLayouts layouts;
  uint32_t string_clone, string_free, obj_clone, obj_drop, alloc;
  MirTyList release_tys; MirIdList release_fns; const bool *str_literal;
} LowerCx;

static uint32_t rt_extern(LowerCx *cx, uint32_t *cache, const char *name, const MirTy *params, uint32_t count, MirTy ret) {
  return mir_pass_extern(cx->module, cache, name, params, count, ret, ret != MIR_VOID, true, MR_NONE);
}
static void to_call_rt(MirInst *inst, uint32_t ext) { inst->op = MOP_Call; inst->imm = mir_imm_ext(ext); }
static void to_call(MirInst *inst, uint32_t func) { inst->op = MOP_Call; inst->imm = mir_imm_func(func); }
static void commit_block(MirBlockData *block, MirInstList *out, bool changed) { if (changed) mir_block_set_insts(block, out); else mir_inst_list_free(out); }
static uint32_t array_bytes(MirLayouts *layouts, MirTy array) { const MirTyData *d = mir_ty_data(layouts->module, array); return mir_type_mem(layouts, d->elem).size * d->id; }

static bool hold_array_fields(LowerCx *cx, MirEmit *e, MirInst *inst) {
  const bool set = inst->op == MOP_TypeSet;
  const MirTypeDef *def = &cx->module->type_defs.ptr[set ? mir_ty_data(cx->module, mir_value_ty(e->f, inst->args[0]))->id : inst->imm.a];
  MirValue *args = NULL;
  for (uint32_t a = set ? 1 : 0; a < inst->nargs; a++) {
    const MirTy array = mir_value_ty(e->f, inst->args[a]); if (mir_ty_data(cx->module, array)->kind != MK_ARRAY) continue;
    const uint32_t field = set ? inst->imm.b : a; if (field >= def->nfields || def->fields[field].ty != array || def->fields[field].borrowed) continue;
    if (args == NULL) args = mir_args_copy(cx->module, inst->args, inst->nargs);
    const MirValue size = me_int(e, array_bytes(&cx->layouts, array)); const MirTy int_p = MIR_INT;
    const MirValue block = set ? me_op1(e, MOP_TypeGet, inst->args[0], inst->imm, array)
                               : me_call_ext(e, rt_extern(cx, &cx->alloc, "msrt_alloc", &int_p, 1, MIR_PTR), &size, 1, array);
    const MirValue copy[3] = {block, inst->args[a], size};
    (void)me_op(e, MOP_MemCopy, copy, 3, mir_imm_none(), MIR_NONE);
    (void)me_op1(e, MOP_Forget, inst->args[a], mir_imm_none(), MIR_NONE);
    args[a] = block;
  }
  if (args != NULL) inst->args = args;
  return args != NULL;
}

static void lower_containers(LowerCx *cx, MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList out = {0}; bool changed = false;
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      MirInst inst = func->blocks.ptr[bi].insts.ptr[ii]; MirEmit e = {cx->module, func, &out, inst.loc};
      if (inst.op == MOP_TypeNew || inst.op == MOP_TypeSet) {
        if (hold_array_fields(cx, &e, &inst)) changed = true;
        if (inst.op == MOP_TypeSet) {
          const MirTyData *d = mir_ty_data(cx->module, mir_value_ty(func, inst.args[0]));
          if (d->kind == MK_TYPE && cx->module->type_defs.ptr[d->id].indirect) {
            const MirTy fty = cx->module->type_defs.ptr[d->id].fields[inst.imm.b].ty;
            if (mir_needs_drop(cx->module, fty)) { (void)me_op1(&e, MOP_Drop, me_op1(&e, MOP_TypeGet, inst.args[0], inst.imm, fty), mir_imm_none(), MIR_NONE); changed = true; }
          }
        }
        mir_inst_list_push(&out, inst); continue;
      }
      if (inst.op == MOP_ArrayGet || inst.op == MOP_ArraySet) {
        const MirTy elem = mir_ty_data(cx->module, mir_value_ty(func, inst.args[0]))->elem;
        const MirValue at = me_op2(&e, MOP_PtrAdd, inst.args[0], me_op2(&e, MOP_IMul, inst.args[1], me_int(&e, mir_type_mem(&cx->layouts, elem).size), mir_imm_none(), MIR_INT), mir_imm_none(), MIR_PTR);
        changed = true;
        if (inst.op == MOP_ArrayGet) { mir_inst_list_push(&out, mir_inst(MOP_Load, mir_imm_ty(elem), inst.res, inst.loc, mir_args_copy(cx->module, &at, 1), 1)); continue; }
        const bool owns = mir_needs_drop(cx->module, elem);
        if (owns) (void)me_op1(&e, MOP_Drop, me_op1(&e, MOP_Take, at, mir_imm_ty(elem), elem), mir_imm_none(), MIR_NONE);
        (void)me_op2(&e, owns ? MOP_Put : MOP_Store, at, inst.args[2], mir_imm_none(), MIR_NONE); continue;
      }
      if (inst.op == MOP_Clone && inst.nargs > 0) {
        const MirTy ty = mir_value_ty(func, inst.args[0]); const MirTyData *d = mir_ty_data(cx->module, ty);
        if (d->kind == MK_ARRAY) {
          const uint32_t bytes = array_bytes(&cx->layouts, ty);
          mir_inst_list_push(&out, mir_inst(MOP_Slot, mir_imm_int(bytes), inst.res, inst.loc, mir_args_copy(cx->module, NULL, 0), 0));
          if (mir_needs_drop(cx->module, d->elem)) (void)me_op2(&e, MOP_Call, inst.args[0], inst.res, mir_imm_func(mir_glue_find(cx->glue, MG_CLONE, ty, 0)), MIR_NONE);
          else { const MirValue args[3] = {inst.res, inst.args[0], me_int(&e, bytes)}; (void)me_op(&e, MOP_MemCopy, args, 3, mir_imm_none(), MIR_NONE); }
          changed = true; continue;
        }
        if (d->kind == MK_BYTES || (d->kind == MK_LIST && !mir_needs_drop(cx->module, d->elem))) {
          const bool bytes = d->kind == MK_BYTES; MirValue args[2] = {inst.args[0], MIR_NONE}; uint32_t nargs = 1;
          if (!bytes) { args[1] = me_op(&e, MOP_TypeDesc, NULL, 0, mir_imm_ty(d->elem), MIR_PTR); nargs = 2; }
          const MirTy params[2] = {ty, MIR_PTR};
          to_call_rt(&inst, rt_extern(cx, NULL, bytes ? "msrt_bytes_copy" : "msrt_list_clone", params, nargs, ty));
          inst.args = mir_args_copy(cx->module, args, nargs); inst.nargs = nargs; changed = true;
        }
      } else if (inst.op == MOP_ListSetU || (inst.op == MOP_ListDropLast && !(inst.imm.tag == MI_INT && inst.imm.i == 1))) {
        const bool set = inst.op == MOP_ListSetU; const MirTy elem = mir_ty_data(cx->module, mir_value_ty(func, inst.args[0]))->elem;
        if (mir_needs_drop(cx->module, elem)) {
          const MirValue at = set ? inst.args[1] : me_op2(&e, MOP_ISub, me_op1(&e, MOP_Leaf, inst.args[0], mir_imm_kind(MWD_LEN), MIR_INT), me_int(&e, 1), mir_imm_none(), MIR_INT);
          (void)me_op1(&e, MOP_Drop, me_op2(&e, MOP_ListGetU, inst.args[0], at, mir_imm_none(), elem), mir_imm_none(), MIR_NONE);
          if (!set) inst.imm = mir_imm_int(1);
          changed = true;
        }
      }
      mir_inst_list_push(&out, inst);
    }
    commit_block(&func->blocks.ptr[bi], &out, changed);
  }
}

static void lower_str_drops(LowerCx *cx, MirFunc *func) {
  MirValue slot = MIR_NONE;
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList out = {0}; bool changed = false;
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      const MirInst held = func->blocks.ptr[bi].insts.ptr[ii];
      if (held.op != MOP_Drop || mir_value_ty(func, held.args[0]) != MIR_STR) { mir_inst_list_push(&out, held); continue; }
      changed = true; if (slot == MIR_NONE) slot = mir_new_value(func, MIR_PTR);
      MirEmit e = {cx->module, func, &out, held.loc}; const MirValue value = held.args[0];
      (void)me_op2(&e, MOP_Store, slot, value, mir_imm_none(), MIR_NONE);
      const MirValue word = me_op1(&e, MOP_Load, me_ptr_add(&e, slot, 8), mir_imm_ty(MIR_INT), MIR_INT);
      const MirValue owns = me_op2(&e, MOP_ICmp, me_op2(&e, MOP_Shift, word, me_int(&e, 62), mir_imm_kind(MSH_USHR), MIR_INT), me_int(&e, 0), mir_imm_cc(MCC_EQ), MIR_BOOL);
      (void)me_op2(&e, MOP_DropIf, owns, value, mir_imm_none(), MIR_NONE);
    }
    commit_block(&func->blocks.ptr[bi], &out, changed);
  }
  if (slot != MIR_NONE) {
    const MirInst made = mir_inst(MOP_Slot, mir_imm_ty(MIR_STR), slot, func->loc, mir_args_copy(cx->module, NULL, 0), 0);
    mir_block_insert(&func->blocks.ptr[0], mir_entry_insert_at(func), &made);
  }
}

static void split_drop_ifs(MirModule *module, MirFunc *func) {
  for (size_t bi = 0; bi < func->blocks.len; bi++)
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
      if (func->blocks.ptr[bi].insts.ptr[ii].op != MOP_DropIf) continue;
      const MirInst held = func->blocks.ptr[bi].insts.ptr[ii]; const MirTerm term = func->blocks.ptr[bi].term; const MirLoc term_loc = func->blocks.ptr[bi].term_loc;
      MirInstList rest = {0};
      for (size_t idx = ii + 1; idx < func->blocks.ptr[bi].insts.len; idx++) mir_inst_list_push(&rest, func->blocks.ptr[bi].insts.ptr[idx]);
      func->blocks.ptr[bi].insts.len = ii;
      const MirBlock drop = mir_new_block(func), next = mir_new_block(func); const MirValue victim = held.args[1];
      mir_inst_list_push(&func->blocks.ptr[drop].insts, mir_inst(MOP_Drop, mir_imm_none(), MIR_NONE, held.loc, mir_args_copy(module, &victim, 1), 1));
      func->blocks.ptr[drop].term = (MirTerm){.kind = MT_BR, .value = MIR_NONE, .a = {.block = next}}; func->blocks.ptr[drop].term_loc = held.loc;
      func->blocks.ptr[next].insts = rest; func->blocks.ptr[next].term = term; func->blocks.ptr[next].term_loc = term_loc;
      func->blocks.ptr[bi].term = (MirTerm){.kind = MT_CONDBR, .value = held.args[0], .a = {.block = drop}, .b = {.block = next}}; func->blocks.ptr[bi].term_loc = held.loc;
      break;
    }
}

static LowerKind kind_of(LowerCx *cx, MirTy ty) {
  if (!mir_needs_drop(cx->module, ty)) return LK_PLAIN;
  if (mir_is_str_like(&cx->layouts, ty)) return LK_STR;
  const MirTyData *d = mir_ty_data(cx->module, ty);
  const bool obj = d->kind == MK_FN || (d->kind == MK_OBJ && d->obj_class != MIR_OBJ_COLLECTION) ||
                   (d->is_opt && mir_opt_is_nullable(&cx->layouts, mir_opt_elem(cx->module, ty)) && !mir_layouts_opt_boxed(&cx->layouts, mir_opt_elem(cx->module, ty)));
  return obj ? LK_OBJ : LK_GLUE;
}

static MirValue resolve_remap(const MirValue *remap, MirValue v) { while (remap[v] != v) v = remap[v]; return v; }

static void lower_rc_op(LowerCx *cx, MirInst *inst, LowerKind kind, MirTy ty, bool is_clone) {
  const MirTy param = kind == LK_STR ? MIR_STR : MIR_PTR, ret = is_clone ? param : MIR_VOID;
  if (kind == LK_STR) to_call_rt(inst, rt_extern(cx, is_clone ? &cx->string_clone : &cx->string_free, is_clone ? "msrt_string_clone" : "msrt_string_free", &param, 1, ret));
  else if (kind == LK_OBJ) to_call_rt(inst, rt_extern(cx, is_clone ? &cx->obj_clone : &cx->obj_drop, is_clone ? "msrt_obj_clone" : "msrt_obj_drop", &param, 1, ret));
  else { const uint32_t glue = mir_glue_find(cx->glue, is_clone ? MG_CLONE : MG_DROP, ty, 0); if (glue != MIR_NONE) to_call(inst, glue); }
}

static bool lower_inst(LowerCx *cx, MirFunc *func, MirInst *inst, MirValue *remap, bool *any_remap) {
  if (inst->op == MOP_MoveOut) { remap[inst->res] = resolve_remap(remap, inst->args[0]); *any_remap = true; return true; }
  if (inst->op == MOP_Forget) return true;
  if (inst->op == MOP_Clone) {
    const MirValue src = resolve_remap(remap, inst->args[0]); const MirTy ty = mir_value_ty(func, src); const LowerKind k = kind_of(cx, ty);
    if (k == LK_PLAIN || (k == LK_STR && cx->str_literal[src])) { remap[inst->res] = src; *any_remap = true; return true; }
    lower_rc_op(cx, inst, k, ty, true); return false;
  }
  if (inst->op == MOP_Drop) {
    const MirTy ty = mir_value_ty(func, inst->args[0]); const LowerKind k = kind_of(cx, ty);
    if (k == LK_PLAIN) return true;
    lower_rc_op(cx, inst, k, ty, false); return false;
  }
  if (inst->op == MOP_ListRelease) {
    const MirTy ty = mir_value_ty(func, inst->args[0]);
    for (size_t i = 0; i < cx->release_tys.len; i++) if (cx->release_tys.ptr[i] == ty) { to_call(inst, cx->release_fns.ptr[i]); return false; }
  }
  return false;
}

static void lower_closures(LowerCx *cx, MirFunc *func) {
  bool any = false;
  for (size_t bi = 0; bi < func->blocks.len && !any; bi++)
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len && !any; ii++) any = func->blocks.ptr[bi].insts.ptr[ii].op == MOP_ClosureNew;
  if (!any) return;
  MsArena scratch = ms_arena_new(); const bool *framed = mir_framed_closures(&scratch, cx->module, func); bool *empty = NULL;
  if (framed != NULL) {
    empty = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1);
    for (size_t bi = 0; bi < func->blocks.len; bi++)
      for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &func->blocks.ptr[bi].insts.ptr[ii];
        if (inst->op != MOP_ClosureNew || inst->res == MIR_NONE || !framed[inst->res]) continue;
        bool owns = false; for (uint32_t a = 0; a < inst->nargs; a++) owns = owns || mir_needs_drop(cx->module, mir_value_ty(func, inst->args[a]));
        empty[inst->res] = !owns;
      }
  }
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirBlockData *block = &func->blocks.ptr[bi]; MirInstList out = {0};
    for (size_t ii = 0; ii < block->insts.len; ii++) {
      const MirInst *inst = &block->insts.ptr[ii];
      if (empty != NULL && inst->op == MOP_Drop && empty[inst->args[0]]) continue;
      if (inst->op != MOP_ClosureNew) { mir_inst_list_push(&out, *inst); continue; }
      const MirLoc loc = inst->loc; const uint32_t code = inst->imm.a; const bool is_framed = framed != NULL && framed[inst->res];
      const MirClosureLayout layout = mir_closure_layout(&cx->layouts, &cx->module->funcs.ptr[code]);
      const uint32_t header[3] = {mir_glue_find(cx->glue, MG_CLOSURE_CLONE, MIR_VOID, code),
                                  mir_glue_find(cx->glue, is_framed ? MG_CLOSURE_DROP_FRAMED : MG_CLOSURE_DROP, MIR_VOID, code), code};
      MirEmit e = {cx->module, func, &out, loc}; const MirTy int_p = MIR_INT; const MirValue sz = is_framed ? MIR_NONE : me_int(&e, (int64_t)layout.size);
      const MirValue obj = is_framed ? me_op(&e, MOP_Slot, NULL, 0, mir_imm_int((int64_t)layout.size), MIR_PTR)
                                     : me_call_ext(&e, rt_extern(cx, &cx->alloc, "msrt_alloc", &int_p, 1, MIR_PTR), &sz, 1, MIR_PTR);
      for (uint32_t h = 0; h < 3; h++) (void)me_op2(&e, MOP_Put, me_ptr_add(&e, obj, (int64_t)(h * 8)), me_op(&e, MOP_FuncAddr, NULL, 0, mir_imm_func(header[h]), MIR_PTR), mir_imm_none(), MIR_NONE);
      for (uint32_t c = 0; c < layout.ncaptures && c < inst->nargs; c++)
        if (layout.captures[c].leaves.len != 0) (void)me_op2(&e, MOP_Put, me_ptr_add(&e, obj, layout.captures[c].offset), inst->args[c], mir_imm_none(), MIR_NONE);
      mir_inst_list_push(&out, mir_inst(MOP_Conv, mir_imm_none(), inst->res, loc, mir_args_copy(cx->module, &obj, 1), 1));
    }
    mir_block_set_insts(block, &out);
  }
  ms_arena_free(&scratch);
}

static void lower_function(LowerCx *cx, MirFunc *func) {
  lower_containers(cx, func); lower_str_drops(cx, func); split_drop_ifs(cx->module, func); lower_closures(cx, func);
  MsArena scratch = ms_arena_new();
  bool *literal = MS_ARENA_NEW_ARRAY(&scratch, bool, func->values.len + 1), any_remap = false;
  MirValue *remap = MS_ARENA_NEW_ARRAY(&scratch, MirValue, func->values.len + 1);
  for (size_t v = 0; v <= func->values.len; v++) remap[v] = (MirValue)v;
  for (size_t bi = 0; bi < func->blocks.len; bi++)
    for (size_t ii = 0; ii < func->blocks.ptr[bi].insts.len; ii++)
      if (mir_lit_str(&func->blocks.ptr[bi].insts.ptr[ii]) && func->blocks.ptr[bi].insts.ptr[ii].res != MIR_NONE) literal[func->blocks.ptr[bi].insts.ptr[ii].res] = true;
  cx->str_literal = literal;
  for (size_t bi = 0; bi < func->blocks.len; bi++) {
    MirInstList *insts = &func->blocks.ptr[bi].insts; size_t kept = 0;
    for (size_t ii = 0; ii < insts->len; ii++) if (!lower_inst(cx, func, &insts->ptr[ii], remap, &any_remap)) insts->ptr[kept++] = insts->ptr[ii];
    insts->len = kept;
  }
  if (any_remap) {
    for (size_t bi = 0; bi < func->blocks.len; bi++) {
      MirBlockData *block = &func->blocks.ptr[bi];
      for (size_t ii = 0; ii < block->insts.len; ii++) for (uint32_t a = 0; a < block->insts.ptr[ii].nargs; a++) block->insts.ptr[ii].args[a] = resolve_remap(remap, block->insts.ptr[ii].args[a]);
      MirTerm *term = &block->term; if (term->value != MIR_NONE) term->value = resolve_remap(remap, term->value);
      for (uint32_t t = 0; t < mir_term_ntargets(term); t++) { MirTarget *tg = mir_term_target(term, t); for (uint32_t a = 0; a < tg->nargs; a++) tg->args[a] = resolve_remap(remap, tg->args[a]); }
    }
  }
  cx->str_literal = NULL; ms_arena_free(&scratch);
}

void mir_lower_ops(MirModule *module, const MirGlue *glue) {
  LowerCx cx = {.module = module, .glue = glue, .string_clone = MIR_NONE, .string_free = MIR_NONE, .obj_clone = MIR_NONE, .obj_drop = MIR_NONE, .alloc = MIR_NONE};
  const size_t nfuncs = module->funcs.len;
  for (size_t fi = 0; fi < nfuncs; fi++)
    for (size_t bi = 0; bi < cx.module->funcs.ptr[fi].blocks.len; bi++)
      for (size_t ii = 0; ii < cx.module->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &cx.module->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        const MirTy ty = inst->op == MOP_ListRelease ? mir_value_ty(&cx.module->funcs.ptr[fi], inst->args[0]) : MIR_NONE;
        if (ty == MIR_NONE) continue;
        bool known = false; for (size_t k = 0; k < cx.release_tys.len && !known; k++) known = cx.release_tys.ptr[k] == ty;
        if (known) continue;
        const uint32_t rel = mir_glue_list_release(cx.module, ty);
        mir_tylist_push(&cx.release_tys, ty); mir_idlist_push(&cx.release_fns, rel);
      }
  mir_layouts_init(&cx.layouts, module);
  for (size_t i = 0; i < nfuncs; i++) lower_function(&cx, &module->funcs.ptr[i]);
  for (size_t i = 0; i < cx.release_fns.len; i++) lower_function(&cx, &module->funcs.ptr[cx.release_fns.ptr[i]]);
  mir_layouts_free(&cx.layouts); mir_tylist_free(&cx.release_tys); mir_idlist_free(&cx.release_fns);
}

/* ---- pipeline driver ---- */

static bool verified(const MirModule *module, const char *pass, MsStrBuild *error) {
  MirVerifyErrors errors = {0}; const bool ok = mir_verify_module(module, false, &errors);
  if (!ok) {
    ms_strbuild_printf(error, "module does not verify after %s:", pass);
    for (size_t i = 0; i < errors.errors.len; i++) { ms_strbuild_append_byte(error, '\n'); mir_verify_error_text(&errors.errors.ptr[i], error); }
  }
  mir_verify_errors_free(&errors); return ok;
}

bool mir_pipeline_prepare(MirModule *module, const MirPipelineOptions *options, MsStrBuild *error) {
  module->drops_cached = true; mir_array_results(module);
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t fi = 0; fi < module->funcs.len; fi++) {
      MirFunc *f = &module->funcs.ptr[fi]; if (f->ret_view || f->blocks.len == 0) continue;
      for (size_t bi = 0; bi < f->blocks.len && !f->ret_view; bi++) {
        const MirBlockData *blk = &f->blocks.ptr[bi]; if (blk->term.kind != MT_RET || blk->term.value == MIR_NONE) continue;
        for (size_t b2 = 0; b2 < f->blocks.len && !f->ret_view; b2++)
          for (size_t ii = 0; ii < f->blocks.ptr[b2].insts.len; ii++)
            if (f->blocks.ptr[b2].insts.ptr[ii].res == blk->term.value) { if (mir_result_views(module, f, &f->blocks.ptr[b2].insts.ptr[ii])) { f->ret_view = true; changed = true; } break; }
      }
    }
  }
  if (!mir_elaborate(module, error)) return false;
  (void)mir_depth_mark(module);
  return !options->verify || verified(module, "elaborate", error);
}

bool mir_pipeline_finish(MirModule *module, const MirPipelineOptions *options, MirData *data, MsStrBuild *error) {
  if (options->count_ops) {
    const MirTy int_param = MIR_INT; const uint32_t add_rt = mir_extern_get(module, ms_span_of_text("msrt_ops_add"), &int_param, 1, MIR_VOID, true, MR_NONE);
    for (uint32_t i = 0; i < module->funcs.len; i++) {
      MirFunc *func = &module->funcs.ptr[i];
      for (uint32_t block = 0; block < func->blocks.len; block++) {
        MirBlockData *b = &func->blocks.ptr[block]; const MirLoc loc = b->insts.len > 0 ? b->insts.ptr[0].loc : b->term_loc;
        const MirValue count = mir_new_value(func, MIR_INT), done = mir_new_value(func, MIR_VOID);
        const MirInst c = mir_inst(MOP_Const, mir_imm_int((int64_t)b->insts.len + 1), count, loc, mir_args_copy(module, NULL, 0), 0);
        const MirInst call = mir_inst(MOP_Call, mir_imm_ext(add_rt), done, loc, mir_args_copy(module, &count, 1), 1);
        const uint32_t at = block == 0 ? mir_entry_insert_at(func) : 0;
        mir_block_insert(b, at, &call); mir_block_insert(b, at, &c);
      }
    }
  }
  (void)mir_expand(module, options->checks);
  if ((options->verify || options->verify_final) && !verified(module, "expand", error)) return false;
  MirGlue glue = {0}; mir_glue_run_and_expand(module, &glue); (void)mir_depth_lower(module);
  mir_lower_ops(module, &glue); mir_data_build(module, &glue, data); mir_glue_free(&glue); return true;
}

/* ---- array return lowering ---- */

void mir_array_results(MirModule *module) {
  const size_t nfuncs = module->funcs.len;
  bool *rewrite = MS_ARENA_NEW_ARRAY(&module->arena, bool, nfuncs + 1), any = false;
  for (size_t i = 0; i < nfuncs; i++) {
    const MirFunc *f = &module->funcs.ptr[i];
    rewrite[i] = f->kind == MFK_NORMAL && (f->linkage != ML_INTERNAL || f->blocks.len != 0) && mir_ty_data(module, f->ret)->kind == MK_ARRAY;
    any = any || rewrite[i];
  }
  if (!any) return;
  for (size_t i = 0; i < nfuncs; i++)
    for (size_t bi = 0; bi < module->funcs.ptr[i].blocks.len; bi++)
      for (size_t ii = 0; ii < module->funcs.ptr[i].blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &module->funcs.ptr[i].blocks.ptr[bi].insts.ptr[ii];
        if (inst->imm.tag == MI_FUNC && !mir_call_fn(inst) && inst->imm.a < nfuncs && module->funcs.ptr[inst->imm.a].linkage == ML_INTERNAL) rewrite[inst->imm.a] = false;
      }
  MirLayouts layouts; mir_layouts_init(&layouts, module);
  MirTy *arrays = MS_ARENA_NEW_ARRAY(&module->arena, MirTy, nfuncs + 1);
  for (size_t i = 0; i < nfuncs; i++) {
    MirFunc *f = &module->funcs.ptr[i]; if (!rewrite[i]) continue;
    arrays[i] = f->ret; MirParam *params = MS_ARENA_NEW_ARRAY(&module->arena, MirParam, (size_t)f->nparams + 1);
    params[0] = (MirParam){arrays[i], (uint8_t)MM_BORROW};
    for (uint32_t p = 0; p < f->nparams; p++) params[p + 1] = f->params[p];
    f->params = params; f->nparams++; f->ret = MIR_VOID;
    if (f->blocks.len == 0) continue;
    MirBlockParamList entry = {0}; const MirValue ret_ptr = mir_new_value(f, arrays[i]);
    mir_block_param_list_push(&entry, (MirBlockParam){ret_ptr, (uint8_t)MM_BORROW});
    for (size_t p = 0; p < f->blocks.ptr[0].params.len; p++) mir_block_param_list_push(&entry, f->blocks.ptr[0].params.ptr[p]);
    f->blocks.ptr[0].params = entry;
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirBlockData *block = &f->blocks.ptr[bi]; if (block->term.kind != MT_RET || block->term.value == MIR_NONE) continue;
      MirEmit e = {module, f, &block->insts, block->term_loc}; const MirValue value = block->term.value;
      const MirValue copy[3] = {ret_ptr, value, me_int(&e, array_bytes(&layouts, arrays[i]))};
      (void)me_op(&e, MOP_MemCopy, copy, 3, mir_imm_none(), MIR_NONE);
      (void)me_op1(&e, MOP_Forget, value, mir_imm_none(), MIR_NONE); block->term.value = MIR_NONE;
    }
  }
  for (size_t i = 0; i < nfuncs; i++) {
    MirFunc *f = &module->funcs.ptr[i];
    for (size_t bi = 0; bi < f->blocks.len; bi++) {
      MirInstList out = {0}; bool changed = false;
      for (size_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        MirInst inst = f->blocks.ptr[bi].insts.ptr[ii];
        if (!mir_call_fn(&inst) || inst.imm.a >= nfuncs || !rewrite[inst.imm.a] || inst.res == MIR_NONE) { mir_inst_list_push(&out, inst); continue; }
        mir_inst_list_push(&out, mir_inst(MOP_Slot, mir_imm_int(array_bytes(&layouts, arrays[inst.imm.a])), inst.res, inst.loc, mir_args_copy(module, NULL, 0), 0));
        MirValue *args = MS_ARENA_NEW_ARRAY(&module->arena, MirValue, (size_t)inst.nargs + 1); args[0] = inst.res;
        for (uint32_t a = 0; a < inst.nargs; a++) args[a + 1] = inst.args[a];
        mir_inst_list_push(&out, mir_inst(MOP_Call, inst.imm, mir_new_value(f, MIR_VOID), inst.loc, args, inst.nargs + 1)); changed = true;
      }
      commit_block(&f->blocks.ptr[bi], &out, changed);
    }
  }
  mir_layouts_free(&layouts);
}
