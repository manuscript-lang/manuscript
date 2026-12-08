/* opt_strfuse.c: string/bytes grow-in-place (`opt_strfuse`), inline string append (`opt_appendfast`), and
 * derived-result storage reuse (`opt_bytetake`). */
#include "base/safe.h"
#include "compiler/opt/opt_internal.h"

/* ---- opt_strfuse ---- */

typedef struct FuseSite {
  MirBlock block;
  uint32_t call, drop;
  bool join, bytes;
} FuseSite;

static bool twin_position(const MirModule *m, const MirFunc *f, const MirInst *inst, bool *join, bool *bytes) {
  if (inst->op != MOP_CallRt || inst->imm.tag != MI_EXT || inst->nargs == 0) {
    return false;
  }
  const MirTy first = mir_value_ty(f, inst->args[0]);
  const uint8_t role = m->externs.ptr[inst->imm.a].role;
  *bytes = first == MIR_BYTES && role == MR_BYTES_CONCAT;
  if (*bytes) {
    return true;
  }
  *join = first == MIR_STR && role == MR_STRING_JOIN;
  return first == MIR_STR && (role == MR_STRING_CONCAT || *join);
}

static uint32_t count_uses(const MirInst *inst, MirValue v) {
  uint32_t n = 0;
  for (uint32_t k = 0; k < inst->nargs; k++) {
    n += inst->args[k] == v ? 1u : 0u;
  }
  return n;
}

static bool disturbs(const MirInst *inst, MirValue s) { return inst->op != MOP_Load && opt_inst_uses(inst, s); }

static bool blocks_disturb(const MirBlockData *blk, uint32_t from, uint32_t to, MirValue s) {
  for (uint32_t i = from; i < to && i < blk->insts.len; i++) {
    if (disturbs(&blk->insts.ptr[i], s)) {
      return true;
    }
  }
  return false;
}

static bool slot_untouched(MsArena *arena, const MirFunc *f, const MirPreds *preds, MirBlock from, uint32_t load_at,
                           MirBlock to, uint32_t call_at, MirValue s) {
  const bool *between = opt_blocks_between(arena, f, preds, from, to);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    if (b != from && b != to && between[b] && blocks_disturb(&f->blocks.ptr[b], 0, (uint32_t)f->blocks.ptr[b].insts.len, s)) {
      return false;
    }
  }
  const MirTerm *own = &f->blocks.ptr[to].term;
  for (uint32_t t = 0; t < mir_term_ntargets(own); t++) {
    const uint32_t next = mir_term_target_const(own, t)->block;
    if (next != from && between[next]) {
      return false;
    }
  }
  return !blocks_disturb(&f->blocks.ptr[from], load_at + 1, (uint32_t)f->blocks.ptr[from].insts.len, s) &&
         !blocks_disturb(&f->blocks.ptr[to], 0, call_at, s);
}

static bool may_write_field(const MirModule *m, const MirFunc *f, const MirInst *inst) {
  switch ((MirOp)inst->op) {
  case MOP_Put:
  case MOP_Store:
  case MOP_Take:
  case MOP_Call:
  case MOP_CallInd:
  case MOP_CallMethod:
  case MOP_ListPush:
  case MOP_BytesPush:
    return true;
  case MOP_CallRt:
    if (inst->imm.tag != MI_EXT || !m->externs.ptr[inst->imm.a].leaf) {
      return true;
    }
    for (uint32_t i = 0; i < inst->nargs; i++) {
      if (mir_value_ty(f, inst->args[i]) == MIR_PTR) {
        return true;
      }
    }
    return false;
  default:
    return false;
  }
}

