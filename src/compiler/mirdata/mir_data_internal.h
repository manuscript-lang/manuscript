/* compiler/mirdata/mir_data_internal.h: what mir_data.c and mir_data_const.c share while building static data. */
#ifndef MS_COMPILER_MIR_MIR_DATA_INTERNAL_H
#define MS_COMPILER_MIR_MIR_DATA_INTERNAL_H

#include "compiler/mir/mir_internal.h"
#include "compiler/mirdata/mir_data.h"

typedef struct DataCx {
  MirModule *module;
  const MirGlue *glue;
  MirLayouts *layouts;
  MirData *data;
} DataCx;

uint32_t mird_add_sym(DataCx *cx, const MirDataSym *sym);
MsSpan mird_name(DataCx *cx, const char *kind, uint32_t n);

/* The symbol of long string literal `id` (created on first use), or MIR_NONE for a short one. */
uint32_t mird_string_sym(DataCx *cx, uint32_t id);

/* The shared block of payloadless case `case_index` of boxed alternative `alt` (of type `ty`), created on first
 * use; MIR_NONE when the alternative is not boxed or the case has a payload. */
uint32_t mird_unit_sym(DataCx *cx, MirTy ty, uint32_t alt, uint32_t case_index);

/* Lays out the constant a MOP_ConstView names (its recipe is documented at MirListConst) and records its symbol. */
void mird_const_view(DataCx *cx, const MirFunc *func, const MirInst *inst);

#endif
