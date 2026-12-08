/* opt_bytesfast.c: inline Bytes fast paths (`opt_bytesfast`) and capacity-reserved builder append
 * (`opt_pushreserve`). */
#include "compiler/opt/opt_internal.h"

/* ---- opt_bytesfast ---- */

enum { BF_LEN = 8, BF_WINDOW = 16, BF_ERANGE = 2 };

static MirValue bf_memory(MirBuilder *b, MirValue bytes, MirTy ty) {
  return ty == MIR_PTR ? bytes : mir_b_slot_with(b, ty, bytes, false);
}

static uint32_t bf_build_read_word(MirModule *m, uint32_t slow_ext, const MirExtern *e) {
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("bytes_read_word")), e->params, 5, e->ret);
  MirValue ps[5];
  mir_b_params(&b, ps, 5);
  const MirValue bytes = ps[0], at = ps[1], width = ps[2], little = ps[3], out = ps[4];
  const MirBlock check = mir_b_new_block(&b), fast = mir_b_new_block(&b), slow = mir_b_new_block(&b);
  const MirBlock fail = mir_b_new_block(&b), store = mir_b_new_block(&b);
  const MirValue loaded = mir_b_add_block_param(&b, store, MIR_INT, MM_BORROW);
  const MirValue vec = bf_memory(&b, bytes, e->params[0].ty);
  const MirValue len = ob_load(&b, vec, BF_LEN, MIR_INT);
  const MirValue zero = mir_b_iconst(&b, 0);
  const MirValue rest = mir_b_binop(&b, MOP_ISub, len, at);
  MirValue ok = ob_and(&b, mir_b_icmp(&b, MCC_GE, at, zero), mir_b_icmp(&b, MCC_LE, at, len));
  ok = ob_and(&b, ok, mir_b_icmp(&b, MCC_GE, rest, width));
  mir_b_cond_enter(&b, ok, check, fail);
  const MirValue single = ob_icmp_k(&b, MCC_EQ, width, 1);
  mir_b_cond_enter(&b, mir_b_binop(&b, MOP_Or, little, single), fast, slow);
  const MirValue p = ob_past(&b, ob_load(&b, vec, 0, MIR_PTR), at);
  static const int64_t widths[4] = {1, 2, 4, 8};
  MirBlock cases[4];
  MirCase switch_cases[4];
  for (uint32_t i = 0; i < 4; i++) {
    cases[i] = mir_b_new_block(&b);
    switch_cases[i] = (MirCase){widths[i], {cases[i], NULL, 0}};
  }
  mir_b_switch(&b, width, switch_cases, 4, slow);
  for (uint32_t i = 0; i < 4; i++) {
    mir_b_enter(&b, cases[i]);
    const MirValue x = ob_loadu(&b, p, widths[i]);
    mir_b_br(&b, store, &x, 1);
  }
  mir_b_enter(&b, store);
  mir_b_store(&b, out, loaded);
  mir_b_ret(&b, ob_flag(&b, e->ret, 0));
  mir_b_switch_to(&b, slow);
  const MirValue args[5] = {bytes, at, width, little, out};
  mir_b_ret(&b, mir_b_call_rt(&b, slow_ext, args, 5));
  mir_b_switch_to(&b, fail);
  mir_b_ret(&b, ob_flag(&b, e->ret, BF_ERANGE));
  return ob_finish(&b);
}

static void bf_probe(MirBuilder *b, MirValue p, MirValue repeated, MirValue from, int64_t off, MirBlock hit,
                     MirBlock miss, const MirValue *miss_args, uint32_t nmiss) {
  const int64_t low7 = 0x7f7f7f7f7f7f7f7fLL, high = (int64_t)0x8080808080808080ULL;
  const MirValue word = ob_loadu(b, ob_add(b, p, off), 8);
  const MirValue x = mir_b_binop(b, MOP_Xor, word, repeated);
  MirValue y = ob_int(b, MOP_IAdd, ob_int(b, MOP_And, x, low7), low7);
  y = ob_int(b, MOP_And, mir_b_binop(b, MOP_Or, y, x), high);
  const MirValue t = ob_int(b, MOP_Xor, y, high);
  const MirValue none = ob_icmp_k(b, MCC_EQ, t, 0);
  const MirValue tz = mir_b_emit1(b, MOP_Ctz, t, mir_imm_none(), MIR_INT);
  const MirValue idx = ob_int(b, MOP_IAdd, ob_int(b, MOP_Ushr, tz, 3), off);
  const MirValue found_at = mir_b_binop(b, MOP_IAdd, from, idx);
  mir_b_br_if(b, none, miss, miss_args, nmiss, hit, &found_at, 1);
}