static bool lift_slot_take(MirModule *m, MirFunc *f, const MirPreds *preds, MirBlock b, const uint32_t *uses,
                           MsArena *arena) {
  MirBlockData *blk = &f->blocks.ptr[b];
  for (uint32_t j = 0; j < blk->insts.len; j++) {
    bool join = false, bytes = false;
    if (!twin_position(m, f, &blk->insts.ptr[j], &join, &bytes) || bytes) {
      continue;
    }
    const MirValue a = blk->insts.ptr[j].args[0];
    if (uses[a] != 1) {
      continue;
    }
    uint32_t lb = MIR_NONE, li = 0;
    for (uint32_t x = 0; x < f->blocks.len && lb == MIR_NONE; x++) {
      for (uint32_t y = 0; y < f->blocks.ptr[x].insts.len; y++) {
        const MirInst *def = &f->blocks.ptr[x].insts.ptr[y];
        if (def->res == a) {
          lb = def->op == MOP_Load && def->nargs == 1 && mir_value_ty(f, a) == MIR_STR ? x : MIR_NONE;
          li = y;
          break;
        }
      }
    }
    if (lb == MIR_NONE || (lb == b && li >= j)) {
      continue;
    }
    const MirValue slot = f->blocks.ptr[lb].insts.ptr[li].args[0];
    if (opt_inst_uses(&blk->insts.ptr[j], slot)) {
      continue;
    }
    uint32_t k = j + 1;
    while (k < blk->insts.len && blk->insts.ptr[k].op == MOP_Drop) {
      k++;
    }
    const bool slot_take =
        k + 1 < blk->insts.len && blk->insts.ptr[k].op == MOP_Take && blk->insts.ptr[k].nargs == 1 &&
        blk->insts.ptr[k].args[0] == slot && blk->insts.ptr[k + 1].op == MOP_Drop &&
        blk->insts.ptr[k + 1].args[0] == blk->insts.ptr[k].res;
    const bool field_take =
        !slot_take && lb == b && k + 3 < blk->insts.len && blk->insts.ptr[k].op == MOP_Load &&
        blk->insts.ptr[k].nargs == 1 && blk->insts.ptr[k].args[0] == slot &&
        mir_value_ty(f, blk->insts.ptr[k].res) == MIR_STR && uses[blk->insts.ptr[k].res] == 1 &&
        blk->insts.ptr[k + 1].op == MOP_MoveOut && blk->insts.ptr[k + 1].nargs == 1 &&
        blk->insts.ptr[k + 1].args[0] == blk->insts.ptr[k].res && uses[blk->insts.ptr[k + 1].res] == 1 &&
        blk->insts.ptr[k + 2].op == MOP_Drop && blk->insts.ptr[k + 2].args[0] == blk->insts.ptr[k + 1].res &&
        blk->insts.ptr[k + 3].op == MOP_Put && blk->insts.ptr[k + 3].nargs == 2 &&
        blk->insts.ptr[k + 3].args[0] == slot && blk->insts.ptr[k + 3].args[1] == blk->insts.ptr[j].res;
    if (!slot_take && !field_take) {
      continue;
    }
    if (lb == b) {
      bool clear = true;
      for (uint32_t x = li + 1; x < j; x++) {
        clear &= !opt_inst_uses(&blk->insts.ptr[x], a) && !opt_inst_uses(&blk->insts.ptr[x], slot) &&
                 (!field_take || !may_write_field(m, f, &blk->insts.ptr[x]));
      }
      if (!clear) {
        continue;
      }
    } else if (!slot_untouched(arena, f, preds, lb, li, b, j, slot)) {
      continue;
    }
    const MirInst first = blk->insts.ptr[k];
    const MirInst second = field_take ? blk->insts.ptr[k + 1] : (MirInst){0};
    const MirValue owned = field_take ? second.res : first.res;
    MirInst *out = MS_ARENA_NEW_ARRAY(arena, MirInst, (size_t)blk->insts.len + 1);
    uint32_t n = 0;
    for (uint32_t x = 0; x < blk->insts.len; x++) {
      if (x == k || (field_take && x == k + 1) || (lb == b && x == li)) {
        continue;
      }
      if (x == j) {
        out[n++] = first;
        if (field_take) {
          out[n++] = second;
        }
        out[n] = blk->insts.ptr[x];
        out[n++].args[0] = owned;
        continue;
      }
      out[n++] = blk->insts.ptr[x];
    }
    opt_block_set_insts(blk, out, n);
    if (lb != b) {
      mir_block_remove(&f->blocks.ptr[lb], &li, 1);
    }
    return true;
  }
  return false;
}

