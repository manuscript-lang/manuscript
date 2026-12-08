#include "compiler/emit/emit_cx.h"

#include "compiler/mir/mir_analysis.h"
#include <stdio.h>
#include "base/alloc.h"
#include "base/hash.h"

/* Owns the arithmetic carried in 32 bits.
 *
 * A loop-carried `Int` that the program masks to 32 bits on every pass (`x & 0xFFFF_FFFF`) is a 32-bit
 * wrapping value that happens to sit in an `i64`. LLVM does not shrink such a recurrence itself, and a masked
 * `i64` recurrence is not a reduction, so the loop stays scalar. Two things are written in 32 bits instead:
 *
 *  - a block parameter that only receives values below 2^32 and some of them masks: an `i32` phi, widened where
 *    it is read (`narrow`);
 *  - an `iadd`, `isub`, `imul`, `and`, `or` or `xor` whose every use is another such operation or an `and` with
 *    a constant below 2^32 (`low`): the low 32 bits of the result depend only on the low 32 bits of the operands,
 *    so it is computed on `i32`, and the `and` is the one widening.
 *
 * The loop is then the plain `i32` reduction the vectorizer knows, in `i32` lanes. */


/* A mask that wraps a value at 16 to 32 bits: `2^k - 1` for `k` from 16 to 32. A narrower mask picks a field out of a
 * word, which is not a wrapped sum. */
static bool is_mask32(const EmitCx *cx, MirValue value) {
  if (!cx->is_iconst[value]) {
    return false;
  }
  const int64_t mask = cx->iconst[value];
  return mask >= 0xFFFF && mask <= UINT32_MAX && (mask & (mask + 1)) == 0;
}

/* Whether `value` is below 2^32 by how it is made: a constant, or an `and` with one. */
static bool fits_32(const EmitCx *cx, const MirInst *def, bool *masked) {
  if (def == NULL) {
    return false;
  }
  if (def->op == MOP_IConst) {
    return def->imm.i >= 0 && def->imm.i <= UINT32_MAX;
  }
  if (def->op != MOP_And) {
    return false;
  }
  for (uint32_t side = 0; side < 2; side++) {
    const MirValue mask = def->args[side];
    if (cx->is_iconst[mask] && cx->iconst[mask] >= 0 && cx->iconst[mask] <= UINT32_MAX) {
      *masked = *masked || is_mask32(cx, mask);
      return true;
    }
  }
  return false;
}

static const char *low_operation(uint8_t op) {
  switch ((MirOp)op) {
  case MOP_IAdd: return "add";
  case MOP_ISub: return "sub";
  case MOP_IMul: return "mul";
  case MOP_And: return "and";
  case MOP_Or: return "or";
  case MOP_Xor: return "xor";
  default: return NULL;
  }
}

/* Whether `inst` may read operand `value` through its low 32 bits only. */
static bool reads_low(const EmitCx *cx, const MirInst *inst) {
  if (low_operation(inst->op) == NULL || inst->nargs != 2) {
    return false;
  }
  return cx->low[inst->res] || (inst->op == MOP_And && (is_mask32(cx, inst->args[0]) || is_mask32(cx, inst->args[1])));
}

typedef struct LowScan {
  bool *low;
  bool changed;
} LowScan;

static void forbid_low(void *context, MirValue value) {
  LowScan *scan = context;
  scan->changed = scan->changed || scan->low[value];
  scan->low[value] = false;
}

/* Which results are computed on 32 bits: every operation of the kinds above, then each one dropped that has a use
 * reading more than its low 32 bits (a terminator, another kind of instruction), until none changes. */
