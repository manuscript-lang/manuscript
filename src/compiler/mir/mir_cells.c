/* compiler/mir/mir_cells.c: which stack slots and held cells are live together, so the emitters can share storage. */
#include "compiler/mir/mir_internal.h"

/* ---- stack slot & held-cell liveness and interference ---- */

typedef enum Access { ACCESS_READ, ACCESS_WRITE, ACCESS_DERIVE, ACCESS_ESCAPE } Access;

bool mir_extern_pins_argument(const MirExtern *external) {
  return external->role == MR_BORROWS_ARGUMENT || external->role == MR_VIEW_RESULT;
}

static Access access_of(const MirModule *module, const MirInst *inst, uint32_t arg) {
  switch ((MirOp)inst->op) {
  case MOP_Load: case MOP_Take: case MOP_PtrLoadU: return arg == 0 ? ACCESS_READ : ACCESS_ESCAPE;
  case MOP_Store: case MOP_Put: case MOP_PtrStoreU: return arg == 0 ? ACCESS_WRITE : ACCESS_ESCAPE;
  case MOP_PtrField: case MOP_PtrAlt: case MOP_PtrAdd: return arg == 0 ? ACCESS_DERIVE : ACCESS_ESCAPE;
  case MOP_MemCopy: return arg == 0 ? ACCESS_WRITE : ACCESS_READ;
  case MOP_Call:
    /* A function that returns an address returns one inside what its arguments point at, so the cell stays live
     * for as long as that result may be read. */
    if (mir_call_fn(inst) && module->funcs.ptr[inst->imm.a].ret == MIR_PTR) return ACCESS_ESCAPE;
    return mir_call_ext(inst) && mir_extern_pins_argument(&module->externs.ptr[inst->imm.a]) ? ACCESS_ESCAPE : ACCESS_WRITE;
  default: return ACCESS_ESCAPE;
  }
}

typedef struct Scan {
  uint32_t *owner;
  bool *bad, *wide;
  const bool *values, *fixed;
} Scan;

static bool is_cell_value(const Scan *scan, uint32_t object) {
  return scan->values != NULL && scan->values[object];
}

static bool find_slots(const MirFunc *func, const bool *values, uint32_t *owner) {
  bool any = false;
  for (size_t value = 0; value < func->values.len; value++) {
    owner[value] = values != NULL && values[value] ? (uint32_t)value : MIR_NONE;
    any = any || owner[value] != MIR_NONE;
  }
  for (size_t block = 0; block < func->blocks.len; block++) {
    const MirInstList *insts = &func->blocks.ptr[block].insts;
    for (size_t index = 0; index < insts->len; index++) {
      const MirInst *inst = &insts->ptr[index];
      if (((inst->op == MOP_Slot && inst->imm.tag == MI_TY) || inst->op == MOP_StrData) &&
          inst->res != MIR_NONE) {
        owner[inst->res] = inst->res;
        any = true;
      }
    }
  }
  return any;
}

static void derive_owners(const MirModule *module, const MirFunc *func, Scan *scan) {
  uint32_t *owner = scan->owner;
  for (bool grew = true; grew;) {
    grew = false;
    for (size_t block = 0; block < func->blocks.len; block++) {
      const MirInstList *insts = &func->blocks.ptr[block].insts;
      for (size_t index = 0; index < insts->len; index++) {
        const MirInst *inst = &insts->ptr[index];
        if (inst->res == MIR_NONE || inst->nargs == 0 || owner[inst->res] != MIR_NONE) {
          continue;
        }
        if ((MirOp)inst->op == MOP_Select && inst->nargs == 3) {
          const uint32_t first = owner[inst->args[1]], second = owner[inst->args[2]];
          if (first == MIR_NONE && second == MIR_NONE) {
            continue;
          }
          if (first != MIR_NONE && second != MIR_NONE && first != second) {
            scan->bad[first] = scan->bad[second] = true;
          }
          owner[inst->res] = first != MIR_NONE ? first : second;
          grew = true;
        } else if (owner[inst->args[0]] != MIR_NONE && access_of(module, inst, 0) == ACCESS_DERIVE) {
          owner[inst->res] = owner[inst->args[0]];
          grew = true;
        }
      }
    }
  }
}