static bool lift_slot_takes(MirModule *m, MirFunc *f) {
  bool changed = false;
  MsArena arena = ms_arena_new();
  const uint32_t *uses = mir_use_counts(&arena, f);
  const MirPreds preds = mir_preds(&arena, f);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    while (lift_slot_take(m, f, &preds, b, uses, &arena)) {
      changed = true;
      uses = mir_use_counts(&arena, f);
    }
  }
  ms_arena_free(&arena);
  return changed;
}

static uint32_t find_fuse_sites(MsArena *arena, const MirModule *m, const MirFunc *f, FuseSite **out) {
  const MirBits owned = mir_owned_values(arena, m, f, false);
  uint32_t *next_block = MS_ARENA_NEW_ARRAY_UNINIT(arena, uint32_t, f->values.len + 1);
  uint32_t *next_index = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->values.len + 1);
  if (f->values.len > 0) {
    __builtin_memset(next_block, 0xFF, f->values.len * sizeof *next_block);
  }
  uint32_t count = 0;
  FuseSite *sites = MS_ARENA_NEW_ARRAY(arena, FuseSite, mir_inst_count(f) + 1);
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = (uint32_t)blk->insts.len; i-- > 0;) {
      const MirInst *inst = &blk->insts.ptr[i];
      bool join = false, bytes = false;
      if (twin_position(m, f, inst, &join, &bytes)) {
        const MirValue a = inst->args[0];
        const uint32_t j = next_index[a];
        if (mir_bits_test(&owned, a) && count_uses(inst, a) == 1 && next_block[a] == b && blk->insts.ptr[j].op == MOP_Drop) {
          sites[count++] = (FuseSite){b, i, j, join, bytes};
        }
      }
      for (uint32_t k = 0; k < inst->nargs; k++) {
        next_block[inst->args[k]] = b;
        next_index[inst->args[k]] = i;
      }
    }
  }
  *out = sites;
  return count;
}

static uint32_t fuse_extern(MirModule *m, const MirFunc *f, const MirInst *inst, const FuseSite *s) {
  MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, inst->nargs);
  for (uint32_t k = 0; k < inst->nargs; k++) {
    params[k] = (MirParam){mir_value_ty(f, inst->args[k]), k == 0 ? MM_MOVE : MM_BORROW};
  }
  MirExtern def = {0};
  const char *name = s->bytes ? "msrt_bytes_concat_grow" : s->join ? "msrt_string_join_grow" : "msrt_string_append";
  def.name = mir_name(m, ms_span_of_text(name));
  def.params = params;
  def.nparams = inst->nargs;
  def.ret = s->bytes ? MIR_BYTES : MIR_STR;
  def.fresh = true;
  def.leaf = true;
  def.role = s->bytes ? MR_BYTES_CONCAT_GROW : s->join ? MR_STRING_JOIN_GROW : MR_STRING_APPEND;
  return mir_extern_intern(m, &def);
}

static bool has_twin_call(const MirModule *m, const MirFunc *f) {
  bool join = false, bytes = false;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirBlockData *blk = &f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      if (twin_position(m, f, &blk->insts.ptr[i], &join, &bytes)) {
        return true;
      }
    }
  }
  return false;
}

bool opt_strfuse(MirModule *m) {
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    if (!has_twin_call(m, f)) {
      continue;
    }
    changed |= lift_slot_takes(m, f);
    MsArena arena = ms_arena_new();
    FuseSite *sites = NULL;
    const uint32_t count = find_fuse_sites(&arena, m, f, &sites);
    bool **dead = count > 0 ? opt_dead_flags(&arena, f) : NULL;
    for (uint32_t s = 0; s < count; s++) {
      MirInst *call = &f->blocks.ptr[sites[s].block].insts.ptr[sites[s].call];
      call->imm.a = fuse_extern(m, f, call, &sites[s]);
      dead[sites[s].block][sites[s].drop] = true;
    }
    if (count > 0) {
      opt_sweep_dead(f, dead, &arena);
      changed = true;
    }
    ms_arena_free(&arena);
  }
  return changed;
}

