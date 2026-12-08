/* The `pushreserve` pass: appends to a builder that the program reserved for the whole loop skip the capacity test.
 *
 *   var out = BytesBuilder()
 *   out.reserve(n)
 *   for at in 0..n { out.append(...) }
 *
 * `reserve(n)` makes room for `n` more bytes and the loop runs `n` times with one `append` each, so the builder
 * never grows inside it. The call of `bytes_append` in such a loop becomes a call of a generated `inline(always)`
 * function that stores the byte and the new length with no capacity test (the byte test stays). A loop qualifies when
 * every one of these holds, and is left alone otherwise:
 *
 *  - one counter `c` starts at 0 in the only entry block and steps by 1 on the only back edge; the header leaves
 *    the loop when `c < N` is false, and the body has no loop of its own;
 *  - the loop leaves only through the header test and through faults (the edge a fault test or the unwinding test
 *    takes), so every iteration up to `N` runs;
 *  - the loop holds exactly one `bytes_append`, on a builder slot no other instruction of the loop mentions;
 *  - the blocks that run before the loop (the dominators of its entry block) leave room for `N` more bytes in the slot:
 *    a `reserve(N)` on it, or on another slot whose value is `put` into it, with no other use of the slot or the
 *    value in between; no block that leads to the loop outside that path mentions the slot; and the `reserve` lies in
 *    every loop that also holds the loop's entry block, so the loop starts once per reserve.
 *
 * The builder keeps its data pointer, length and capacity at offsets 0, 8 and 16 (see `bytes_push` in the emitters). */
#include "compiler/opt/opt_pass.h"
#include "compiler/opt/opt_build.h"

typedef struct PrCtx {
  MirModule *m;
  MirFunc *f;
  MsArena *arena;
  MirPreds preds;
  MirBlock *idom;
  uint32_t nb;
  const MirInst **def; /* the instruction defining each value, NULL for a parameter */
  MirBlock *def_block;
  bool **bodies;  /* the body of each loop */
  uint32_t nbodies, cbodies;
} PrCtx;

typedef struct PrLoop {
  MirBlock header, latch, entry;
  bool *body;
  MirValue counter, bound;
  MirBlock exit;
} PrLoop;

typedef struct PrHelper {
  uint32_t ext;
  MirTy value;
  uint32_t func;
} PrHelper;

static uint32_t pr_ntargets(const MirTerm *t) {
  return t->kind == MT_BR ? 1u : t->kind == MT_CONDBR ? 2u : t->kind == MT_SWITCH ? (uint32_t)t->ncases + 1u : 0u;
}

static bool pr_defined_in(const PrCtx *c, MirValue v, const bool *set) {
  return v < c->f->values.len && c->def_block[v] != MIR_NONE && set[c->def_block[v]];
}

static const MirInst *pr_def(const PrCtx *c, MirValue v) { return v < c->f->values.len ? c->def[v] : NULL; }

static bool pr_is_const(const PrCtx *c, MirValue v, int64_t n) {
  const MirInst *d = pr_def(c, v);
  return d != NULL && d->op == MOP_IConst && d->imm.i == n;
}

/* The natural loop of the back edge `latch -> header`. */
static bool *pr_body(PrCtx *c, MirBlock header, MirBlock latch) {
  bool *body = ms_arena_alloc_array(c->arena, sizeof(bool), 1, c->nb);
  __builtin_memset(body, 0, c->nb);
  MirBlock *work = ms_arena_alloc_array(c->arena, sizeof(MirBlock), 4, c->nb);
  uint32_t n = 0;
  body[header] = true;
  if (!body[latch]) {
    body[latch] = true;
    work[n++] = latch;
  }
  while (n > 0) {
    const MirBlock b = work[--n];
    for (uint32_t i = 0; i < mir_preds_count(&c->preds, b); i++) {
      const MirBlock p = mir_pred(&c->preds, b, i);
      if (!body[p]) {
        body[p] = true;
        work[n++] = p;
      }
    }
  }
  return body;
}

/* The edge `from -> target` is taken only when a fault has been posted: the true edge of a fault test or of the
 * unwinding test, or an edge into a block that ends in a fault. */
