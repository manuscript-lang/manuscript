/* opt_strfuse.c: string/bytes grow-in-place (`opt_strfuse`), Bytes fast paths (`opt_bytesfast`),
 * capacity-reserved builder append (`opt_pushreserve`), and derived-result storage reuse (`opt_bytetake`). */
#include "compiler/opt/opt_internal.h"

/* ---- opt_strfuse ---- */

typedef struct FuseSite {
  MirBlock block;
  uint32_t call, drop;
  bool join, bytes;
} FuseSite;

static bool twin_position(const MirModule *m, const MirFunc *f, const MirInst *inst, bool *join, bool *bytes) {
  const MirRole role = opt_ext_role(m, inst);
  if (role == MR_NONE || inst->nargs == 0) {
    return false;
  }
  const MirTy first = mir_value_ty(f, inst->args[0]);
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

static bool blocks_disturb(const MirBlockData *blk, uint32_t from, uint32_t to, MirValue s) {
  for (uint32_t i = from; i < to && i < blk->insts.len; i++) {
    if (blk->insts.ptr[i].op != MOP_Load && opt_inst_uses(&blk->insts.ptr[i], s)) {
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
  case MOP_Put: case MOP_Store: case MOP_Take: case MOP_ListPush: case MOP_PtrStoreU:
    return true;
  case MOP_Call:
    if (!mir_call_ext(inst) || !m->externs.ptr[inst->imm.a].leaf) {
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
      for (uint32_t x = li + 1; x < j && clear; x++) {
        clear = !opt_inst_uses(&blk->insts.ptr[x], a) && !opt_inst_uses(&blk->insts.ptr[x], slot) &&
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

static uint32_t find_fuse_sites(MsArena *arena, const MirModule *m, const MirFunc *f, FuseSite **out) {
  const MirBits owned = mir_owned_values(arena, m, f, false);
  uint32_t *next_block = opt_new_u32_none(arena, f->values.len + 1);
  uint32_t *next_index = MS_ARENA_NEW_ARRAY(arena, uint32_t, f->values.len + 1);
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
  const char *name = s->bytes ? "msrt_bytes_concat_grow" : s->join ? "msrt_string_join_grow" : "msrt_string_append";
  MirExtern def = {
    .name = mir_name(m, ms_span_of_text(name)),
    .params = params,
    .nparams = inst->nargs,
    .ret = s->bytes ? MIR_BYTES : MIR_STR,
    .fresh = true,
    .leaf = true,
    .role = s->bytes ? MR_BYTES_CONCAT_GROW : s->join ? MR_STRING_JOIN_GROW : MR_STRING_APPEND,
  };
  return mir_extern_intern(m, &def);
}

bool opt_strfuse(MirModule *m) {
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi];
    bool has_twin = false, join = false, bytes = false;
    for (uint32_t b = 0; b < f->blocks.len && !has_twin; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len && !has_twin; i++) {
        has_twin = twin_position(m, f, &f->blocks.ptr[b].insts.ptr[i], &join, &bytes);
      }
    }
    if (!has_twin) {
      continue;
    }
    MsArena arena = ms_arena_new();
    const MirPreds preds = mir_preds(&arena, f);
    const uint32_t *uses = mir_use_counts(&arena, f);
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      while (lift_slot_take(m, f, &preds, b, uses, &arena)) {
        changed = true;
        uses = mir_use_counts(&arena, f);
      }
    }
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

/* ---- opt_bytesfast ---- */

/* `msrt_bytes_read_word(bytes, at, width, little)` is fallible, so it lowers with the value slot and the failure
 * text slot every `T!` native takes (lower_extern.c). */
enum { BF_LEN = 8, BF_WINDOW = 16, BF_ERANGE = 2, BF_READ_PARAMS = 6 };

/* An index or count parameter of a runtime extern is one machine word, declared `Int` or `UInt`; the helpers compute on
 * it as an `Int`, so a `UInt` is read through a no-op conversion and passed on to the slow call as it came. */
static bool bf_is_word(MirTy ty) { return ty == MIR_INT || ty == MIR_UINT64; }

static MirValue bf_word(MirBuilder *b, MirTy ty, MirValue v) {
  return ty == MIR_UINT64 ? mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_INT) : v;
}

static uint32_t bf_build_read_word(MirModule *m, uint32_t slow_ext, const MirExtern *e) {
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("bytes_read_word")), e->params, BF_READ_PARAMS, e->ret);
  MirValue ps[BF_READ_PARAMS];
  mir_b_params(&b, ps, BF_READ_PARAMS);
  const MirValue bytes = ps[0], at = bf_word(&b, e->params[1].ty, ps[1]), width = bf_word(&b, e->params[2].ty, ps[2]);
  const MirValue little = ps[3], out = ps[4];
  const MirBlock check = mir_b_new_block(&b), fast = mir_b_new_block(&b), slow = mir_b_new_block(&b);
  const MirBlock fail = mir_b_new_block(&b), store = mir_b_new_block(&b);
  const MirValue loaded = mir_b_add_block_param(&b, store, MIR_INT, MM_BORROW);
  const MirValue vec = ob_mem_slot(&b, bytes, e->params[0].ty), len = ob_load(&b, vec, BF_LEN, MIR_INT);
  const MirValue zero = mir_b_iconst(&b, 0), rest = mir_b_binop(&b, MOP_ISub, len, at);
  const MirValue ok[3] = {mir_b_icmp(&b, MCC_GE, at, zero), mir_b_icmp(&b, MCC_LE, at, len),
                          mir_b_icmp(&b, MCC_GE, rest, width)};
  mir_b_cond_enter(&b, ob_all(&b, ok, 3), check, fail);
  mir_b_cond_enter(&b, ob_or(&b, little, ob_icmp_k(&b, MCC_EQ, width, 1)), fast, slow);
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
  mir_b_ret(&b, mir_b_call_rt(&b, slow_ext, ps, BF_READ_PARAMS));
  mir_b_switch_to(&b, fail);
  mir_b_ret(&b, ob_flag(&b, e->ret, BF_ERANGE));
  return ob_finish(&b);
}

static void bf_probe(MirBuilder *b, MirValue p, MirValue repeated, MirValue from, int64_t off, MirBlock hit,
                     MirBlock miss, const MirValue *miss_args, uint32_t nmiss) {
  const int64_t low7 = 0x7f7f7f7f7f7f7f7fLL, high = (int64_t)0x8080808080808080ULL;
  const MirValue x = mir_b_binop(b, MOP_Xor, ob_loadu(b, ob_add(b, p, off), 8), repeated);
  MirValue y = ob_int(b, MOP_IAdd, ob_int(b, MOP_And, x, low7), low7);
  y = ob_int(b, MOP_And, ob_or(b, y, x), high);
  const MirValue t = ob_int(b, MOP_Xor, y, high);
  const MirValue tz = mir_b_emit1(b, MOP_BitCount, t, mir_imm_kind(MBC_CTZ), MIR_INT);
  const MirValue found_at = mir_b_binop(b, MOP_IAdd, from, ob_int(b, MOP_IAdd, ob_shift(b, MSH_USHR, tz, 3), off));
  mir_b_br_if(b, ob_icmp_k(b, MCC_EQ, t, 0), miss, miss_args, nmiss, hit, &found_at, 1);
}

static uint32_t bf_build_index_of_byte(MirModule *m, uint32_t slow_ext, const MirExtern *e) {
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("bytes_index_of_byte")), e->params, 4, e->ret);
  MirValue ps[4];
  mir_b_params(&b, ps, 4);
  const MirValue bytes = ps[0], start = bf_word(&b, e->params[2].ty, ps[2]), out = ps[3];
  const MirBlock window = mir_b_new_block(&b), second = mir_b_new_block(&b), slow = mir_b_new_block(&b);
  const MirBlock found = mir_b_new_block(&b);
  const MirValue at = mir_b_add_block_param(&b, found, MIR_INT, MM_BORROW);
  const MirValue resume = mir_b_add_block_param(&b, slow, MIR_INT, MM_BORROW);
  const MirValue value = e->params[1].ty != MIR_INT ? mir_b_emit1(&b, MOP_Conv, ps[1], mir_imm_none(), MIR_INT) : ps[1];
  const MirValue vec = ob_mem_slot(&b, bytes, e->params[0].ty), len = ob_load(&b, vec, BF_LEN, MIR_INT);
  /* A `UInt` start of 2^63 or more reads as negative here: it is past the end, so the slow path decides. */
  const MirValue zero = mir_b_iconst(&b, 0), from = mir_b_select(&b, mir_b_icmp(&b, MCC_LT, start, zero), zero, start);
  const MirValue conds[4] = {ob_icmp_k(&b, MCC_GE, mir_b_binop(&b, MOP_ISub, len, from), BF_WINDOW),
                             mir_b_icmp(&b, MCC_GE, value, zero), ob_icmp_k(&b, MCC_LE, value, 255),
                             e->params[2].ty == MIR_UINT64 ? mir_b_icmp(&b, MCC_GE, start, zero)
                                                           : mir_b_bconst(&b, true)};
  mir_b_br_if(&b, ob_all(&b, conds, 4), window, NULL, 0, slow, &start, 1);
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
  const MirValue args[4] = {bytes, ps[1], e->params[2].ty == MIR_UINT64 ? mir_b_emit1(&b, MOP_Conv, resume, mir_imm_none(), MIR_UINT64) : resume, out};
  mir_b_ret(&b, mir_b_call_rt(&b, slow_ext, args, 4));
  return ob_finish(&b);
}