/* ---- opt_appendfast ---- */

enum { AF_MAX_PIECE = 16 };

static void af_copy_ends(MirBuilder *b, MirValue src, MirValue dst, MirValue n, int64_t width, MirBlock done) {
  const MirValue back = ob_int(b, MOP_ISub, n, width);
  const MirValue src_hi = ob_past(b, src, back), dst_hi = ob_past(b, dst, back);
  const MirValue lo = ob_loadu(b, src, width), hi = ob_loadu(b, src_hi, width);
  ob_storeu(b, dst, lo, width);
  ob_storeu(b, dst_hi, hi, width);
  mir_b_jmp(b, done);
}

static void af_copy_small(MirBuilder *b, MirValue src, MirValue dst, MirValue n, MirBlock done) {
  const MirValue half = ob_int(b, MOP_Ushr, n, 1), last = ob_int(b, MOP_ISub, n, 1);
  const MirValue src_mid = ob_past(b, src, half), src_last = ob_past(b, src, last);
  const MirValue dst_mid = ob_past(b, dst, half), dst_last = ob_past(b, dst, last);
  const MirValue x0 = ob_loadu(b, src, 1), x1 = ob_loadu(b, src_mid, 1), x2 = ob_loadu(b, src_last, 1);
  ob_storeu(b, dst, x0, 1);
  ob_storeu(b, dst_mid, x1, 1);
  ob_storeu(b, dst_last, x2, 1);
  mir_b_jmp(b, done);
}

static void opt_copy_short(MirBuilder *b, MirValue src, MirValue dst, MirValue n) {
  const MirBlock big = mir_b_new_block(b), rest = mir_b_new_block(b), mid = mir_b_new_block(b);
  const MirBlock small = mir_b_new_block(b), done = mir_b_new_block(b);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, n, 8), big, rest);
  af_copy_ends(b, src, dst, n, 8, done);
  mir_b_switch_to(b, rest);
  mir_b_cond_enter(b, ob_icmp_k(b, MCC_GE, n, 4), mid, small);
  af_copy_ends(b, src, dst, n, 4, done);
  mir_b_switch_to(b, small);
  af_copy_small(b, src, dst, n, done);
  mir_b_enter(b, done);
}

typedef struct AfWords {
  MirValue slot_a, slot_b, aw0, aw1, bw0, bw1, zero, one;
} AfWords;

static void af_spill(MirBuilder *b, MirValue a, MirValue piece, AfWords *w) {
  w->slot_a = mir_b_slot_with(b, MIR_STR, a, true);
  w->slot_b = mir_b_slot_with(b, MIR_STR, piece, false);
  w->aw0 = ob_load(b, w->slot_a, 0, MIR_INT);
  w->aw1 = ob_load(b, w->slot_a, 8, MIR_INT);
  w->bw0 = ob_load(b, w->slot_b, 0, MIR_INT);
  w->bw1 = ob_load(b, w->slot_b, 8, MIR_INT);
  w->zero = mir_b_iconst(b, 0);
  w->one = mir_b_iconst(b, 1);
}

static MirValue af_or(MirBuilder *b, MirValue x, MirValue y) { return mir_b_binop(b, MOP_Or, x, y); }

static MirValue af_ascii(MirBuilder *b, const AfWords *w, MirValue inline_piece) {
  const MirValue a_flag = ob_int(b, MOP_And, w->aw1, OPT_STR_ASCII);
  const MirValue b_flag = ob_int(b, MOP_And, w->bw1, OPT_STR_ASCII);
  const MirValue a_plain = mir_b_icmp(b, MCC_EQ, a_flag, w->zero);
  const MirValue b_flagged = mir_b_icmp(b, MCC_NE, b_flag, w->zero);
  const MirValue high0 = ob_int(b, MOP_And, w->bw0, (int64_t)UINT64_C(0x8080808080808080));
  const MirValue high1 = ob_int(b, MOP_And, w->bw1, INT64_C(0x0080808080808080));
  const MirValue bits_ascii = mir_b_icmp(b, MCC_EQ, af_or(b, high0, high1), w->zero);
  return af_or(b, a_plain, mir_b_select(b, inline_piece, bits_ascii, b_flagged));
}