static bool pr_fault_edge(const PrCtx *c, MirBlock from, uint32_t index, MirBlock target) {
  const MirTerm *t = &c->f->blocks.ptr[from].term;
  const MirBlockData *tb = &c->f->blocks.ptr[target];
  if (tb->term.kind == MT_FAULT || tb->term.kind == MT_UNREACHABLE) {
    return true;
  }
  if (t->kind != MT_CONDBR || index != 0) {
    return false;
  }
  const MirInst *d = pr_def(c, t->value);
  return d != NULL && (d->op == MOP_FaultSite ||
                       (d->op == MOP_CallRt && c->m->externs.ptr[d->imm.a].role == MR_UNWINDING));
}

static bool pr_param_index(const MirFunc *f, MirBlock block, MirValue v, uint32_t *index) {
  const MirBlockData *b = &f->blocks.ptr[block];
  for (uint32_t i = 0; i < b->params.len; i++) {
    if (b->params.ptr[i].value == v) {
      *index = i;
      return true;
    }
  }
  return false;
}

/* The counted shape of the loop with back edge `latch -> header`; false when it is not one. */
static bool pr_counted(PrCtx *c, MirBlock header, MirBlock latch, PrLoop *loop) {
  const MirFunc *f = c->f;
  const MirBlockData *h = &f->blocks.ptr[header];
  const MirTerm *ht = &h->term;
  const MirInst *cmp = ht->kind == MT_CONDBR ? pr_def(c, ht->value) : NULL;
  uint32_t ci = 0;
  if (cmp == NULL || cmp->op != MOP_ICmp || cmp->imm.tag != MI_CC || cmp->imm.a != (uint32_t)MCC_LT ||
      c->def_block[ht->value] != header || !pr_param_index(f, header, cmp->args[0], &ci)) {
    return false;
  }
  loop->header = header;
  loop->latch = latch;
  loop->body = pr_body(c, header, latch);
  loop->counter = cmp->args[0];
  loop->bound = cmp->args[1];
  if (!loop->body[ht->a.block] || loop->body[ht->b.block]) {
    return false;
  }
  loop->exit = ht->b.block;
  if (pr_defined_in(c, loop->bound, loop->body)) {
    return false;
  }
  uint32_t into = 0;
  if (pr_param_index(f, header, loop->bound, &into)) {
    return false;
  }
  /* The only entry: a block that branches to the header with the counter at 0. */
  loop->entry = MIR_NONE;
  for (uint32_t i = 0; i < mir_preds_count(&c->preds, header); i++) {
    const MirBlock p = mir_pred(&c->preds, header, i);
    if (p == latch) {
      continue;
    }
    if (loop->entry != MIR_NONE) {
      return false;
    }
    loop->entry = p;
  }
  if (loop->entry == MIR_NONE || loop->body[loop->entry]) {
    return false;
  }
  const MirTerm *et = &f->blocks.ptr[loop->entry].term;
  if (et->kind != MT_BR || et->a.block != header || ci >= et->a.nargs || !pr_is_const(c, et->a.args[ci], 0)) {
    return false;
  }
  const MirTerm *lt = &f->blocks.ptr[latch].term;
  if (lt->kind != MT_BR || lt->a.block != header || ci >= lt->a.nargs) {
    return false;
  }
  const MirInst *step = pr_def(c, lt->a.args[ci]);
  return step != NULL && (step->op == MOP_IAdd || step->op == MOP_IAddChk) && step->nargs == 2 &&
         ((step->args[0] == loop->counter && pr_is_const(c, step->args[1], 1)) ||
          (step->args[1] == loop->counter && pr_is_const(c, step->args[0], 1)));
}

/* Every edge out of the loop is the header's exit or a fault edge, and no block inside is the header of a loop. */
static bool pr_runs_to_the_end(const PrCtx *c, const PrLoop *loop) {
  for (MirBlock b = 0; b < c->nb; b++) {
    if (!loop->body[b]) {
      continue;
    }
    const MirTerm *t = &c->f->blocks.ptr[b].term;
    for (uint32_t i = 0; i < pr_ntargets(t); i++) {
      const MirBlock to = mir_term_target_const(t, i)->block;
      if (!loop->body[to] && !(b == loop->header && to == loop->exit) && !pr_fault_edge(c, b, i, to)) {
        return false;
      }
      if (loop->body[to] && to != loop->header && mir_dominates(c->idom, to, b)) {
        return false; /* a loop of its own */
      }
      if (to == loop->header && b != loop->latch) {
        return false;
      }
    }
  }
  return true;
}

