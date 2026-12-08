#include "compiler/emit/emit_cx.h"

#include <string.h>
#include "base/alloc.h"
#include "compiler/mir/mir_tables.h"
#include <stdio.h>

/* Scans assembly `llc` writes for the program, finds each function and the source places `.loc` marks inside it,
 * and writes the assembly back with a label at every place and at the end of every function. */

typedef enum AsmFormat { ASM_ELF, ASM_MACHO, ASM_COFF } AsmFormat;

/* What was found of one module function. */
typedef struct AsmFunc {
  bool found;
  bool ended;
  bool fresh;       /* no instruction since the last range's label */
  uint32_t first;   /* its ranges are ranges.ptr[first .. first + count) */
  uint32_t count;
  MsSpan label;     /* the function's symbol exactly as the assembly spells it */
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
  MsNames symbols;     /* the CGU's function symbols; an id maps to a local function index through `by_symbol` */
  uint32_t *by_symbol; /* per symbol id: local function index + 1 */
  AsmFunc *funcs;      /* per local function */
  AsmRangeList ranges; /* off is the number of the range's label */
  AsmOrderList order;  /* the local function indices found, in the order the assembly lists them */
  uint32_t next_label;
  uint32_t current;    /* local function index, or UINT32_MAX outside functions */
  bool skipping;       /* inside a COFF `.def @feat.00` block, which llc writes again */
  MsStrBuild out;
} AsmScan;

/* Owns the debug metadata of source places and assembly fault tables. */



enum { MD_UNIT = 0, MD_FILE = 1, MD_FLAGS = 2, MD_NO_TYPES = 3, MD_TYPE = 4, MD_FIRST = 5 };

void emit_debug_init(EmitDebug *debug) {
  debug->nodes = ms_strbuild_new();
  debug->next = MD_FIRST;
  debug->subprogram = 0;
  debug->cached = 0;
  debug->cached_line = 0;
  debug->cached_column = 0;
  debug->cached_scope = 0;
  debug->file_nodes = NULL;
  debug->block_nodes = NULL;
  debug->nfiles = 0;
  debug->func_file = MIR_NONE;
  memset(debug->basic_types, 0, sizeof debug->basic_types);
}

void emit_debug_free(EmitDebug *debug) {
  ms_free(debug->file_nodes);
  ms_free(debug->block_nodes);
  ms_strbuild_free(&debug->nodes);
}

/* Appends `text` as the inside of an LLVM string. */
static void append_quoted(MsStrBuild *out, MsSpan text) {
  for (size_t index = 0; index < text.len; index++) {
    uint8_t byte = text.ptr[index];
    if (byte >= 0x20 && byte < 0x7f && byte != '"' && byte != '\\') {
      ms_strbuild_append_byte(out, byte);
      continue;
    }
    ms_strbuild_append_byte(out, '\\');
    if (byte < 16) {
      ms_strbuild_append_byte(out, '0');
    }
    ms_strbuild_append_u64_radix(out, byte, 16);
  }
}

/* The DIFile node of module file `file`, made on first use. */
static uint32_t file_node(const EmitCx *cx, uint32_t file) {
  EmitDebug *debug = cx->debug;
  if (file >= debug->nfiles) {
    return MD_FILE;
  }
  if (debug->file_nodes[file] == 0) {
    debug->file_nodes[file] = debug->next++;
    ms_strbuild_printf(&debug->nodes, "!%u = !DIFile(filename: \"", debug->file_nodes[file]);
    append_quoted(&debug->nodes, cx->module->files.ptr[file]);
    ms_strbuild_append_text(&debug->nodes, "\", directory: \"\")\n");
  }
  return debug->file_nodes[file];
}

/* The scope that puts a line of module file `file` in the function being written: the subprogram itself for its
 * own file, otherwise a block that names the other file. */