static MirValue af_condition(MirBuilder *b, const AfWords *w, MirValue *la, MirValue *lb, MirValue *inline_piece) {
  const MirValue atag = ob_int(b, MOP_Ushr, w->aw1, OPT_STR_TAG_SHIFT);
  const MirValue owned = mir_b_icmp(b, MCC_EQ, atag, w->zero);
  *la = ob_int(b, MOP_And, w->aw1, OPT_STR_LEN_MASK);
  const MirValue has_text = mir_b_icmp(b, MCC_GT, *la, w->zero);
  const MirValue btag = ob_int(b, MOP_Ushr, w->bw1, OPT_STR_TAG_SHIFT);
  *inline_piece = mir_b_icmp(b, MCC_EQ, btag, w->one);
  MirValue inline_len = ob_int(b, MOP_Ushr, w->bw1, OPT_STR_INLINE_LEN_SHIFT);
  inline_len = ob_int(b, MOP_And, inline_len, OPT_STR_INLINE_MAX);
  const MirValue flat_len = ob_int(b, MOP_And, w->bw1, OPT_STR_LEN_MASK);
  *lb = mir_b_select(b, *inline_piece, inline_len, flat_len);
  const MirValue some = mir_b_icmp(b, MCC_GT, *lb, w->zero);
  const MirValue short_piece = ob_icmp_k(b, MCC_LE, *lb, AF_MAX_PIECE);
  MirValue spare = ob_int(b, MOP_Ushr, w->aw1, OPT_STR_SPARE_SHIFT);
  spare = ob_int(b, MOP_And, spare, OPT_STR_SPARE_FIELD);
  const MirValue room = mir_b_icmp(b, MCC_GE, spare, *lb);
  const MirValue end = mir_b_binop(b, MOP_IAdd, w->aw0, *la);
  const MirValue below = mir_b_icmp(b, MCC_LT, w->bw0, w->aw0);
  const MirValue above = mir_b_icmp(b, MCC_GT, w->bw0, end);
  const MirValue apart = af_or(b, *inline_piece, af_or(b, below, above));
  const MirValue ascii = af_ascii(b, w, *inline_piece);
  MirValue ok = owned;
  const MirValue rest[6] = {has_text, some, short_piece, room, apart, ascii};
  for (uint32_t i = 0; i < 6; i++) {
    ok = ob_and(b, ok, rest[i]);
  }
  return ok;
}

static uint32_t af_build(MirModule *m, uint32_t slow) {
  const MirParam params[2] = {{MIR_STR, MM_MOVE}, {MIR_STR, MM_BORROW}};
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("string_append_fast")), params, 2, MIR_STR);
  MirValue ps[2];
  mir_b_params(&b, ps, 2);
  const MirBlock fast = mir_b_new_block(&b), slow_block = mir_b_new_block(&b);
  AfWords w = {0};
  af_spill(&b, ps[0], ps[1], &w);
  MirValue la = MIR_NONE, lb = MIR_NONE, inline_piece = MIR_NONE;
  const MirValue ok = af_condition(&b, &w, &la, &lb, &inline_piece);
  mir_b_cond_enter(&b, ok, fast, slow_block);
  const MirValue text = ob_load(&b, w.slot_a, 0, MIR_PTR);
  const MirValue flat_from = ob_load(&b, w.slot_b, 0, MIR_PTR);
  const MirValue from = mir_b_select(&b, inline_piece, w.slot_b, flat_from);
  opt_copy_short(&b, from, ob_past(&b, text, la), lb);
  const MirValue grown = mir_b_binop(&b, MOP_IAdd, w.aw1, lb);
  const MirValue tagged = mir_b_binop(&b, MOP_ISub, grown, ob_int(&b, MOP_Shl, lb, OPT_STR_SPARE_SHIFT));
  mir_b_store(&b, ob_add(&b, w.slot_a, 8), tagged);
  mir_b_ret(&b, mir_b_take(&b, w.slot_a, MIR_STR));
  mir_b_switch_to(&b, slow_block);
  const MirValue taken[2] = {mir_b_take(&b, w.slot_a, MIR_STR), ps[1]};
  mir_b_ret(&b, mir_b_call_rt(&b, slow, taken, 2));
  return ob_finish(&b);
}

