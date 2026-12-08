#include "compiler/emit/emit_cx.h"

#include "base/alloc.h"
#include <stdio.h>
#include <string.h>

typedef enum AsmFormat { ASM_ELF, ASM_MACHO, ASM_COFF } AsmFormat;

typedef struct AsmFunc {
  bool found, ended, fresh;
  uint32_t first, count;
  MsSpan label;
} AsmFunc;

MS_LIST_DEFINE(AsmRangeList, asm_range_list, MirCodeRange)
MS_LIST_DEFINE(AsmOrderList, asm_order_list, uint32_t)

typedef struct AsmScan {
  AsmFormat format;
  const MirModule *module;
  const MirCgu *cgu;
  const MirTableInfo *info;
  uint32_t nfuncs;
  MsArena *arena;
  MsNames symbols;
  uint32_t *by_symbol;
  AsmFunc *funcs;
  AsmRangeList ranges;
  AsmOrderList order;
  uint32_t next_label, current;
  bool skipping;
  MsStrBuild out;
} AsmScan;

enum { MD_UNIT = 0, MD_FILE = 1, MD_FLAGS = 2, MD_NO_TYPES = 3, MD_TYPE = 4, MD_FIRST = 5 };

void emit_debug_init(EmitDebug *debug) {
  *debug = (EmitDebug){.nodes = ms_strbuild_new(), .next = MD_FIRST, .func_file = MIR_NONE};
}

void emit_debug_free(EmitDebug *debug) {
  ms_free(debug->file_nodes);
  ms_free(debug->block_nodes);
  ms_strbuild_free(&debug->nodes);
}

static uint32_t file_node(const EmitCx *cx, uint32_t file) {
  EmitDebug *debug = cx->debug;
  if (file >= debug->nfiles) return MD_FILE;
  if (debug->file_nodes[file] == 0) {
    debug->file_nodes[file] = debug->next++;
    ms_strbuild_printf(&debug->nodes, "!%u = !DIFile(filename: \"", debug->file_nodes[file]);
    emit_append_escaped(&debug->nodes, cx->module->files.ptr[file]);
    ms_strbuild_append_text(&debug->nodes, "\", directory: \"\")\n");
  }
  return debug->file_nodes[file];
}

static uint32_t scope_node(const EmitCx *cx, uint32_t file) {
  EmitDebug *debug = cx->debug;
  if (file >= debug->nfiles || file == debug->func_file) return debug->subprogram;
  if (debug->block_nodes[file] == 0) {
    debug->block_nodes[file] = debug->next++;
    ms_strbuild_printf(&debug->nodes, "!%u = !DILexicalBlockFile(scope: !%u, file: !%u, discriminator: 0)\n",
                       debug->block_nodes[file], debug->subprogram, file_node(cx, file));
  }
  return debug->block_nodes[file];
}

uint32_t emit_debug_subprogram(EmitCx *cx, uint32_t index) {
  EmitDebug *debug = cx->debug;
  const MirFunc *func = &cx->module->funcs.ptr[index];
  if (debug->file_nodes == NULL) {
    debug->nfiles = (uint32_t)cx->module->files.len;
    debug->file_nodes = ms_alloc_zeroed((debug->nfiles + 1) * sizeof(uint32_t));
    debug->block_nodes = ms_alloc_zeroed((debug->nfiles + 1) * sizeof(uint32_t));
  } else {
    memset(debug->block_nodes, 0, (debug->nfiles + 1) * sizeof(uint32_t));
  }
  debug->subprogram = debug->next++;
  debug->cached = 0;
  debug->func_file = func->loc.file;
  const uint32_t file = file_node(cx, func->loc.file);
  ms_strbuild_printf(&debug->nodes, "!%u = distinct !DISubprogram(name: \"", debug->subprogram);
  emit_append_escaped(&debug->nodes, ms_names_span(&cx->module->names, func->display != MS_NAME_EMPTY ? func->display : func->name));
  ms_strbuild_printf(&debug->nodes,
                     "\", scope: !%u, file: !%u, line: %u, type: !%u, scopeLine: %u, spFlags: DISPFlagDefinition, "
                     "unit: !%u)\n",
                     file, file, func->loc.line, MD_TYPE, func->loc.line, MD_UNIT);
  return debug->subprogram;
}