static void scan_inst(const MirModule *module, const Scan *scan, const MirInst *inst) {
  const bool select = (MirOp)inst->op == MOP_Select && inst->nargs == 3;
  for (uint32_t index = 0; index < inst->nargs; index++) {
    const uint32_t slot = scan->owner[inst->args[index]];
    if (slot == MIR_NONE || is_cell_value(scan, slot)) {
      continue;
    }
    if (select && index > 0) {
      scan->wide[slot] = true;
      continue;
    }
    const Access how = access_of(module, inst, index);
    switch ((MirOp)inst->op) {
    case MOP_Load: case MOP_Take: case MOP_Store: case MOP_Put: case MOP_PtrField: case MOP_PtrAlt: case MOP_MemCopy: break;
    case MOP_PtrAdd:
      if (index == 0 && inst->nargs == 2 && scan->fixed[inst->args[1]]) {
        break;
      }
      scan->wide[slot] = true;
      break;
    default: scan->wide[slot] = true;
    }
    if ((how == ACCESS_DERIVE && index > 0) || how == ACCESS_ESCAPE) {
      scan->bad[slot] = true;
    }
  }
}

typedef struct Live {
  uint32_t words;
  uint64_t *in, *out, *gen, *kill;
} Live;

static uint64_t *row(uint64_t *rows, const Live *live, size_t block) { return rows + block * live->words; }
static void set_bit(uint64_t *bits, uint32_t number) { bits[number / 64] |= (uint64_t)1 << (number % 64); }
static bool has_bit(const uint64_t *bits, uint32_t number) { return (bits[number / 64] >> (number % 64) & 1) != 0; }

#define MAX_LIVE_WORDS ((size_t)1 << 22)

typedef struct Walk {
  const MirFunc *func;
  const uint32_t *owner, *ordinal;
  const Live *live;
  uint32_t words;
  uint64_t *conflict;
  MirCellDeath *deaths;
  uint32_t ndeaths;
} Walk;

static void add_conflict(const Walk *walk, uint32_t a, uint32_t b) {
  if (a != b) {
    set_bit(walk->conflict + (size_t)a * walk->words, b);
    set_bit(walk->conflict + (size_t)b * walk->words, a);
  }
}

static void conflict_with(const Walk *walk, uint32_t object, const uint64_t *set) {
  for (uint32_t word = 0; word < walk->words; word++) {
    for (uint64_t bits = set[word]; bits != 0; bits &= bits - 1) {
      add_conflict(walk, object, word * 64 + (uint32_t)__builtin_ctzll(bits));
    }
  }
}

static void visit_term_val(const uint32_t *owner, const uint32_t *ordinal, uint64_t *set, const Scan *scan,
                           MirValue val) {
  const uint32_t o = owner[val];
  if (o == MIR_NONE) {
    return;
  }
  if (set != NULL) {
    set_bit(set, ordinal[o]);
  }
  if (scan != NULL && !is_cell_value(scan, o)) {
    scan->bad[o] = true;
  }
}

static void visit_term_values(const uint32_t *owner, const uint32_t *ordinal, uint64_t *set, const Scan *scan,
                              const MirTerm *term) {
  if ((term->kind == MT_CONDBR || term->kind == MT_SWITCH || term->kind == MT_RET) && term->value != MIR_NONE) {
    visit_term_val(owner, ordinal, set, scan, term->value);
  }
  const uint32_t ntargets = mir_term_ntargets(term);
  for (uint32_t i = 0; i < ntargets; i++) {
    const MirTarget *target = mir_term_target_const(term, i);
    for (uint32_t a = 0; a < target->nargs; a++) {
      visit_term_val(owner, ordinal, set, scan, target->args[a]);
    }
  }
}

static void walk_edges(const Walk *walk, uint32_t block, uint64_t *scratch) {
  const MirBlockData *data = &walk->func->blocks.ptr[block];
  for (uint32_t target = 0; target < mir_term_ntargets(&data->term); target++) {
    const MirTarget *edge = mir_term_target_const(&data->term, target);
    const MirBlockData *next = &walk->func->blocks.ptr[edge->block];
    for (uint32_t word = 0; word < walk->words; word++) {
      scratch[word] = row(walk->live->in, walk->live, edge->block)[word];
    }
    for (uint32_t param = 0; param < next->params.len; param++) {
      const MirValue value = next->params.ptr[param].value;
      if (walk->owner[value] == value) {
        set_bit(scratch, walk->ordinal[value]);
      }
    }
    for (uint32_t param = 0; param < next->params.len; param++) {
      const MirValue value = next->params.ptr[param].value;
      if (walk->owner[value] != value) {
        continue;
      }
      const uint32_t object = walk->ordinal[value];
      conflict_with(walk, object, scratch);
      for (uint32_t arg = 0; arg < edge->nargs; arg++) {
        const uint32_t owner = walk->owner[edge->args[arg]];
        if (owner != MIR_NONE && arg != param) {
          add_conflict(walk, object, walk->ordinal[owner]);
        }
      }
    }
  }
}