static void plan_low(EmitCx *cx, MsArena *arena) {
  const MirFunc *func = cx->func;
  LowScan scan = {MS_ARENA_NEW_ARRAY(arena, bool, (size_t)func->values.len + 1), true};
  __builtin_memset(scan.low, 0, sizeof *scan.low * ((size_t)func->values.len + 1));
  bool any = false;
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t at = 0; at < data->insts.len; at++) {
      const MirInst *inst = &data->insts.ptr[at];
      if (inst->res != MIR_NONE && low_operation(inst->op) != NULL && inst->nargs == 2 && func->values.ptr[inst->res] == MIR_INT) {
        scan.low[inst->res] = true;
        any = true;
      }
    }
  }
  cx->low = any ? scan.low : NULL;
  while (any && scan.changed) {
    scan.changed = false;
    for (uint32_t block = 0; block < func->blocks.len; block++) {
      const MirBlockData *data = &func->blocks.ptr[block];
      for (uint32_t at = 0; at < data->insts.len; at++) {
        const MirInst *inst = &data->insts.ptr[at];
        if (inst->res != MIR_NONE && low_operation(inst->op) != NULL && inst->nargs == 2 && reads_low(cx, inst)) {
          continue;
        }
        for (uint32_t arg = 0; arg < inst->nargs; arg++) {
          forbid_low(&scan, inst->args[arg]);
        }
      }
      mir_term_each_value(&data->term, forbid_low, &scan);
    }
  }
}

void emit_plan_narrow(EmitCx *cx, MsArena *arena) {
  plan_low(cx, arena);
  const MirFunc *func = cx->func;
  const size_t count = (size_t)func->values.len + 1;
  const MirInst **def = MS_ARENA_NEW_ARRAY(arena, const MirInst *, count);
  bool *narrow = MS_ARENA_NEW_ARRAY(arena, bool, count);
  bool *wrapped = MS_ARENA_NEW_ARRAY(arena, bool, count); /* some value it receives is masked, or comes from one that is */
  __builtin_memset(def, 0, sizeof *def * count);
  __builtin_memset(narrow, 0, sizeof *narrow * count);
  __builtin_memset(wrapped, 0, sizeof *wrapped * count);
  for (uint32_t block = 0; block < func->blocks.len; block++) {
    const MirBlockData *data = &func->blocks.ptr[block];
    for (uint32_t at = 0; at < data->insts.len; at++) {
      if (data->insts.ptr[at].res != MIR_NONE) {
        def[data->insts.ptr[at].res] = &data->insts.ptr[at];
      }
    }
    for (uint32_t index = 0; block != 0 && index < data->params.len; index++) {
      const MirValue param = data->params.ptr[index].value;
      MsSpan leaves = emit_value_leaves(cx, param);
      narrow[param] = func->values.ptr[param] == MIR_INT && leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_I64 &&
                      !emit_wide_held(cx, param) && cx->into_start[block + 1] > cx->into_start[block];
    }
  }
  /* Start from every integer parameter and drop those that receive a value that may not fit, until none changes. */
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t block = 1; block < func->blocks.len; block++) {
      const MirBlockData *data = &func->blocks.ptr[block];
      for (uint32_t index = 0; index < data->params.len; index++) {
        const MirValue param = data->params.ptr[index].value;
        for (uint32_t at = cx->into_start[block]; narrow[param] && at < cx->into_start[block + 1]; at++) {
          const MirTarget *target = mir_term_target_const(&func->blocks.ptr[cx->into_from[at]].term, cx->into_edge[at]);
          const MirValue arg = target->args[index];
          bool masked = false;
          if (!narrow[arg] && !fits_32(cx, def[arg], &masked)) {
            narrow[param] = false;
            changed = true;
          }
          if (!wrapped[param] && (masked || (narrow[arg] && wrapped[arg]))) {
            wrapped[param] = true;
            changed = true;
          }
        }
      }
    }
  }
  for (uint32_t value = 0; value < count; value++) {
    narrow[value] = narrow[value] && wrapped[value];
  }
  cx->narrow = narrow;
}

/* `%nt<block>_<edge>_<index> = trunc ...` for each narrowed parameter of the blocks `term` leads to. */
void emit_narrow_edges(EmitCx *cx, const MirTerm *term, uint32_t from) {
  if (cx->narrow == NULL) {
    return;
  }
  for (uint32_t edge = 0; edge < mir_term_ntargets(term); edge++) {
    const MirTarget *target = mir_term_target_const(term, edge);
    const MirBlockData *to = &cx->func->blocks.ptr[target->block];
    for (uint32_t index = 0; index < to->params.len; index++) {
      if (cx->narrow[to->params.ptr[index].value]) {
        ms_strbuild_printf(cx->out, "  %%nt%u_%u_%u = trunc i64 %%v%u to i32\n", from, edge, index, target->args[index]);
      }
    }
  }
}