static uint32_t bf_build_index_of_byte(MirModule *m, uint32_t slow_ext, const MirExtern *e) {
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("bytes_index_of_byte")), e->params, 4, e->ret);
  MirValue ps[4];
  mir_b_params(&b, ps, 4);
  const MirValue bytes = ps[0], start = ps[2], out = ps[3];
  const MirBlock window = mir_b_new_block(&b), second = mir_b_new_block(&b), slow = mir_b_new_block(&b);
  const MirBlock found = mir_b_new_block(&b);
  const MirValue at = mir_b_add_block_param(&b, found, MIR_INT, MM_BORROW);
  const MirValue resume = mir_b_add_block_param(&b, slow, MIR_INT, MM_BORROW);
  MirValue value = ps[1];
  if (e->params[1].ty != MIR_INT) {
    value = mir_b_emit1(&b, MOP_Conv, value, mir_imm_none(), MIR_INT);
  }
  const MirValue vec = bf_memory(&b, bytes, e->params[0].ty);
  const MirValue len = ob_load(&b, vec, BF_LEN, MIR_INT);
  const MirValue zero = mir_b_iconst(&b, 0);
  const MirValue from = mir_b_select(&b, mir_b_icmp(&b, MCC_LT, start, zero), zero, start);
  const MirValue room = ob_icmp_k(&b, MCC_GE, mir_b_binop(&b, MOP_ISub, len, from), BF_WINDOW);
  const MirValue byte = ob_and(&b, mir_b_icmp(&b, MCC_GE, value, zero), ob_icmp_k(&b, MCC_LE, value, 255));
  mir_b_br_if(&b, ob_and(&b, room, byte), window, NULL, 0, slow, &start, 1);
  mir_b_enter(&b, window);
  const MirValue p = ob_past(&b, ob_load(&b, vec, 0, MIR_PTR), from);
  const MirValue repeated = ob_int(&b, MOP_IMul, value, 0x0101010101010101LL);
  const MirValue after = ob_int(&b, MOP_IAdd, from, BF_WINDOW);
  bf_probe(&b, p, repeated, from, 0, found, second, NULL, 0);
  mir_b_enter(&b, second);
  bf_probe(&b, p, repeated, from, 8, found, slow, &after, 1);
  mir_b_enter(&b, found);
  mir_b_store(&b, out, at);
  mir_b_ret(&b, ob_flag(&b, e->ret, 1));
  mir_b_enter(&b, slow);
  const MirValue args[4] = {bytes, ps[1], resume, out};
  mir_b_ret(&b, mir_b_call_rt(&b, slow_ext, args, 4));
  return ob_finish(&b);
}

static uint32_t bf_build_append(MirModule *m, uint32_t slow_ext, const MirExtern *e) {
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("bytes_append")), e->params, 2, e->ret);
  MirValue ps[2];
  mir_b_params(&b, ps, 2);
  const MirBlock fast = mir_b_new_block(&b), slow = mir_b_new_block(&b);
  const MirValue byte = e->params[1].ty == MIR_INT ? ps[1] : mir_b_emit1(&b, MOP_Conv, ps[1], mir_imm_none(), MIR_INT);
  const MirValue len = ob_load(&b, ps[0], 8, MIR_INT);
  const MirValue cap = ob_load(&b, ps[0], 16, MIR_INT);
  const MirValue has_room = mir_b_icmp(&b, MCC_ULT, len, cap);
  const MirValue ok = e->params[1].ty == MIR_UINT8 ? has_room : ob_and(&b, ob_icmp_k(&b, MCC_ULE, byte, 255), has_room);
  mir_b_cond_enter(&b, ok, fast, slow);
  ob_storeu(&b, ob_past(&b, ob_load(&b, ps[0], 0, MIR_PTR), len), byte, 1);
  mir_b_store(&b, ob_add(&b, ps[0], 8), ob_int(&b, MOP_IAdd, len, 1));
  mir_b_ret(&b, MIR_NONE);
  mir_b_switch_to(&b, slow);
  (void)mir_b_call_rt(&b, slow_ext, ps, 2);
  mir_b_ret(&b, MIR_NONE);
  return ob_finish(&b);
}

static bool bf_is_int(MirTy t) { return t == MIR_INT || t == MIR_UINT8; }
static bool bf_is_bytes(MirTy t) { return t == MIR_BYTES || t == MIR_PTR; }