static void walk_block(Walk *walk, uint32_t block, uint64_t *set) {
  const MirBlockData *data = &walk->func->blocks.ptr[block];
  for (uint32_t word = 0; word < walk->words; word++) {
    set[word] = row(walk->live->out, walk->live, block)[word];
  }
  visit_term_values(walk->owner, walk->ordinal, set, NULL, &data->term);
  for (size_t index = data->insts.len; index-- > 0;) {
    const MirInst *inst = &data->insts.ptr[index];
    if (inst->res != MIR_NONE && walk->owner[inst->res] == inst->res) {
      const uint32_t object = walk->ordinal[inst->res];
      conflict_with(walk, object, set);
      const bool call = mir_op_is_call((MirOp)inst->op);
      for (uint32_t arg = 0; call && arg < inst->nargs; arg++) {
        const uint32_t owner = walk->owner[inst->args[arg]];
        if (owner != MIR_NONE) {
          add_conflict(walk, object, walk->ordinal[owner]);
        }
      }
      set[object / 64] &= ~((uint64_t)1 << (object % 64));
    }
    for (uint32_t arg = 0; arg < inst->nargs; arg++) {
      const uint32_t owner = walk->owner[inst->args[arg]];
      if (owner != MIR_NONE) {
        if (walk->deaths != NULL && !has_bit(set, walk->ordinal[owner])) {
          walk->deaths[walk->ndeaths++] = (MirCellDeath){block, (uint32_t)index, walk->ordinal[owner]};
        }
        set_bit(set, walk->ordinal[owner]);
      }
    }
  }
  for (uint32_t param = 0; param < data->params.len; param++) {
    const MirValue value = data->params.ptr[param].value;
    if (walk->owner[value] == value) {
      conflict_with(walk, walk->ordinal[value], set);
    }
  }
}