static uint32_t location_node(EmitDebug *debug, uint32_t line, uint32_t column, uint32_t scope) {
  if (column > UINT16_MAX) column = 0;
  if (debug->cached != 0 && debug->cached_line == line && debug->cached_column == column && debug->cached_scope == scope) {
    return debug->cached;
  }
  debug->cached = debug->next++;
  debug->cached_line = line;
  debug->cached_column = column;
  debug->cached_scope = scope;
  ms_strbuild_printf(&debug->nodes, "!%u = !DILocation(line: %u, column: %u, scope: !%u)\n", debug->cached, line,
                     column, scope);
  return debug->cached;
}

static bool is_instruction(MsSpan line) {
  return line.len > 2 && line.ptr[0] == ' ' && line.ptr[1] == ' ' && line.ptr[2] != ' ' &&
         line.ptr[line.len - 1] != '[';
}

static void tag_text(MsStrBuild *out, size_t from, uint32_t node) {
  const size_t len = ms_strbuild_span(out).len - from;
  uint8_t stack[512];
  MsStrBuild heap = {0};
  const uint8_t *buf = stack;
  if (len <= sizeof stack) {
    __builtin_memcpy(stack, ms_strbuild_span(out).ptr + from, len);
  } else {
    heap = ms_strbuild_new();
    ms_strbuild_append(&heap, ms_span_of(ms_strbuild_span(out).ptr + from, len));
    buf = ms_strbuild_span(&heap).ptr;
  }
  out->bytes.len = from;
  for (size_t start = 0; start < len;) {
    size_t end = start;
    while (end < len && buf[end] != '\n') end++;
    MsSpan line = ms_span_of(buf + start, end - start);
    ms_strbuild_append(out, line);
    if (is_instruction(line)) ms_strbuild_printf(out, ", !dbg !%u", node);
    if (end < len) ms_strbuild_append_byte(out, '\n');
    start = end + 1;
  }
  if (len > sizeof stack) ms_strbuild_free(&heap);
}

void emit_debug_place(EmitCx *cx, size_t from, MirLoc loc) {
  if (cx->debug == NULL || ms_strbuild_length(cx->out) == from) return;
  bool known = !mir_loc_none(loc) && loc.line != 0;
  uint32_t line = known ? loc.line : cx->body_line;
  uint32_t scope = known && loc.scope != 0 ? cx->scope_base + loc.scope : cx->body_scope;
  const uint32_t file = known && loc.file != MIR_NONE ? loc.file : cx->debug->func_file;
  tag_text(cx->out, from, location_node(cx->debug, line, scope, scope_node(cx, file)));
}

static uint32_t basic_type(EmitCx *cx, MirTy ty) {
  const char *name = NULL;
  uint32_t bits = 0, encoding = 0;
  if (!mir_debug_scalar(cx->module, ty, &name, &bits, &encoding)) return 0;
  const uint32_t kind = mir_ty_data(cx->module, ty)->kind;
  EmitDebug *debug = cx->debug;
  if (debug->basic_types[kind] == 0) {
    debug->basic_types[kind] = debug->next++;
    ms_strbuild_printf(&debug->nodes, "!%u = !DIBasicType(name: \"%s\", size: %u, encoding: %u)\n",
                       debug->basic_types[kind], name, bits, encoding);
  }
  return debug->basic_types[kind];
}

