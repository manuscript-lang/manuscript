/* compiler/opt/opt_strfuse.c: string/bytes grow-in-place (`opt_strfuse`), Bytes fast paths (`opt_bytesfast`), capacity-reserved builder append (`opt_pushreserve`), and derived-result storage reuse (`opt_bytetake`). */
#include "compiler/opt/opt_internal.h"

/* ---- opt_strfuse ---- */

typedef struct FuseSite { MirBlock block; uint32_t call, drop; bool join, bytes; } FuseSite;

static bool twin_position(const MirModule *m, const MirFunc *f, const MirInst *inst, bool *join, bool *bytes) {
  const MirRole role = opt_ext_role(m, inst);
  if (role == MR_NONE || inst->nargs == 0) return false;
  const MirTy first = mir_value_ty(f, inst->args[0]);
  *bytes = first == MIR_BYTES && role == MR_BYTES_CONCAT;
  if (*bytes) return true;
  *join = first == MIR_STR && role == MR_STRING_JOIN;
  return first == MIR_STR && (role == MR_STRING_CONCAT || *join);
}

static bool blocks_disturb(const MirBlockData *blk, uint32_t from, uint32_t to, MirValue s) {
  for (uint32_t i = from; i < to && i < blk->insts.len; i++) if (blk->insts.ptr[i].op != MOP_Load && opt_inst_uses(&blk->insts.ptr[i], s)) return true;
  return false;
}

static bool may_write_field(const MirModule *m, const MirFunc *f, const MirInst *inst) {
  if (inst->op == MOP_Put || inst->op == MOP_Store || inst->op == MOP_Take || inst->op == MOP_ListPush || inst->op == MOP_PtrStoreU) return true;
  if (inst->op != MOP_Call) return false;
  if (!mir_call_ext(inst) || !m->externs.ptr[inst->imm.a].leaf) return true;
  for (uint32_t i = 0; i < inst->nargs; i++) if (mir_value_ty(f, inst->args[i]) == MIR_PTR) return true;
  return false;
}

static bool lift_slot_take(MirModule *m, MirFunc *f, const MirPreds *preds, MirBlock b, const uint32_t *uses, MsArena *arena) {
  MirBlockData *blk = &f->blocks.ptr[b];
  const MirInst **def_inst = NULL; MirBlock *def_blk = NULL;
  for (uint32_t j = 0; j < blk->insts.len; j++) {
    bool join = false, bytes = false;
    if (!twin_position(m, f, &blk->insts.ptr[j], &join, &bytes) || bytes) continue;
    const MirValue a = blk->insts.ptr[j].args[0];
    if (uses[a] != 1) continue;
    if (def_inst == NULL) opt_defs(arena, f, &def_inst, &def_blk);
    const MirInst *def = def_inst[a]; const uint32_t lb = def != NULL && def->op == MOP_Load && def->nargs == 1 && mir_value_ty(f, a) == MIR_STR ? def_blk[a] : MIR_NONE;
    if (lb == MIR_NONE) continue;
    const uint32_t li = (uint32_t)(def - f->blocks.ptr[lb].insts.ptr);
    if (lb == b && li >= j) continue;
    const MirValue slot = def->args[0];
    if (opt_inst_uses(&blk->insts.ptr[j], slot)) continue;
    uint32_t k = j + 1;
    while (k < blk->insts.len && blk->insts.ptr[k].op == MOP_Drop) k++;
    const bool slot_take = k + 1 < blk->insts.len && blk->insts.ptr[k].op == MOP_Take && blk->insts.ptr[k].nargs == 1 &&
                           blk->insts.ptr[k].args[0] == slot && blk->insts.ptr[k + 1].op == MOP_Drop && blk->insts.ptr[k + 1].args[0] == blk->insts.ptr[k].res;
    const bool field_take = !slot_take && lb == b && k + 3 < blk->insts.len && blk->insts.ptr[k].op == MOP_Load && blk->insts.ptr[k].nargs == 1 &&
                            blk->insts.ptr[k].args[0] == slot && mir_value_ty(f, blk->insts.ptr[k].res) == MIR_STR && uses[blk->insts.ptr[k].res] == 1 &&
                            blk->insts.ptr[k + 1].op == MOP_MoveOut && blk->insts.ptr[k + 1].nargs == 1 && blk->insts.ptr[k + 1].args[0] == blk->insts.ptr[k].res &&
                            uses[blk->insts.ptr[k + 1].res] == 1 && blk->insts.ptr[k + 2].op == MOP_Drop && blk->insts.ptr[k + 2].args[0] == blk->insts.ptr[k + 1].res &&
                            blk->insts.ptr[k + 3].op == MOP_Put && blk->insts.ptr[k + 3].nargs == 2 && blk->insts.ptr[k + 3].args[0] == slot && blk->insts.ptr[k + 3].args[1] == blk->insts.ptr[j].res;
    if (!slot_take && !field_take) continue;
    if (lb == b) {
      bool clear = true;
      for (uint32_t x = li + 1; x < j && clear; x++) clear = !opt_inst_uses(&blk->insts.ptr[x], a) && !opt_inst_uses(&blk->insts.ptr[x], slot) && (!field_take || !may_write_field(m, f, &blk->insts.ptr[x]));
      if (!clear) continue;
    } else {
      const bool *between = opt_blocks_between(arena, f, preds, lb, b);
      bool ok = !blocks_disturb(&f->blocks.ptr[lb], li + 1, (uint32_t)f->blocks.ptr[lb].insts.len, slot) && !blocks_disturb(blk, 0, j, slot);
      for (uint32_t x = 0; ok && x < f->blocks.len; x++) if (x != lb && x != b && between[x] && blocks_disturb(&f->blocks.ptr[x], 0, (uint32_t)f->blocks.ptr[x].insts.len, slot)) ok = false;
      for (uint32_t t = 0; ok && t < mir_term_ntargets(&blk->term); t++) { const uint32_t nxt = mir_term_target_const(&blk->term, t)->block; if (nxt != lb && between[nxt]) ok = false; }
      if (!ok) continue;
    }
    const MirInst first = blk->insts.ptr[k], second = field_take ? blk->insts.ptr[k + 1] : (MirInst){0};
    const MirValue owned = field_take ? second.res : first.res;
    MirInst *out = MS_ARENA_NEW_ARRAY(arena, MirInst, (size_t)blk->insts.len + 1); uint32_t n = 0;
    for (uint32_t x = 0; x < blk->insts.len; x++) {
      if (x == k || (field_take && x == k + 1) || (lb == b && x == li)) continue;
      if (x == j) { out[n++] = first; if (field_take) out[n++] = second; out[n] = blk->insts.ptr[x]; out[n++].args[0] = owned; }
      else out[n++] = blk->insts.ptr[x];
    }
    opt_block_set_insts(blk, out, n);
    if (lb != b) mir_block_remove(&f->blocks.ptr[lb], &li, 1);
    return true;
  }
  return false;
}

