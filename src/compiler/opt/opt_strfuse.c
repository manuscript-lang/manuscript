/* compiler/opt/opt_strfuse.c: string/bytes grow-in-place (`opt_strfuse`) and derived-result storage reuse (`opt_bytetake`). */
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