bool mir_cell_conflicts(MsArena *arena, const MirModule *module, const MirFunc *func, const bool *values,
                        bool want_deaths, MirCellMap *map) {
  const size_t count = func->values.len + 1;
  uint32_t *owner = MS_ARENA_NEW_ARRAY(arena, uint32_t, count);
  if (!find_slots(func, values, owner)) {
    return false;
  }
  bool *bad = MS_ARENA_NEW_ARRAY(arena, bool, count);
  bool *wide = MS_ARENA_NEW_ARRAY(arena, bool, count);
  bool *fixed = MS_ARENA_NEW_ARRAY(arena, bool, count);
  for (size_t block = 0; block < func->blocks.len; block++) {
    const MirInstList *insts = &func->blocks.ptr[block].insts;
    for (size_t index = 0; index < insts->len; index++) {
      if (mir_const_int(&insts->ptr[index]) && insts->ptr[index].res != MIR_NONE) {
        fixed[insts->ptr[index].res] = true;
      }
    }
  }
  Scan scan = {owner, bad, wide, values, fixed};
  derive_owners(module, func, &scan);
  uint32_t *ordinal = MS_ARENA_NEW_ARRAY(arena, uint32_t, count);
  uint32_t *object_value = MS_ARENA_NEW_ARRAY(arena, uint32_t, count);
  uint32_t nobjects = 0;
  for (size_t value = 0; value < func->values.len; value++) {
    ordinal[value] = MIR_NONE;
    if (owner[value] == value) {
      ordinal[value] = nobjects;
      object_value[nobjects++] = (uint32_t)value;
    }
  }
  for (size_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (size_t index = 0; index < data->insts.len; index++) {
      scan_inst(module, &scan, &data->insts.ptr[index]);
    }
    visit_term_values(scan.owner, NULL, NULL, &scan, &data->term);
  }
  Live live = {.words = (nobjects + 63) / 64};
  if ((live.words + 1) * (func->blocks.len + nobjects + 1) > MAX_LIVE_WORDS) {
    return false;
  }
  const size_t cells = live.words * func->blocks.len + 1;
  live.in = MS_ARENA_NEW_ARRAY(arena, uint64_t, cells);
  live.out = MS_ARENA_NEW_ARRAY(arena, uint64_t, cells);
  live.gen = MS_ARENA_NEW_ARRAY(arena, uint64_t, cells);
  live.kill = MS_ARENA_NEW_ARRAY(arena, uint64_t, cells);
  uint64_t *term_set = MS_ARENA_NEW_ARRAY(arena, uint64_t, live.words + 1);
  for (size_t block = 0; block < func->blocks.len; block++) {
    uint64_t *gen = row(live.gen, &live, block), *kill = row(live.kill, &live, block);
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t param = 0; param < data->params.len; param++) {
      const MirValue value = data->params.ptr[param].value;
      if (owner[value] == value) {
        set_bit(kill, ordinal[value]);
      }
    }
    for (size_t index = 0; index < data->insts.len; index++) {
      const MirInst *inst = &data->insts.ptr[index];
      for (uint32_t arg = 0; arg < inst->nargs; arg++) {
        const uint32_t object = owner[inst->args[arg]];
        if (object != MIR_NONE && !has_bit(kill, ordinal[object])) {
          set_bit(gen, ordinal[object]);
        }
      }
      if (inst->res != MIR_NONE && owner[inst->res] == inst->res) {
        set_bit(kill, ordinal[inst->res]);
      }
    }
    __builtin_memset(term_set, 0, sizeof(uint64_t) * live.words);
    visit_term_values(owner, ordinal, term_set, NULL, &data->term);
    for (uint32_t word = 0; word < live.words; word++) {
      gen[word] |= term_set[word] & ~kill[word];
    }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t block = func->blocks.len; block-- > 0;) {
      const MirTerm *term = &func->blocks.ptr[block].term;
      uint64_t *out = row(live.out, &live, block);
      for (uint32_t target = 0; target < mir_term_ntargets(term); target++) {
        const uint64_t *next = row(live.in, &live, mir_term_target_const(term, target)->block);
        for (uint32_t word = 0; word < live.words; word++) {
          out[word] |= next[word];
        }
      }
      uint64_t *in = row(live.in, &live, block);
      const uint64_t *gen = row(live.gen, &live, block), *kill = row(live.kill, &live, block);
      for (uint32_t word = 0; word < live.words; word++) {
        const uint64_t updated = gen[word] | (out[word] & ~kill[word]);
        changed = changed || updated != in[word];
        in[word] = updated;
      }
    }
  }
  uint64_t *rows = MS_ARENA_NEW_ARRAY(arena, uint64_t, (size_t)nobjects * live.words + 1);
  uint32_t operands = 0;
  for (uint32_t block = 0; want_deaths && block < func->blocks.len; block++) {
    for (size_t index = 0; index < func->blocks.ptr[block].insts.len; index++) {
      operands += func->blocks.ptr[block].insts.ptr[index].nargs;
    }
  }
  MirCellDeath *deaths = want_deaths ? MS_ARENA_NEW_ARRAY(arena, MirCellDeath, (size_t)operands + 1) : NULL;
  Walk walk = {func, owner, ordinal, &live, live.words, rows, deaths, 0};
  uint64_t *set = MS_ARENA_NEW_ARRAY(arena, uint64_t, live.words + 1);
  uint64_t *scratch = MS_ARENA_NEW_ARRAY(arena, uint64_t, live.words + 1);
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    walk_block(&walk, block, set);
    walk_edges(&walk, block, scratch);
  }
  bool *keep = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)nobjects + 1);
  bool *promotable = MS_ARENA_NEW_ARRAY(arena, bool, (size_t)nobjects + 1);
  for (uint32_t object = 0; object < nobjects; object++) {
    const uint32_t value = object_value[object];
    keep[object] = !bad[value];
    promotable[object] = !wide[value] && !bad[value] && !is_cell_value(&scan, value);
  }
  *map = (MirCellMap){.nobjects = nobjects, .words = live.words, .value = object_value, .ordinal = ordinal,
                      .conflict = rows, .shareable = keep, .promotable = promotable, .deaths = deaths,
                      .ndeaths = walk.ndeaths};
  return true;
}