bool opt_strfuse(MirModule *m) {
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi]; bool has_twin = false, join = false, bytes = false;
    for (uint32_t b = 0; b < f->blocks.len && !has_twin; b++)
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len && !has_twin; i++) has_twin = twin_position(m, f, &f->blocks.ptr[b].insts.ptr[i], &join, &bytes);
    if (!has_twin) continue;
    MsArena arena = ms_arena_new();
    const MirPreds preds = mir_preds(&arena, f); const uint32_t *uses = mir_use_counts(&arena, f);
    for (uint32_t b = 0; b < f->blocks.len; b++) while (lift_slot_take(m, f, &preds, b, uses, &arena)) { changed = true; uses = mir_use_counts(&arena, f); }
    const MirBits owned = mir_owned_values(&arena, m, f, false);
    uint32_t *next_b = opt_new_u32_none(&arena, f->values.len + 1), *next_i = MS_ARENA_NEW_ARRAY(&arena, uint32_t, f->values.len + 1), count = 0;
    FuseSite *sites = MS_ARENA_NEW_ARRAY(&arena, FuseSite, opt_total_insts(f) + 1);
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      const MirBlockData *blk = &f->blocks.ptr[b];
      for (uint32_t i = (uint32_t)blk->insts.len; i-- > 0;) {
        const MirInst *in = &blk->insts.ptr[i];
        if (twin_position(m, f, in, &join, &bytes)) {
          const MirValue a = in->args[0]; const uint32_t j = next_i[a]; uint32_t cu = 0;
          for (uint32_t k = 0; k < in->nargs; k++) cu += in->args[k] == a;
          if (mir_bits_test(&owned, a) && cu == 1 && next_b[a] == b && blk->insts.ptr[j].op == MOP_Drop) sites[count++] = (FuseSite){b, i, j, join, bytes};
        }
        for (uint32_t k = 0; k < in->nargs; k++) { next_b[in->args[k]] = b; next_i[in->args[k]] = i; }
      }
    }
    if (count > 0) {
      bool **dead = opt_dead_flags(&arena, f);
      for (uint32_t s = 0; s < count; s++) {
        MirInst *call = &f->blocks.ptr[sites[s].block].insts.ptr[sites[s].call];
        MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, call->nargs);
        for (uint32_t k = 0; k < call->nargs; k++) params[k] = (MirParam){mir_value_ty(f, call->args[k]), k == 0 ? MM_MOVE : MM_BORROW};
        const MirExtern def = {.name = mir_name(m, ms_span_of_text(sites[s].bytes ? "msrt_bytes_concat_grow" : sites[s].join ? "msrt_string_join_grow" : "msrt_string_append")),
                               .params = params, .nparams = call->nargs, .ret = sites[s].bytes ? MIR_BYTES : MIR_STR, .fresh = true, .leaf = true,
                               .role = sites[s].bytes ? MR_BYTES_CONCAT_GROW : sites[s].join ? MR_STRING_JOIN_GROW : MR_STRING_APPEND};
        call->imm.a = mir_extern_intern(m, &def); dead[sites[s].block][sites[s].drop] = true;
      }
      opt_sweep_dead(f, dead); changed = true;
    }
    ms_arena_free(&arena);
  }
  return changed;
}