static uint32_t scope_node(const EmitCx *cx, uint32_t file) {
  EmitDebug *debug = cx->debug;
  if (file >= debug->nfiles || file == debug->func_file) {
    return debug->subprogram;
  }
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
    debug->file_nodes = ms_realloc(NULL, (debug->nfiles + 1) * sizeof(uint32_t));
    debug->block_nodes = ms_realloc(NULL, (debug->nfiles + 1) * sizeof(uint32_t));
    memset(debug->file_nodes, 0, (debug->nfiles + 1) * sizeof(uint32_t));
  }
  memset(debug->block_nodes, 0, (debug->nfiles + 1) * sizeof(uint32_t));
  debug->subprogram = debug->next++;
  debug->cached = 0;
  debug->func_file = func->loc.file;
  const uint32_t file = file_node(cx, func->loc.file);
  ms_strbuild_printf(&debug->nodes, "!%u = distinct !DISubprogram(name: \"", debug->subprogram);
  /* A debugger finds `work`, not the symbol `work.1` (a linkage name would make gdb show the symbol). */
  append_quoted(&debug->nodes, ms_names_span(&cx->module->names, func->display != MS_NAME_EMPTY ? func->display : func->name));
  ms_strbuild_printf(&debug->nodes,
                     "\", scope: !%u, file: !%u, line: %u, type: !%u, scopeLine: %u, spFlags: DISPFlagDefinition, "
                     "unit: !%u)\n",
                     file, file, func->loc.line, MD_TYPE, func->loc.line, MD_UNIT);
  return debug->subprogram;
}