static uint32_t af_first_site(const MirModule *m) {
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    const MirFunc *f = &m->funcs.ptr[fi];
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        const MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
        if (inst->op == MOP_CallRt && m->externs.ptr[inst->imm.a].role == MR_STRING_APPEND) {
          return inst->imm.a;
        }
      }
    }
  }
  return MIR_NONE;
}

bool opt_appendfast(MirModule *m) {
  const uint32_t slow = af_first_site(m);
  if (slow == MIR_NONE) {
    return false;
  }
  const uint32_t original = (uint32_t)m->funcs.len;
  const uint32_t helper = af_build(m, slow);
  if (helper == MIR_NONE) {
    return false;
  }
  for (uint32_t fi = 0; fi < original; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    for (uint32_t bi = 0; bi < f->blocks.len; bi++) {
      for (uint32_t ii = 0; ii < f->blocks.ptr[bi].insts.len; ii++) {
        MirInst *inst = &f->blocks.ptr[bi].insts.ptr[ii];
        if (inst->op == MOP_CallRt && m->externs.ptr[inst->imm.a].role == MR_STRING_APPEND) {
          inst->op = MOP_Call;
          inst->imm = (MirImm){.tag = MI_FUNC, .a = helper};
        }
      }
    }
  }
  return true;
}

/* ---- opt_bytetake ---- */

typedef struct TakeSite {
  MirBlock block;
  uint32_t call, ext, first_drop, ndrops;
} TakeSite;

typedef struct DropAt {
  MirBlock block;
  uint32_t index;
} DropAt;

static uint32_t take_twin(MirModule *m, uint32_t ext) {
  MirExtern def = m->externs.ptr[ext];
  def.name = mir_name_suffixed(m, def.name, ms_span_of_text("_take"));
  MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, def.nparams);
  __builtin_memcpy(params, def.params, sizeof(MirParam) * def.nparams);
  params[0].mode = MM_MOVE;
  def.params = params;
  def.role = MR_NONE;
  return mir_extern_intern(m, &def);
}

static void mark_reached(const MirFunc *f, MirBlock from, bool *reached, MirBlock *stack) {
  size_t top = 0;
  stack[top++] = from;
  while (top > 0) {
    const MirTerm *term = &f->blocks.ptr[stack[--top]].term;
    for (uint32_t k = 0; k < mir_term_ntargets(term); k++) {
      const MirBlock to = mir_term_target_const(term, k)->block;
      if (!reached[to]) {
        reached[to] = true;
        stack[top++] = to;
      }
    }
  }
}

