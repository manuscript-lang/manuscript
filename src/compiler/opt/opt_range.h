/* range: shared state and interfaces across opt_range.c, opt_range_eval.c, and opt_range_prove.c. */
#ifndef MS_COMPILER_OPT_OPT_RANGE_H
#define MS_COMPILER_OPT_OPT_RANGE_H

#include "compiler/opt/opt_internal.h"

__extension__ typedef __int128 RgWide;

#define RG_ZNEW(a, T, n) MS_ARENA_NEW_ARRAY((a), T, (n))
#define RG_NEW(a, T, n) MS_ARENA_NEW_ARRAY_UNINIT((a), T, (n))

/* ---- intervals ---- */

typedef struct RgItv {
  int64_t lo, hi;
} RgItv;

#define RG_TOP ((RgItv){INT64_MIN, INT64_MAX})
#define RG_BOOL ((RgItv){0, 1})

static inline RgItv rg_point(int64_t v) { return (RgItv){v, v}; }
static inline bool rg_is_point(RgItv x) { return x.lo == x.hi; }
static inline RgItv rg_join(RgItv x, RgItv y) {
  return (RgItv){x.lo < y.lo ? x.lo : y.lo, x.hi > y.hi ? x.hi : y.hi};
}
static inline bool rg_itv_eq(RgItv x, RgItv y) { return x.lo == y.lo && x.hi == y.hi; }

static inline bool rg_meet(RgItv x, RgItv y, RgItv *out) {
  const int64_t lo = x.lo > y.lo ? x.lo : y.lo, hi = x.hi < y.hi ? x.hi : y.hi;
  if (lo > hi) return false;
  *out = (RgItv){lo, hi};
  return true;
}

static inline bool rg_fits(RgWide lo, RgWide hi) { return lo >= INT64_MIN && hi <= INT64_MAX; }

static inline RgItv rg_clamp(RgWide lo, RgWide hi) {
  if (lo < INT64_MIN) lo = INT64_MIN;
  if (hi > INT64_MAX) hi = INT64_MAX;
  return lo > hi ? RG_TOP : (RgItv){(int64_t)lo, (int64_t)hi};
}

static inline RgItv rg_exact_itv(RgWide lo, RgWide hi) {
  return rg_fits(lo, hi) ? (RgItv){(int64_t)lo, (int64_t)hi} : RG_TOP;
}

typedef enum RgArith { RG_MUL, RG_DIV } RgArith;
void rg_corners(RgArith op, RgItv x, RgItv y, RgWide *lo, RgWide *hi);

/* ---- environments ---- */

typedef struct RgEnt {
  MirValue v;
  RgItv itv;
} RgEnt;

typedef struct RgRel {
  MirValue a, b;
  bool strict;
  /* Holds in the unsigned order (from an unsigned compare); never read by the signed proofs. */
  bool uns;
} RgRel;

typedef struct RgEnv {
  MsArena *arena;
  RgEnt *ent;
  uint32_t nent, cent;
  RgRel *rel;
  uint32_t nrel, crel;
} RgEnv;

void rg_env_narrow(RgEnv *e, MirValue v, RgWide lo, RgWide hi);

/* ---- analysis state ---- */

typedef enum RgEdgeKind { RG_PLAIN, RG_THEN, RG_ELSE, RG_CASE, RG_DEFAULT } RgEdgeKind;

typedef struct RgEdge {
  uint32_t pred;
  uint8_t kind;
  int64_t key;
  const MirValue *args;
  uint32_t nargs;
} RgEdge;

typedef struct RgSquare {
  uint32_t block, index, next;
} RgSquare;

typedef struct RgAccess {
  uint32_t block, index, next;
  MirValue origin;
} RgAccess;

typedef struct RgFa {
  const MirModule *m;
  const MirFunc *f;
  uint32_t nv, nb, nrpo;
  MirBlock *rpo, *idom;
  MirDomTree dom;
  uint32_t *rpo_pos;
  /* Defining instruction (NULL for parameters) and defining block, plus non-entry block params. */
  const MirInst **def_inst;
  MirBlock *def_blk;
  uint32_t *param_blk, *param_idx;
  uint32_t *sq_head;
  RgSquare *squares;
  uint32_t nsq, csq;
  uint32_t *acc_head;
  RgAccess *accesses;
  uint32_t nacc, cacc;
  uint32_t *in_start;
  RgEdge *in;
  RgItv *base;
  uint8_t *has_base;
  RgEnv *envs;
  uint32_t *widen;
  MirValue *lenof, *lengths;
  uint32_t *last_read;
  MsArena arena, gen[2], tmp;
  uint32_t round;
} RgFa;