/* Room guaranteed for `count` more bytes in the builder a slot holds or a value is (`cap >= len + count`). */
typedef struct PrRoom {
  MirValue key; /* a slot or a value */
  MirValue count;
  MirBlock origin; /* the block of the `reserve` that made the room */
} PrRoom;

typedef struct PrRooms {
  PrRoom *v;
  uint32_t n, cap;
} PrRooms;

static const PrRoom *pr_room_find(const PrRooms *r, MirValue key) {
  for (uint32_t i = 0; i < r->n; i++) {
    if (r->v[i].key == key) {
      return &r->v[i];
    }
  }
  return NULL;
}

static void pr_room_erase(PrRooms *r, MirValue key) {
  for (uint32_t i = 0; i < r->n; i++) {
    if (r->v[i].key == key) {
      r->v[i] = r->v[--r->n];
      return;
    }
  }
}

static void pr_room_set(MsArena *a, PrRooms *r, MirValue key, MirValue count, MirBlock origin) {
  pr_room_erase(r, key);
  OPT_PUSH(a, r->v, r->n, r->cap, PrRoom, ((PrRoom){key, count, origin}));
}

typedef struct PrMention {
  MirValue slot;
  bool found;
} PrMention;

static void pr_mention(void *context, MirValue v) {
  PrMention *mention = context;
  mention->found = mention->found || v == mention->slot;
}

/* The room the blocks that run before the loop leave in the builder slot `slot`: they are the dominators of the loop's
 * entry, read in order. A reserve gives a slot room, a `put` of a value that had room gives it to the slot, and any
 * other use of the slot or of a value ends it. */
static MirValue pr_room_before(PrCtx *c, const PrLoop *loop, MirValue slot, MirBlock *origin) {
  uint32_t depth = 0;
  for (MirBlock b = loop->entry; ; b = c->idom[b]) {
    depth++;
    if (c->idom[b] == b) {
      break;
    }
  }
  MirBlock *chain = ms_arena_alloc_array(c->arena, sizeof(MirBlock), 4, depth);
  uint32_t at = depth;
  for (MirBlock b = loop->entry; ; b = c->idom[b]) {
    chain[--at] = b;
    if (c->idom[b] == b) {
      break;
    }
  }
  PrRooms rooms = {0};
  for (uint32_t ci = 0; ci < depth; ci++) {
    const MirBlockData *blk = &c->f->blocks.ptr[chain[ci]];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      const PrRoom *held = inst->nargs > 0 ? pr_room_find(&rooms, inst->args[0]) : NULL;
      if ((inst->op == MOP_Take || inst->op == MOP_Load) && inst->res != MIR_NONE) {
        if (held != NULL) {
          pr_room_set(c->arena, &rooms, inst->res, held->count, held->origin);
          if (inst->op == MOP_Take) {
            pr_room_erase(&rooms, inst->args[0]);
          }
        }
      } else if ((inst->op == MOP_Put || inst->op == MOP_Store) && inst->nargs == 2) {
        const PrRoom *value = pr_room_find(&rooms, inst->args[1]);
        if (value != NULL) {
          pr_room_set(c->arena, &rooms, inst->args[0], value->count, value->origin);
        } else {
          pr_room_erase(&rooms, inst->args[0]);
        }
      } else if (inst->op == MOP_CallRt && c->m->externs.ptr[inst->imm.a].role == MR_BYTES_RESERVE && inst->nargs == 2) {
        pr_room_set(c->arena, &rooms, inst->args[0], inst->args[1], chain[ci]);
      } else {
        for (uint32_t a = 0; a < inst->nargs; a++) {
          pr_room_erase(&rooms, inst->args[a]);
        }
      }
    }
  }
  const PrRoom *room = pr_room_find(&rooms, slot);
  *origin = room == NULL ? MIR_NONE : room->origin;
  return room == NULL ? MIR_NONE : room->count;
}

