/* compiler/opt/opt_internal.h: internal optimizer passes and shared IR helpers. */
#ifndef MS_COMPILER_OPT_OPT_INTERNAL_H
#define MS_COMPILER_OPT_OPT_INTERNAL_H

#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/opt/opt.h"

/* ---- switches & containers ---- */

typedef struct OptSubst { MirValue *to; uint32_t n, count; } OptSubst;
OptSubst opt_subst_new(MsArena *arena, uint32_t nvalues);
void opt_subst_set(OptSubst *s, MirValue from, MirValue to);
void opt_subst_term(MirTerm *term, const OptSubst *s);
void opt_subst_apply(MirFunc *f, OptSubst *s);

static inline MirValue opt_subst_resolve(const OptSubst *s, MirValue v) {
  while (v < s->n && s->to[v] != MIR_NONE) v = s->to[v];
  return v;
}

typedef struct OptInstVec { MirInst *v; uint32_t n, cap; } OptInstVec;
typedef struct OptIdList { uint32_t *v; uint32_t n, cap; } OptIdList;

void *opt_grow(MsArena *a, void *arr, uint32_t n, uint32_t *cap, size_t elem);
#define OPT_PUSH(a, arr, n, cap, T, x)                                                                       \
  do {                                                                                                       \
    if ((n) == (cap)) (arr) = (T *)opt_grow((a), (arr), (n), &(cap), sizeof(T));                             \
    (arr)[(n)++] = (x);                                                                                      \
  } while (0)

static inline void opt_inst_vec_push(MsArena *a, OptInstVec *vec, const MirInst *inst) { OPT_PUSH(a, vec->v, vec->n, vec->cap, MirInst, *inst); }
static inline void opt_id_push(MsArena *a, OptIdList *l, uint32_t x) { OPT_PUSH(a, l->v, l->n, l->cap, uint32_t, x); }

/* ---- IR editing and queries ---- */

void opt_block_set_insts(MirBlockData *b, const MirInst *src, uint32_t n);
bool **opt_dead_flags(MsArena *arena, const MirFunc *f);
void opt_sweep_dead(MirFunc *f, bool *const *dead);
MirTarget opt_target_clone_remap(MirModule *m, const MirTarget *t, const MirBlock *bmap, const MirValue *vmap, uint32_t nv);
static inline MirTarget opt_target_clone(MirModule *m, const MirTarget *t) { return opt_target_clone_remap(m, t, NULL, NULL, 0); }
MirTerm opt_term_clone_remap(MirModule *m, const MirTerm *src, const MirBlock *bmap, const MirValue *vmap, uint32_t nv);
void opt_term_set_br(MirTerm *t, MirTarget target);
MirInst opt_inst_make(MirModule *m, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirValue res, MirLoc loc);
void opt_func_deep_clone(MirModule *m, const MirFunc *f, MirFunc *out);
int64_t opt_cmp_u32(uint8_t *env, const uint8_t *a, const uint8_t *b);
uint32_t opt_max_nargs(const MirFunc *f);

static inline uint32_t opt_total_insts(const MirFunc *f) {
  uint32_t n = 0;
  for (uint32_t b = 0; b < f->blocks.len; b++) n += (uint32_t)f->blocks.ptr[b].insts.len;
  return n;
}

static inline uint32_t *opt_new_u32_none(MsArena *a, size_t n) {
  uint32_t *p = MS_ARENA_NEW_ARRAY_UNINIT(a, uint32_t, n);
  if (n > 0) __builtin_memset(p, 0xFF, n * sizeof *p);
  return p;
}

static inline bool opt_term_has_val(const MirTerm *t) {
  return (t->kind == MT_RET || t->kind == MT_CONDBR || t->kind == MT_SWITCH) && t->value != MIR_NONE;
}

static inline const MirExtern *opt_extern_of(const MirModule *m, const MirInst *in) {
  return mir_call_ext(in) && in->imm.a < m->externs.len ? &m->externs.ptr[in->imm.a] : NULL;
}

static inline MirRole opt_ext_role(const MirModule *m, const MirInst *in) {
  return mir_call_ext(in) ? (MirRole)m->externs.ptr[in->imm.a].role : MR_NONE;
}

static inline bool opt_inst_uses(const MirInst *inst, MirValue v) {
  for (uint32_t i = 0; i < inst->nargs; i++) if (inst->args[i] == v) return true;
  return false;
}

void opt_mark_term_values(const MirTerm *t, bool *flags);
bool opt_func_has_op(const MirFunc *f, MirOp op);
void opt_defs(MsArena *arena, const MirFunc *f, const MirInst ***insts_out, MirBlock **blocks_out);
bool *opt_blocks_between(MsArena *arena, const MirFunc *f, const MirPreds *preds, MirBlock from, MirBlock to);

static inline MirBlock *opt_def_blocks(MsArena *a, const MirFunc *f) { MirBlock *b = NULL; opt_defs(a, f, NULL, &b); return b; }

typedef struct OptUseSite { uint32_t block, index; } OptUseSite;
typedef struct OptValueUses { uint32_t *off; OptUseSite *sites; bool *in_term; uint32_t nv; } OptValueUses;
OptValueUses opt_value_uses(MsArena *arena, const MirFunc *f);

typedef struct OptBorrows { uint32_t *start; MirValue *list; } OptBorrows;
OptBorrows opt_borrows_of(MsArena *arena, const MirModule *m, const MirFunc *f);
void opt_borrow_hold(const OptBorrows *br, MirValue v, uint32_t nvalues, bool *held, MirValue *stack);
bool opt_held_escapes_param(const MirModule *m, const MirFunc *f, const bool *held, MirValue ignore);

typedef struct OptIncoming { uint32_t *base, *off; MirValue *args; } OptIncoming;
OptIncoming opt_incoming_args(MsArena *arena, const MirFunc *f);
bool opt_param_single_val(const OptIncoming *in, uint32_t row, MirValue p, const uint32_t *map, uint32_t *out);
void opt_drop_block_params(MirModule *m, MirFunc *f, const uint32_t *base, const bool *drop);

enum { OPT_CACHE_KEYS = 3 };
typedef struct OptCacheEntry { uint64_t k[OPT_CACHE_KEYS]; uint32_t val; } OptCacheEntry;
typedef struct OptCache { OptCacheEntry *v; uint32_t n, cap; } OptCache;
uint32_t opt_cache_get(const OptCache *c, const uint64_t *k, uint32_t nk);
void opt_cache_put(MsArena *a, OptCache *c, const uint64_t *k, uint32_t nk, uint32_t val);

/* ---- passes ---- */

bool opt_unwind_sites(MirModule *m);
bool opt_bytetake(MirModule *m);
bool opt_strfuse(MirModule *m);
bool opt_splitview(MirModule *m);
bool opt_strfast(MirModule *m);
bool opt_copyelim_func(MirModule *m, MirFunc *f);
bool opt_copyelim_takes(MirModule *m);
bool opt_lastuse_func(MirModule *m, MirFunc *f);
bool opt_simplify_func(MirModule *m, MirFunc *f);
bool opt_known_alt_drops_func(MirModule *m, MirFunc *f);
bool opt_loop_checks_func(MirModule *m, MirFunc *f);
bool opt_closure_spec(MirModule *m);
bool opt_leafinline(MirModule *m);
bool opt_strip_depth(MirModule *m);
bool opt_remove_dead(MirModule *m);

#endif
