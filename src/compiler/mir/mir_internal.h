/* compiler/mir/mir_internal.h: shared internal declarations across compiler/mir/. */
#ifndef MS_COMPILER_MIR_MIR_INTERNAL_H
#define MS_COMPILER_MIR_MIR_INTERNAL_H

#include "base/arena.h"
#include "base/message.h"
#include "base/strbuild.h"
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_data.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/mir/mir_verify.h"

static inline void mir_put_le32(uint8_t *dst, uint32_t value) {
  for (uint32_t index = 0; index < 4; index++) dst[index] = (uint8_t)(value >> (8 * index));
}

static inline void mir_put_le64(uint8_t *dst, uint64_t value) {
  for (uint32_t index = 0; index < 8; index++) dst[index] = (uint8_t)(value >> (8 * index));
}

/* ---- open-addressed uint64 map & persistent sets/maps (mir_persist.c) ---- */

typedef struct MirHash {
  uint64_t *key, *val;
  uint8_t *used;
  uint32_t cap, n;
} MirHash;

bool mh_get(const MirHash *map, uint64_t key, uint64_t *value);
static inline bool mh_has(const MirHash *map, uint64_t key) { return mh_get(map, key, NULL); }
bool mh_put(MsArena *arena, MirHash *map, uint64_t key, uint64_t value);
uint64_t *mh_keys(MsArena *arena, const MirHash *map);

typedef struct PNode PNode;
typedef struct OwnerSet {
  const PNode *root;
  uint32_t height;
} OwnerSet;

void owner_insert(MsArena *arena, OwnerSet *set, uint32_t value);
bool owner_remove(MsArena *arena, OwnerSet *set, uint32_t value);
bool owner_has(const OwnerSet *set, uint32_t value);
bool owner_equal(const OwnerSet *x, const OwnerSet *y);
uint32_t owner_first(const OwnerSet *set);
static inline bool owner_is_empty(const OwnerSet *set) { return set->root == NULL; }
uint32_t *owner_to_vec(MsArena *arena, const OwnerSet *set, uint32_t *count);

typedef struct PMapNode PMapNode;
typedef struct PosMap {
  const PMapNode *root;
  uint32_t height, len;
} PosMap;

bool posmap_get(const PosMap *map, uint32_t key, uint64_t *out);
void posmap_insert(MsArena *arena, PosMap *map, uint32_t key, uint64_t value);
bool posmap_remove(MsArena *arena, PosMap *map, uint32_t key);
uint64_t *posmap_values(MsArena *arena, const PosMap *map);
uint32_t posmap_values_into(const PosMap *map, uint64_t *out);
bool posmap_same_values(const PosMap *x, const PosMap *y);

/* ---- shared sorting key (mir_module.c) ---- */

typedef struct MirIdSpan {
  uint32_t id;
  MsSpan name;
} MirIdSpan;

int64_t mir_cmp_id_span(uint8_t *env, const uint8_t *a, const uint8_t *b);

/* ---- passes ---- */

bool mir_func_is_raw(const MirFunc *func, bool *closes);
bool mir_elaborate(MirModule *module, MsStrBuild *error);
bool mir_depth_mark(MirModule *module);
bool mir_depth_lower(MirModule *module);
bool mir_expand(MirModule *module, bool checks);
bool mir_expand_owned(MirModule *module);

/* Rewrites functions that return an array to write it into caller-made storage (mir_array_ret.c). */
void mir_array_results(MirModule *module);

enum { MIR_DESC_SHARED = 5, MIR_DESC_POD = 6, MIR_DESC_LIST = 7, MIR_DESC_MAP = 8, MIR_DESC_SET = 9,
       MIR_DESC_CUSTOM = 10 };
enum { MIR_DESC_BYTES = 64, MIR_DESC_INNER0 = 16, MIR_DESC_INNER1 = 24, MIR_DESC_DROP = 32,
       MIR_DESC_COPY = 40, MIR_DESC_EQ = 48, MIR_DESC_HASH = 56 };
#define MIR_FORGOTTEN_SCOPE ((UINT32_C(1) << (32 - MIR_SCOPE_SHIFT)) - 1)

typedef struct MirDescPlan {
  MsSpan runtime;
  uint32_t size, align, kind;
  MirTy inner[2];
  MirTy slot_glue;
  bool has_eq_hash;
  uint32_t eq, hash;
} MirDescPlan;

MirDescPlan mir_desc_plan(const MirModule *module, MirLayouts *layouts, MirTy key);
void mir_desc_glue(MirModule *module);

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
bool mir_glue(MirModule *module, MirGlue *glue);
uint32_t mir_glue_list_release(MirModule *module, MirTy ty);
void mir_glue_run_and_expand(MirModule *module, MirGlue *glue);

void mir_lower_ops(MirModule *module, const MirGlue *glue);

/* ---- static data and shape tables (mir_data.c) ---- */

void mir_data_build(MirModule *module, const MirGlue *glue, MirData *out);
void mir_shape_desc_types(const MirModule *module, MirLayouts *layouts, MirTy ty, MirIdList *out);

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

typedef struct ElState {
  PosMap seq, at;
  OwnerSet odd;
  uint32_t next;
  ElNode *tip;
  bool tainted;
} ElState;

typedef struct ElOwner { uint32_t pos; MirValue v; ElSt st; } ElOwner;

enum {
  EL_F_PARAM_OWNED = 1 << 0, EL_F_DISOWN_MOVE = 1 << 1, EL_F_UNPIN_LIVE = 1 << 2,
  EL_F_REOWNED = 1 << 3, EL_F_SEEN = 1 << 4, EL_F_UNPINNED = 1 << 5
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
                    const bool *has, MirHash flagged, MirHash ckeys, const ElFparams *fparams);

/* ---- verifier internals (mir_verify*.c) ---- */

typedef struct MirVerifyCx {
  const MirModule *m;
  const MirFunc *f;
  const bool *drops;
  MsArena *arena;
  MirLayouts *layouts;
} MirVerifyCx;

MsSpan mir_verify_inst_types(const MirVerifyCx *cx, const MirInst *inst);

#endif
