#include "compiler/emit/emit_cx.h"

#include "base/alloc.h"
#include "base/hash.h"
#include "compiler/mir/mir_analysis.h"
#include <stdio.h>

/* ---- shared text scanners ---- */

static const uint8_t NAME_BYTE[256] = {
    ['.'] = 1, ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1, ['4'] = 1, ['5'] = 1, ['6'] = 1, ['7'] = 1, ['8'] = 1,
    ['9'] = 1, ['A'] = 1, ['B'] = 1, ['C'] = 1, ['D'] = 1, ['E'] = 1, ['F'] = 1, ['G'] = 1, ['H'] = 1, ['I'] = 1,
    ['J'] = 1, ['K'] = 1, ['L'] = 1, ['M'] = 1, ['N'] = 1, ['O'] = 1, ['P'] = 1, ['Q'] = 1, ['R'] = 1, ['S'] = 1,
    ['T'] = 1, ['U'] = 1, ['V'] = 1, ['W'] = 1, ['X'] = 1, ['Y'] = 1, ['Z'] = 1, ['_'] = 1, ['a'] = 1, ['b'] = 1,
    ['c'] = 1, ['d'] = 1, ['e'] = 1, ['f'] = 1, ['g'] = 1, ['h'] = 1, ['i'] = 1, ['j'] = 1, ['k'] = 1, ['l'] = 1,
    ['m'] = 1, ['n'] = 1, ['o'] = 1, ['p'] = 1, ['q'] = 1, ['r'] = 1, ['s'] = 1, ['t'] = 1, ['u'] = 1, ['v'] = 1,
    ['w'] = 1, ['x'] = 1, ['y'] = 1, ['z'] = 1,
};

static inline bool name_byte(uint8_t byte) { return NAME_BYTE[byte] != 0; }
static inline bool num_or_name(uint8_t byte) { return NAME_BYTE[byte] != 0 || byte == '-'; }

static size_t name_end(const uint8_t *text, size_t at, size_t limit) {
  while (at < limit && name_byte(text[at])) at++;
  return at;
}

static size_t line_end(const uint8_t *text, size_t at, size_t limit) {
  const uint8_t *nl = __builtin_memchr(text + at, '\n', limit - at);
  return nl == NULL ? limit : (size_t)(nl - text);
}

static bool starts(const uint8_t *text, size_t at, size_t end, const char *prefix, size_t len) {
  return at + len <= end && __builtin_memcmp(text + at, prefix, len) == 0;
}

#define STARTS(text, at, end, lit) starts((text), (at), (end), (lit), sizeof(lit) - 1)

/* ---- 32-bit wrapped recurrences ---- */

static bool is_mask32(const EmitCx *cx, MirValue value) {
  if (!cx->is_iconst[value]) return false;
  const int64_t mask = cx->iconst[value];
  return mask >= 0xFFFF && mask <= UINT32_MAX && (mask & (mask + 1)) == 0;
}