void emit_debug_params(EmitCx *cx) {
  EmitDebug *debug = cx->debug;
  const MirFunc *func = cx->func;
  if (debug == NULL) return;
  for (size_t at = 0; at < func->names.len; at++) {
    const MirNamedValue *named = &func->names.ptr[at];
    uint32_t arg = 0;
    for (uint32_t param = 0; param < func->nparams && arg == 0; param++) {
      arg = func->blocks.ptr[0].params.ptr[param].value == named->value ? param + 1 : 0;
    }
    const MirTy ty = arg == 0 ? MIR_NONE : func->params[arg - 1].ty;
    if (arg == 0 || !named->param || named->scope != 0 || emit_is_indirect(cx, ty)) continue;
    const MsSpan leaves = emit_leaves(cx, ty);
    const uint32_t type = leaves.len == 1 ? basic_type(cx, ty) : 0;
    if (type == 0) continue;
    const uint32_t variable = debug->next++, line = func->loc.line;
    ms_strbuild_printf(&debug->nodes, "!%u = !DILocalVariable(name: \"", variable);
    emit_append_escaped(&debug->nodes, ms_names_span(&cx->module->names, named->name));
    ms_strbuild_printf(&debug->nodes, "\", arg: %u, scope: !%u, file: !%u, line: %u, type: !%u)\n", arg,
                       debug->subprogram, file_node(cx, func->loc.file), line, type);
    ms_strbuild_printf(cx->out, "  call void @llvm.dbg.value(metadata %s ", emit_leaf_type(leaves.ptr[0]));
    emit_name(cx, cx->out, named->value, 0);
    ms_strbuild_printf(cx->out, ", metadata !%u, metadata !DIExpression()), !dbg !%u\n", variable,
                       location_node(debug, line, cx->body_scope, debug->subprogram));
  }
}

void emit_debug_finish(const EmitCx *cx, MsSpan source) {
  EmitDebug *debug = cx->debug;
  MsStrBuild *out = cx->out;
  ms_strbuild_printf(out,
                     "\n!llvm.dbg.cu = !{!%u}\n!llvm.module.flags = !{!%u}\n"
                     "!%u = distinct !DICompileUnit(language: DW_LANG_C99, file: !%u, producer: \"ms\", "
                     "isOptimized: true, runtimeVersion: 0, emissionKind: FullDebug)\n"
                     "!%u = !DIFile(filename: \"",
                     MD_UNIT, MD_FLAGS, MD_UNIT, MD_FILE, MD_FILE);
  emit_append_escaped(out, source);
  ms_strbuild_printf(out,
                     "\", directory: \"\")\n!%u = !{i32 2, !\"Debug Info Version\", i32 3}\n!%u = !{}\n"
                     "!%u = !DISubroutineType(types: !%u)\n",
                     MD_FLAGS, MD_NO_TYPES, MD_TYPE, MD_NO_TYPES);
  ms_strbuild_append(out, ms_strbuild_span(&debug->nodes));
}

/* ---- assembly scanner ---- */

static const char *asm_local_prefix(AsmFormat format) { return format == ASM_MACHO ? "L" : ".L"; }

static void asm_scan_init_cgu(AsmScan *scan, MsArena *arena, AsmFormat format, const MirModule *module,
                              const MirCgu *cgu, const MirTableInfo *info) {
  const uint32_t count = cgu->nfuncs;
  *scan = (AsmScan){.format = format, .module = module, .cgu = cgu, .info = info, .nfuncs = count,
                    .arena = arena, .out = ms_strbuild_new(), .next_label = 1, .current = UINT32_MAX};
  ms_names_init(&scan->symbols);
  scan->funcs = MS_ARENA_NEW_ARRAY(arena, AsmFunc, (size_t)count + 1);
  for (uint32_t li = 0; li < count; li++) {
    (void)ms_names_intern(&scan->symbols, ms_names_span(&module->names, module->funcs.ptr[cgu->funcs[li]].name));
  }
  scan->by_symbol = MS_ARENA_NEW_ARRAY(arena, uint32_t, ms_names_count(&scan->symbols) + 1);
  for (uint32_t li = 0; li < count; li++) {
    MsName name = ms_names_intern(&scan->symbols, ms_names_span(&module->names, module->funcs.ptr[cgu->funcs[li]].name));
    scan->by_symbol[name] = li + 1;
  }
}