static bool bf_shape(const MirExtern *e) {
  if (e->role == MR_BYTES_READ_WORD) {
    return e->nparams == 5 && (e->ret == MIR_INT || e->ret == MIR_UINT8) && bf_is_bytes(e->params[0].ty) &&
           e->params[1].ty == MIR_INT && e->params[2].ty == MIR_INT && e->params[3].ty == MIR_BOOL &&
           e->params[4].ty == MIR_PTR;
  }
  if (e->role == MR_BYTES_INDEX_OF_BYTE) {
    return e->nparams == 4 && (e->ret == MIR_BOOL || e->ret == MIR_UINT8) && bf_is_bytes(e->params[0].ty) &&
           bf_is_int(e->params[1].ty) && e->params[2].ty == MIR_INT && e->params[3].ty == MIR_PTR;
  }
  if (e->role == MR_BYTES_APPEND) {
    return e->nparams == 2 && e->ret == MIR_VOID && e->params[0].ty == MIR_PTR && bf_is_int(e->params[1].ty);
  }
  return false;
}

typedef struct BfHelper {
  uint8_t role;
  MirTy bytes, value;
  uint32_t func;
} BfHelper;

bool opt_bytesfast(MirModule *m) {
  const uint32_t original = (uint32_t)m->funcs.len;
  BfHelper *helpers = NULL;
  uint32_t nhelpers = 0, chelpers = 0;
  bool changed = false;
  for (uint32_t fi = 0; fi < original; fi++) {
    for (uint32_t bi = 0; bi < m->funcs.ptr[fi].blocks.len; bi++) {
      for (uint32_t ii = 0; ii < m->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
        MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        if (inst->op != MOP_CallRt || !bf_shape(&m->externs.ptr[inst->imm.a])) {
          continue;
        }
        const MirExtern *e = &m->externs.ptr[inst->imm.a];
        const uint8_t role = e->role;
        const MirTy value = e->params[1].ty;
        uint32_t helper = MIR_NONE;
        for (uint32_t h = 0; h < nhelpers; h++) {
          if (helpers[h].role == role && helpers[h].bytes == e->params[0].ty && helpers[h].value == value) {
            helper = helpers[h].func;
          }
        }
        if (helper == MIR_NONE) {
          helper = role == MR_BYTES_READ_WORD  ? bf_build_read_word(m, inst->imm.a, e)
                   : role == MR_BYTES_APPEND ? bf_build_append(m, inst->imm.a, e)
                                             : bf_build_index_of_byte(m, inst->imm.a, e);
          if (helper == MIR_NONE) {
            continue;
          }
          OPT_PUSH(&m->arena, helpers, nhelpers, chelpers, BfHelper,
                   ((BfHelper){role, e->params[0].ty, value, helper}));
          inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        }
        inst->op = MOP_Call;
        inst->imm = (MirImm){.tag = MI_FUNC, .a = helper};
        changed = true;
      }
    }
  }
  return changed;
}

/* ---- opt_pushreserve ---- */

typedef struct PrCtx {
  MirModule *m;
  MirFunc *f;
  MsArena *arena;
  MirPreds preds;
  MirBlock *idom;
  uint32_t nb;
  const MirInst **def;
  MirBlock *def_block;
  bool **bodies;
  uint32_t nbodies, cbodies;
} PrCtx;

typedef struct PrLoop {
  MirBlock header, latch, entry, exit;
  bool *body;
  MirValue counter, bound;
} PrLoop;

typedef struct PrHelper {
  uint32_t ext;
  MirTy value;
  uint32_t func;
} PrHelper;

static bool pr_defined_in(const PrCtx *c, MirValue v, const bool *set) {
  return v < c->f->values.len && c->def_block[v] != MIR_NONE && set[c->def_block[v]];
}

static const MirInst *pr_def(const PrCtx *c, MirValue v) { return v < c->f->values.len ? c->def[v] : NULL; }

static bool pr_is_const(const PrCtx *c, MirValue v, int64_t n) {
  const MirInst *d = pr_def(c, v);
  return d != NULL && d->op == MOP_IConst && d->imm.i == n;
}

