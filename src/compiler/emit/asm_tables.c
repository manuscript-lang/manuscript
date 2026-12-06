/* Owns writing the fault tables as assembly data (see asm_tables.h). */
#include "compiler/emit/asm_tables.h"

#include <stdio.h>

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

/* The symbol of a table block: `ms_tables` for a program of one module; with several, unit `unit` names its own block
 * `ms_tables_<unit>` and `ms_tables` is the set of them (`unit` `UINT32_MAX`). */
static void table_symbol(AsmFormat format, uint32_t units, uint32_t unit, char *out, size_t capacity) {
  const char *underscore = format == ASM_MACHO ? "_" : "";
  if (units <= 1 || unit == UINT32_MAX) {
    snprintf(out, capacity, "%sms_tables", underscore);
  } else {
    snprintf(out, capacity, "%sms_tables_%u", underscore, unit);
  }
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

/* The set a program of several modules hands the runtime (MsTableSet): its version and count, then each block. */
static void write_set(AsmFormat format, uint32_t units, MsStrBuild *out) {
  char symbol[40];
  table_symbol(format, units, UINT32_MAX, symbol, sizeof symbol);
  write_section(format, symbol, out);
  ms_strbuild_printf(out, "\t.long\t%u\n\t.long\t%u\n", TABLES_SET_VERSION, units);
  for (uint32_t unit = 0; unit < units; unit++) {
    table_symbol(format, units, unit, symbol, sizeof symbol);
    ms_strbuild_printf(out, "\t.quad\t%s\n", symbol);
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

static bool emit_asm_tables(MsArena *arena, const MirModule *module, const MirCgu *cgu, const MirTableInfo *info,
                            MsSpan assembly, uint32_t unit, uint32_t units, MsStrBuild *out, MsStrBuild *why) {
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
      uint32_t gfi = cgu != NULL ? cgu->funcs[li] : li;
      const AsmFunc *found = &scan.funcs[li];
      const uint32_t raw_file = module->funcs.ptr[gfi].loc.file;
      const uint32_t file = (cgu != NULL && raw_file < module->files.len) ? cgu->file_map[raw_file] : raw_file;
      funcs[index] = (MirFuncTable){.name = info->display[li],
                                    .file = file,
                                    .line = module->funcs.ptr[gfi].loc.line,
                                    .ranges = scan.ranges.ptr + found->first,
                                    .nranges = found->count};
    }
    const MsSpan *file_list = cgu != NULL ? cgu->files : module->files.ptr;
    const size_t nfiles = cgu != NULL ? cgu->nfiles : module->files.len;
    MirTables tables;
    mir_fault_tables_files(arena, module, file_list, nfiles, funcs, count, grown.scopes, grown.nscopes, &tables);
    Slots slots = make_slots(arena, &tables);
    char symbol[64];
    if (cgu != NULL) {
      const char *underscore = scan.format == ASM_MACHO ? "_" : "";
      snprintf(symbol, sizeof symbol, "%s%.*s", underscore, (int)cgu->table_symbol.len,
               (const char *)cgu->table_symbol.ptr);
    } else {
      table_symbol(scan.format, units, unit, symbol, sizeof symbol);
    }
    ms_strbuild_append(out, ms_strbuild_span(&scan.out));
    write_section(scan.format, symbol, out);
    write_blob(&scan, &tables, &slots, scan.order.ptr, symbol, out);
    if (cgu == NULL && unit == 0 && units > 1) {
      write_set(scan.format, units, out);
    }
  }
  asm_scan_free(&scan);
  return ok;
}

bool link_asm_tables(MsArena *arena, const MirModule *module, const MirTableInfo *info, MsSpan assembly,
                     uint32_t unit, uint32_t units, MsStrBuild *out, MsStrBuild *why) {
  return emit_asm_tables(arena, module, NULL, info, assembly, unit, units, out, why);
}

bool link_asm_tables_cgu(MsArena *arena, const MirModule *module, const MirCgu *cgu, const MirTableInfo *info,
                         MsSpan assembly, MsStrBuild *out, MsStrBuild *why) {
  return emit_asm_tables(arena, module, cgu, info, assembly, 0, 1, out, why);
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
