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

bool mir_func_is_raw(const MirFunc *func, bool *closes);

/* ---- shared sorting key (mir_module.c) ---- */

typedef struct MirIdSpan {
  uint32_t id;
  MsSpan name;
} MirIdSpan;

int64_t mir_cmp_id_span(uint8_t *env, const uint8_t *a, const uint8_t *b);

/* ---- passes ---- */

bool mir_elaborate(MirModule *module, MsStrBuild *error);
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

/* ---- drop elaboration internals (mir_elab.c, mir_elab_emit.c) ---- */

enum { EL_LIVE, EL_MOVED, EL_MAYBE, EL_CLOSED, EL_MAYBE_CLOSED, EL_CLOSED_OR_MOVED, EL_PLAIN_KINDS };
typedef uint32_t ElSt;

typedef struct ElPart { uint32_t alt, cs, mask; } ElPart;

typedef struct ElNode {
  MirValue v;
  int64_t scope;
  const struct ElNode *next;
  bool uniform;
  MirBlock block;
} ElNode;

typedef struct PMapNode PMapNode;
typedef struct PosMap { const PMapNode *root; uint32_t height, len; } PosMap;
bool posmap_get(const PosMap *map, uint32_t key, uint64_t *out);
void posmap_insert(MsArena *arena, PosMap *map, uint32_t key, uint64_t value);
bool posmap_remove(MsArena *arena, PosMap *map, uint32_t key);
uint64_t *posmap_values(MsArena *arena, const PosMap *map);
uint32_t posmap_values_into(const PosMap *map, uint64_t *out);
bool posmap_same_values(const PosMap *x, const PosMap *y);

typedef struct ElState {
  PosMap seq, at;
  uint32_t next;
  ElNode *tip;
  bool tainted;
} ElState;

typedef struct ElOwner { uint32_t pos; MirValue v; ElSt st; } ElOwner;

enum {
  EL_F_PARAM_OWNED = 1 << 0, EL_F_DISOWN_MOVE = 1 << 1, EL_F_UNPIN_LIVE = 1 << 2,
  EL_F_REOWNED = 1 << 3, EL_F_SEEN = 1 << 4, EL_F_UNPINNED = 1 << 5, EL_F_DISOWNED = 1 << 6
};

typedef struct ElCx {
  const MirModule *m;
  MsArena *ma;
  MsStrBuild *error;
  const MirFunc *f;
  uint32_t nvalues0, nscopes, shield_enter, shield_exit, nparts, cparts;
  int64_t *tag_scope, *tag_kind, *parent;
  MirIdList *owners;
  uint8_t *vflags;
  ElPart *parts;
} ElCx;

typedef struct ElFparams { MirIdList key, param; } ElFparams;

#define el_fail(cx, ...) (ms_strbuild_printf((cx)->error, __VA_ARGS__), false)
static inline bool el_vflag(const ElCx *cx, MirValue v, uint8_t bit) {
  return cx->vflags != NULL && v <= cx->nvalues0 && (cx->vflags[v] & bit) != 0;
}
static inline void el_set_vflag(ElCx *cx, MirValue v, uint8_t bit) {
  if (v <= cx->nvalues0) cx->vflags[v] |= bit;
}
static inline int64_t el_parent_scope(const ElCx *cx, int64_t s) {
  return (uint64_t)s < cx->nscopes ? cx->parent[s] : -1;
}
static inline uint32_t el_seq_entries(ElCx *cx, const ElState *state, uint64_t *stack, size_t cap, uint64_t **out) {
  *out = state->seq.len <= cap ? stack : posmap_values(cx->ma, &state->seq);
  return *out == stack ? posmap_values_into(&state->seq, stack) : state->seq.len;
}

bool el_is_part(ElSt state);
const ElPart *el_part_of(const ElCx *cx, ElSt state);
void el_push(ElCx *cx, ElState *state, MirValue value, ElSt kind);
bool el_lookup(const ElState *state, MirValue value, uint32_t *position, ElSt *kind);
static inline bool el_get(const ElState *state, MirValue value, ElSt *kind) {
  return el_lookup(state, value, NULL, kind);
}
void el_remove(ElCx *cx, ElState *state, MirValue value);
ElOwner *el_owners(ElCx *cx, const ElState *state, uint32_t *count);
int64_t el_owner_by_position(uint8_t *env, const uint8_t *x, const uint8_t *y);
bool el_is_slot_owner(const ElCx *cx, MirValue value);
bool el_tagged(const ElCx *cx, MirValue value);
bool el_apply(ElCx *cx, ElState *state, const MirInst *inst);
MirValue *el_own_params(const ElCx *cx, uint32_t block, uint32_t *count);
bool el_emit_blocks(ElCx *cx, MirModule *m, MirFunc *f, const MirBlock *order, uint32_t norder, const ElState *entry,
                    const bool *has, const bool *flagged, const MirValue *ckeys, const MirValue *ckey_owners,
                    uint32_t nckeys, const ElFparams *fparams);


#endif