/* The `i32` name of operand `arg` of `inst`: a literal, the 32-bit result it is, or a `trunc` written first. */
static void operand32(EmitCx *cx, const MirInst *inst, uint32_t arg, char *name, size_t size) {
  const MirValue value = inst->args[arg];
  if (cx->is_iconst[value]) {
    snprintf(name, size, "%d", (int)(uint32_t)cx->iconst[value]);
  } else if (cx->low != NULL && cx->low[value]) {
    snprintf(name, size, "%%v%u.n", value);
  } else {
    snprintf(name, size, "%%tl%u_%u", inst->res, arg);
    ms_strbuild_printf(cx->out, "  %s = trunc i64 %%v%u to i32\n", name, value);
  }
}

bool emit_narrow_inst(EmitCx *cx, const MirInst *inst) {
  if (cx->low == NULL || inst->res == MIR_NONE || low_operation(inst->op) == NULL || inst->nargs != 2 ||
      !reads_low(cx, inst) || (!cx->low[inst->res] && !cx->low[inst->args[0]] && !cx->low[inst->args[1]])) {
    return false;
  }
  char a[32], b[32];
  operand32(cx, inst, 0, a, sizeof a);
  operand32(cx, inst, 1, b, sizeof b);
  const char *operation = low_operation(inst->op);
  if (cx->low[inst->res]) {
    ms_strbuild_printf(cx->out, "  %%v%u.n = %s i32 %s, %s\n", inst->res, operation, a, b);
  } else { /* the `and` that widens */
    ms_strbuild_printf(cx->out, "  %%v%u.a = and i32 %s, %s\n  %%v%u = zext i32 %%v%u.a to i64\n", inst->res, a, b, inst->res, inst->res);
  }
  return true;
}

/* ---- dead pure definitions ----
 *
 * Drops the register definitions nothing reads.
 *
 * The emitter writes a MIR value's register where the value is made, and a use that takes the value through a stack
 * cell, a held result or a cell's address reads the cell and not the register: the `load`, `ptrtoint` or `add` that
 * made it stays unread (a quarter of the loads of the test executable of the router). Such a line has no effect;
 * LLVM would delete it, but only after reading it. A line that defines a register by a pure operation and whose register
 * is named nowhere else is dropped, and so are the lines that only fed it (found by counting names again, so a chain
 * goes away together). Loads that are volatile stay: Debug builds use them to keep a value in its frame slot. */


typedef struct Name {
  size_t at, len; /* the register's name in the text, after `%` */
  uint32_t count; /* the times it is named, its definition included */
  uint32_t line;  /* 1 + the number of the pure line that defines it; 0 when none does */
  size_t def_at, def_end; /* that line's bytes */
} Name;

typedef struct Names {
  Name *entries;
  uint32_t *index; /* open addressing over `entries`; UINT32_MAX empty */
  size_t mask, len;
} Names;

static const uint8_t NAME_BYTE[256] = {
    ['.'] = 1, ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1, ['4'] = 1, ['5'] = 1, ['6'] = 1, ['7'] = 1, ['8'] = 1,
    ['9'] = 1, ['A'] = 1, ['B'] = 1, ['C'] = 1, ['D'] = 1, ['E'] = 1, ['F'] = 1, ['G'] = 1, ['H'] = 1, ['I'] = 1,
    ['J'] = 1, ['K'] = 1, ['L'] = 1, ['M'] = 1, ['N'] = 1, ['O'] = 1, ['P'] = 1, ['Q'] = 1, ['R'] = 1, ['S'] = 1,
    ['T'] = 1, ['U'] = 1, ['V'] = 1, ['W'] = 1, ['X'] = 1, ['Y'] = 1, ['Z'] = 1, ['_'] = 1, ['a'] = 1, ['b'] = 1,
    ['c'] = 1, ['d'] = 1, ['e'] = 1, ['f'] = 1, ['g'] = 1, ['h'] = 1, ['i'] = 1, ['j'] = 1, ['k'] = 1, ['l'] = 1,
    ['m'] = 1, ['n'] = 1, ['o'] = 1, ['p'] = 1, ['q'] = 1, ['r'] = 1, ['s'] = 1, ['t'] = 1, ['u'] = 1, ['v'] = 1,
    ['w'] = 1, ['x'] = 1, ['y'] = 1, ['z'] = 1,
};

