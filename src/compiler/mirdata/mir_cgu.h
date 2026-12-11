/* compiler/mirdata/mir_cgu.h: partitions a renamed MirModule into self-contained per-file Codegen Units (CGUs)
 * shared by both LLVM (Release) and Cranelift (Debug) back ends.
 *
 * Each CGU owns a canonically sorted slice of functions, its exact set of referenced external functions, externs,
 * and static-data symbols, a unit-local sorted file list (`files` + `file_map`), and a unit-local `MirTableInfo`
 * under its own `ms_tables_<tag_hash>` symbol. When `multi` is true, linking adds a synthetic `tables_set.o`
 * defining `ms_tables` (`MsTableSet` ABI 4) pointing to every CGU's table block. */
#ifndef MS_COMPILER_MIR_MIR_CGU_H
#define MS_COMPILER_MIR_MIR_CGU_H

#include "base/arena.h"
#include "compiler/mir/mir.h"
#include "compiler/mirdata/mir_data.h"

/* ---- fault tables (runtime MsTables) & canonical symbols ---- */

typedef struct MirCodeRange {
  uint32_t off, file, line, scope;
} MirCodeRange;

typedef struct MirFuncTable {
  MsSpan name;
  uint32_t file; /* MIR_NONE when unknown */
  uint32_t line;
  uint32_t size; /* bytes of code */
  const MirCodeRange *ranges;
  uint32_t nranges;
} MirFuncTable;

typedef struct MirTablePointer {
  size_t at, to;
} MirTablePointer;

typedef struct MirTablePc {
  size_t at, func;
  uint32_t off;
} MirTablePc;

#define MIR_TABLE_POINTERS 5

typedef struct MirTables {
  uint8_t *blob;
  size_t size;
  MirTablePointer pointers[MIR_TABLE_POINTERS];
  MirTablePc *pcs;
  size_t npcs;
} MirTables;

void mir_fault_tables_files(MsArena *arena, const MirModule *module, const MsSpan *files, size_t nfiles,
                            const MirFuncTable *funcs, uint32_t nfuncs, const MirScope *scopes, uint32_t nscopes,
                            MirTables *out);

#define MIR_ENTRY_SYMBOL "ms_entry"

typedef struct MirTableInfo {
  MsSpan *display;     /* per function: the name a trace shows (before mir_name_symbols) */
  MirScope *scopes;    /* the unit's scope list: every MIR scope, then owned function bodies, then avail bodies */
  uint32_t nscopes;
  uint32_t first_body; /* 1-based scope id of owned function 0's body (`total_mir_scopes + 1`) */
} MirTableInfo;

void mir_table_info(MsArena *arena, const MirModule *module, MirTableInfo *out);
void mir_name_symbols(MirModule *module);
bool mir_debug_scalar(const MirModule *module, MirTy ty, const char **name, uint32_t *bits, uint32_t *encoding);

/* ---- per-file Codegen Units (CGUs) ---- */

typedef struct MirCgu {
  MsSpan tag;            /* logical CGU identity (`__ms_common`, `__ms_glue_0`..`7`, or file path) */
  MsSpan table_symbol;   /* `ms_tables` when single-unit, else `ms_tables_<16hex>` */
  bool defines_data;     /* defines all `MirData` symbols */
  bool defines_main;     /* defines C `main(argc, argv)` */
  uint32_t *funcs;       /* global function ids defined in this CGU, sorted by canonical symbol name */
  uint32_t nfuncs;
  uint32_t *avail_funcs; /* external global function ids emitted `available_externally` for LLVM inlining, sorted */
  uint32_t navail_funcs;
  uint32_t *ref_funcs;   /* external global function ids declared only (excludes funcs and avail_funcs), sorted */
  uint32_t nref_funcs;
  uint32_t *ref_externs; /* global extern ids referenced by this CGU, sorted by name */
  uint32_t nref_externs;
  uint32_t *ref_data;    /* global MirDataSym ids referenced by this CGU when !defines_data, sorted by name */
  uint32_t nref_data;
  MsSpan *files;         /* unit-local file paths referenced by this CGU, sorted alphabetically */
  uint32_t nfiles;
  uint32_t *file_map;    /* length `module->files.len`: global file id -> local index, or MIR_NONE */
  MirTableInfo tables;   /* unit-local display names and scopes (file ids remapped through `file_map`) */
} MirCgu;

typedef struct MirCguPlan {
  MsArena arena;
  MirCgu *cgus;
  uint32_t ncgus;
  bool multi;
} MirCguPlan;

/* Builds a CGU partition of `module`, with its `data` and whole-module `full_tables` (call after
 * `mir_name_symbols` and `mir_data_name_symbols`).
 * When `single_unit` is true (or the module has <= 1 distinct source file), produces one single-unit CGU.
 * When `with_avail` is true and `multi` is true, populates `avail_funcs` for cross-CGU LLVM inlining. */
void mir_cgu_plan_build(const MirModule *module, const MirData *data, const MirTableInfo *full_tables, bool single_unit,
                        bool with_avail, MirCguPlan *out);

/* Builds a 1-CGU plan for a single independently lowered file module (excluding 0-block ML_IMPORT stubs from funcs). */
void mir_cgu_plan_build_file(const MirModule *module, const MirData *data, const MirTableInfo *full_tables, MsSpan tag,
                             bool defines_main, MirCguPlan *out);

/* The table symbol of the CGU tagged `tag` in a program of several: `ms_tables_<16hex>`. */
MsSpan mir_cgu_table_symbol(MsArena *arena, MsSpan tag);

void mir_cgu_plan_free(MirCguPlan *plan);

#endif