/* The blocks on a path from `from` to `to` that does not return to `from`. */
static bool *pr_between(PrCtx *c, MirBlock from, MirBlock to) {
  bool *forward = ms_arena_alloc_array(c->arena, sizeof(bool), 1, c->nb);
  bool *backward = ms_arena_alloc_array(c->arena, sizeof(bool), 1, c->nb);
  MirBlock *work = ms_arena_alloc_array(c->arena, sizeof(MirBlock), 4, c->nb);
  __builtin_memset(forward, 0, c->nb);
  __builtin_memset(backward, 0, c->nb);
  uint32_t n = 0;
  const MirTerm *start = &c->f->blocks.ptr[from].term;
  for (uint32_t i = 0; i < pr_ntargets(start); i++) {
    const MirBlock next = mir_term_target_const(start, i)->block;
    if (next != from && !forward[next]) {
      forward[next] = true;
      work[n++] = next;
    }
  }
  while (n > 0) {
    const MirBlock b = work[--n];
    const MirTerm *t = &c->f->blocks.ptr[b].term;
    for (uint32_t i = 0; i < pr_ntargets(t); i++) {
      const MirBlock next = mir_term_target_const(t, i)->block;
      if (next != from && !forward[next]) {
        forward[next] = true;
        work[n++] = next;
      }
    }
  }
  backward[to] = true;
  work[n++] = to;
  while (n > 0) {
    const MirBlock b = work[--n];
    for (uint32_t i = 0; i < mir_preds_count(&c->preds, b); i++) {
      const MirBlock p = mir_pred(&c->preds, b, i);
      if (p != from && !backward[p]) {
        backward[p] = true;
        work[n++] = p;
      }
    }
  }
  for (MirBlock b = 0; b < c->nb; b++) {
    forward[b] = forward[b] && backward[b];
  }
  return forward;
}

/* Whether the slot `slot` is used in a block that runs before the loop and is not one of its dominators, in a
 * way the room it was given could not survive: any mention counts. `between` marks the blocks that can run after the reserve and before the entry. */
static bool pr_uses_off_path(const PrCtx *c, const PrLoop *loop, const bool *between, MirValue slot) {
  for (MirBlock b = 0; b < c->nb; b++) {
    if (!between[b] || mir_dominates(c->idom, b, loop->entry)) {
      continue;
    }
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      for (uint32_t a = 0; a < blk->insts.ptr[i].nargs; a++) {
        if (blk->insts.ptr[i].args[a] == slot) {
          return true;
        }
      }
    }
    PrMention mention = {.slot = slot};
    mir_term_each_value(&blk->term, pr_mention, &mention);
    if (mention.found) {
      return true;
    }
  }
  return false;
}

/* The loop's one append uses `slot`, and nothing else in the loop mentions it. */
static bool pr_loop_uses_only(const PrCtx *c, const PrLoop *loop, MirValue slot, const MirInst *append) {
  for (MirBlock b = 0; b < c->nb; b++) {
    if (!loop->body[b]) {
      continue;
    }
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *inst = &blk->insts.ptr[i];
      for (uint32_t a = 0; a < inst->nargs; a++) {
        if (inst->args[a] == slot && !(inst == append && a == 0)) {
          return false;
        }
      }
    }
    PrMention mention = {.slot = slot};
    mir_term_each_value(&blk->term, pr_mention, &mention);
    if (mention.found) {
      return false;
    }
  }
  return true;
}

/* `bytes_append` with the capacity test left out: a byte stores at the length and the length grows by one; a value
 * that is not a byte still goes to the runtime, which faults. */
static uint32_t pr_build_helper(MirModule *m, uint32_t slow_ext, const MirExtern *e) {
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("bytes_append_reserved")), e->params, 2, e->ret);
  MirValue ps[2];
  mir_b_params(&b, ps, 2);
  MirValue wide = ps[1];
  const bool typed = e->params[1].ty == MIR_UINT8; /* a `UInt8` is always a byte */
  MirBlock fast = MIR_NONE, slow = MIR_NONE;
  if (e->params[1].ty != MIR_INT) {
    wide = mir_b_emit(&b, MOP_Conv, &wide, 1, (MirImm){0}, MIR_INT);
  }
  if (!typed) {
    fast = mir_b_new_block(&b);
    slow = mir_b_new_block(&b);
    const MirValue is_byte = ob_and(&b, mir_b_icmp(&b, MCC_GE, wide, mir_b_iconst(&b, 0)),
                                    mir_b_icmp(&b, MCC_LE, wide, mir_b_iconst(&b, 255)));
    ob_br_if(&b, is_byte, fast, slow);
    mir_b_switch_to(&b, fast);
  }
  const MirValue data = ob_load(&b, ps[0], 0, MIR_PTR);
  const MirValue length = ob_load(&b, ps[0], 8, MIR_INT);
  const MirValue at = ob_past(&b, data, length);
  const MirValue store[2] = {at, wide};
  (void)mir_b_emit(&b, MOP_PtrStoreU, store, 2, (MirImm){.tag = MI_INT, .i = 1}, MIR_NONE);
  mir_b_store(&b, ob_add(&b, ps[0], 8), ob_int(&b, MOP_IAdd, length, 1));
  mir_b_ret(&b, MIR_NONE);
  if (!typed) {
    mir_b_switch_to(&b, slow);
    (void)mir_b_call_rt(&b, slow_ext, ps, 2);
    mir_b_ret(&b, MIR_NONE);
  }
  uint32_t id = MIR_NONE;
  return mir_b_finish(&b, &id) ? id : MIR_NONE;
}