static MsSpan label_symbol(const AsmScan *scan, MsSpan line, MsSpan *exact) {
  size_t end = 0;
  bool quoted = false;
  while (end < line.len && (quoted || line.ptr[end] != ':')) {
    quoted = line.ptr[end] == '"' ? !quoted : quoted;
    end++;
  }
  if (end >= line.len || end == 0) return ms_span_of(NULL, 0);
  *exact = ms_span_of(line.ptr, end);
  MsSpan symbol = *exact;
  if (symbol.len >= 2 && symbol.ptr[0] == '"') symbol = ms_span_of(symbol.ptr + 1, symbol.len - 2);
  if (scan->format == ASM_MACHO && symbol.len > 0 && symbol.ptr[0] == '_') {
    symbol = ms_span_of(symbol.ptr + 1, symbol.len - 1);
  }
  return symbol;
}

static void start_function(AsmScan *scan, uint32_t index, MsSpan exact) {
  AsmFunc *func = &scan->funcs[index];
  if (func->found) return;
  func->found = true;
  func->label = ms_arena_copy(scan->arena, exact);
  func->first = (uint32_t)scan->ranges.len;
  scan->current = index;
  asm_order_list_push(&scan->order, index);
  const uint32_t gfi = scan->cgu->funcs[index];
  uint32_t label = scan->next_label++;
  asm_range_list_push(&scan->ranges, (MirCodeRange){label, MIR_NONE, scan->module->funcs.ptr[gfi].loc.line, 0});
  func->count = 1;
  func->fresh = true;
  ms_strbuild_printf(&scan->out, "%sms_loc_%u:\n", asm_local_prefix(scan->format), label);
}

static void end_function(AsmScan *scan) {
  AsmFunc *func = &scan->funcs[scan->current];
  if (!func->ended) {
    func->ended = true;
    ms_strbuild_printf(&scan->out, "%sms_end_%u:\n", asm_local_prefix(scan->format), scan->current);
  }
  scan->current = UINT32_MAX;
}

static bool parse_number(MsSpan line, size_t *at, uint32_t *out) {
  while (*at < line.len && (line.ptr[*at] == ' ' || line.ptr[*at] == '\t')) (*at)++;
  if (*at >= line.len || line.ptr[*at] < '0' || line.ptr[*at] > '9') return false;
  uint64_t value = 0;
  while (*at < line.len && line.ptr[*at] >= '0' && line.ptr[*at] <= '9') {
    value = value * 10 + (uint64_t)(line.ptr[*at] - '0');
    (*at)++;
  }
  *out = value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
  return true;
}

static void place_loc(AsmScan *scan, MsSpan line, size_t at, uint32_t want) {
  uint32_t numbers[4];
  for (uint32_t i = 0; i < want; i++) {
    if (!parse_number(line, &at, &numbers[i])) return;
  }
  uint32_t source_line = numbers[want - 2], column = numbers[want - 1];
  AsmFunc *func = &scan->funcs[scan->current];
  uint32_t body = scan->info->first_body + scan->current;
  uint32_t scope = column == body ? 0 : column;
  MirCodeRange *last = &scan->ranges.ptr[func->first + func->count - 1];
  if (last->line == source_line && last->scope == scope) return;
  if (func->fresh) {
    last->line = source_line;
    last->scope = scope;
    return;
  }
  uint32_t label = scan->next_label++;
  asm_range_list_push(&scan->ranges, (MirCodeRange){label, MIR_NONE, source_line, scope});
  func->count++;
  func->fresh = true;
  ms_strbuild_printf(&scan->out, "%sms_loc_%u:\n", asm_local_prefix(scan->format), label);
}

static bool is_directive(MsSpan line, const char *name) {
  MsSpan text = ms_span_of_text(name);
  return ms_span_starts_with(line, text) &&
         (line.len == text.len || line.ptr[text.len] == ' ' || line.ptr[text.len] == '\t');
}

