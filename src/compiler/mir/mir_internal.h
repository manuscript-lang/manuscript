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

/* ---- little-endian serialization helpers ---- */

static inline void mir_put_le32(uint8_t *dst, uint32_t value) {
  for (uint32_t index = 0; index < 4; index++) {
    dst[index] = (uint8_t)(value >> (8 * index));
  }
}

static inline void mir_put_le64(uint8_t *dst, uint64_t value) {
  for (uint32_t index = 0; index < 8; index++) {
    dst[index] = (uint8_t)(value >> (8 * index));
  }
}

/* ---- open-addressed uint64 map (mir_persist.c) ---- */

typedef struct MirHash {
  uint64_t *key, *val;
  uint8_t *used;
  uint32_t cap, n;
} MirHash;

bool mh_get(const MirHash *map, uint64_t key, uint64_t *value);
static inline bool mh_has(const MirHash *map, uint64_t key) {
  return mh_get(map, key, NULL);
}
bool mh_put(MsArena *arena, MirHash *map, uint64_t key, uint64_t value);
uint64_t *mh_keys(MsArena *arena, const MirHash *map);

/* ---- persistent dense sets and maps (mir_persist.c) ---- */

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
  uint32_t height;
  uint32_t len;
} PosMap;

bool posmap_get(const PosMap *map, uint32_t key, uint64_t *out);
void posmap_insert(MsArena *arena, PosMap *map, uint32_t key, uint64_t value);
bool posmap_remove(MsArena *arena, PosMap *map, uint32_t key);
uint64_t *posmap_values(MsArena *arena, const PosMap *map);
uint32_t posmap_values_into(const PosMap *map, uint64_t *out);
bool posmap_same_values(const PosMap *x, const PosMap *y);

/* ---- passes (elaborate, depth, expand, descriptors, glue, lower_ops) ---- */

bool mir_func_is_raw(const MirFunc *func, bool *closes);
bool mir_elaborate(MirModule *module, MsStrBuild *error);
bool mir_depth_mark(MirModule *module);
bool mir_depth_lower(MirModule *module);
bool mir_expand(MirModule *module, bool checks);
bool mir_expand_owned(MirModule *module);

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
  uint32_t a, b;
  MirTy ty;
  uint32_t func;
} MirGlueEntry;

MS_LIST_DEFINE(MirGlueEntryList, mir_glue_entry_list, MirGlueEntry)

typedef struct MirGlue {
  MirGlueEntryList entries;
  MirIdList bodies;
} MirGlue;

void mir_glue_free(MirGlue *glue);
uint32_t mir_glue_find(const MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a, uint32_t b);
bool mir_glue(MirModule *module, MirGlue *glue);
uint32_t mir_glue_list_release(MirModule *module, MirTy ty);
void mir_glue_run_and_expand(MirModule *module, MirGlue *glue);

enum {
  MIRGL_CLOSURE_CODE_OFFSET = 16,
  MIRGL_DEEP_DROP_HEADROOM = 192 << 10,
  MIRGL_MAX_CHAIN_FIELD = 32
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

typedef struct GlTail {
  bool some;
  uint32_t field;
  bool optional;
  int64_t offset;
} GlTail;

void mirgl_record(MirGlue *glue, MirGlueKind kind, MirTy ty, uint32_t a, uint32_t b, uint32_t func);
uint32_t mirgl_count(const MirGlue *glue, MirGlueKind kind);
MirValue mirgl_ptr_at(MirBuilder *b, MirValue base, int64_t offset);
uint32_t mirgl_finish(MirBuilder *b);
MsName mirgl_name(MirModule *module, size_t n, const char *suffix);
uint32_t mirgl_extern(MirModule *module, const char *name, const MirTy *params, uint32_t nparams, MirTy ret, bool fresh);
bool mirgl_is_opt(const MirModule *module, MirTy ty, MirTy *inner);
MirTy mirgl_elem(const MirModule *module, MirTy ty, bool seq);
bool mirgl_recurses(const MirModule *module, MirTy ty);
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

void mir_lower_ops(MirModule *module, const MirGlue *glue);

/* ---- static data and shape tables (mir_data.c, mir_shape_table.c) ---- */

typedef struct DataCx {
  MirModule *module;
  const MirGlue *glue;
  MirLayouts *layouts;
  MirData *data;
} DataCx;

void mir_data_build(MirModule *module, const MirGlue *glue, MirData *out);
uint32_t mird_add_sym(DataCx *cx, const MirDataSym *sym);
MsSpan mird_name(DataCx *cx, const char *kind, uint32_t n);
MirRef mird_descriptor(DataCx *cx, MirTy key);
void mird_visit_shape(DataCx *cx, const MirFunc *func, const MirInst *inst);
void mir_shape_desc_types(const MirModule *module, MirLayouts *layouts, MirTy ty, MirIdList *out);

/* ---- verifier internals (mir_verify*.c) ---- */

typedef struct MirVerifyCx {
  const MirModule *m;
  const MirFunc *f;
  const bool *drops;
  MsArena *arena;
  MirLayouts *layouts;
} MirVerifyCx;

MsSpan mir_verify_inst_types(const MirVerifyCx *cx, const MirInst *inst);

typedef struct Mv {
  MirVerifyErrors *errs;
  MirVerifyCx cx;
  MsArena scratch;
  bool require_locs;
  uint32_t first;
} Mv;

static inline bool mv_clean(const Mv *v) { return v->errs->errors.len == v->first; }
void mv_err_(Mv *v, MirBlock block, const char *fmt, ...);
#define mv_err(v, block, ...) mv_err_((v), (block), MS_FMT_ARGS(__VA_ARGS__))
const char *mv_op_name(const MirInst *in);
MirTy mv_ty(const Mv *v, MirValue x);
bool mv_rc(const Mv *v, MirValue x);
MirMode *mv_modes(Mv *v, const MirInst *in);
void mv_scoped_closures(Mv *v);
void mv_check_ownership(Mv *v, const MirBlock *rpo, uint32_t count);

#endif