static uint32_t bf_build_append(MirModule *m, uint32_t slow_ext, const MirExtern *e, bool reserved) {
  MirBuilder b;
  mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text(reserved ? "bytes_append_reserved" : "bytes_append")),
                       e->params, 2, e->ret);
  MirValue ps[2];
  mir_b_params(&b, ps, 2);
  const bool typed = e->params[1].ty == MIR_UINT8;
  const MirValue byte = e->params[1].ty == MIR_INT ? ps[1] : mir_b_emit1(&b, MOP_Conv, ps[1], mir_imm_none(), MIR_INT);
  MirValue len = reserved ? MIR_NONE : ob_load_header(&b, ps[0], 8, MIR_INT);
  MirBlock slow = MIR_NONE;
  if (!reserved || !typed) {
    MirValue ok = typed ? MIR_NONE : ob_icmp_k(&b, MCC_ULE, byte, 255);
    if (!reserved) {
      const MirValue has_room = mir_b_icmp(&b, MCC_ULT, len, ob_load_header(&b, ps[0], 16, MIR_INT));
      ok = typed ? has_room : ob_and(&b, ok, has_room);
    }
    slow = mir_b_new_block(&b);
    mir_b_cond_enter(&b, ok, mir_b_new_block(&b), slow);
  }
  const MirValue data = ob_load_header(&b, ps[0], 0, MIR_PTR);
  if (reserved) {
    len = ob_load_header(&b, ps[0], 8, MIR_INT);
  }
  ob_storeu(&b, ob_past(&b, data, len), byte, 1);
  ob_store_header(&b, ob_add(&b, ps[0], 8), ob_int(&b, MOP_IAdd, len, 1));
  mir_b_ret(&b, MIR_NONE);
  if (slow != MIR_NONE) {
    mir_b_switch_to(&b, slow);
    (void)mir_b_call_rt(&b, slow_ext, ps, 2);
    mir_b_ret(&b, MIR_NONE);
  }
  return ob_finish(&b);
}