static bool indented(AsmScan *scan, MsSpan line) {
  MsSpan text = ms_span_of(line.ptr + 1, line.len - 1);
  if (scan->format == ASM_COFF && ms_span_starts_with_text(text, ".def\t@feat.00")) {
    scan->skipping = true;
    return true;
  }
  if (scan->skipping) {
    scan->skipping = !is_directive(text, ".endef");
    return true;
  }
  if (scan->current == UINT32_MAX) return false;
  if (is_directive(text, ".loc")) {
    place_loc(scan, text, 4, 3);
    return false;
  }
  if (is_directive(text, ".cv_loc")) {
    place_loc(scan, text, 7, 4);
    return true;
  }
  if (is_directive(text, ".size") || is_directive(text, ".cfi_endproc") || is_directive(text, ".seh_endproc")) {
    end_function(scan);
    return false;
  }
  uint8_t first = text.len > 0 ? text.ptr[0] : '.';
  if (first != '.' && first != '#' && first != '/' && first != ';' && first != '@') {
    scan->funcs[scan->current].fresh = false;
  }
  return false;
}

static void scan_line(AsmScan *scan, MsSpan line) {
  bool drop = false;
  if (scan->format == ASM_COFF) {
    MsSpan text = line.len > 0 && line.ptr[0] == '\t' ? ms_span_of(line.ptr + 1, line.len - 1) : line;
    size_t at = 0;
    if (ms_span_find(text, ms_span_of_text("@feat.00"), &at)) {
      scan->skipping = is_directive(text, ".def");
      return;
    }
    if (scan->current != UINT32_MAX && ms_span_starts_with_text(line, ".Lfunc_end") && line.ptr[line.len - 1] == ':') {
      ms_strbuild_append(&scan->out, line);
      ms_strbuild_append_byte(&scan->out, '\n');
      end_function(scan);
      return;
    }
  }
  if (line.len > 0 && line.ptr[0] == '\t') {
    drop = indented(scan, line);
  } else if (line.len > 0 && line.ptr[0] != '.' && line.ptr[0] != '#' && line.ptr[0] != ' ') {
    MsSpan exact = ms_span_of(NULL, 0), symbol = label_symbol(scan, line, &exact);
    MsName name = MS_NAME_EMPTY;
    if (symbol.len > 0 && ms_names_find(&scan->symbols, symbol, &name) && scan->by_symbol[name] != 0) {
      ms_strbuild_append(&scan->out, line);
      ms_strbuild_append_byte(&scan->out, '\n');
      start_function(scan, scan->by_symbol[name] - 1, exact);
      return;
    }
  }
  if (!drop) {
    ms_strbuild_append(&scan->out, line);
    ms_strbuild_append_byte(&scan->out, '\n');
  }
}

static bool asm_scan(AsmScan *scan, MsSpan text, MsStrBuild *why) {
  for (size_t start = 0; start < text.len;) {
    size_t end = start;
    while (end < text.len && text.ptr[end] != '\n') end++;
    const size_t len = end > start && text.ptr[end - 1] == '\r' ? end - start - 1 : end - start;
    scan_line(scan, ms_span_of(text.ptr + start, len));
    start = end + 1;
  }
  for (uint32_t i = 0; i < scan->order.len; i++) {
    uint32_t func = scan->order.ptr[i];
    if (!scan->funcs[func].ended) {
      ms_strbuild_append_text(why, "the assembly of a function has no end: ");
      ms_strbuild_append(why, scan->funcs[func].label);
      return false;
    }
  }
  return true;
}

/* ---- assembly fault tables ---- */

enum { TABLES_SET_VERSION = 4 };

static AsmFormat asm_host_format(void) {
#if defined(__APPLE__)
  return ASM_MACHO;
#elif defined(_WIN32)
  return ASM_COFF;
#else
  return ASM_ELF;
#endif
}

typedef enum SlotKind { SLOT_BYTES, SLOT_SELF, SLOT_FUNC, SLOT_LABEL, SLOT_SIZE, SLOT_SECOND } SlotKind;

typedef struct Slots {
  uint8_t *kind;
  uint32_t *arg;
} Slots;

static void mark_word(Slots *slots, size_t at, SlotKind kind, uint32_t arg) {
  slots->kind[at / 4] = (uint8_t)kind;
  slots->arg[at / 4] = arg;
  if (kind != SLOT_SIZE) slots->kind[at / 4 + 1] = SLOT_SECOND;
}

