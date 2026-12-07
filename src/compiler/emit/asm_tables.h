/* compiler/emit/asm_tables.h: the fault tables as assembly.
 *
 * The runtime names functions and source lines in a fault trace from a table of code addresses (MsTables). Only
 * the assembler knows those addresses, so after `llc` wrote the program's assembly this step puts a label at the
 * start and end of every function and at every source place (`.loc`), asks MIR for the table bytes
 * (mir_fault_tables), and appends them to the assembly as data whose address words are label differences and
 * symbols the assembler and linker resolve. The result defines the symbol `ms_tables`. */
#ifndef MS_COMPILER_EMIT_ASM_TABLES_H
#define MS_COMPILER_EMIT_ASM_TABLES_H

#include "compiler/emit/asm_scan.h"

/* Rewrites `assembly` into `out` and appends the tables for one self-contained CGU `cgu` (its table symbol is
 * `cgu->table_symbol`; does not emit `MsTableSet`). `module` is renamed (mir_name_symbols) and `info` was made
 * before that. A function LLVM removed, or one that is not in this assembly, is left out of the tables. */
bool link_asm_tables_cgu(MsArena *arena, const MirModule *module, const MirCgu *cgu, const MirTableInfo *info,
                         MsSpan assembly, MsStrBuild *out, MsStrBuild *why);

/* Appends assembly defining `ms_tables` (`MsTableSet` ABI 4) referencing every symbol in `table_symbols[0..count-1]`. */
void link_asm_tables_set(const MsSpan *table_symbols, uint32_t count, MsStrBuild *out);

#endif