/* ---- opt_bytesfast ---- */

/* `msrt_bytes_read_word(bytes, at, width, little)` is fallible, so it lowers with value + failure text slots (lower_c.c). */
enum { BF_LEN = 8, BF_WINDOW = 16, BF_ERANGE = 2, BF_READ_PARAMS = 6 };

static uint32_t bf_build_read_word(MirModule *m, uint32_t slow_ext, const MirExtern *e) {
  MirBuilder b; mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("bytes_read_word")), e->params, BF_READ_PARAMS, e->ret);
  MirValue ps[BF_READ_PARAMS]; mir_b_params(&b, ps, BF_READ_PARAMS);
  const MirValue at = ob_word(&b, ps[1], e->params[1].ty), width = ob_word(&b, ps[2], e->params[2].ty);
  const MirBlock check = mir_b_new_block(&b), fast = mir_b_new_block(&b), slow = mir_b_new_block(&b), fail = mir_b_new_block(&b), store = mir_b_new_block(&b);
  const MirValue loaded = mir_b_add_block_param(&b, store, MIR_INT, MM_BORROW);
  const MirValue vec = ob_mem_slot(&b, ps[0], e->params[0].ty), len = ob_load(&b, vec, BF_LEN, MIR_INT), zero = mir_b_iconst(&b, 0);
  const MirValue ok[3] = {mir_b_icmp(&b, MCC_GE, at, zero), mir_b_icmp(&b, MCC_LE, at, len), mir_b_icmp(&b, MCC_GE, mir_b_binop(&b, MOP_ISub, len, at), width)};
  mir_b_cond_enter(&b, ob_all(&b, ok, 3), check, fail);
  mir_b_cond_enter(&b, ob_or(&b, ps[3], ob_icmp_k(&b, MCC_EQ, width, 1)), fast, slow);
  const MirValue p = ob_past(&b, ob_load(&b, vec, 0, MIR_PTR), at);
  static const int64_t widths[4] = {1, 2, 4, 8};
  MirBlock cases[4]; MirCase sc[4];
  for (uint32_t i = 0; i < 4; i++) { cases[i] = mir_b_new_block(&b); sc[i] = (MirCase){widths[i], {cases[i], NULL, 0}}; }
  mir_b_switch(&b, width, sc, 4, slow);
  for (uint32_t i = 0; i < 4; i++) { mir_b_enter(&b, cases[i]); const MirValue x = ob_loadu(&b, p, widths[i]); mir_b_br(&b, store, &x, 1); }
  mir_b_enter(&b, store); mir_b_store(&b, ps[4], loaded); mir_b_ret(&b, ob_flag(&b, e->ret, 0));
  mir_b_switch_to(&b, slow); mir_b_ret(&b, mir_b_call_rt(&b, slow_ext, ps, BF_READ_PARAMS));
  mir_b_switch_to(&b, fail); mir_b_ret(&b, ob_flag(&b, e->ret, BF_ERANGE));
  return ob_finish(&b);
}

static void bf_probe(MirBuilder *b, MirValue p, MirValue rep, MirValue from, int64_t off, MirBlock hit, MirBlock miss, const MirValue *ma, uint32_t nm) {
  const int64_t low7 = 0x7f7f7f7f7f7f7f7fLL, high = (int64_t)0x8080808080808080ULL;
  const MirValue x = mir_b_binop(b, MOP_Xor, ob_loadu(b, ob_add(b, p, off), 8), rep);
  const MirValue y = ob_int(b, MOP_And, ob_or(b, ob_int(b, MOP_IAdd, ob_int(b, MOP_And, x, low7), low7), x), high);
  const MirValue t = ob_int(b, MOP_Xor, y, high);
  const MirValue at = mir_b_binop(b, MOP_IAdd, from, ob_int(b, MOP_IAdd, ob_shift(b, MSH_USHR, mir_b_emit1(b, MOP_BitCount, t, mir_imm_kind(MBC_CTZ), MIR_INT), 3), off));
  mir_b_br_if(b, ob_icmp_k(b, MCC_EQ, t, 0), miss, ma, nm, hit, &at, 1);
}