static void write_section(AsmFormat format, const char *symbol, MsStrBuild *out) {
  switch (format) {
  case ASM_MACHO:
    ms_strbuild_printf(out, "\t.section\t__DATA,__const\n\t.globl\t%s\n\t.p2align\t3\n%s:\n", symbol, symbol);
    break;
  case ASM_COFF:
    ms_strbuild_printf(out, "\t.section\t.rdata,\"dr\"\n\t.globl\t%s\n\t.p2align\t3\n%s:\n", symbol, symbol);
    break;
  default:
    ms_strbuild_printf(out,
                       "\t.section\t.data.rel.ro.%s,\"aw\",@progbits\n\t.globl\t%s\n"
                       "\t.type\t%s,@object\n\t.p2align\t3\n%s:\n",
                       symbol, symbol, symbol, symbol);
    break;
  }
}

static void write_blob(const AsmScan *scan, const MirTables *tables, const Slots *slots, const uint32_t *module_of,
                       const char *table, MsStrBuild *out) {
  const char *prefix = asm_local_prefix(scan->format);
  for (size_t at = 0; at < tables->size;) {
    SlotKind kind = at % 4 == 0 ? (SlotKind)slots->kind[at / 4] : SLOT_BYTES;
    if (kind == SLOT_SECOND) {
      at += 4;
      continue;
    }
    if (kind != SLOT_BYTES) {
      const uint32_t arg = slots->arg[at / 4];
      if (kind == SLOT_SELF) ms_strbuild_printf(out, "\t.quad\t%s+%u\n", table, arg);
      else if (kind == SLOT_FUNC) {
        ms_strbuild_append_text(out, "\t.quad\t");
        ms_strbuild_append(out, scan->funcs[module_of[arg]].label);
        ms_strbuild_append_byte(out, '\n');
      } else if (kind == SLOT_LABEL) {
        ms_strbuild_printf(out, "\t.quad\t%sms_loc_%u\n", prefix, arg);
      } else {
        ms_strbuild_printf(out, "\t.long\t%sms_end_%u-", prefix, module_of[arg]);
        ms_strbuild_append(out, scan->funcs[module_of[arg]].label);
        ms_strbuild_append_byte(out, '\n');
      }
      at += kind == SLOT_SIZE ? 4 : 8;
      continue;
    }
    ms_strbuild_append_text(out, "\t.byte\t");
    for (uint32_t count = 0; count < 16 && at < tables->size; count++) {
      ms_strbuild_append_u64(out, tables->blob[at++]);
      if (count == 15 || at >= tables->size || (at % 4 == 0 && slots->kind[at / 4] != SLOT_BYTES)) break;
      ms_strbuild_append_byte(out, ',');
    }
    ms_strbuild_append_byte(out, '\n');
  }
}

/* Builds the exact `MirScope` table for LLVM-inlined frames extracted from `DILocation` `inlinedAt` chains.
 * Indices `info->nscopes .. info->nscopes + nllvm - 1` match the 1-based scope IDs written into `.loc` columns
 * (`info->nscopes + 1 .. info->nscopes + nllvm`), so scanned ranges need no remapping. Pre-existing MIR scopes
 * (such as inlined default arguments, `< info->first_body`) clone their owning function's body scope and MIR
 * scope chain into extra slots appended after `info->nscopes + nllvm`. */
static uint32_t clone_mir_scope_chain(MirScope *scopes, uint32_t *total, const MirTableInfo *info,
                                      uint32_t mir_sid, uint32_t owner_sid) {
  const MirScope orig = info->scopes[mir_sid - 1];
  uint32_t parent = owner_sid;
  if (orig.parent != 0 && orig.parent < info->first_body) {
    parent = clone_mir_scope_chain(scopes, total, info, orig.parent, owner_sid);
  }
  const uint32_t idx = (*total)++;
  scopes[idx] = (MirScope){.name = orig.name, .file = orig.file, .parent = parent, .call_line = orig.call_line};
  return idx + 1;
}