/* `reserve(slot, N)` at the end of the loop's entry block, where `N` is the loop's trip count. */
static void pr_hoist_reserve(MirModule *m, MirFunc *f, const PrLoop *loop, MirValue slot) {
  uint32_t ext = MIR_NONE;
  for (uint32_t e = 0; e < m->externs.len; e++) {
    if (m->externs.ptr[e].role == MR_BYTES_RESERVE) {
      ext = e;
    }
  }
  if (ext == MIR_NONE) {
    MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, 2);
    params[0] = (MirParam){MIR_PTR, MM_BORROW};
    params[1] = (MirParam){MIR_INT, MM_BORROW};
    MirExtern def = {0};
    def.name = mir_name(m, ms_span_of_text("msrt_bytesbuilder_reserve"));
    def.params = params;
    def.nparams = 2;
    def.ret = MIR_VOID;
    def.role = MR_BYTES_RESERVE;
    ext = mir_extern_intern(m, &def);
  }
  MirBlockData *entry = &f->blocks.ptr[loop->entry];
  const MirValue args[2] = {slot, loop->bound};
  const MirInst call = opt_inst_make(m, MOP_CallRt, args, 2, mir_imm_ext(ext), mir_new_value(f, MIR_VOID),
                                     entry->insts.len > 0 ? entry->insts.ptr[entry->insts.len - 1].loc : (MirLoc){0});
  mir_block_insert(entry, (uint32_t)entry->insts.len, &call);
}