static inline bool name_byte(uint8_t byte) {
  return NAME_BYTE[byte] != 0;
}

static Name *name_entry(Names *names, const uint8_t *text, size_t at, size_t len, bool add) {
  size_t slot = ms_hash_span(ms_span_of(text + at, len)) & names->mask;
  while (names->index[slot] != UINT32_MAX) {
    Name *entry = &names->entries[names->index[slot]];
    if (entry->len == len && __builtin_memcmp(text + entry->at, text + at, len) == 0) {
      return entry;
    }
    slot = (slot + 1) & names->mask;
  }
  if (!add) {
    return NULL;
  }
  names->entries[names->len] = (Name){.at = at, .len = len};
  names->index[slot] = (uint32_t)names->len++;
  return &names->entries[names->len - 1];
}

/* Adds `delta` to the count of every register the span `[at, end)` names. */
static void count_line(Names *names, const uint8_t *text, size_t at, size_t end, bool add, int delta) {
  for (size_t pos = at; pos < end;) {
    const uint8_t *pct = __builtin_memchr(text + pos, '%', end - pos);
    if (pct == NULL) {
      break;
    }
    const size_t start = (size_t)(pct - text) + 1;
    size_t stop = start;
    while (stop < end && name_byte(text[stop])) {
      stop++;
    }
    if (stop > start) {
      Name *entry = name_entry(names, text, start, stop - start, add);
      if (entry != NULL) {
        entry->count = (uint32_t)((int)entry->count + delta);
      }
    }
    pos = stop;
  }
}

/* Takes the line `[at, end)` out of the counts and queues each register it leaves named only by its own definition. */
static void drop_line(Names *names, const uint8_t *text, size_t at, size_t end, size_t *queue, size_t *queued) {
  for (size_t pos = at; pos < end;) {
    const uint8_t *pct = __builtin_memchr(text + pos, '%', end - pos);
    if (pct == NULL) {
      break;
    }
    const size_t start = (size_t)(pct - text) + 1;
    size_t stop = start;
    while (stop < end && name_byte(text[stop])) {
      stop++;
    }
    if (stop > start) {
      Name *entry = name_entry(names, text, start, stop - start, false);
      if (entry != NULL && --entry->count == 1 && entry->line != 0) {
        queue[(*queued)++] = (size_t)(entry - names->entries);
      }
    }
    pos = stop;
  }
}

static bool starts(const uint8_t *text, size_t at, size_t end, const char *prefix, size_t len) {
  return at + len <= end && __builtin_memcmp(text + at, prefix, len) == 0;
}

#define STARTS(text, at, end, lit) starts((text), (at), (end), (lit), sizeof(lit) - 1)