static void append_llvm_scopes(MsArena *arena, const MirModule *module, const MirCgu *cgu, const MirTableInfo *info,
                               const LlvmInlinedScope *llvm_scopes, uint32_t nllvm, MirTableInfo *out) {
  if (nllvm == 0) {
    *out = *info;
    return;
  }
  const uint32_t first_body = info->first_body;
  /* Map each pre-existing MIR scope (1 .. first_body - 1) to its owning function's body scope id. */
  uint32_t *mir_owner = first_body > 1 ? MS_ARENA_NEW_ARRAY(arena, uint32_t, first_body) : NULL;
  if (mir_owner != NULL) {
    uint32_t base = 0;
    for (uint32_t li = 0; li < cgu->nfuncs; li++) {
      const uint32_t count = (uint32_t)module->funcs.ptr[cgu->funcs[li]].scopes.len;
      for (uint32_t s = 0; s < count && base + s + 1 < first_body; s++) {
        mir_owner[base + s + 1] = first_body + li;
      }
      base += count;
    }
    for (uint32_t ai = 0; ai < cgu->navail_funcs; ai++) {
      const uint32_t count = (uint32_t)module->funcs.ptr[cgu->avail_funcs[ai]].scopes.len;
      for (uint32_t s = 0; s < count && base + s + 1 < first_body; s++) {
        mir_owner[base + s + 1] = first_body + cgu->nfuncs + ai;
      }
      base += count;
    }
  }
  /* Upper bound on extra cloned scopes for inlined MIR scopes (each adds at most `first_body` scopes). */
  size_t extra_cap = 0;
  for (uint32_t i = 0; i < nllvm; i++) {
    if (llvm_scopes[i].orig_scope > 0 && llvm_scopes[i].orig_scope < first_body) {
      extra_cap += first_body;
    }
  }
  const uint32_t fixed = info->nscopes + nllvm;
  MirScope *scopes = MS_ARENA_NEW_ARRAY(arena, MirScope, (size_t)fixed + extra_cap + 1);
  for (uint32_t i = 0; i < info->nscopes; i++) {
    scopes[i] = info->scopes[i];
  }
  uint32_t total = fixed;
  for (uint32_t i = 0; i < nllvm; i++) {
    const LlvmInlinedScope e = llvm_scopes[i];
    uint32_t parent = 0;
    if (e.parent_is_root) {
      parent = (e.parent > 0 && e.parent < first_body) ? e.parent : 0;
    } else if (e.parent > info->nscopes && e.parent <= fixed) {
      parent = e.parent;
    }
    if (e.orig_scope == 0 || e.orig_scope > info->nscopes) {
      scopes[info->nscopes + i] = (MirScope){.name = MS_NAME_EMPTY, .file = MIR_NONE, .parent = 0, .call_line = 0};
      continue;
    }
    if (e.orig_scope >= first_body) {
      MirScope entry = info->scopes[e.orig_scope - 1];
      entry.parent = parent;
      entry.call_line = e.call_line;
      scopes[info->nscopes + i] = entry;
      continue;
    }
    /* Inlined instruction inside a pre-existing MIR scope (e.g. default argument): preserve both the callee's
     * body frame at `e.call_line` and the MIR scope's own `call_line` chain inside the callee. */
    const uint32_t owner_body = mir_owner != NULL ? mir_owner[e.orig_scope] : 0;
    uint32_t owner_sid = parent;
    if (owner_body >= first_body && owner_body <= info->nscopes) {
      MirScope owner_entry = info->scopes[owner_body - 1];
      owner_entry.parent = parent;
      owner_entry.call_line = e.call_line;
      const uint32_t idx = total++;
      scopes[idx] = owner_entry;
      owner_sid = idx + 1;
    }
    const MirScope orig = info->scopes[e.orig_scope - 1];
    uint32_t mir_parent = owner_sid;
    if (orig.parent != 0 && orig.parent < first_body) {
      mir_parent = clone_mir_scope_chain(scopes, &total, info, orig.parent, owner_sid);
    }
    scopes[info->nscopes + i] =
        (MirScope){.name = orig.name, .file = orig.file, .parent = mir_parent, .call_line = orig.call_line};
  }
  *out = (MirTableInfo){.display = info->display, .scopes = scopes, .nscopes = total, .first_body = first_body};
}

