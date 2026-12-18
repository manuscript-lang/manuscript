/* compiler/mirdata/mir_cgu.h: fault tables, canonical symbol naming, and per-file CGU partitioning. */
#ifndef MS_COMPILER_MIR_MIR_CGU_H
#define MS_COMPILER_MIR_MIR_CGU_H

#include "base/arena.h"
#include "base/sha256.h"
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_data.h"

#define MIR_TABLE_POINTERS 5
#define MIR_ENTRY_SYMBOL "ms_entry"

typedef struct MirCodeRange { uint32_t off, file, line, scope; } MirCodeRange;
typedef struct MirFuncTable { MsSpan name; uint32_t file, line, size; const MirCodeRange *ranges; uint32_t nranges; } MirFuncTable;
typedef struct MirTablePointer { size_t at, to; } MirTablePointer;
typedef struct MirTablePc { size_t at, func; uint32_t off; } MirTablePc;
typedef struct MirTables { uint8_t *blob; size_t size; MirTablePointer pointers[MIR_TABLE_POINTERS]; MirTablePc *pcs; size_t npcs; } MirTables;

void mir_fault_tables_files(MsArena *arena, const MirModule *module, const MsSpan *files, size_t nfiles,
                            const MirFuncTable *funcs, uint32_t nfuncs, const MirScope *scopes, uint32_t nscopes, MirTables *out);

typedef struct MirTableInfo { MsSpan *display; MirScope *scopes; uint32_t nscopes, first_body; } MirTableInfo;
void mir_table_info(MsArena *arena, const MirModule *module, MirTableInfo *out);
void mir_name_symbols(MirModule *module);
void mir_hash_const_view(MsSha256 *ctx, const MirListConst *view);
bool mir_debug_scalar(const MirModule *module, MirTy ty, const char **name, uint32_t *bits, uint32_t *encoding);

typedef struct MirCgu {
  MsSpan tag, table_symbol;
  bool defines_data, defines_main;
  uint32_t *funcs, nfuncs, *avail_funcs, navail_funcs, *ref_funcs, nref_funcs;
  uint32_t *ref_externs, nref_externs, *ref_data, nref_data;
  MsSpan *files; uint32_t nfiles, *file_map;
  MirTableInfo tables;
} MirCgu;

typedef struct MirCguPlan { MsArena arena; MirCgu *cgus; uint32_t ncgus; bool multi; } MirCguPlan;
void mir_cgu_plan_build(const MirModule *module, const MirData *data, const MirTableInfo *full_tables, bool single_unit, bool with_avail, MirCguPlan *out);
MsSpan mir_cgu_table_symbol(MsArena *arena, MsSpan tag);
void mir_cgu_plan_free(MirCguPlan *plan);

#endif
