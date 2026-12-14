/* compiler/mir/mir_internal.h: shared internal declarations across compiler/mir/. */
#ifndef MS_COMPILER_MIR_MIR_INTERNAL_H
#define MS_COMPILER_MIR_MIR_INTERNAL_H

#include "base/arena.h"
#include "base/message.h"
#include "base/strbuild.h"
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/mir/mir_data.h"

static inline void mir_put_le32(uint8_t *dst, uint32_t value) {
  for (uint32_t index = 0; index < 4; index++) dst[index] = (uint8_t)(value >> (8 * index));
}

static inline void mir_put_le64(uint8_t *dst, uint64_t value) {
  for (uint32_t index = 0; index < 8; index++) dst[index] = (uint8_t)(value >> (8 * index));
}


/* ---- shared sorting key (mir_module.c) ---- */

typedef struct MirIdSpan {
  uint32_t id;
  MsSpan name;
} MirIdSpan;

int64_t mir_cmp_id_span(uint8_t *env, const uint8_t *a, const uint8_t *b);

/* ---- passes ---- */

bool mir_depth_mark(MirModule *module);
bool mir_depth_lower(MirModule *module);
bool mir_expand(MirModule *module, bool checks);
bool mir_expand_owned(MirModule *module);

/* Rewrites functions that return an array to write it into caller-made storage (mir_array_ret.c). */
void mir_array_results(MirModule *module);

bool mir_glue(MirModule *module, MirGlue *glue);
uint32_t mir_glue_list_release(MirModule *module, MirTy ty);
void mir_glue_run_and_expand(MirModule *module, MirGlue *glue);

void mir_lower_ops(MirModule *module, const MirGlue *glue);

/* ---- shared instruction-emission helpers ---- */

typedef struct MirEmit {
  MirModule *m;
  MirFunc *f;
  MirInstList *out;
  MirLoc loc;
} MirEmit;

static inline MirValue me_op(MirEmit *e, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirTy ty) {
  const MirValue res = ty == MIR_NONE ? MIR_NONE : mir_new_value(e->f, ty);
  mir_inst_list_push(e->out, mir_inst(op, imm, res, e->loc, mir_args_copy(e->m, args, nargs), nargs));
  return res;
}
static inline MirValue me_op1(MirEmit *e, MirOp op, MirValue a, MirImm imm, MirTy ty) {
  return me_op(e, op, &a, 1, imm, ty);
}
static inline MirValue me_op2(MirEmit *e, MirOp op, MirValue a, MirValue b, MirImm imm, MirTy ty) {
  const MirValue args[2] = {a, b};
  return me_op(e, op, args, 2, imm, ty);
}
static inline MirValue me_int(MirEmit *e, int64_t v) { return me_op(e, MOP_Const, NULL, 0, mir_imm_int(v), MIR_INT); }
static inline MirValue me_ptr_add(MirEmit *e, MirValue base, int64_t off) {
  return off == 0 ? base : me_op2(e, MOP_PtrAdd, base, me_int(e, off), mir_imm_none(), MIR_PTR);
}
static inline MirValue me_call_ext(MirEmit *e, uint32_t ext, const MirValue *args, uint32_t nargs, MirTy ret) {
  return me_op(e, MOP_Call, args, nargs, mir_imm_ext(ext), ret);
}
static inline uint32_t mir_pass_extern(MirModule *m, uint32_t *cache, const char *name, const MirTy *params,
                                       uint32_t nparams, MirTy ret, bool fresh, bool leaf, MirRole role) {
  if (cache != NULL && *cache != MIR_NONE) return *cache;
  MirParam buf[4];
  for (uint32_t i = 0; i < nparams && i < 4; i++) buf[i] = (MirParam){params[i], MM_BORROW};
  const MirExtern def = {.name = mir_name(m, ms_span_of_text(name)), .params = buf, .nparams = nparams,
                         .ret = ret, .fresh = fresh, .leaf = leaf, .role = (uint8_t)role};
  const uint32_t id = mir_extern_intern(m, &def);
  if (fresh) m->externs.ptr[id].fresh = true;
  if (cache != NULL) *cache = id;
  return id;
}

#endif