static uint32_t bf_build_index_of_byte(MirModule *m, uint32_t slow_ext, const MirExtern *e) {
  MirBuilder b; mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text("bytes_index_of_byte")), e->params, 4, e->ret);
  MirValue ps[4]; mir_b_params(&b, ps, 4);
  const MirValue start = ob_word(&b, ps[2], e->params[2].ty);
  const MirBlock win = mir_b_new_block(&b), sec = mir_b_new_block(&b), slow = mir_b_new_block(&b), found = mir_b_new_block(&b);
  const MirValue at = mir_b_add_block_param(&b, found, MIR_INT, MM_BORROW), resume = mir_b_add_block_param(&b, slow, MIR_INT, MM_BORROW);
  const MirValue val = ob_word(&b, ps[1], e->params[1].ty), vec = ob_mem_slot(&b, ps[0], e->params[0].ty), len = ob_load(&b, vec, BF_LEN, MIR_INT);
  const MirValue zero = mir_b_iconst(&b, 0), from = mir_b_select(&b, mir_b_icmp(&b, MCC_LT, start, zero), zero, start);
  const MirValue conds[4] = {ob_icmp_k(&b, MCC_GE, mir_b_binop(&b, MOP_ISub, len, from), BF_WINDOW), mir_b_icmp(&b, MCC_GE, val, zero),
                             ob_icmp_k(&b, MCC_LE, val, 255), e->params[2].ty == MIR_UINT64 ? mir_b_icmp(&b, MCC_GE, start, zero) : mir_b_bconst(&b, true)};
  mir_b_br_if(&b, ob_all(&b, conds, 4), win, NULL, 0, slow, &start, 1);
  mir_b_enter(&b, win);
  const MirValue p = ob_past(&b, ob_load(&b, vec, 0, MIR_PTR), from), rep = ob_int(&b, MOP_IMul, val, 0x0101010101010101LL), after = ob_int(&b, MOP_IAdd, from, BF_WINDOW);
  bf_probe(&b, p, rep, from, 0, found, sec, NULL, 0); mir_b_enter(&b, sec); bf_probe(&b, p, rep, from, 8, found, slow, &after, 1);
  mir_b_enter(&b, found); mir_b_store(&b, ps[3], at); mir_b_ret(&b, ob_flag(&b, e->ret, 1));
  mir_b_enter(&b, slow);
  const MirValue args[4] = {ps[0], ps[1], e->params[2].ty == MIR_UINT64 ? mir_b_emit1(&b, MOP_Conv, resume, mir_imm_none(), MIR_UINT64) : resume, ps[3]};
  mir_b_ret(&b, mir_b_call_rt(&b, slow_ext, args, 4));
  return ob_finish(&b);
}

static uint32_t bf_build_append(MirModule *m, uint32_t slow_ext, const MirExtern *e, bool reserved) {
  MirBuilder b; mir_b_init_fast_path(&b, m, mir_name(m, ms_span_of_text(reserved ? "bytes_append_reserved" : "bytes_append")), e->params, 2, e->ret);
  MirValue ps[2]; mir_b_params(&b, ps, 2);
  const bool typed = e->params[1].ty == MIR_UINT8;
  const MirValue byte = ob_word(&b, ps[1], e->params[1].ty);
  MirValue len = reserved ? MIR_NONE : ob_load_header(&b, ps[0], 8, MIR_INT);
  MirBlock slow = MIR_NONE;
  if (!reserved || !typed) {
    MirValue ok = typed ? MIR_NONE : ob_icmp_k(&b, MCC_ULE, byte, 255);
    if (!reserved) { const MirValue hr = mir_b_icmp(&b, MCC_ULT, len, ob_load_header(&b, ps[0], 16, MIR_INT)); ok = typed ? hr : ob_and(&b, ok, hr); }
    slow = mir_b_new_block(&b); mir_b_cond_enter(&b, ok, mir_b_new_block(&b), slow);
  }
  const MirValue data = ob_load_header(&b, ps[0], 0, MIR_PTR);
  if (reserved) len = ob_load_header(&b, ps[0], 8, MIR_INT);
  ob_storeu(&b, ob_past(&b, data, len), byte, 1);
  ob_store_header(&b, ob_add(&b, ps[0], 8), ob_int(&b, MOP_IAdd, len, 1));
  mir_b_ret(&b, MIR_NONE);
  if (slow != MIR_NONE) { mir_b_switch_to(&b, slow); (void)mir_b_call_rt(&b, slow_ext, ps, 2); mir_b_ret(&b, MIR_NONE); }
  return ob_finish(&b);
}