static uint32_t location_node(EmitDebug *debug, uint32_t line, uint32_t column, uint32_t scope) {
  /* LLVM's DILocation column is 16-bit (0..65535). When a large module's scope count exceeds that
   * range, emit column 0 so IR parsing succeeds and asm_scan records the line under the body scope. */
  if (column > UINT16_MAX) {
    column = 0;
  }
  if (debug->cached != 0 && debug->cached_line == line && debug->cached_column == column &&
      debug->cached_scope == scope) {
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

/* The line of the first instruction of the function that has one of its own (not an inlined callee's), or the
 * function's own line when none does. */
static uint32_t body_line(EmitCx *cx) {
  if (cx->body_line == 0) {
    cx->body_line = UINT32_MAX;
    for (uint32_t block = 0; cx->body_line == UINT32_MAX && block < cx->func->blocks.len; block++) {
      const MirBlockData *data = &cx->func->blocks.ptr[block];
      for (uint32_t index = 0; index < data->insts.len; index++) {
        MirLoc at = data->insts.ptr[index].loc;
        if (!mir_loc_none(at) && at.line != 0 && at.scope == 0) {
          cx->body_line = at.line;
          break;
        }
      }
    }
  }
  return cx->body_line == UINT32_MAX ? cx->func->loc.line : cx->body_line;
}

/* Whether the line at `at` of `text` is an instruction: indented by two spaces and not the head of a `switch`
 * (which spans several lines, its closing bracket line takes the metadata). */
static bool is_instruction(MsSpan line) {
  return line.len > 2 && line.ptr[0] == ' ' && line.ptr[1] == ' ' && line.ptr[2] != ' ' &&
         line.ptr[line.len - 1] != '[';
}

/* Adds `, !dbg !<node>` to every instruction written since `from`. */
static void tag_text(MsStrBuild *out, size_t from, uint32_t node) {
  MsSpan written = ms_strbuild_span(out);
  const size_t len = written.len - from;
  uint8_t stack[512];
  MsStrBuild heap = {0};
  const uint8_t *buf = stack;
  if (len <= sizeof stack) {
    __builtin_memcpy(stack, written.ptr + from, len);
  } else {
    heap = ms_strbuild_new();
    ms_strbuild_append(&heap, ms_span_of(written.ptr + from, len));
    buf = ms_strbuild_span(&heap).ptr;
  }
  out->bytes.len = from;
  size_t start = 0;
  while (start < len) {
    size_t end = start;
    while (end < len && buf[end] != '\n') {
      end++;
    }
    MsSpan line = ms_span_of(buf + start, end - start);
    ms_strbuild_append(out, line);
    if (is_instruction(line)) {
      ms_strbuild_printf(out, ", !dbg !%u", node);
    }
    if (end < len) {
      ms_strbuild_append_byte(out, '\n');
    }
    start = end + 1;
  }
  if (len > sizeof stack) {
    ms_strbuild_free(&heap);
  }
}

void emit_debug_place(EmitCx *cx, size_t from, MirLoc loc) {
  if (cx->debug == NULL || ms_strbuild_length(cx->out) == from) {
    return;
  }
  bool known = !mir_loc_none(loc) && loc.line != 0;
  uint32_t line = known ? loc.line : body_line(cx);
  /* Scope 0 is the function itself; LLVM may inline it into another, so it gets a number of its own. */
  uint32_t scope = known && loc.scope != 0 ? cx->scope_base + loc.scope : cx->body_scope;
  const uint32_t file = known && loc.file != MIR_NONE ? loc.file : cx->debug->func_file;
  tag_text(cx->out, from, location_node(cx->debug, line, scope, scope_node(cx, file)));
}

/* The DIBasicType of scalar type `ty`, or 0 when it is not one. */
static uint32_t basic_type(EmitCx *cx, MirTy ty) {
  const char *name = NULL;
  uint32_t bits = 0, encoding = 0;
  if (!mir_debug_scalar(cx->module, ty, &name, &bits, &encoding)) {
    return 0;
  }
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
  if (debug == NULL) {
    return;
  }
  for (size_t at = 0; at < func->names.len; at++) {
    const MirNamedValue *named = &func->names.ptr[at];
    uint32_t arg = 0;
    for (uint32_t param = 0; param < func->nparams && arg == 0; param++) {
      arg = func->blocks.ptr[0].params.ptr[param].value == named->value ? param + 1 : 0;
    }
    const MirTy ty = arg == 0 ? MIR_NONE : func->params[arg - 1].ty;
    /* An inlined callee's names (scope above 0) belong to its own frame, which has no subprogram of its own yet. */
    if (arg == 0 || !named->param || named->scope != 0 || emit_is_indirect(cx, ty)) {
      continue;
    }
    const MsSpan leaves = emit_leaves(cx, ty);
    const uint32_t type = leaves.len == 1 ? basic_type(cx, ty) : 0;
    if (type == 0) {
      continue;
    }
    const uint32_t variable = debug->next++;
    const uint32_t line = func->loc.line;
    ms_strbuild_printf(&debug->nodes, "!%u = !DILocalVariable(name: \"", variable);
    append_quoted(&debug->nodes, ms_names_span(&cx->module->names, named->name));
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
  append_quoted(out, source);
  ms_strbuild_printf(out,
                     "\", directory: \"\")\n!%u = !{i32 2, !\"Debug Info Version\", i32 3}\n!%u = !{}\n"
                     "!%u = !DISubroutineType(types: !%u)\n",
                     MD_FLAGS, MD_NO_TYPES, MD_TYPE, MD_NO_TYPES);
  ms_strbuild_append(out, ms_strbuild_span(&debug->nodes));
}

/* Owns reading the assembly and placing labels (see asm_scan.h). */

static const char *asm_local_prefix(AsmFormat format) {
  return format == ASM_MACHO ? "L" : ".L";
}

static void asm_scan_init_cgu(AsmScan *scan, MsArena *arena, AsmFormat format, const MirModule *module,
                       const MirCgu *cgu, const MirTableInfo *info) {
  const uint32_t count = cgu->nfuncs;
  *scan = (AsmScan){.format = format, .module = module, .cgu = cgu, .info = info, .nfuncs = count,
                    .arena = arena, .current = UINT32_MAX};
  scan->out = ms_strbuild_new();
  scan->next_label = 1;
  ms_names_init(&scan->symbols);
  scan->funcs = MS_ARENA_NEW_ARRAY(arena, AsmFunc, (size_t)count + 1);
  for (uint32_t li = 0; li < count; li++) {
    const uint32_t gfi = cgu->funcs[li];
    (void)ms_names_intern(&scan->symbols, ms_names_span(&module->names, module->funcs.ptr[gfi].name));
  }
  scan->by_symbol = MS_ARENA_NEW_ARRAY(arena, uint32_t, ms_names_count(&scan->symbols) + 1);
  for (uint32_t li = 0; li < count; li++) {
    const uint32_t gfi = cgu->funcs[li];
    MsName name = ms_names_intern(&scan->symbols, ms_names_span(&module->names, module->funcs.ptr[gfi].name));
    scan->by_symbol[name] = li + 1;
  }
}

static void asm_scan_free(AsmScan *scan) {
  ms_names_free(&scan->symbols);
  asm_range_list_free(&scan->ranges);
  asm_order_list_free(&scan->order);
  ms_strbuild_free(&scan->out);
}

/* The symbol a label line at column 0 defines, without quotes or the Mach-O underscore; empty for a line that
 * is not a label. `exact` gets the text as written. */
static MsSpan label_symbol(const AsmScan *scan, MsSpan line, MsSpan *exact) {
  size_t end = 0;
  bool quoted = false;
  while (end < line.len && (quoted || line.ptr[end] != ':')) {
    quoted = line.ptr[end] == '"' ? !quoted : quoted;
    end++;
  }
  if (end >= line.len || end == 0) {
    return ms_span_of(NULL, 0);
  }
  *exact = ms_span_of(line.ptr, end);
  MsSpan symbol = *exact;
  if (symbol.len >= 2 && symbol.ptr[0] == '"') {
    symbol = ms_span_of(symbol.ptr + 1, symbol.len - 2);
  }
  if (scan->format == ASM_MACHO && symbol.len > 0 && symbol.ptr[0] == '_') {
    symbol = ms_span_of(symbol.ptr + 1, symbol.len - 1);
  }
  return symbol;
}

static void start_function(AsmScan *scan, uint32_t index, MsSpan exact) {
  AsmFunc *func = &scan->funcs[index];
  if (func->found) {
    return;
  }
  func->found = true;
  func->label = ms_arena_copy(scan->arena, exact);
  func->first = (uint32_t)scan->ranges.len;
  scan->current = index;
  asm_order_list_push(&scan->order, index);
  const uint32_t gfi = scan->cgu->funcs[index];
  /* The start of the function is a range of its own until a `.loc` says otherwise. */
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
  while (*at < line.len && (line.ptr[*at] == ' ' || line.ptr[*at] == '\t')) {
    (*at)++;
  }
  if (*at >= line.len || line.ptr[*at] < '0' || line.ptr[*at] > '9') {
    return false;
  }
  uint64_t value = 0;
  while (*at < line.len && line.ptr[*at] >= '0' && line.ptr[*at] <= '9') {
    value = value * 10 + (uint64_t)(line.ptr[*at] - '0');
    (*at)++;
  }
  *out = value > UINT32_MAX ? UINT32_MAX : (uint32_t)value;
  return true;
}

/* A `.loc file line column ...`, or `.cv_loc function file line column` (CodeView). `want` is the count of
 * numbers up to the column. */
static void place_loc(AsmScan *scan, MsSpan line, size_t at, uint32_t want) {
  uint32_t numbers[4];
  for (uint32_t index = 0; index < want; index++) {
    if (!parse_number(line, &at, &numbers[index])) {
      return;
    }
  }
  uint32_t source_line = numbers[want - 2];
  uint32_t column = numbers[want - 1];
  AsmFunc *func = &scan->funcs[scan->current];
  /* The column is a scope number; the function's own body is scope 0 of the tables. */
  uint32_t body = scan->info->nscopes - scan->nfuncs + scan->current + 1;
  uint32_t scope = column == body ? 0 : column;
  MirCodeRange *last = &scan->ranges.ptr[func->first + func->count - 1];
  if (last->line == source_line && last->scope == scope) {
    return;
  }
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

/* Whether `line` (after its tab) names directive `name` followed by blank or the end. */
static bool is_directive(MsSpan line, const char *name) {
  MsSpan text = ms_span_of_text(name);
  if (!ms_span_starts_with(line, text)) {
    return false;
  }
  return line.len == text.len || line.ptr[text.len] == ' ' || line.ptr[text.len] == '\t';
}

/* One indented line: a directive or an instruction. True when the line is dropped. */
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
  if (scan->current == UINT32_MAX) {
    return false;
  }
  /* llc writes DWARF `.loc` for every target of ours, mingw's included; `.cv_loc` appears only for CodeView. */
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

/* Any COFF line llc writes about `@feat.00`: its `.def` block, `.globl`, and the `.set` or `=` that defines it, bare
 * or quoted, at column 0 or after a tab. The object step's own llc writes them again, and a second definition is
 * an error. A `.def` also starts a block of lines that is dropped up to its `.endef`. */
static bool is_feat_line(MsSpan line, bool *opens_block) {
  MsSpan text = line.len > 0 && line.ptr[0] == '\t' ? ms_span_of(line.ptr + 1, line.len - 1) : line;
  size_t at = 0;
  if (!ms_span_find(text, ms_span_of_text("@feat.00"), &at)) {
    return false;
  }
  *opens_block = is_directive(text, ".def");
  return true;
}

static void scan_line(AsmScan *scan, MsSpan line) {
  bool drop = false;
  bool opens_block = false;
  if (scan->format == ASM_COFF && is_feat_line(line, &opens_block)) {
    scan->skipping = opens_block;
    return;
  }
  /* A COFF function that needs no unwind info has no `.seh_endproc`: the `.Lfunc_end` label closes it. */
  if (scan->format == ASM_COFF && scan->current != UINT32_MAX && ms_span_starts_with_text(line, ".Lfunc_end") &&
      line.ptr[line.len - 1] == ':') {
    ms_strbuild_append(&scan->out, line);
    ms_strbuild_append_byte(&scan->out, '\n');
    end_function(scan);
    return;
  }
  if (line.len > 0 && line.ptr[0] == '\t') {
    drop = indented(scan, line);
  } else if (line.len > 0 && line.ptr[0] != '.' && line.ptr[0] != '#' && line.ptr[0] != ' ') {
    MsSpan exact = ms_span_of(NULL, 0);
    MsSpan symbol = label_symbol(scan, line, &exact);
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
  size_t start = 0;
  while (start < text.len) {
    size_t end = start;
    while (end < text.len && text.ptr[end] != '\n') {
      end++;
    }
    /* A Windows toolchain writes CRLF: the directives and labels are matched without the carriage return. */
    const size_t length = end > start && text.ptr[end - 1] == '\r' ? end - start - 1 : end - start;
    scan_line(scan, ms_span_of(text.ptr + start, length));
    start = end + 1;
  }
  for (uint32_t index = 0; index < scan->order.len; index++) {
    uint32_t func = scan->order.ptr[index];
    if (!scan->funcs[func].ended) {
      ms_strbuild_append_text(why, "the assembly of a function has no end: ");
      ms_strbuild_append(why, scan->funcs[func].label);
      return false;
    }
  }
  return true;
}

/* Owns writing the fault tables as assembly data (see asm_tables.h). */


enum { TABLES_SET_VERSION = 4 }; /* MS_TABLES_SET of the runtime */

/* The assembly format of the host. */
static AsmFormat asm_host_format(void) {
#if defined(__APPLE__)
  return ASM_MACHO;
#elif defined(_WIN32)
  return ASM_COFF;
#else
  return ASM_ELF;
#endif
}

/* What a word of the blob stands for. */
typedef enum SlotKind { SLOT_BYTES, SLOT_SELF, SLOT_FUNC, SLOT_LABEL, SLOT_SIZE, SLOT_SECOND } SlotKind;

typedef struct Slots {
  uint8_t *kind;  /* per 4 bytes of the blob */
  uint32_t *arg;  /* SELF: offset in the blob; FUNC: index in the scan order; LABEL: label number */
} Slots;

static void mark_word(Slots *slots, size_t at, SlotKind kind, uint32_t arg) {
  slots->kind[at / 4] = (uint8_t)kind;
  slots->arg[at / 4] = arg;
  if (kind != SLOT_SIZE) {
    slots->kind[at / 4 + 1] = SLOT_SECOND;
  }
}

static Slots make_slots(MsArena *arena, const MirTables *tables) {
  size_t count = tables->size / 4 + 2;
  Slots slots = {MS_ARENA_NEW_ARRAY(arena, uint8_t, count), MS_ARENA_NEW_ARRAY(arena, uint32_t, count)};
  for (size_t index = 0; index < MIR_TABLE_POINTERS; index++) {
    mark_word(&slots, tables->pointers[index].at, SLOT_SELF, (uint32_t)tables->pointers[index].to);
  }
  for (size_t index = 0; index < tables->npcs; index++) {
    const MirTablePc *pc = &tables->pcs[index];
    if (pc->off == 0) {
      mark_word(&slots, pc->at, SLOT_FUNC, (uint32_t)pc->func);
      mark_word(&slots, pc->at + 8, SLOT_SIZE, (uint32_t)pc->func);
    } else {
      mark_word(&slots, pc->at, SLOT_LABEL, pc->off);
    }
  }
  return slots;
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

static void write_word(const AsmScan *scan, MsStrBuild *out, SlotKind kind, uint32_t arg, const uint32_t *module_of,
                       const char *table) {
  const char *prefix = asm_local_prefix(scan->format);
  if (kind == SLOT_SELF) {
    ms_strbuild_printf(out, "\t.quad\t%s+%u\n", table, arg);
  } else if (kind == SLOT_FUNC) {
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
}

/* Writes the blob: events as symbol expressions, the rest as bytes. */
static void write_blob(const AsmScan *scan, const MirTables *tables, const Slots *slots, const uint32_t *module_of,
                       const char *table, MsStrBuild *out) {
  size_t at = 0;
  while (at < tables->size) {
    SlotKind kind = at % 4 == 0 ? (SlotKind)slots->kind[at / 4] : SLOT_BYTES;
    if (kind == SLOT_SECOND) {
      at += 4;
      continue;
    }
    if (kind != SLOT_BYTES) {
      write_word(scan, out, kind, slots->arg[at / 4], module_of, table);
      at += kind == SLOT_SIZE ? 4 : 8;
      continue;
    }
    ms_strbuild_append_text(out, "\t.byte\t");
    for (uint32_t count = 0; count < 16 && at < tables->size; count++) {
      ms_strbuild_append_u64(out, tables->blob[at++]);
      bool more = count < 15 && at < tables->size && !(at % 4 == 0 && slots->kind[at / 4] != SLOT_BYTES);
      if (!more) {
        break;
      }
      ms_strbuild_append_byte(out, ',');
    }
    ms_strbuild_append_byte(out, '\n');
  }
}

/* LLVM inlines function bodies into one another, and the assembly names only the body a place belongs to. A run
 * of ranges of another function's body (scope numbers from `first_body` up) is such an inlined body: it gets a
 * scope of its own, called from the place of the range before it, so a trace shows the caller too. The new scopes
 * follow `info->scopes`. */
static void attribute_inlined_bodies(MsArena *arena, AsmScan *scan, const MirTableInfo *info, MirTableInfo *out) {
  const uint32_t first_body = info->nscopes - scan->nfuncs + 1;
  MirScope *scopes = MS_ARENA_NEW_ARRAY(arena, MirScope, (size_t)info->nscopes + scan->ranges.len + 1);
  for (uint32_t index = 0; index < info->nscopes; index++) {
    scopes[index] = info->scopes[index];
  }
  uint32_t total = info->nscopes;
  for (size_t at = 0; at < scan->order.len; at++) {
    const AsmFunc *found = &scan->funcs[scan->order.ptr[at]];
    uint32_t previous_scope = 0;
    uint32_t previous_line = 0;
    uint32_t previous_original = 0;
    for (uint32_t index = found->first; index < found->first + found->count; index++) {
      MirCodeRange *range = &scan->ranges.ptr[index];
      const uint32_t original = range->scope;
      if (original >= first_body && original <= info->nscopes) {
        if (original != previous_original) {
          MirScope entry = info->scopes[original - 1];
          entry.parent = previous_scope;
          entry.call_line = previous_line;
          scopes[total++] = entry;
        }
        range->scope = total;
      }
      previous_original = original;
      previous_scope = range->scope;
      previous_line = range->line;
    }
  }
  *out = (MirTableInfo){.display = info->display, .scopes = scopes, .nscopes = total};
}

bool link_asm_tables_cgu(MsArena *arena, const MirModule *module, const MirCgu *cgu, const MirTableInfo *info,
                         MsSpan assembly, MsStrBuild *out, MsStrBuild *why) {
  AsmScan scan;
  asm_scan_init_cgu(&scan, arena, asm_host_format(), module, cgu, info);
  bool ok = asm_scan(&scan, assembly, why);
  MirTableInfo grown = *info;
  if (ok) {
    attribute_inlined_bodies(arena, &scan, info, &grown);
    uint32_t count = (uint32_t)scan.order.len;
    MirFuncTable *funcs = MS_ARENA_NEW_ARRAY(arena, MirFuncTable, (size_t)count + 1);
    for (uint32_t index = 0; index < count; index++) {
      uint32_t li = scan.order.ptr[index];
      uint32_t gfi = cgu->funcs[li];
      const AsmFunc *found = &scan.funcs[li];
      const uint32_t raw_file = module->funcs.ptr[gfi].loc.file;
      const uint32_t file = raw_file < module->files.len ? cgu->file_map[raw_file] : raw_file;
      funcs[index] = (MirFuncTable){.name = info->display[li],
                                    .file = file,
                                    .line = module->funcs.ptr[gfi].loc.line,
                                    .ranges = scan.ranges.ptr + found->first,
                                    .nranges = found->count};
    }
    MirTables tables;
    mir_fault_tables_files(arena, module, cgu->files, cgu->nfiles, funcs, count, grown.scopes, grown.nscopes, &tables);
    Slots slots = make_slots(arena, &tables);
    char symbol[64];
    const char *underscore = scan.format == ASM_MACHO ? "_" : "";
    snprintf(symbol, sizeof symbol, "%s%.*s", underscore, (int)cgu->table_symbol.len, (const char *)cgu->table_symbol.ptr);
    ms_strbuild_append(out, ms_strbuild_span(&scan.out));
    write_section(scan.format, symbol, out);
    write_blob(&scan, &tables, &slots, scan.order.ptr, symbol, out);
  }
  asm_scan_free(&scan);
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