static inline MsArena *rg_tmp(RgFa *fa) { return &fa->tmp; }
static inline void rg_tmp_reset(RgFa *fa) { ms_arena_reset(&fa->tmp); }

static inline bool rg_term_has_val(const MirTerm *t) {
  return (t->kind == MT_CONDBR || t->kind == MT_SWITCH || t->kind == MT_RET) && t->value != MIR_NONE;
}

static inline const MirInst *rg_def_inst(const RgFa *fa, MirValue v) {
  return v < fa->nv ? fa->def_inst[v] : NULL;
}

static inline bool rg_constant(const RgFa *fa, MirValue v, int64_t *out) {
  const MirInst *i = rg_def_inst(fa, v);
  if (i == NULL || i->op != MOP_IConst || i->imm.tag != MI_INT) return false;
  *out = i->imm.i;
  return true;
}

static inline uint32_t rg_class(const RgFa *fa, MirValue v) {
  return fa->lenof[v] != MIR_NONE ? fa->lenof[v] : fa->lengths[v];
}

static inline bool rg_tracked(MirTy ty) { return ty == MIR_INT || ty == MIR_BOOL || ty == MIR_UINT64; }

/* The value a Int/UInt conversion reads: they are the same word, so facts about one hold for the other. */
static inline MirValue rg_unconv(const RgFa *fa, MirValue v) {
  for (const MirInst *d = rg_def_inst(fa, v); d != NULL && d->op == MOP_Conv && d->nargs == 1 &&
                                              rg_tracked(fa->f->values.ptr[d->res]) &&
                                              rg_tracked(fa->f->values.ptr[d->args[0]]);
       d = rg_def_inst(fa, v)) {
    v = d->args[0];
  }
  return v;
}

static inline bool rg_same_value(const RgFa *fa, MirValue a, MirValue b) {
  a = rg_unconv(fa, a);
  b = rg_unconv(fa, b);
  return a == b || (fa->lenof[a] != MIR_NONE && fa->lenof[b] == fa->lenof[a]);
}

/* ---- edits ---- */

typedef enum RgEditKind { RG_EDIT_OP, RG_EDIT_BOOL, RG_EDIT_INT, RG_EDIT_TERM } RgEditKind;

typedef struct RgEdit {
  uint8_t kind, op;
  uint32_t block, index;
  int64_t value;
  MirTerm term;
} RgEdit;

typedef struct RgEdits {
  RgEdit *v;
  uint32_t n, cap;
} RgEdits;

/* opt_range.c */
void rg_fa_init(RgFa *fa, const MirModule *m, const MirFunc *f);
bool rg_fa_solve(RgFa *fa);
void rg_fa_free(RgFa *fa);
bool rg_list_length(const RgFa *fa, MirValue v, int64_t *out);

/* opt_range_eval.c */
bool rg_get(const RgFa *fa, MirValue v, const RgEnv *env, RgItv *out);
RgEnv rg_edge_env(RgFa *fa, MsArena *arena, const RgEdge *e);
void rg_build_env(RgFa *fa, uint32_t bi, RgEnv *out);
void rg_refine_cond(RgFa *fa, MirValue cond, bool truth, RgEnv *env);
bool rg_eval(const RgFa *fa, const MirInst *inst, const RgEnv *env, RgItv *out);
void rg_collect_edits(RgFa *fa, RgEdits *out);

/* opt_range_prove.c */
MirValue *rg_length_origins(MsArena *arena, const MirModule *m, const MirFunc *f);
void rg_rel_known(const RgFa *fa, MirValue a, MirValue b, const RgEnv *env, bool *lt, bool *le);
bool rg_flat_index_fits(const RgFa *fa, const MirInst *inst, uint32_t bi, uint32_t ii, const RgEnv *env);
bool rg_index_in_bounds(RgFa *fa, MirValue idx, MirValue list, uint32_t bi, uint32_t ii, const RgEnv *env);

#endif
