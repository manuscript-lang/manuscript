/* compiler/mir/mir_analysis.h: MIR ownership modes, CFG/dominators, bit sets, ranges, and editing helpers. */
#ifndef MS_COMPILER_MIR_MIR_ANALYSIS_H
#define MS_COMPILER_MIR_MIR_ANALYSIS_H

#include "compiler/mir/mir.h"

MS_NODISCARD MS_NONNULL bool mir_result_borrowed(const MirModule *module, const MirFunc *func, const MirInst *inst);
MS_NODISCARD MS_NONNULL bool mir_result_mode(const MirModule *module, const MirFunc *func, const MirInst *inst, MirMode *mode);
void mir_arg_modes(const MirModule *module, const MirFunc *func, const MirInst *inst, MirMode *out);
bool mir_result_views(const MirModule *module, const MirFunc *func, const MirInst *inst);

static inline const MirTarget *mir_term_target_const(const MirTerm *t, uint32_t i) {
  return t->kind == MT_SWITCH ? (i < t->ncases ? &t->cases[i].target : &t->b) : (i == 0 ? &t->a : &t->b);
}
typedef void (*MirUseFn)(void *context, MirValue *value);
typedef void (*MirValueFn)(void *context, MirValue value);
void mir_term_each_value(const MirTerm *term, MirValueFn visit, void *context);

typedef struct MirPreds { const uint32_t *start; const MirBlock *list; } MirPreds;
static inline uint32_t mir_preds_count(const MirPreds *p, MirBlock b) { return p->start[b + 1] - p->start[b]; }
static inline MirBlock mir_pred(const MirPreds *p, MirBlock b, uint32_t i) { return p->list[p->start[b] + i]; }
MirPreds mir_preds(MsArena *arena, const MirFunc *func);
uint32_t mir_rpo(MsArena *arena, const MirFunc *func, MirBlock **order);
bool *mir_depth_breakers(MsArena *arena, const MirModule *module);
MirBlock *mir_dominators(MsArena *arena, const MirFunc *func, const MirBlock *order, uint32_t count, const MirPreds *preds);
bool mir_dominates(const MirBlock *idom, MirBlock a, MirBlock b);

typedef struct MirDomTree { const MirBlock *idom; const uint32_t *pre, *size; } MirDomTree;
MirDomTree mir_dom_tree(MsArena *arena, const MirFunc *func, const MirBlock *order, uint32_t reachable, const MirBlock *idom);
static inline bool mir_tree_dominates(const MirDomTree *t, MirBlock a, MirBlock b) {
  return t->idom[a] != MIR_NONE && t->idom[b] != MIR_NONE && t->pre[b] >= t->pre[a] && t->pre[b] - t->pre[a] < t->size[a];
}

uint32_t mir_inst_count(const MirFunc *func);
uint32_t *mir_use_counts(MsArena *arena, const MirFunc *func);
bool mir_is_scalar(const MirModule *module, MirTy ty);

typedef struct MirBits { uint64_t *words; uint32_t nbits; } MirBits;
MirBits mir_bits_new(MsArena *arena, uint32_t nbits);
static inline bool mir_bits_test(const MirBits *s, uint32_t i) { return i < s->nbits && ((s->words[i >> 6] >> (i & 63)) & 1) != 0; }
static inline void mir_bits_set(MirBits *s, uint32_t i) { if (i < s->nbits) s->words[i >> 6] |= UINT64_C(1) << (i & 63); }
static inline void mir_bits_clear(MirBits *s, uint32_t i) { if (i < s->nbits) s->words[i >> 6] &= ~(UINT64_C(1) << (i & 63)); }
MirBits mir_owned_values(MsArena *arena, const MirModule *module, const MirFunc *func, bool entry_params);

void mir_narrow_range(const MirModule *module, MirTy from, MirTy to, int64_t *lo, int64_t *hi);
MS_NODISCARD MS_NONNULL bool mir_sized_result_range(const MirModule *module, const MirFunc *func, const MirInst *inst, int64_t *lo, int64_t *hi);

MsName mir_name_suffixed(MirModule *module, MsName base, MsSpan suffix);
uint32_t mir_extern_intern(MirModule *module, const MirExtern *def);
void mir_block_insert(MirBlockData *block, uint32_t at, const MirInst *inst);
void mir_block_remove(MirBlockData *block, const uint32_t *dead, uint32_t ndead);
void mir_func_clone(const MirFunc *func, MirFunc *out);
void mir_func_release(MirFunc *func);
void mir_func_compact_blocks(MirFunc *func);
uint32_t mir_entry_insert_at(const MirFunc *func);

#endif
