/* compiler/mir/mir_elab.h: drop elaboration, the state its source files share (mir_elab*.c). */
#ifndef MS_COMPILER_MIR_MIR_ELAB_H
#define MS_COMPILER_MIR_MIR_ELAB_H

#include "compiler/mir/mir_internal.h"

enum {
  EL_LIVE,
  EL_MOVED,
  EL_MAYBE,
  EL_CLOSED,
  EL_MAYBE_CLOSED,
  EL_CLOSED_OR_MOVED,
  EL_PLAIN_KINDS
};
typedef uint32_t ElSt;

typedef struct ElPart {
  uint32_t alt, cs, mask;
} ElPart;

typedef struct ElNode {
  MirValue v;
  int64_t scope;
  const struct ElNode *next;
  bool uniform;
  MirBlock block;
} ElNode;

typedef struct ElState {
  PosMap seq;
  PosMap at;
  OwnerSet odd;
  uint32_t next;
  ElNode *tip;
  bool tainted;
} ElState;

typedef struct ElOwner {
  uint32_t pos;
  MirValue v;
  ElSt st;
} ElOwner;

enum {
  EL_F_PARAM_OWNED = 1 << 0,
  EL_F_DISOWN_MOVE = 1 << 1,
  EL_F_UNPIN_LIVE = 1 << 2,
  EL_F_REOWNED = 1 << 3,
  EL_F_SEEN = 1 << 4,
  EL_F_UNPINNED = 1 << 5,
};

typedef struct ElCx {
  const MirModule *m;
  MsArena *ma;
  MsStrBuild *error;
  const MirFunc *f;
  uint32_t nvalues0;
  int64_t *tag_scope;
  int64_t *tag_kind;
  MirIdList *owners;
  int64_t *parent;
  uint8_t *vflags;
  uint32_t nscopes;
  uint32_t shield_enter, shield_exit;
  ElPart *parts;
  uint32_t nparts, cparts;
} ElCx;

typedef struct ElFparams {
  MirIdList key, param;
} ElFparams;

#define el_fail(cx, ...) (ms_strbuild_printf((cx)->error, __VA_ARGS__), false)

static inline bool el_vflag(const ElCx *cx, MirValue v, uint8_t bit) {
  return cx->vflags != NULL && v <= cx->nvalues0 && (cx->vflags[v] & bit) != 0;
}

static inline void el_set_vflag(ElCx *cx, MirValue v, uint8_t bit) {
  if (v <= cx->nvalues0) {
    cx->vflags[v] |= bit;
  }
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
ElOwner *el_odd(ElCx *cx, const ElState *state, uint32_t *count);

bool el_is_slot_owner(const ElCx *cx, MirValue value);
bool el_tagged(const ElCx *cx, MirValue value);

bool el_apply(ElCx *cx, ElState *state, const MirInst *inst);
MirValue *el_own_params(const ElCx *cx, uint32_t block, uint32_t *count);
bool el_analyze(ElCx *cx, const MirBlock *order, uint32_t norder, ElState *entry, bool *has);

bool el_emit_blocks(ElCx *cx, MirModule *m, MirFunc *f, const MirBlock *order, uint32_t norder, const ElState *entry,
                    const bool *has, MirHash flagged, MirHash ckeys, const ElFparams *fparams);

#endif