bool link_asm_tables_cgu(MsArena *arena, const MirModule *module, const MirCgu *cgu, const MirTableInfo *info,
                         const LlvmInlinedScope *llvm_scopes, uint32_t nllvm_scopes, MsSpan assembly, MsStrBuild *out, MsStrBuild *why) {
  AsmScan scan;
  asm_scan_init_cgu(&scan, arena, asm_host_format(), module, cgu, info);
  bool ok = asm_scan(&scan, assembly, why);
  MirTableInfo grown = *info;
  if (ok) {
    append_llvm_scopes(arena, module, cgu, info, llvm_scopes, nllvm_scopes, &grown);
    uint32_t count = (uint32_t)scan.order.len;
    MirFuncTable *funcs = MS_ARENA_NEW_ARRAY(arena, MirFuncTable, (size_t)count + 1);
    for (uint32_t i = 0; i < count; i++) {
      uint32_t li = scan.order.ptr[i], gfi = cgu->funcs[li], raw_file = module->funcs.ptr[gfi].loc.file;
      const AsmFunc *found = &scan.funcs[li];
      funcs[i] = (MirFuncTable){.name = info->display[li],
                                .file = raw_file < module->files.len ? cgu->file_map[raw_file] : raw_file,
                                .line = module->funcs.ptr[gfi].loc.line,
                                .ranges = scan.ranges.ptr + found->first,
                                .nranges = found->count};
    }
    MirTables tables;
    mir_fault_tables_files(arena, module, cgu->files, cgu->nfiles, funcs, count, grown.scopes, grown.nscopes, &tables);
    size_t scount = tables.size / 4 + 2;
    Slots slots = {MS_ARENA_NEW_ARRAY(arena, uint8_t, scount), MS_ARENA_NEW_ARRAY(arena, uint32_t, scount)};
    for (size_t i = 0; i < MIR_TABLE_POINTERS; i++) mark_word(&slots, tables.pointers[i].at, SLOT_SELF, (uint32_t)tables.pointers[i].to);
    for (size_t i = 0; i < tables.npcs; i++) {
      const MirTablePc *pc = &tables.pcs[i];
      if (pc->off == 0) {
        mark_word(&slots, pc->at, SLOT_FUNC, (uint32_t)pc->func);
        mark_word(&slots, pc->at + 8, SLOT_SIZE, (uint32_t)pc->func);
      } else {
        mark_word(&slots, pc->at, SLOT_LABEL, pc->off);
      }
    }
    char symbol[64];
    const char *underscore = scan.format == ASM_MACHO ? "_" : "";
    snprintf(symbol, sizeof symbol, "%s%.*s", underscore, (int)cgu->table_symbol.len, (const char *)cgu->table_symbol.ptr);
    ms_strbuild_append(out, ms_strbuild_span(&scan.out));
    write_section(scan.format, symbol, out);
    write_blob(&scan, &tables, &slots, scan.order.ptr, symbol, out);
  }
  ms_names_free(&scan.symbols);
  asm_range_list_free(&scan.ranges);
  asm_order_list_free(&scan.order);
  ms_strbuild_free(&scan.out);
  return ok;
}

void link_asm_tables_set(const MsSpan *table_symbols, uint32_t count, MsStrBuild *out) {
  const AsmFormat format = asm_host_format();
  const char *underscore = format == ASM_MACHO ? "_" : "";
  char symbol[40];
  snprintf(symbol, sizeof symbol, "%sms_tables", underscore);
  write_section(format, symbol, out);
  ms_strbuild_printf(out, "\t.long\t%u\n\t.long\t%u\n", TABLES_SET_VERSION, count);
  for (uint32_t i = 0; i < count; i++) {
    ms_strbuild_printf(out, "\t.quad\t%s%.*s\n", underscore, (int)table_symbols[i].len,
                       (const char *)table_symbols[i].ptr);
  }
}