static bool bf_rewrite(MirModule *m, MsArena *a, OptCache *cache, uint32_t fi, uint32_t bi, uint32_t ii) {
  MirInst *inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
  const MirExtern *e = &m->externs.ptr[inst->imm.a];
  const bool p0 = e->nparams > 0 && (e->params[0].ty == MIR_BYTES || e->params[0].ty == MIR_PTR);
  const bool p1 = e->nparams > 1 && (e->params[1].ty == MIR_INT || e->params[1].ty == MIR_UINT8);
  const bool ok = (e->role == MR_BYTES_READ_WORD && e->nparams == BF_READ_PARAMS && (e->ret == MIR_INT || e->ret == MIR_UINT8) && p0 && ob_is_word(e->params[1].ty) && ob_is_word(e->params[2].ty) && e->params[3].ty == MIR_BOOL && e->params[4].ty == MIR_PTR && e->params[5].ty == MIR_PTR) ||
                  (e->role == MR_BYTES_INDEX_OF_BYTE && e->nparams == 4 && (e->ret == MIR_BOOL || e->ret == MIR_UINT8) && p0 && p1 && ob_is_word(e->params[2].ty) && e->params[3].ty == MIR_PTR) ||
                  (e->role == MR_BYTES_APPEND && e->nparams == 2 && e->ret == MIR_VOID && e->params[0].ty == MIR_PTR && p1);
  if (!ok) return false;
  const uint8_t role = e->role;
  const uint64_t key[4] = {role, e->params[0].ty, e->params[1].ty, e->nparams > 2 ? e->params[2].ty : MIR_VOID};
  uint32_t helper = opt_cache_get(cache, key, 4);
  if (helper == MIR_NONE) {
    helper = role == MR_BYTES_READ_WORD ? bf_build_read_word(m, inst->imm.a, e) : role == MR_BYTES_APPEND ? bf_build_append(m, inst->imm.a, e, false) : bf_build_index_of_byte(m, inst->imm.a, e);
    if (helper == MIR_NONE) return false;
    opt_cache_put(a, cache, key, 4, helper);
    inst = &m->funcs.ptr[fi].blocks.ptr[bi].insts.ptr[ii];
  }
  opt_call_set_fn(inst, helper);
  return true;
}

bool opt_bytesfast(MirModule *m) { return opt_rewrite_ext_calls(m, bf_rewrite); }

/* ---- opt_pushreserve ---- */

typedef struct PrCtx { MirModule *m; MirFunc *f; MsArena *arena; MirPreds preds; MirBlock *idom; uint32_t nb, nbodies, cbodies; const MirInst **def; MirBlock *def_block; bool **bodies; } PrCtx;
typedef struct PrLoop { MirBlock header, latch, entry, exit; bool *body; MirValue counter, bound; } PrLoop;
typedef struct PrRoom { MirValue key, count; MirBlock origin; } PrRoom;

static bool pr_param_index(const MirFunc *f, MirBlock block, MirValue v, uint32_t *index) {
  const MirBlockData *b = &f->blocks.ptr[block];
  for (uint32_t i = 0; i < b->params.len; i++) if (b->params.ptr[i].value == v) { *index = i; return true; }
  return false;
}

static bool pr_counted(PrCtx *c, MirBlock header, MirBlock latch, PrLoop *loop) {
  const MirFunc *f = c->f; const MirTerm *ht = &f->blocks.ptr[header].term;
  const MirInst *cmp = ht->kind == MT_CONDBR && ht->value < f->values.len ? c->def[ht->value] : NULL;
  uint32_t ci = 0, into = 0;
  if (cmp == NULL || cmp->op != MOP_ICmp || cmp->imm.tag != MI_CC || cmp->imm.a != (uint32_t)MCC_LT ||
      c->def_block[ht->value] != header || !pr_param_index(f, header, cmp->args[0], &ci)) return false;
  *loop = (PrLoop){header, latch, MIR_NONE, ht->b.block, opt_loop_body(c->arena, f, &c->preds, header, &latch, 1), cmp->args[0], cmp->args[1]};
  if (!loop->body[ht->a.block] || loop->body[loop->exit] || (loop->bound < f->values.len && c->def_block[loop->bound] != MIR_NONE && loop->body[c->def_block[loop->bound]]) ||
      pr_param_index(f, header, loop->bound, &into)) return false;
  for (uint32_t i = 0; i < mir_preds_count(&c->preds, header); i++) {
    const MirBlock p = mir_pred(&c->preds, header, i);
    if (p == latch) continue;
    if (loop->entry != MIR_NONE) return false;
    loop->entry = p;
  }
  if (loop->entry == MIR_NONE || loop->body[loop->entry]) return false;
  const MirTerm *et = &f->blocks.ptr[loop->entry].term, *lt = &f->blocks.ptr[latch].term;
  if (et->kind != MT_BR || et->a.block != header || ci >= et->a.nargs || !opt_is_ic_eq(c->def, et->a.args[ci], 0) ||
      lt->kind != MT_BR || lt->a.block != header || ci >= lt->a.nargs || lt->a.args[ci] >= f->values.len) return false;
  const MirInst *step = c->def[lt->a.args[ci]];
  return step != NULL && (mir_key(step) == MOP_IAdd || mir_key(step) == MOP_IAddChk) && step->nargs == 2 &&
         ((step->args[0] == loop->counter && opt_is_ic_eq(c->def, step->args[1], 1)) || (step->args[1] == loop->counter && opt_is_ic_eq(c->def, step->args[0], 1)));
}

