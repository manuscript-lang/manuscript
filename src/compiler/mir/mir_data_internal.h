/* compiler/mir/mir_data_internal.h: shared helpers between mir_data.c and mir_shape_table.c. */
#ifndef MS_COMPILER_MIR_MIR_DATA_INTERNAL_H
#define MS_COMPILER_MIR_MIR_DATA_INTERNAL_H

#include "compiler/mir/mir_data.h"
#include "compiler/mir/mir_layout.h"

typedef struct DataCx {
  MirModule *module;
  const MirGlue *glue;
  MirLayouts *layouts;
  MirData *data;
} DataCx;

uint32_t mird_add_sym(DataCx *cx, const MirDataSym *sym);
MsSpan mird_name(DataCx *cx, const char *kind, uint32_t n);
MirRef mird_descriptor(DataCx *cx, MirTy key);
void mird_visit_shape(DataCx *cx, const MirFunc *func, const MirInst *inst);
void mir_shape_desc_types(const MirModule *module, MirLayouts *layouts, MirTy ty, MirIdList *out);

#endif
