/* compiler/mir/mir_internal.h: shared internal declarations across compiler/mir/. */
#ifndef MS_COMPILER_MIR_MIR_INTERNAL_H
#define MS_COMPILER_MIR_MIR_INTERNAL_H

#include "base/arena.h"
#include "base/message.h"
#include "base/strbuild.h"
#include "compiler/mir/mir.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_glue.h"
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

bool mir_func_is_raw(const MirFunc *func, bool *closes);

/* ---- shared sorting key (mir_module.c) ---- */

typedef struct MirIdSpan {
  uint32_t id;
  MsSpan name;
} MirIdSpan;

int64_t mir_cmp_id_span(uint8_t *env, const uint8_t *a, const uint8_t *b);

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