static bool pr_runs_to_the_end(const PrCtx *c, const PrLoop *loop) {
  for (MirBlock b = 0; b < c->nb; b++) {
    if (!loop->body[b]) continue;
    const MirTerm *t = &c->f->blocks.ptr[b].term;
    for (uint32_t i = 0; i < mir_term_ntargets(t); i++) {
      const MirBlock to = mir_term_target_const(t, i)->block; const MirBlockData *tb = &c->f->blocks.ptr[to];
      const MirInst *d = t->kind == MT_CONDBR && i == 0 && t->value < c->f->values.len ? c->def[t->value] : NULL;
      const bool fault = tb->term.kind == MT_FAULT || tb->term.kind == MT_UNREACHABLE || (d != NULL && (d->op == MOP_FaultSite || opt_ext_role(c->m, d) == MR_UNWINDING));
      if ((!loop->body[to] && !(b == loop->header && to == loop->exit) && !fault) || (loop->body[to] && to != loop->header && mir_dominates(c->idom, to, b)) || (to == loop->header && b != loop->latch)) return false;
    }
  }
  return true;
}

static MirValue pr_room_before(PrCtx *c, const PrLoop *loop, MirValue slot, MirBlock *origin) {
  MirBlock *chain = NULL; uint32_t depth = 0, cap = 0, nr = 0, cr = 0; PrRoom *rv = NULL;
  for (MirBlock b = loop->entry;; b = c->idom[b]) { OPT_PUSH(c->arena, chain, depth, cap, MirBlock, b); if (c->idom[b] == b) break; }
  for (uint32_t ci = depth; ci-- > 0;) {
    const MirBlockData *blk = &c->f->blocks.ptr[chain[ci]];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      uint32_t h0 = UINT32_MAX, h1 = UINT32_MAX;
      for (uint32_t r = 0; r < nr; r++) { if (in->nargs > 0 && rv[r].key == in->args[0]) h0 = r; if (in->nargs > 1 && rv[r].key == in->args[1]) h1 = r; }
      if ((in->op == MOP_Take || in->op == MOP_Load) && in->res != MIR_NONE) {
        if (h0 != UINT32_MAX) {
          const PrRoom saved = {in->res, rv[h0].count, rv[h0].origin};
          if (in->op == MOP_Take) rv[h0] = rv[--nr];
          uint32_t rm = UINT32_MAX; for (uint32_t r = 0; r < nr; r++) if (rv[r].key == in->res) rm = r;
          if (rm != UINT32_MAX) rv[rm] = saved; else OPT_PUSH(c->arena, rv, nr, cr, PrRoom, saved);
        }
      } else if ((in->op == MOP_Put || in->op == MOP_Store) && in->nargs == 2) {
        if (h1 != UINT32_MAX) {
          const PrRoom saved = {in->args[0], rv[h1].count, rv[h1].origin};
          if (h0 != UINT32_MAX) rv[h0] = saved; else OPT_PUSH(c->arena, rv, nr, cr, PrRoom, saved);
        } else if (h0 != UINT32_MAX) rv[h0] = rv[--nr];
      } else if (opt_ext_role(c->m, in) == MR_BYTES_RESERVE && in->nargs == 2) {
        const PrRoom saved = {in->args[0], in->args[1], chain[ci]};
        if (h0 != UINT32_MAX) rv[h0] = saved; else OPT_PUSH(c->arena, rv, nr, cr, PrRoom, saved);
      } else {
        for (uint32_t a = 0; a < in->nargs; a++) for (uint32_t r = 0; r < nr; r++) if (rv[r].key == in->args[a]) { rv[r] = rv[--nr]; break; }
      }
    }
  }
  for (uint32_t r = 0; r < nr; r++) if (rv[r].key == slot) { *origin = rv[r].origin; return rv[r].count; }
  *origin = MIR_NONE; return MIR_NONE;
}

static bool pr_slot_used(const PrCtx *c, const bool *blocks, MirBlock skip_dom, MirValue slot, const MirInst *allow_arg0) {
  for (MirBlock b = 0; b < c->nb; b++) {
    if (!blocks[b] || (skip_dom != MIR_NONE && mir_dominates(c->idom, b, skip_dom))) continue;
    const MirBlockData *blk = &c->f->blocks.ptr[b];
    for (uint32_t i = 0; i < blk->insts.len; i++) {
      const MirInst *in = &blk->insts.ptr[i];
      for (uint32_t a = 0; a < in->nargs; a++) if (in->args[a] == slot && !(in == allow_arg0 && a == 0)) return true;
    }
    if (opt_term_uses(&blk->term, slot)) return true;
  }
  return false;
}