/* The register a line `  %name = <operation> ...` defines when the operation has no effect, else false. */
static bool pure_definition(const uint8_t *text, size_t at, size_t end, size_t *name, size_t *name_len) {
  if (!STARTS(text, at, end, "  %")) {
    return false;
  }
  *name = at + 3;
  size_t stop = *name;
  while (stop < end && name_byte(text[stop])) {
    stop++;
  }
  *name_len = stop - *name;
  if (*name_len == 0 || !STARTS(text, stop, end, " = ") || stop + 3 >= end) {
    return false;
  }
  const size_t op = stop + 3;
  switch (text[op]) {
  case 'a':
    return STARTS(text, op, end, "add ") || STARTS(text, op, end, "and ") || STARTS(text, op, end, "ashr ");
  case 'g':
    return STARTS(text, op, end, "getelementptr ");
  case 'i':
    return STARTS(text, op, end, "icmp ") || STARTS(text, op, end, "inttoptr ");
  case 'l':
    return STARTS(text, op, end, "load i") || STARTS(text, op, end, "load ptr") ||
           STARTS(text, op, end, "load double") || STARTS(text, op, end, "load float") ||
           STARTS(text, op, end, "lshr ");
  case 'm':
    return STARTS(text, op, end, "mul ");
  case 'o':
    return STARTS(text, op, end, "or ");
  case 'p':
    return STARTS(text, op, end, "ptrtoint ") || STARTS(text, op, end, "phi ");
  case 's':
    return STARTS(text, op, end, "sub ") || STARTS(text, op, end, "shl ") || STARTS(text, op, end, "sext ") ||
           STARTS(text, op, end, "select ");
  case 't':
    return STARTS(text, op, end, "trunc ");
  case 'x':
    return STARTS(text, op, end, "xor ");
  case 'z':
    return STARTS(text, op, end, "zext ");
  default:
    return false;
  }
}

void emit_drop_dead_definitions(MsStrBuild *body) {
  const MsSpan span = ms_strbuild_span(body);
  const uint8_t *text = span.ptr;
  size_t lines = 1;
  size_t mentions = 0; /* the `%` signs: no more names than these are ever added */
  for (size_t at = 0; at < span.len; at++) {
    lines += text[at] == '\n' ? 1 : 0;
    mentions += text[at] == '%' ? 1 : 0;
  }
  Names names = {.entries = ms_alloc((mentions + 1) * sizeof(Name)), .mask = 1};
  while (names.mask < mentions * 2 + 2) {
    names.mask <<= 1;
  }
  names.index = ms_alloc(names.mask * sizeof(uint32_t));
  __builtin_memset(names.index, 0xff, names.mask * sizeof(uint32_t));
  names.mask -= 1;
  count_line(&names, text, 0, span.len, true, 1);
  /* The pure definitions, each found once; those whose register nothing else names start the queue. */
  size_t *queue = ms_alloc((names.len + 1) * sizeof(size_t));
  size_t queued = 0;
  size_t number = 0;
  for (size_t at = 0; at < span.len; number++) {
    const uint8_t *newline = __builtin_memchr(text + at, '\n', span.len - at);
    const size_t end = newline == NULL ? span.len : (size_t)(newline - text);
    size_t name = 0;
    size_t name_len = 0;
    if (pure_definition(text, at, end, &name, &name_len)) {
      Name *entry = name_entry(&names, text, name, name_len, false);
      if (entry != NULL && entry->line == 0) {
        entry->line = (uint32_t)number + 1;
        entry->def_at = at;
        entry->def_end = end;
        if (entry->count == 1) {
          queue[queued++] = (size_t)(entry - names.entries);
        }
      }
    }
    at = end + 1;
  }
  bool *dead = ms_alloc_zeroed(lines + 1);
  size_t dropped = 0;
  while (queued > 0) {
    const Name *entry = &names.entries[queue[--queued]];
    dead[entry->line - 1] = true;
    dropped++;
    drop_line(&names, text, entry->def_at, entry->def_end, queue, &queued);
  }
  if (dropped != 0) {
    MsStrBuild out = ms_strbuild_new();
    ms_list_reserve(&out.bytes, 1, span.len);
    number = 0;
    for (size_t at = 0; at < span.len; number++) {
      const uint8_t *newline = __builtin_memchr(text + at, '\n', span.len - at);
      const size_t end = newline == NULL ? span.len : (size_t)(newline - text);
      if (!dead[number]) {
        ms_strbuild_append(&out, ms_span_of(text + at, end - at));
        if (newline != NULL) {
          ms_strbuild_append_byte(&out, '\n');
        }
      }
      at = end + 1;
    }
    ms_strbuild_free(body);
    *body = out;
  }
  ms_free(dead);
  ms_free(queue);
  ms_free(names.entries);
  ms_free(names.index);
}