static bool pr_function(MirModule *m, uint32_t fi, PrHelper **helpers, uint32_t *nhelpers, uint32_t *chelpers) {
  MirFunc *f = &m->funcs.ptr[fi];
  if (f->blocks.len < 3) {
    return false;
  }
  MsArena arena = ms_arena_new();
  PrCtx c = {.m = m, .f = f, .arena = &arena, .nb = (uint32_t)f->blocks.len};
  bool changed = false;
  c.preds = mir_preds(&arena, f);
  MirBlock *order = NULL;
  const uint32_t reachable = mir_rpo(&arena, f, &order);
  c.idom = mir_dominators(&arena, f, order, reachable, &c.preds);
  c.def = ms_arena_alloc_array(&arena, sizeof(MirInst *), sizeof(void *), f->values.len + 1);
  c.def_block = ms_arena_alloc_array(&arena, sizeof(MirBlock), 4, f->values.len + 1);
  __builtin_memset(c.def, 0, sizeof(MirInst *) * (f->values.len + 1));
  __builtin_memset(c.def_block, 0xFF, sizeof(MirBlock) * (f->values.len + 1));
  for (MirBlock b = 0; b < c.nb; b++) {
    for (uint32_t i = 0; i < f->blocks.ptr[b].params.len; i++) {
      c.def_block[f->blocks.ptr[b].params.ptr[i].value] = b;
    }
    for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
      const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
      if (inst->res != MIR_NONE) {
        c.def[inst->res] = inst;
        c.def_block[inst->res] = b;
      }
    }
  }
  /* The blocks inside some loop. */
  for (uint32_t oi = 0; oi < reachable; oi++) {
    const MirBlock u = order[oi];
    const MirTerm *t = &f->blocks.ptr[u].term;
    for (uint32_t i = 0; i < pr_ntargets(t); i++) {
      const MirBlock v = mir_term_target_const(t, i)->block;
      if (mir_dominates(c.idom, v, u)) {
        bool *body = pr_body(&c, v, u);
        OPT_PUSH(&arena, c.bodies, c.nbodies, c.cbodies, bool *, body);
      }
    }
  }
  for (uint32_t oi = 0; oi < reachable; oi++) {
    const MirBlock latch = order[oi];
    const MirTerm *t = &f->blocks.ptr[latch].term;
    if (t->kind != MT_BR || !mir_dominates(c.idom, t->a.block, latch)) {
      continue;
    }
    PrLoop loop;
    if (!pr_counted(&c, t->a.block, latch, &loop) || !pr_runs_to_the_end(&c, &loop)) {
      continue;
    }
    /* The one append, and the slot it appends to. */
    const MirInst *append = NULL;
    MirBlock append_block = MIR_NONE;
    uint32_t appends = 0;
    for (MirBlock b = 0; b < c.nb; b++) {
      for (uint32_t i = 0; loop.body[b] && i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
        if (inst->op == MOP_CallRt && m->externs.ptr[inst->imm.a].role == MR_BYTES_APPEND) {
          append = inst;
          append_block = b;
          appends++;
        }
      }
    }
    const MirExtern *e = append == NULL ? NULL : &m->externs.ptr[append->imm.a];
    if (appends != 1 || e->nparams != 2 || e->params[0].ty != MIR_PTR || append->nargs != 2) {
      continue;
    }
    const MirValue slot = append->args[0];
    const MirInst *slot_def = pr_def(&c, slot);
    if (slot_def == NULL || slot_def->op != MOP_Slot || pr_defined_in(&c, slot, loop.body)) {
      continue;
    }
    MirBlock origin = MIR_NONE;
    if (!pr_loop_uses_only(&c, &loop, slot, append)) {
      continue;
    }
    const MirValue room = pr_room_before(&c, &loop, slot, &origin);
    if (room == MIR_NONE && mir_dominates(c.idom, append_block, latch)) {
      /* No reserve, and every iteration appends once: reserve the trip count at the end of the entry block. */
      pr_hoist_reserve(m, f, &loop, slot);
      changed = true;
      break;
    }
    if (room != loop.bound || origin == MIR_NONE) {
      continue;
    }
    /* The loop may start again only after the reserve ran again: the reserve lies in every loop around the entry. */
    bool again = false;
    for (uint32_t k = 0; k < c.nbodies; k++) {
      again = again || (c.bodies[k][loop.entry] && !c.bodies[k][origin]);
    }
    /* The blocks that can run between the reserve and the loop's start are off the path the room was read along. */
    bool *between = origin == loop.entry ? NULL : pr_between(&c, origin, loop.entry); /* a reserve at the entry's end has nothing between */
    if (again || (between != NULL && pr_uses_off_path(&c, &loop, between, slot))) {
      continue;
    }
    uint32_t helper = MIR_NONE;
    for (uint32_t h = 0; h < *nhelpers; h++) {
      if ((*helpers)[h].ext == append->imm.a && (*helpers)[h].value == e->params[1].ty) {
        helper = (*helpers)[h].func;
      }
    }
    if (helper == MIR_NONE) {
      helper = pr_build_helper(m, append->imm.a, e);
      if (helper == MIR_NONE) {
        continue;
      }
      OPT_PUSH(&m->arena, *helpers, *nhelpers, *chelpers, PrHelper, ((PrHelper){append->imm.a, e->params[1].ty, helper}));
      f = &m->funcs.ptr[fi]; /* the function array may have moved */
      append = NULL;
    }
    /* Find the instruction again: the module's arrays may have moved. */
    for (MirBlock b = 0; b < c.nb && !changed; b++) {
      for (uint32_t i = 0; loop.body[b] && i < f->blocks.ptr[b].insts.len; i++) {
        MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
        if (inst->op == MOP_CallRt && m->externs.ptr[inst->imm.a].role == MR_BYTES_APPEND) {
          inst->op = MOP_Call;
          inst->imm = (MirImm){.tag = MI_FUNC, .a = helper};
          changed = true;
          break;
        }
      }
    }
    break; /* the analysis tables describe the function as it was */
  }
  ms_arena_free(&arena);
  return changed;
}

bool opt_pushreserve(MirModule *m) {
  const uint32_t original = (uint32_t)m->funcs.len;
  PrHelper *helpers = NULL;
  uint32_t nhelpers = 0, chelpers = 0;
  bool changed = false;
  for (uint32_t fi = 0; fi < original; fi++) {
    while (pr_function(m, fi, &helpers, &nhelpers, &chelpers)) { /* one loop per call: its tables describe the function as it was */
      changed = true;
    }
  }
  return changed;
}
