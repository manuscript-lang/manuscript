/* compiler/mir/mir_cgu.h: partitions a renamed MirModule into self-contained per-file Codegen Units (CGUs)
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
#include "compiler/mir/mir_data.h"
#include "compiler/mir/mir_glue.h"
#include "compiler/mir/mir_tables.h"

typedef struct MirCgu {
  MsSpan tag;            /* logical CGU identity (`__ms_common`, `__ms_glue_0`..`7`, or file path) */
  MsSpan table_symbol;   /* `ms_tables` when single-unit, else `ms_tables_<16hex>` */
  bool defines_data;     /* defines all `MirData` symbols */
  bool defines_main;     /* defines C `main(argc, argv)` */
  uint32_t *funcs;       /* global function ids defined in this CGU, sorted by canonical symbol name */
  uint32_t nfuncs;
  uint32_t *ref_funcs;   /* external global function ids referenced by this CGU, sorted by canonical name */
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

/* Builds a CGU partition of `module` (call after `mir_name_symbols` and `mir_data_name_symbols`).
 * When `single_unit` is true (or the module has <= 1 distinct source file), produces one single-unit CGU. */
void mir_cgu_plan_build(const MirModule *module, const MirData *data, const MirGlue *glue,
                        const MirTableInfo *full_tables, bool single_unit, MirCguPlan *out);

void mir_cgu_plan_free(MirCguPlan *plan);

#endif