static bool *pr_body(PrCtx *c, MirBlock header, MirBlock latch) {
  bool *body = MS_ARENA_NEW_ARRAY(c->arena, bool, c->nb);
  MirBlock *work = MS_ARENA_NEW_ARRAY_UNINIT(c->arena, MirBlock, c->nb);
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
  return d != NULL &&
         (d->op == MOP_FaultSite || (d->op == MOP_CallRt && c->m->externs.ptr[d->imm.a].role == MR_UNWINDING));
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

static bool pr_runs_to_the_end(const PrCtx *c, const PrLoop *loop) {
  for (MirBlock b = 0; b < c->nb; b++) {
    if (!loop->body[b]) {
      continue;
    }
    const MirTerm *t = &c->f->blocks.ptr[b].term;
    for (uint32_t i = 0; i < mir_term_ntargets(t); i++) {
      const MirBlock to = mir_term_target_const(t, i)->block;
      if (!loop->body[to] && !(b == loop->header && to == loop->exit) && !pr_fault_edge(c, b, i, to)) {
        return false;
      }
      if (loop->body[to] && to != loop->header && mir_dominates(c->idom, to, b)) {
        return false;
      }
      if (to == loop->header && b != loop->latch) {
        return false;
      }
    }
  }
  return true;
}

typedef struct PrRoom {
  MirValue key, count;
  MirBlock origin;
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

static MirValue pr_room_before(PrCtx *c, const PrLoop *loop, MirValue slot, MirBlock *origin) {
  uint32_t depth = 0;
  for (MirBlock b = loop->entry;; b = c->idom[b]) {
    depth++;
    if (c->idom[b] == b) {
      break;
    }
  }
  MirBlock *chain = MS_ARENA_NEW_ARRAY_UNINIT(c->arena, MirBlock, depth);
  uint32_t at = depth;
  for (MirBlock b = loop->entry;; b = c->idom[b]) {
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
      } else if (inst->op == MOP_CallRt && c->m->externs.ptr[inst->imm.a].role == MR_BYTES_RESERVE &&
                 inst->nargs == 2) {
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

static bool pr_uses_off_path(const PrCtx *c, const PrLoop *loop, const bool *between, MirValue slot) {
  for (MirBlock b = 0; b < c->nb; b++) {
    if (!between[b] || mir_dominates(c->idom, b, loop->entry)) {
      continue;
    }
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      if (opt_inst_uses(&blk->insts.ptr[i], slot)) {
        return true;
      }
    }
    if (opt_term_uses(&blk->term, slot)) {
      return true;
    }
  }
  return false;
}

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
    if (opt_term_uses(&blk->term, slot)) {
      return false;
    }
  }
  return true;
}

static uint32_t pr_build_helper(MirModule *m, uint32_t slow_ext, const MirExtern *e) {
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("bytes_append_reserved")), e->params, 2, e->ret);
  MirValue ps[2];
  mir_b_params(&b, ps, 2);
  MirValue wide = ps[1];
  const bool typed = e->params[1].ty == MIR_UINT8;
  MirBlock fast = MIR_NONE, slow = MIR_NONE;
  if (e->params[1].ty != MIR_INT) {
    wide = mir_b_emit1(&b, MOP_Conv, wide, mir_imm_none(), MIR_INT);
  }
  if (!typed) {
    fast = mir_b_new_block(&b);
    slow = mir_b_new_block(&b);
    const MirValue is_byte = ob_and(&b, ob_icmp_k(&b, MCC_GE, wide, 0), ob_icmp_k(&b, MCC_LE, wide, 255));
    mir_b_cond_enter(&b, is_byte, fast, slow);
  }
  const MirValue data = ob_load(&b, ps[0], 0, MIR_PTR);
  const MirValue length = ob_load(&b, ps[0], 8, MIR_INT);
  ob_storeu(&b, ob_past(&b, data, length), wide, 1);
  mir_b_store(&b, ob_add(&b, ps[0], 8), ob_int(&b, MOP_IAdd, length, 1));
  mir_b_ret(&b, MIR_NONE);
  if (!typed) {
    mir_b_switch_to(&b, slow);
    (void)mir_b_call_rt(&b, slow_ext, ps, 2);
    mir_b_ret(&b, MIR_NONE);
  }
  return ob_finish(&b);
}

static void pr_hoist_reserve(MirModule *m, MirFunc *f, const PrLoop *loop, MirValue slot) {
  const MirTy params[2] = {MIR_PTR, MIR_INT};
  const uint32_t ext =
      mir_extern_get(m, ms_span_of_text("msrt_bytesbuilder_reserve"), params, 2, MIR_VOID, false, MR_BYTES_RESERVE);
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
  opt_defs(&arena, f, &c.def, &c.def_block);
  for (uint32_t oi = 0; oi < reachable; oi++) {
    const MirBlock u = order[oi];
    const MirTerm *t = &f->blocks.ptr[u].term;
    for (uint32_t i = 0; i < mir_term_ntargets(t); i++) {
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
      pr_hoist_reserve(m, f, &loop, slot);
      changed = true;
      break;
    }
    if (room != loop.bound || origin == MIR_NONE) {
      continue;
    }
    bool again = false;
    for (uint32_t k = 0; k < c.nbodies; k++) {
      again = again || (c.bodies[k][loop.entry] && !c.bodies[k][origin]);
    }
    const bool *between = origin == loop.entry ? NULL : opt_blocks_between(&arena, f, &c.preds, origin, loop.entry);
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
      OPT_PUSH(&m->arena, *helpers, *nhelpers, *chelpers, PrHelper,
               ((PrHelper){append->imm.a, e->params[1].ty, helper}));
      f = &m->funcs.ptr[fi];
    }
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
    break;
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
    while (pr_function(m, fi, &helpers, &nhelpers, &chelpers)) {
      changed = true;
    }
  }
  return changed;
}
