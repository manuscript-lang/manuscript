/* compiler/mir/mir_glue_internal.h: what the glue files share: context, recursive-chain tail metadata, and
 * internal table/builder helpers. Not part of the layer's interface. */
#ifndef MS_COMPILER_MIR_MIR_GLUE_INTERNAL_H
#define MS_COMPILER_MIR_MIR_GLUE_INTERNAL_H

#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_glue.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"

enum {
  MIRGL_CLOSURE_CODE_OFFSET = 16,
  MIRGL_DEEP_DROP_HEADROOM = 192 << 10,
  MIRGL_MAX_CHAIN_FIELD = 32 /* a mask covers 32 fields */
};

typedef struct GlCx {
  MirModule *module;
  MirGlue *glue;
  MirLayouts *layouts;
  MsName name;
  MirParam param;
  MirTy ty;
  const MirTyData *data;
} GlCx;

/* The tail of a recursive-alternative chain: the field of a case that holds the same boxed alternative again. */
typedef struct GlTail {
  bool some;
  uint32_t field;
  bool optional;
  int64_t offset; /* clone: where the next block's pointer lives in this block */
} GlTail;

/* ---- table and emit helpers (mir_glue.c) ---- */

void mirgl_record(MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a, uint32_t b, uint32_t func);
uint32_t mirgl_count(const MirGlue *glue, MirGlueKind kind);
MirValue mirgl_ptr_at(MirBuilder *b, MirValue base, int64_t offset);
uint32_t mirgl_finish(MirBuilder *b);
MsName mirgl_name(MirModule *module, size_t n, const char *suffix);
uint32_t mirgl_extern(MirModule *module, const char *name, const MirTy *params, uint32_t nparams, MirTy ret,
                      bool fresh);

/* ---- type queries (mir_glue.c) ---- */

bool mirgl_is_opt(const MirModule *module, MirTy ty, MirTy *inner);
MirTy mirgl_elem(const MirModule *module, MirTy ty, bool seq);
bool mirgl_recurses(const MirModule *module, MirTy ty);

/* ---- builders (mir_glue_emit.c) ---- */

uint32_t mirgl_make_drop(MirModule *module, MirGlue *glue, MirLayouts *layouts, MirTy ty);
uint32_t mirgl_make_clone(MirModule *module, MirGlue *glue, MirLayouts *layouts, MirTy ty);
uint32_t mirgl_make_slot_drop(MirModule *module, MirTy ty);
uint32_t mirgl_make_slot_copy(MirModule *module, MirTy ty);
uint32_t mirgl_make_block_drop(MirModule *module, MirTy ty);
uint32_t mirgl_make_block_clone(MirModule *module, MirLayouts *layouts, MirTy ty);
uint32_t mirgl_make_block_clone_deny(MirModule *module);
uint32_t mirgl_wrap_deep_drop(MirModule *module, MirGlue *glue, MirLayouts *layouts, MirTy ty, uint32_t body);
uint32_t mirgl_wrap_deep_clone(MirModule *module, MirGlue *glue, MirLayouts *layouts, MirTy ty, uint32_t body);
uint32_t mirgl_make_closure_drop(MirModule *module, MirLayouts *layouts, uint32_t closure, bool framed);
uint32_t mirgl_make_closure_clone(MirModule *module, MirGlue *glue, MirLayouts *layouts, uint32_t closure);

#endif