static bool pr_function(MirModule *m, uint32_t fi, OptCache *helpers) {
  MirFunc *f = &m->funcs.ptr[fi];
  if (f->blocks.len < 3) return false;
  MsArena arena = ms_arena_new();
  const OptDom dom = opt_dom_build(&arena, f);
  PrCtx c = {.m = m, .f = f, .arena = &arena, .preds = dom.preds, .idom = dom.idom, .nb = (uint32_t)f->blocks.len};
  opt_defs(&arena, f, &c.def, &c.def_block);
  for (uint32_t oi = 0; oi < dom.reachable; oi++) {
    const MirBlock u = dom.order[oi]; const MirTerm *t = &f->blocks.ptr[u].term;
    for (uint32_t i = 0; i < mir_term_ntargets(t); i++) {
      const MirBlock v = mir_term_target_const(t, i)->block;
      if (mir_dominates(c.idom, v, u)) OPT_PUSH(&arena, c.bodies, c.nbodies, c.cbodies, bool *, opt_loop_body(&arena, f, &c.preds, v, &u, 1));
    }
  }
  bool changed = false;
  for (uint32_t oi = 0; oi < dom.reachable; oi++) {
    const MirBlock latch = dom.order[oi]; const MirTerm *t = &f->blocks.ptr[latch].term; PrLoop loop;
    if (t->kind != MT_BR || !mir_dominates(c.idom, t->a.block, latch) || !pr_counted(&c, t->a.block, latch, &loop) || !pr_runs_to_the_end(&c, &loop)) continue;
    const MirInst *append = NULL; MirBlock append_b = MIR_NONE; uint32_t appends = 0;
    for (MirBlock b = 0; b < c.nb; b++)
      for (uint32_t i = 0; loop.body[b] && i < f->blocks.ptr[b].insts.len; i++)
        if (opt_ext_role(m, &f->blocks.ptr[b].insts.ptr[i]) == MR_BYTES_APPEND) { append = &f->blocks.ptr[b].insts.ptr[i]; append_b = b; appends++; }
    const MirExtern *e = append == NULL ? NULL : &m->externs.ptr[append->imm.a];
    if (appends != 1 || e->nparams != 2 || e->params[0].ty != MIR_PTR || append->nargs != 2) continue;
    const MirValue slot = append->args[0]; const MirInst *sd = slot < f->values.len ? c.def[slot] : NULL;
    if (sd == NULL || sd->op != MOP_Slot || (c.def_block[slot] != MIR_NONE && loop.body[c.def_block[slot]]) || pr_slot_used(&c, loop.body, MIR_NONE, slot, append)) continue;
    MirBlock origin = MIR_NONE; const MirValue room = pr_room_before(&c, &loop, slot, &origin);
    if (room == MIR_NONE && mir_dominates(c.idom, append_b, latch)) {
      const uint32_t ext = mir_extern_get(m, ms_span_of_text("msrt_bytesbuilder_reserve"), (const MirTy[]){MIR_PTR, MIR_UINT64}, 2, MIR_VOID, false, MR_BYTES_RESERVE);
      MirBlockData *entry = &f->blocks.ptr[loop.entry];
      const MirLoc at = entry->insts.len > 0 ? entry->insts.ptr[entry->insts.len - 1].loc : (MirLoc){0};
      const MirInst widen = opt_inst_make(m, MOP_Conv, &loop.bound, 1, mir_imm_none(), mir_new_value(f, MIR_UINT64), at);
      mir_block_insert(entry, (uint32_t)entry->insts.len, &widen);
      const MirInst call = opt_inst_make(m, MOP_Call, (const MirValue[]){slot, widen.res}, 2, mir_imm_ext(ext), mir_new_value(f, MIR_VOID), at);
      mir_block_insert(entry, (uint32_t)entry->insts.len, &call);
      changed = true; break;
    }
    if (room != loop.bound || origin == MIR_NONE) continue;
    bool again = false; for (uint32_t k = 0; k < c.nbodies && !again; k++) again = c.bodies[k][loop.entry] && !c.bodies[k][origin];
    const bool *between = origin == loop.entry ? NULL : opt_blocks_between(&arena, f, &c.preds, origin, loop.entry);
    if (again || (between != NULL && pr_slot_used(&c, between, loop.entry, slot, NULL))) continue;
    const uint64_t key[2] = {append->imm.a, e->params[1].ty};
    uint32_t helper = opt_cache_get(helpers, key, 2);
    if (helper == MIR_NONE) {
      if ((helper = bf_build_append(m, append->imm.a, e, true)) == MIR_NONE) continue;
      opt_cache_put(&m->arena, helpers, key, 2, helper); f = &m->funcs.ptr[fi];
    }
    for (MirBlock b = 0; b < c.nb && !changed; b++)
      for (uint32_t i = 0; loop.body[b] && i < f->blocks.ptr[b].insts.len; i++)
        if (opt_ext_role(m, &f->blocks.ptr[b].insts.ptr[i]) == MR_BYTES_APPEND) { opt_call_set_fn(&f->blocks.ptr[b].insts.ptr[i], helper); changed = true; break; }
    break;
  }
  ms_arena_free(&arena);
  return changed;
}

bool opt_pushreserve(MirModule *m) {
  const uint32_t orig = (uint32_t)m->funcs.len; OptCache helpers = {0}; bool changed = false;
  for (uint32_t fi = 0; fi < orig; fi++) while (pr_function(m, fi, &helpers)) changed = true;
  return changed;
}