static bool fits_32(const EmitCx *cx, const MirInst *def, bool *masked) {
  if (def == NULL) return false;
  if (def->op == MOP_IConst) return def->imm.i >= 0 && def->imm.i <= UINT32_MAX;
  if (def->op != MOP_And) return false;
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

static bool reads_low(const EmitCx *cx, const MirInst *inst) {
  if (low_operation(inst->op) == NULL || inst->nargs != 2) return false;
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

static void plan_low(EmitCx *cx, MsArena *arena) {
  const MirFunc *func = cx->func;
  LowScan scan = {MS_ARENA_NEW_ARRAY(arena, bool, (size_t)func->values.len + 1), true};
  bool any = false;
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t at = 0; at < data->insts.len; at++) {
      const MirInst *inst = &data->insts.ptr[at];
      if (inst->res != MIR_NONE && low_operation(inst->op) != NULL && inst->nargs == 2 &&
          func->values.ptr[inst->res] == MIR_INT) {
        scan.low[inst->res] = any = true;
      }
    }
  }
  cx->low = any ? scan.low : NULL;
  while (any && scan.changed) {
    scan.changed = false;
    for (uint32_t b = 0; b < func->blocks.len; b++) {
      const MirBlockData *data = &func->blocks.ptr[b];
      for (uint32_t at = 0; at < data->insts.len; at++) {
        const MirInst *inst = &data->insts.ptr[at];
        if (inst->res != MIR_NONE && low_operation(inst->op) != NULL && inst->nargs == 2 && reads_low(cx, inst)) {
          continue;
        }
        for (uint32_t arg = 0; arg < inst->nargs; arg++) forbid_low(&scan, inst->args[arg]);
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
  bool *wrapped = MS_ARENA_NEW_ARRAY(arena, bool, count);
  for (uint32_t b = 0; b < func->blocks.len; b++) {
    const MirBlockData *data = &func->blocks.ptr[b];
    for (uint32_t at = 0; at < data->insts.len; at++) {
      if (data->insts.ptr[at].res != MIR_NONE) def[data->insts.ptr[at].res] = &data->insts.ptr[at];
    }
    for (uint32_t index = 0; b != 0 && index < data->params.len; index++) {
      const MirValue param = data->params.ptr[index].value;
      MsSpan leaves = emit_value_leaves(cx, param);
      narrow[param] = func->values.ptr[param] == MIR_INT && leaves.len == 1 && leaves.ptr[0] == MIR_LEAF_I64 &&
                      !emit_wide_held(cx, param) && cx->into_start[b + 1] > cx->into_start[b];
    }
  }
  for (bool changed = true; changed;) {
    changed = false;
    for (uint32_t b = 1; b < func->blocks.len; b++) {
      const MirBlockData *data = &func->blocks.ptr[b];
      for (uint32_t index = 0; index < data->params.len; index++) {
        const MirValue param = data->params.ptr[index].value;
        for (uint32_t at = cx->into_start[b]; narrow[param] && at < cx->into_start[b + 1]; at++) {
          const MirTarget *target = mir_term_target_const(&func->blocks.ptr[cx->into_from[at]].term, cx->into_edge[at]);
          const MirValue arg = target->args[index];
          bool masked = false;
          if (!narrow[arg] && !fits_32(cx, def[arg], &masked)) {
            narrow[param] = false;
            changed = true;
          }
          if (!wrapped[param] && (masked || (narrow[arg] && wrapped[arg]))) {
            wrapped[param] = changed = true;
          }
        }
      }
    }
  }
  for (uint32_t v = 0; v < count; v++) narrow[v] = narrow[v] && wrapped[v];
  cx->narrow = narrow;
}

void emit_narrow_edges(EmitCx *cx, const MirTerm *term, uint32_t from) {
  if (cx->narrow == NULL) return;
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
  const char *op = low_operation(inst->op);
  if (cx->low[inst->res]) {
    ms_strbuild_printf(cx->out, "  %%v%u.n = %s i32 %s, %s\n", inst->res, op, a, b);
  } else {
    ms_strbuild_printf(cx->out, "  %%v%u.a = and i32 %s, %s\n  %%v%u = zext i32 %%v%u.a to i64\n",
                       inst->res, a, b, inst->res, inst->res);
  }
  return true;
}

/* ---- identity copy, constant, address round-trip and trivial phi forwarding ---- */

typedef enum CopyKind { KIND_COPY, KIND_ADDRESS, KIND_CAST, KIND_PHI, KIND_OFFSET } CopyKind;

typedef struct Copy {
  size_t name, name_len, value, value_len, line, second, second_len, gep_base, gep_base_len;
  int64_t gep_offset;
  CopyKind kind;
  bool constant, resolved, second_reg, gep;
} Copy;

typedef struct CopyTable {
  Copy *copies;
  size_t len, mask;
  uint32_t *index;
} CopyTable;

typedef struct Line {
  const uint8_t *text;
  size_t at, end, full;
} Line;

static MsSpan slice_of(const uint8_t *text, size_t at, size_t len) { return ms_span_of(text + at, len); }
static bool line_has(const Line *l, size_t at, const char *p) {
  return at <= l->end && ms_span_starts_with_text(slice_of(l->text, at, l->end - at), p);
}
static bool same_slice(const uint8_t *t, size_t a, size_t al, size_t b, size_t bl) {
  return ms_span_equal(slice_of(t, a, al), slice_of(t, b, bl));
}
static bool second_is(const Line *l, size_t at, const char *second) {
  const size_t end = at + 2 + ms_span_of_text(second).len;
  return line_has(l, at, ", ") && line_has(l, at + 2, second) && (end == l->end || l->text[end] == ',');
}
static bool same_literal(const Line *l, const Copy *c, const char *lit) {
  return ms_span_equal(slice_of(l->text, c->value, c->value_len), ms_span_of_text(lit));
}

static bool is_integer(const uint8_t *text, size_t at, size_t len) {
  size_t digits = 0;
  for (size_t i = 0; i < len; i++) {
    const bool digit = text[at + i] >= '0' && text[at + i] <= '9';
    if (!digit && !(i == 0 && text[at + i] == '-')) return false;
    digits += digit ? 1 : 0;
  }
  return digits != 0;
}

static size_t read_first(const Line *line, size_t at, Copy *copy) {
  copy->constant = line->text[at] != '%';
  copy->value = copy->constant ? at : at + 1;
  size_t stop = copy->value;
  while (stop < line->end && num_or_name(line->text[stop])) stop++;
  copy->value_len = stop - copy->value;
  return stop;
}

static bool parse_copy(const Line *line, Copy *copy) {
  if (!line_has(line, line->at, "  %")) return false;
  copy->name = line->at + 3;
  copy->name_len = name_end(line->text, copy->name, line->end) - copy->name;
  copy->kind = KIND_COPY;
  copy->resolved = true;
  copy->line = line->at;
  size_t at = copy->name + copy->name_len;
  static const char *const heads[2][4] = {
      {" = or i64 ", " = or i32 ", " = or i16 ", " = or i8 "},
      {" = add i64 ", " = add i32 ", " = add i16 ", " = add i8 "},
  };
  for (size_t type = 0; type < 4; type++) {
    for (int op = 0; op < 2; op++) {
      if (!line_has(line, at, heads[op][type])) continue;
      const size_t stop = read_first(line, at + ms_span_of_text(heads[op][type]).len, copy);
      if (op == 1 && copy->constant && copy->value_len == 1 && line->text[copy->value] == '0' && line_has(line, stop, ", ")) {
        size_t end = stop + 2;
        while (end < line->end && num_or_name(line->text[end])) end++;
        if (end == line->end && is_integer(line->text, stop + 2, end - stop - 2)) {
          copy->value = stop + 2;
          copy->value_len = end - stop - 2;
          return true;
        }
      }
      if (copy->value_len == 0 || !second_is(line, stop, "0")) return false;
      return op == 0 ? !copy->constant : (copy->constant && is_integer(line->text, copy->value, copy->value_len));
    }
  }
  if (line_has(line, at, " = or i1 ")) {
    const size_t stop = read_first(line, at + 9, copy);
    if (copy->value_len == 0) return false;
    if (!copy->constant) return second_is(line, stop, "false");
    if (!same_literal(line, copy, "false")) return false;
    const bool one = second_is(line, stop, "true");
    copy->value = stop + 2;
    copy->value_len = one ? 4 : 5;
    return one || second_is(line, stop, "false");
  }
  if (line_has(line, at, " = fadd double ")) {
    const size_t stop = read_first(line, at + 15, copy);
    if (copy->value_len == 0) return false;
    if (!copy->constant) return second_is(line, stop, "-0.0");
    return same_literal(line, copy, "0.0") ? second_is(line, stop, "0.0")
                                           : (line->text[copy->value] != '-' && second_is(line, stop, "-0.0"));
  }
  return false;
}

static bool parse_other(const Line *line, Copy *copy) {
  if (!line_has(line, line->at, "  %")) return false;
  copy->name = line->at + 3;
  copy->name_len = name_end(line->text, copy->name, line->end) - copy->name;
  const size_t at = copy->name + copy->name_len;
  copy->line = line->at;
  copy->resolved = copy->constant = false;
  if (copy->name_len == 0) return false;
  if (line_has(line, at, " = ptrtoint ptr %") || line_has(line, at, " = inttoptr i64 %")) {
    const bool is_ptr = line->text[at + 3] == 'p';
    copy->kind = is_ptr ? KIND_ADDRESS : KIND_CAST;
    copy->value = at + 17;
    copy->value_len = name_end(line->text, copy->value, line->end) - copy->value;
    return copy->value_len != 0 && line_has(line, copy->value + copy->value_len, is_ptr ? " to i64" : " to ptr");
  }
  if (line_has(line, at, " = phi ")) {
    copy->kind = KIND_PHI;
    return true;
  }
  if (line_has(line, at, " = add i64 %")) {
    copy->kind = KIND_OFFSET;
    copy->value = at + 12;
    copy->value_len = name_end(line->text, copy->value, line->end) - copy->value;
    size_t stop = copy->value + copy->value_len;
    if (copy->value_len == 0 || !line_has(line, stop, ", ")) return false;
    stop += 2;
    copy->second_reg = stop < line->end && line->text[stop] == '%';
    copy->second = copy->second_reg ? stop + 1 : stop;
    size_t end = copy->second;
    while (end < line->end && num_or_name(line->text[end])) end++;
    copy->second_len = end - copy->second;
    return copy->second_len != 0 && end == line->end;
  }
  return false;
}

static Line line_at(const uint8_t *text, size_t at, size_t limit) {
  Line line = {text, at, line_end(text, at, limit), 0};
  line.full = line.end;
  size_t digits = line.end;
  while (digits > at && text[digits - 1] >= '0' && text[digits - 1] <= '9') digits--;
  static const char suffix[] = ", !dbg !";
  const size_t size = sizeof suffix - 1;
  if (digits < line.end && digits >= at + size && __builtin_memcmp(text + digits - size, suffix, size) == 0) {
    line.end = digits - size;
  }
  return line;
}

static bool may_define(const Line *line) {
  if (!line_has(line, line->at, "  %")) return false;
  const size_t at = name_end(line->text, line->at + 3, line->end);
  if (!line_has(line, at, " = ") || at + 3 >= line->end) return false;
  const uint8_t op = line->text[at + 3];
  return op == 'o' || op == 'a' || op == 'f' || op == 'p' || op == 'i';
}

static Copy *find_entry(const CopyTable *t, const uint8_t *text, size_t at, size_t len) {
  size_t slot = ms_hash_span(ms_span_of(text + at, len)) & t->mask;
  while (t->index[slot] != UINT32_MAX) {
    Copy *c = &t->copies[t->index[slot]];
    if (c->name_len == len && same_slice(text, c->name, len, at, len)) return c;
    slot = (slot + 1) & t->mask;
  }
  return NULL;
}

static void insert_copy(CopyTable *t, const uint8_t *text, const Copy *copy) {
  size_t slot = ms_hash_span(ms_span_of(text + copy->name, copy->name_len)) & t->mask;
  while (t->index[slot] != UINT32_MAX) slot = (slot + 1) & t->mask;
  t->copies[t->len] = *copy;
  t->index[slot] = (uint32_t)t->len++;
}

static Copy resolve_copy(const CopyTable *t, const uint8_t *text, size_t at, size_t len) {
  Copy r = {.value = at, .value_len = len};
  for (size_t hops = 0; hops <= t->len && !r.constant; hops++) {
    const Copy *c = find_entry(t, text, r.value, r.value_len);
    if (c == NULL || c->kind == KIND_ADDRESS || !c->resolved) break;
    r.value = c->value;
    r.value_len = c->value_len;
    r.constant = c->constant;
  }
  return r;
}

static bool single_incoming(const CopyTable *t, const Line *line, Copy *self) {
  const uint8_t *text = line->text;
  size_t at = self->name + self->name_len;
  while (at < line->end && text[at] != '[') at++;
  Copy only = {0};
  bool found = false;
  while (at < line->end && text[at] == '[') {
    at += 2;
    Copy op = {.value = at, .constant = text[at] != '%'};
    size_t stop = at;
    if (!op.constant) {
      op.value = ++at;
      stop = name_end(text, at, line->end);
      op = resolve_copy(t, text, op.value, stop - at);
    } else {
      while (stop < line->end && text[stop] != ',') stop++;
      op.value_len = stop - at;
    }
    if (op.constant || op.value_len != self->name_len || !same_slice(text, op.value, op.value_len, self->name, self->name_len)) {
      if (found && (only.constant != op.constant || !same_slice(text, only.value, only.value_len, op.value, op.value_len))) {
        return false;
      }
      only = op;
      found = true;
    }
    while (stop < line->end && text[stop] != ']') stop++;
    at = stop + 1;
    if (!line_has(line, at, ", [")) break;
    at += 2;
  }
  if (!found) return false;
  self->value = only.value;
  self->value_len = only.value_len;
  self->constant = only.constant;
  return true;
}

static bool parse_offset(const uint8_t *text, size_t at, size_t len, int64_t *out) {
  if (!is_integer(text, at, len)) return false;
  int64_t val = 0;
  const bool neg = text[at] == '-';
  for (size_t i = neg ? 1 : 0; i < len; i++) {
    if (val > INT64_MAX / 10 - 1) return false;
    val = val * 10 + (text[at + i] - '0');
  }
  *out = neg ? -val : val;
  return true;
}

static bool address_plus(const CopyTable *t, const uint8_t *text, Copy *cast) {
  Copy at = resolve_copy(t, text, cast->value, cast->value_len);
  int64_t total = 0;
  for (int hops = 0; hops < 16 && !at.constant; hops++) {
    const Copy *e = find_entry(t, text, at.value, at.value_len);
    if (e == NULL) return false;
    if (e->kind == KIND_ADDRESS) {
      cast->gep_base = e->value;
      cast->gep_base_len = e->value_len;
      cast->gep_offset = total;
      return true;
    }
    if (e->kind != KIND_OFFSET) return false;
    int64_t step = 0;
    if (e->second_reg) {
      const Copy second = resolve_copy(t, text, e->second, e->second_len);
      if (!second.constant || !parse_offset(text, second.value, second.value_len, &step)) return false;
    } else if (!parse_offset(text, e->second, e->second_len, &step)) {
      return false;
    }
    total += step;
    at = resolve_copy(t, text, e->value, e->value_len);
  }
  return false;
}

static bool forward_round(CopyTable *t, const uint8_t *text, size_t size) {
  bool changed = false;
  for (size_t i = 0; i < t->len; i++) {
    Copy *c = &t->copies[i];
    if (c->resolved || c->kind == KIND_COPY || c->kind == KIND_ADDRESS || c->kind == KIND_OFFSET) continue;
    if (c->kind == KIND_CAST) {
      const Copy src = resolve_copy(t, text, c->value, c->value_len);
      const Copy *addr = src.constant ? NULL : find_entry(t, text, src.value, src.value_len);
      if (addr != NULL && addr->kind == KIND_ADDRESS) {
        c->value = addr->value;
        c->value_len = addr->value_len;
        c->resolved = changed = true;
      } else if (!c->gep && address_plus(t, text, c)) {
        c->gep = true;
      }
      continue;
    }
    const Line line = line_at(text, c->line, size);
    Copy single = *c;
    if (single_incoming(t, &line, &single)) {
      c->value = single.value;
      c->value_len = single.value_len;
      c->constant = single.constant;
      c->resolved = changed = true;
    }
  }
  return changed;
}

void emit_forward_copies(MsStrBuild *body) {
  const MsSpan span = ms_strbuild_span(body);
  const uint8_t *text = span.ptr;
  size_t lines = 1;
  for (const uint8_t *nl = __builtin_memchr(text, '\n', span.len); nl != NULL;
       nl = __builtin_memchr(nl + 1, '\n', span.len - (size_t)(nl + 1 - text))) {
    lines++;
  }
  CopyTable t = {.copies = ms_alloc(lines * sizeof(Copy)), .mask = 1};
  while (t.mask < lines * 2) t.mask <<= 1;
  t.index = ms_alloc(t.mask * sizeof(uint32_t));
  __builtin_memset(t.index, 0xff, t.mask * sizeof(uint32_t));
  t.mask -= 1;
  for (size_t at = 0; at < span.len;) {
    const Line line = line_at(text, at, span.len);
    Copy copy = {0};
    if (may_define(&line) && (parse_copy(&line, &copy) || parse_other(&line, &copy))) insert_copy(&t, text, &copy);
    at = line.full + 1;
  }
  for (int round = 0; round < 16 && forward_round(&t, text, span.len); round++) {}
  bool any_change = false;
  for (size_t i = 0; i < t.len && !any_change; i++) any_change = t.copies[i].resolved || t.copies[i].gep;
  if (any_change) {
    for (size_t i = 0; i < t.len; i++) {
      Copy *c = &t.copies[i];
      if (c->kind != KIND_ADDRESS && c->resolved && !c->constant) {
        const Copy dst = resolve_copy(&t, text, c->value, c->value_len);
        c->value = dst.value;
        c->value_len = dst.value_len;
        c->constant = dst.constant;
      }
    }
    MsStrBuild out = ms_strbuild_new();
    ms_list_reserve(&out.bytes, 1, span.len);
    for (size_t at = 0; at < span.len;) {
      const Line line = line_at(text, at, span.len);
      const Copy *def = may_define(&line) ? find_entry(&t, text, line.at + 3, name_end(text, line.at + 3, line.end) - (line.at + 3)) : NULL;
      if (def != NULL && def->line != line.at) def = NULL;
      if (def != NULL && def->kind != KIND_ADDRESS && def->resolved) {
        at = line.full + 1;
        continue;
      }
      if (def != NULL && def->kind == KIND_CAST && def->gep) {
        const Copy base = resolve_copy(&t, text, def->gep_base, def->gep_base_len);
        ms_strbuild_printf(&out, "  %%%.*s = getelementptr i8, ptr %%%.*s, i64 %lld", (int)def->name_len,
                           text + def->name, (int)base.value_len, text + base.value, (long long)def->gep_offset);
      } else {
        for (size_t pos = line.at; pos < line.end;) {
          const uint8_t *pct = __builtin_memchr(text + pos, '%', line.end - pos);
          if (pct == NULL) {
            ms_strbuild_append(&out, slice_of(text, pos, line.end - pos));
            break;
          }
          const size_t pct_at = (size_t)(pct - text);
          if (pct_at > pos) ms_strbuild_append(&out, slice_of(text, pos, pct_at - pos));
          const size_t start = pct_at + 1, length = name_end(text, start, line.end) - start;
          const Copy *c = find_entry(&t, text, start, length);
          if (c != NULL && c->kind != KIND_ADDRESS && c->resolved) {
            if (!c->constant) ms_strbuild_append_byte(&out, '%');
            ms_strbuild_append(&out, slice_of(text, c->value, c->value_len));
          } else {
            ms_strbuild_append(&out, slice_of(text, pct_at, 1 + length));
          }
          pos = start + length;
        }
      }
      ms_strbuild_append(&out, ms_span_of(text + line.end, line.full - line.end));
      ms_strbuild_append_byte(&out, '\n');
      at = line.full + 1;
    }
    ms_strbuild_free(body);
    *body = out;
  }
  ms_free(t.copies);
  ms_free(t.index);
}

/* ---- dead pure definitions ---- */

typedef struct Name {
  size_t at, len, def_at, def_end;
  uint32_t count, line;
} Name;

typedef struct Names {
  Name *entries;
  uint32_t *index;
  size_t mask, len;
} Names;

static Name *name_entry(Names *names, const uint8_t *text, size_t at, size_t len, bool add) {
  size_t slot = ms_hash_span(ms_span_of(text + at, len)) & names->mask;
  while (names->index[slot] != UINT32_MAX) {
    Name *e = &names->entries[names->index[slot]];
    if (e->len == len && __builtin_memcmp(text + e->at, text + at, len) == 0) return e;
    slot = (slot + 1) & names->mask;
  }
  if (!add) return NULL;
  names->entries[names->len] = (Name){.at = at, .len = len};
  names->index[slot] = (uint32_t)names->len++;
  return &names->entries[names->len - 1];
}

static void scan_names(Names *names, const uint8_t *text, size_t at, size_t end, bool add, size_t *queue, size_t *queued) {
  for (size_t pos = at; pos < end;) {
    const uint8_t *pct = __builtin_memchr(text + pos, '%', end - pos);
    if (pct == NULL) break;
    const size_t start = (size_t)(pct - text) + 1, stop = name_end(text, start, end);
    if (stop > start) {
      Name *e = name_entry(names, text, start, stop - start, add);
      if (e != NULL) {
        if (queue == NULL) e->count++;
        else if (--e->count == 1 && e->line != 0) queue[(*queued)++] = (size_t)(e - names->entries);
      }
    }
    pos = stop;
  }
}

static bool pure_definition(const uint8_t *text, size_t at, size_t end, size_t *name, size_t *name_len) {
  if (!STARTS(text, at, end, "  %")) return false;
  *name = at + 3;
  const size_t stop = name_end(text, *name, end);
  *name_len = stop - *name;
  if (*name_len == 0 || !STARTS(text, stop, end, " = ") || stop + 3 >= end) return false;
  const size_t op = stop + 3;
  switch (text[op]) {
  case 'a': return STARTS(text, op, end, "add ") || STARTS(text, op, end, "and ") || STARTS(text, op, end, "ashr ");
  case 'g': return STARTS(text, op, end, "getelementptr ");
  case 'i': return STARTS(text, op, end, "icmp ") || STARTS(text, op, end, "inttoptr ");
  case 'l':
    return STARTS(text, op, end, "load i") || STARTS(text, op, end, "load ptr") ||
           STARTS(text, op, end, "load double") || STARTS(text, op, end, "load float") || STARTS(text, op, end, "lshr ");
  case 'm': return STARTS(text, op, end, "mul ");
  case 'o': return STARTS(text, op, end, "or ");
  case 'p': return STARTS(text, op, end, "ptrtoint ") || STARTS(text, op, end, "phi ");
  case 's': return STARTS(text, op, end, "sub ") || STARTS(text, op, end, "shl ") || STARTS(text, op, end, "sext ") || STARTS(text, op, end, "select ");
  case 't': return STARTS(text, op, end, "trunc ");
  case 'x': return STARTS(text, op, end, "xor ");
  case 'z': return STARTS(text, op, end, "zext ");
  default: return false;
  }
}

void emit_drop_dead_definitions(MsStrBuild *body) {
  const MsSpan span = ms_strbuild_span(body);
  const uint8_t *text = span.ptr;
  size_t lines = 1, mentions = 0;
  for (size_t at = 0; at < span.len; at++) {
    lines += text[at] == '\n';
    mentions += text[at] == '%';
  }
  Names names = {.entries = ms_alloc((mentions + 1) * sizeof(Name)), .mask = 1};
  while (names.mask < mentions * 2 + 2) names.mask <<= 1;
  names.index = ms_alloc(names.mask * sizeof(uint32_t));
  __builtin_memset(names.index, 0xff, names.mask * sizeof(uint32_t));
  names.mask -= 1;
  scan_names(&names, text, 0, span.len, true, NULL, NULL);
  size_t *queue = ms_alloc((names.len + 1) * sizeof(size_t)), queued = 0, number = 0;
  for (size_t at = 0; at < span.len; number++) {
    const size_t end = line_end(text, at, span.len);
    size_t name = 0, name_len = 0;
    if (pure_definition(text, at, end, &name, &name_len)) {
      Name *e = name_entry(&names, text, name, name_len, false);
      if (e != NULL && e->line == 0) {
        e->line = (uint32_t)number + 1;
        e->def_at = at;
        e->def_end = end;
        if (e->count == 1) queue[queued++] = (size_t)(e - names.entries);
      }
    }
    at = end + 1;
  }
  bool *dead = ms_alloc_zeroed(lines + 1);
  size_t dropped = 0;
  while (queued > 0) {
    const Name *e = &names.entries[queue[--queued]];
    dead[e->line - 1] = true;
    dropped++;
    scan_names(&names, text, e->def_at, e->def_end, false, queue, &queued);
  }
  if (dropped != 0) {
    MsStrBuild out = ms_strbuild_new();
    ms_list_reserve(&out.bytes, 1, span.len);
    number = 0;
    for (size_t at = 0; at < span.len; number++) {
      const size_t end = line_end(text, at, span.len);
      if (!dead[number]) {
        ms_strbuild_append(&out, ms_span_of(text + at, end - at));
        if (end < span.len) ms_strbuild_append_byte(&out, '\n');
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