static uint32_t find_take_sites(MsArena *arena, const MirModule *m, const MirFunc *f, TakeSite **out,
                                DropAt **drops_out) {
  bool has_candidate = false;
  for (uint32_t b = 0; b < f->blocks.len && !has_candidate; b++) {
    const MirInstList *insts = &f->blocks.ptr[b].insts;
    for (uint32_t i = 0; i < insts->len && !has_candidate; i++) {
      const MirInst *call = &insts->ptr[i];
      has_candidate = call->op == MOP_CallRt && call->imm.tag == MI_EXT && call->nargs != 0 &&
                      m->externs.ptr[call->imm.a].role == MR_TAKES_DYING;
    }
  }
  if (!has_candidate) {
    *out = NULL;
    *drops_out = NULL;
    return 0;
  }
  const MirBits owned = mir_owned_values(arena, m, f, true);
  MirBlock *order = NULL;
  const uint32_t reachable = mir_rpo(arena, f, &order);
  const MirPreds preds = mir_preds(arena, f);
  const MirBlock *idom = mir_dominators(arena, f, order, reachable, &preds);
  const MirDomTree tree = mir_dom_tree(arena, f, order, reachable, idom);
  const uint32_t insts_total = mir_inst_count(f);
  TakeSite *sites = MS_ARENA_NEW_ARRAY(arena, TakeSite, insts_total + 1);
  DropAt *drops = MS_ARENA_NEW_ARRAY(arena, DropAt, insts_total + 1);
  bool *reached = MS_ARENA_NEW_ARRAY(arena, bool, f->blocks.len + 1);
  MirBlock *stack = MS_ARENA_NEW_ARRAY(arena, MirBlock, f->blocks.len + 1);
  uint32_t count = 0, ndrops = 0;
  for (uint32_t b = 0; b < f->blocks.len; b++) {
    const MirInstList *insts = &f->blocks.ptr[b].insts;
    for (uint32_t i = 0; i < insts->len; i++) {
      const MirInst *call = &insts->ptr[i];
      if (call->op != MOP_CallRt || call->imm.tag != MI_EXT || call->nargs == 0 ||
          m->externs.ptr[call->imm.a].role != MR_TAKES_DYING || !mir_bits_test(&owned, call->args[0]) ||
          tree.idom[b] == MIR_NONE) {
        continue;
      }
      const MirValue v = call->args[0];
      bool ok = true;
      for (uint32_t k = 1; k < call->nargs; k++) {
        ok = ok && call->args[k] != v;
      }
      __builtin_memset(reached, 0, f->blocks.len);
      mark_reached(f, b, reached, stack);
      const uint32_t first = ndrops;
      for (uint32_t pb = 0; pb < f->blocks.len && ok; pb++) {
        const MirInstList *list = &f->blocks.ptr[pb].insts;
        for (uint32_t pi = 0; pi < list->len && ok; pi++) {
          const MirInst *use = &list->ptr[pi];
          if (!opt_inst_uses(use, v) || (pb == b && pi == i)) {
            continue;
          }
          const bool later = reached[pb] || (pb == b && pi > i);
          if ((use->op == MOP_Drop && use->nargs == 1) ||
              (use->op == MOP_DropIf && use->nargs == 2 && use->args[1] == v)) {
            if (later) {
              ok = pb == b ? pi > i : mir_tree_dominates(&tree, b, pb);
              drops[ndrops++] = (DropAt){pb, pi};
            }
          } else {
            ok = !later && (use->res == MIR_NONE || mir_is_scalar(m, f->values.ptr[use->res]));
          }
        }
        ok = ok && !opt_term_uses(&f->blocks.ptr[pb].term, v);
      }
      if (!ok) {
        ndrops = first;
        continue;
      }
      sites[count++] = (TakeSite){b, i, call->imm.a, first, ndrops - first};
    }
  }
  *out = sites;
  *drops_out = drops;
  return count;
}

bool opt_bytetake(MirModule *m) {
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    MsArena arena = ms_arena_new();
    MirFunc *f = &m->funcs.ptr[fi];
    TakeSite *sites = NULL;
    DropAt *drops = NULL;
    const uint32_t count = find_take_sites(&arena, m, f, &sites, &drops);
    if (count > 0) {
      bool **dead = opt_dead_flags(&arena, f);
      for (uint32_t s = 0; s < count; s++) {
        f->blocks.ptr[sites[s].block].insts.ptr[sites[s].call].imm.a = take_twin(m, sites[s].ext);
        for (uint32_t d = sites[s].first_drop; d < sites[s].first_drop + sites[s].ndrops; d++) {
          dead[drops[d].block][drops[d].index] = true;
        }
      }
      opt_sweep_dead(f, dead, &arena);
      changed = true;
    }
    ms_arena_free(&arena);
  }
  return changed;
}