/* ---- opt_bytetake ---- */

typedef struct TakeSite { MirBlock block; uint32_t call, ext, first_drop, ndrops; } TakeSite;
typedef struct DropAt { MirBlock block; uint32_t index; } DropAt;

bool opt_bytetake(MirModule *m) {
  bool changed = false;
  for (uint32_t fi = 0; fi < m->funcs.len; fi++) {
    MirFunc *f = &m->funcs.ptr[fi]; bool has = false;
    for (uint32_t b = 0; b < f->blocks.len && !has; b++)
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len && !has; i++) has = f->blocks.ptr[b].insts.ptr[i].nargs != 0 && opt_ext_role(m, &f->blocks.ptr[b].insts.ptr[i]) == MR_TAKES_DYING;
    if (!has) continue;
    MsArena arena = ms_arena_new();
    const MirBits owned = mir_owned_values(&arena, m, f, true);
    const OptDom dom = opt_dom_build(&arena, f);
    const MirDomTree tree = mir_dom_tree(&arena, f, dom.order, dom.reachable, dom.idom);
    const uint32_t tot = opt_total_insts(f);
    TakeSite *sites = MS_ARENA_NEW_ARRAY(&arena, TakeSite, tot + 1);
    DropAt *drops = MS_ARENA_NEW_ARRAY(&arena, DropAt, tot + 1);
    bool *reached = MS_ARENA_NEW_ARRAY(&arena, bool, f->blocks.len + 1);
    MirBlock *stack = MS_ARENA_NEW_ARRAY(&arena, MirBlock, f->blocks.len + 1);
    uint32_t count = 0, ndrops = 0;
    for (uint32_t b = 0; b < f->blocks.len; b++) {
      for (uint32_t i = 0; i < f->blocks.ptr[b].insts.len; i++) {
        const MirInst *call = &f->blocks.ptr[b].insts.ptr[i];
        if (call->nargs == 0 || opt_ext_role(m, call) != MR_TAKES_DYING || !mir_bits_test(&owned, call->args[0]) || tree.idom[b] == MIR_NONE) continue;
        const MirValue v = call->args[0]; bool ok = true;
        for (uint32_t k = 1; k < call->nargs && ok; k++) ok = call->args[k] != v;
        __builtin_memset(reached, 0, f->blocks.len);
        size_t top = 1; stack[0] = b;
        while (top > 0) {
          const MirTerm *tm = &f->blocks.ptr[stack[--top]].term;
          for (uint32_t k = 0; k < mir_term_ntargets(tm); k++) { const MirBlock to = mir_term_target_const(tm, k)->block; if (!reached[to]) { reached[to] = true; stack[top++] = to; } }
        }
        const uint32_t first = ndrops;
        for (uint32_t pb = 0; pb < f->blocks.len && ok; pb++) {
          const MirInstList *list = &f->blocks.ptr[pb].insts;
          for (uint32_t pi = 0; pi < list->len && ok; pi++) {
            const MirInst *use = &list->ptr[pi];
            if (!opt_inst_uses(use, v) || (pb == b && pi == i)) continue;
            const bool later = reached[pb] || (pb == b && pi > i);
            if ((use->op == MOP_Drop && use->nargs == 1) || (use->op == MOP_DropIf && use->nargs == 2 && use->args[1] == v)) {
              if (later) { ok = pb == b ? pi > i : mir_tree_dominates(&tree, b, pb); drops[ndrops++] = (DropAt){pb, pi}; }
            } else ok = !later && (use->res == MIR_NONE || mir_is_scalar(m, f->values.ptr[use->res]));
          }
          ok &= !opt_term_uses(&f->blocks.ptr[pb].term, v);
        }
        if (!ok) { ndrops = first; continue; }
        sites[count++] = (TakeSite){b, i, call->imm.a, first, ndrops - first};
      }
    }
    if (count > 0) {
      bool **dead = opt_dead_flags(&arena, f);
      for (uint32_t s = 0; s < count; s++) {
        MirExtern def = m->externs.ptr[sites[s].ext];
        def.name = mir_name_suffixed(m, def.name, ms_span_of_text("_take"));
        MirParam *params = MS_ARENA_NEW_ARRAY(&m->arena, MirParam, def.nparams);
        __builtin_memcpy(params, def.params, sizeof(MirParam) * def.nparams);
        params[0].mode = MM_MOVE; def.params = params; def.role = MR_NONE;
        f->blocks.ptr[sites[s].block].insts.ptr[sites[s].call].imm.a = mir_extern_intern(m, &def);
        for (uint32_t d = sites[s].first_drop; d < sites[s].first_drop + sites[s].ndrops; d++) dead[drops[d].block][drops[d].index] = true;
      }
      opt_sweep_dead(f, dead); changed = true;
    }
    ms_arena_free(&arena);
  }
  return changed;
}
