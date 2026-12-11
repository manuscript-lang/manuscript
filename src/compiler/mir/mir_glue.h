/* compiler/mir/mir_glue.h: the table of generated glue functions (drop, clone, closure, block and slot helpers) a module
 * carries: made by compiler/mirpass, read by compiler/mirdata (descriptor relocations) and the backends. */
#ifndef MS_COMPILER_MIR_MIR_GLUE_H
#define MS_COMPILER_MIR_MIR_GLUE_H

#include "base/list.h"
#include "compiler/mir/mir.h"

typedef enum MirGlueKind {
  MG_DROP, MG_CLONE, MG_CLOSURE_DROP, MG_CLOSURE_DROP_FRAMED, MG_CLOSURE_CLONE,
  MG_BLOCK_DROP, MG_BLOCK_CLONE, MG_BLOCK_CLONE_DENY, MG_SLOT_DROP, MG_SLOT_COPY
} MirGlueKind;

typedef struct MirGlueEntry {
  uint8_t kind;
  uint32_t a;
  MirTy ty;
  uint32_t func;
} MirGlueEntry;

MS_LIST_DEFINE(MirGlueEntryList, mir_glue_entry_list, MirGlueEntry)

typedef struct MirGlue {
  MirGlueEntryList entries;
} MirGlue;

void mir_glue_free(MirGlue *glue);
uint32_t mir_glue_find(const MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a);

#endif