static bool bf_shape(const MirExtern *e) {
  const bool p0_bytes = e->nparams > 0 && (e->params[0].ty == MIR_BYTES || e->params[0].ty == MIR_PTR);
  const bool p1_int = e->nparams > 1 && (e->params[1].ty == MIR_INT || e->params[1].ty == MIR_UINT8);
  if (e->role == MR_BYTES_READ_WORD) {
    return e->nparams == BF_READ_PARAMS && (e->ret == MIR_INT || e->ret == MIR_UINT8) && p0_bytes &&
           bf_is_word(e->params[1].ty) && bf_is_word(e->params[2].ty) && e->params[3].ty == MIR_BOOL &&
           e->params[4].ty == MIR_PTR && e->params[5].ty == MIR_PTR;
  }
  if (e->role == MR_BYTES_INDEX_OF_BYTE) {
    return e->nparams == 4 && (e->ret == MIR_BOOL || e->ret == MIR_UINT8) && p0_bytes && p1_int &&
           bf_is_word(e->params[2].ty) && e->params[3].ty == MIR_PTR;
  }
  return e->role == MR_BYTES_APPEND && e->nparams == 2 && e->ret == MIR_VOID && e->params[0].ty == MIR_PTR && p1_int;
}

bool opt_bytesfast(MirModule *m) {
  const uint32_t original = (uint32_t)m->funcs.len;
  OptCache helpers = {0};
  bool changed = false;
  for (uint32_t fi = 0; fi < original; fi++) {
    for (uint32_t bi = 0; bi < m->funcs.ptr[fi].blocks.len; bi++) {
      for (uint32_t ii = 0; ii < m->funcs.ptr[fi].blocks.ptr[bi].insts.len; ii++) {
        MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
        if (!mir_call_ext(inst) || !bf_shape(&m->externs.ptr[inst->imm.a])) {
          continue;
        }
        const MirExtern *e = &m->externs.ptr[inst->imm.a];
        const uint8_t role = e->role;
        const uint64_t key[4] = {role, e->params[0].ty, e->params[1].ty, e->nparams > 2 ? e->params[2].ty : MIR_VOID};
        uint32_t helper = opt_cache_get(&helpers, key, 4);
        if (helper == MIR_NONE) {
          helper = role == MR_BYTES_READ_WORD  ? bf_build_read_word(m, inst->imm.a, e)
                   : role == MR_BYTES_APPEND ? bf_build_append(m, inst->imm.a, e, false)
                                             : bf_build_index_of_byte(m, inst->imm.a, e);
          if (helper == MIR_NONE) {
            continue;
          }
          opt_cache_put(&m->arena, &helpers, key, 4, helper);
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

typedef struct PrRoom {
  MirValue key, count;
  MirBlock origin;
} PrRoom;

typedef struct PrRooms {
  PrRoom *v;
  uint32_t n, cap;
} PrRooms;

static bool pr_defined_in(const PrCtx *c, MirValue v, const bool *set) {
  return v < c->f->values.len && c->def_block[v] != MIR_NONE && set[c->def_block[v]];
}

static bool pr_is_const(const PrCtx *c, MirValue v, int64_t n) {
  return v < c->f->values.len && opt_is_ic_eq(c->def, v, n);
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
  const MirTerm *ht = &f->blocks.ptr[header].term;
  const MirInst *cmp = ht->kind == MT_CONDBR && ht->value < f->values.len ? c->def[ht->value] : NULL;
  uint32_t ci = 0;
  if (cmp == NULL || cmp->op != MOP_ICmp || cmp->imm.tag != MI_CC || cmp->imm.a != (uint32_t)MCC_LT ||
      c->def_block[ht->value] != header || !pr_param_index(f, header, cmp->args[0], &ci)) {
    return false;
  }
  loop->header = header;
  loop->latch = latch;
  loop->body = opt_loop_body(c->arena, c->f, &c->preds, header, &latch, 1);
  loop->counter = cmp->args[0];
  loop->bound = cmp->args[1];
  loop->exit = ht->b.block;
  uint32_t into = 0;
  if (!loop->body[ht->a.block] || loop->body[loop->exit] || pr_defined_in(c, loop->bound, loop->body) ||
      pr_param_index(f, header, loop->bound, &into)) {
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
  const MirTerm *et = &f->blocks.ptr[loop->entry].term, *lt = &f->blocks.ptr[latch].term;
  if (et->kind != MT_BR || et->a.block != header || ci >= et->a.nargs || !pr_is_const(c, et->a.args[ci], 0) ||
      lt->kind != MT_BR || lt->a.block != header || ci >= lt->a.nargs || lt->a.args[ci] >= f->values.len) {
    return false;
  }
  const MirInst *step = c->def[lt->a.args[ci]];
  return step != NULL && (mir_key(step) == MOP_IAdd || mir_key(step) == MOP_IAddChk) && step->nargs == 2 &&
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
      const MirBlockData *tb = &c->f->blocks.ptr[to];
      const MirInst *d = t->kind == MT_CONDBR && i == 0 && t->value < c->f->values.len ? c->def[t->value] : NULL;
      const bool fault = tb->term.kind == MT_FAULT || tb->term.kind == MT_UNREACHABLE ||
                         (d != NULL && (d->op == MOP_FaultSite || opt_ext_role(c->m, d) == MR_UNWINDING));
      if ((!loop->body[to] && !(b == loop->header && to == loop->exit) && !fault) ||
          (loop->body[to] && to != loop->header && mir_dominates(c->idom, to, b)) ||
          (to == loop->header && b != loop->latch)) {
        return false;
      }
    }
  }
  return true;
}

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
  MirBlock *chain = NULL;
  uint32_t depth = 0, cap = 0;
  for (MirBlock b = loop->entry;; b = c->idom[b]) {
    OPT_PUSH(c->arena, chain, depth, cap, MirBlock, b);
    if (c->idom[b] == b) {
      break;
    }
  }
  PrRooms rooms = {0};
  for (uint32_t ci = depth; ci-- > 0;) {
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
      } else if (opt_ext_role(c->m, inst) == MR_BYTES_RESERVE && inst->nargs == 2) {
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

static bool pr_function(MirModule *m, uint32_t fi, OptCache *helpers) {
  MirFunc *f = &m->funcs.ptr[fi];
  if (f->blocks.len < 3) {
    return false;
  }
  MsArena arena = ms_arena_new();
  const OptDom dom = opt_dom_build(&arena, f);
  PrCtx c = {.m = m, .f = f, .arena = &arena, .preds = dom.preds, .idom = dom.idom, .nb = (uint32_t)f->blocks.len};
  opt_defs(&arena, f, &c.def, &c.def_block);
  for (uint32_t oi = 0; oi < dom.reachable; oi++) {
    const MirBlock u = dom.order[oi];
    const MirTerm *t = &f->blocks.ptr[u].term;
    for (uint32_t i = 0; i < mir_term_ntargets(t); i++) {
      const MirBlock v = mir_term_target_const(t, i)->block;
      if (mir_dominates(c.idom, v, u)) {
        bool *body = opt_loop_body(&arena, f, &c.preds, v, &u, 1);
        OPT_PUSH(&arena, c.bodies, c.nbodies, c.cbodies, bool *, body);
      }
    }
  }
  bool changed = false;
  for (uint32_t oi = 0; oi < dom.reachable; oi++) {
    const MirBlock latch = dom.order[oi];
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
        if (opt_ext_role(m, inst) == MR_BYTES_APPEND) {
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
    const MirInst *slot_def = slot < f->values.len ? c.def[slot] : NULL;
    if (slot_def == NULL || slot_def->op != MOP_Slot || pr_defined_in(&c, slot, loop.body) ||
        !pr_loop_uses_only(&c, &loop, slot, append)) {
      continue;
    }
    MirBlock origin = MIR_NONE;
    const MirValue room = pr_room_before(&c, &loop, slot, &origin);
    if (room == MIR_NONE && mir_dominates(c.idom, append_block, latch)) {
      const MirTy params[2] = {MIR_PTR, MIR_UINT64};
      const uint32_t ext =
          mir_extern_get(m, ms_span_of_text("msrt_bytesbuilder_reserve"), params, 2, MIR_VOID, false, MR_BYTES_RESERVE);
      MirBlockData *entry = &f->blocks.ptr[loop.entry];
      const MirLoc at = entry->insts.len > 0 ? entry->insts.ptr[entry->insts.len - 1].loc : (MirLoc){0};
      const MirInst widen = opt_inst_make(m, MOP_Conv, &loop.bound, 1, mir_imm_none(), mir_new_value(f, MIR_UINT64), at);
      mir_block_insert(entry, (uint32_t)entry->insts.len, &widen);
      const MirValue args[2] = {slot, widen.res};
      const MirInst call = opt_inst_make(m, MOP_Call, args, 2, mir_imm_ext(ext), mir_new_value(f, MIR_VOID), at);
      mir_block_insert(entry, (uint32_t)entry->insts.len, &call);
      changed = true;
      break;
    }
    if (room != loop.bound || origin == MIR_NONE) {
      continue;
    }
    bool again = false;
    for (uint32_t k = 0; k < c.nbodies && !again; k++) {
      again = c.bodies[k][loop.entry] && !c.bodies[k][origin];
    }
    const bool *between = origin == loop.entry ? NULL : opt_blocks_between(&arena, f, &c.preds, origin, loop.entry);
    if (again || (between != NULL && pr_uses_off_path(&c, &loop, between, slot))) {
      continue;
    }
    const uint64_t key[2] = {append->imm.a, e->params[1].ty};
    uint32_t helper = opt_cache_get(helpers, key, 2);
    if (helper == MIR_NONE) {
      helper = bf_build_append(m, append->imm.a, e, true);
      if (helper == MIR_NONE) {
        continue;
      }
      opt_cache_put(&m->arena, helpers, key, 2, helper);
      f = &m->funcs.ptr[fi];
    }
    for (MirBlock b = 0; b < c.nb && !changed; b++) {
      for (uint32_t i = 0; loop.body[b] && i < f->blocks.ptr[b].insts.len; i++) {
        MirInst *inst = &f->blocks.ptr[b].insts.ptr[i];
        if (opt_ext_role(m, inst) == MR_BYTES_APPEND) {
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
  OptCache helpers = {0};
  bool changed = false;
  for (uint32_t fi = 0; fi < original; fi++) {
    while (pr_function(m, fi, &helpers)) {
      changed = true;
    }
  }
  return changed;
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
      has_candidate = insts->ptr[i].nargs != 0 && opt_ext_role(m, &insts->ptr[i]) == MR_TAKES_DYING;
    }
  }
  if (!has_candidate) {
    *out = NULL;
    *drops_out = NULL;
    return 0;
  }
  const MirBits owned = mir_owned_values(arena, m, f, true);
  const OptDom dom = opt_dom_build(arena, f);
  const MirDomTree tree = mir_dom_tree(arena, f, dom.order, dom.reachable, dom.idom);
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
      if (call->nargs == 0 || opt_ext_role(m, call) != MR_TAKES_DYING ||
          !mir_bits_test(&owned, call->args[0]) || tree.idom[b] == MIR_NONE) {
        continue;
      }
      const MirValue v = call->args[0];
      bool ok = true;
      for (uint32_t k = 1; k < call->nargs && ok; k++) {
        ok = call->args[k] != v;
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
        MirExtern def = m->externs.ptr[sites[s].ext];
        def.name = mir_name_suffixed(m, def.name, ms_span_of_text("_take"));
        MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, def.nparams);
        __builtin_memcpy(params, def.params, sizeof(MirParam) * def.nparams);
        params[0].mode = MM_MOVE;
        def.params = params;
        def.role = MR_NONE;
        f->blocks.ptr[sites[s].block].insts.ptr[sites[s].call].imm.a = mir_extern_intern(m, &def);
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
