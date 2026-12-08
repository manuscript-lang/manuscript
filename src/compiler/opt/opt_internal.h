/* compiler/opt/opt_internal.h: internal optimizer passes, shared analysis/editing helpers, and fast-path builders. */
#ifndef MS_COMPILER_OPT_OPT_INTERNAL_H
#define MS_COMPILER_OPT_OPT_INTERNAL_H

#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/opt/opt.h"

/* ---- switches ---- */

bool opt_pass_off(const char *name);

/* ---- substitution and containers ---- */

typedef struct OptSubst {
  MirValue *to;
  uint32_t n, count;
} OptSubst;

OptSubst opt_subst_new(MsArena *arena, uint32_t nvalues);
void opt_subst_set(OptSubst *s, MirValue from, MirValue to);
void opt_subst_term(MirTerm *term, const OptSubst *s);
void opt_subst_apply(MirFunc *f, OptSubst *s);

static inline MirValue opt_subst_resolve(const OptSubst *s, MirValue v) {
  while (v < s->n && s->to[v] != MIR_NONE) v = s->to[v];
  return v;
}

typedef struct OptInstVec {
  MirInst *v;
  uint32_t n, cap;
} OptInstVec;

typedef struct OptIdList {
  uint32_t *v;
  uint32_t n, cap;
} OptIdList;

void *opt_grow(MsArena *a, void *arr, uint32_t n, uint32_t *cap, size_t elem);
#define OPT_PUSH(a, arr, n, cap, T, x)                                                                       \
  do {                                                                                                       \
    if ((n) == (cap)) (arr) = (T *)opt_grow((a), (arr), (n), &(cap), sizeof(T));                             \
    (arr)[(n)++] = (x);                                                                                      \
  } while (0)

static inline void opt_inst_vec_push(MsArena *arena, OptInstVec *vec, const MirInst *inst) {
  OPT_PUSH(arena, vec->v, vec->n, vec->cap, MirInst, *inst);
}

static inline void opt_id_push(MsArena *a, OptIdList *l, uint32_t x) {
  OPT_PUSH(a, l->v, l->n, l->cap, uint32_t, x);
}

/* ---- IR editing and queries ---- */

void opt_block_set_insts(MirBlockData *b, const MirInst *src, uint32_t n);
void opt_block_set_params(MirBlockData *b, const MirBlockParam *src, uint32_t n);
void opt_block_append(MirBlockData *b, const MirInst *src, uint32_t n);

bool **opt_dead_flags(MsArena *arena, const MirFunc *f);
void opt_sweep_dead(MirFunc *f, bool *const *dead, MsArena *arena);

bool opt_imm_eq(const MirImm *a, const MirImm *b);
bool opt_op_commutative(uint8_t op, const MirImm *imm);
MirTarget opt_target_clone(MirModule *m, const MirTarget *t);
bool opt_target_eq(const MirTarget *a, const MirTarget *b);
void opt_term_set_br(MirTerm *t, MirTarget target);
MirInst opt_inst_make(MirModule *m, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirValue res,
                      MirLoc loc);
void opt_func_deep_clone(MirModule *m, const MirFunc *f, MirFunc *out);

bool opt_for_each_func(MirModule *m, bool (*pass)(MirModule *view, MirFunc *f));

static inline uint32_t *opt_new_u32_none(MsArena *a, size_t n) {
  uint32_t *p = MS_ARENA_NEW_ARRAY_UNINIT(a, uint32_t, n);
  if (n > 0) __builtin_memset(p, 0xFF, n * sizeof *p);
  return p;
}

int64_t opt_cmp_u32(uint8_t *env, const uint8_t *a, const uint8_t *b);
int64_t opt_cmp_u64(uint8_t *env, const uint8_t *a, const uint8_t *b);

static inline MirRole opt_ext_role(const MirModule *m, const MirInst *in) {
  return in->op == MOP_CallRt && in->imm.tag == MI_EXT ? (MirRole)m->externs.ptr[in->imm.a].role : MR_NONE;
}

static inline bool opt_is_ic(const MirInst *const *defs, MirValue v, int64_t *out) {
  const MirInst *d = v != MIR_NONE ? defs[v] : NULL;
  if (d == NULL || d->op != MOP_IConst) return false;
  *out = d->imm.i;
  return true;
}

static inline bool opt_is_ic_eq(const MirInst *const *defs, MirValue v, int64_t want) {
  int64_t x = 0;
  return opt_is_ic(defs, v, &x) && x == want;
}

static inline bool opt_inst_uses(const MirInst *inst, MirValue v) {
  for (uint32_t i = 0; i < inst->nargs; i++) {
    if (inst->args[i] == v) return true;
  }
  return false;
}

bool opt_term_uses(const MirTerm *term, MirValue v);
void opt_mark_term_values(const MirTerm *t, bool *flags);
bool opt_func_has_op(const MirFunc *f, MirOp op);
void opt_defs(MsArena *arena, const MirFunc *f, const MirInst ***insts_out, MirBlock **blocks_out);
void opt_block_replace_val(MirBlockData *b, MirValue from, MirValue to);
bool *opt_blocks_between(MsArena *arena, const MirFunc *f, const MirPreds *preds, MirBlock from, MirBlock to);
bool *opt_loop_body(MsArena *a, const MirFunc *f, const MirPreds *preds, MirBlock header, const MirBlock *seeds,
                    uint32_t nseeds);
MirValue *opt_splice_vals(MirModule *m, const MirValue *old, uint32_t nold, uint32_t at, const MirValue *ins,
                          uint32_t nins);

static inline const MirInst **opt_def_insts(MsArena *arena, const MirFunc *f) {
  const MirInst **insts = NULL;
  opt_defs(arena, f, &insts, NULL);
  return insts;
}

static inline MirBlock *opt_def_blocks(MsArena *arena, const MirFunc *f) {
  MirBlock *blocks = NULL;
  opt_defs(arena, f, NULL, &blocks);
  return blocks;
}

typedef struct OptIncoming {
  uint32_t *base, *off;
  MirValue *args;
} OptIncoming;

OptIncoming opt_incoming_args(MsArena *arena, const MirFunc *f);
bool opt_param_single_val(const OptIncoming *in, uint32_t row, MirValue p, const uint32_t *map, uint32_t *out);
uint32_t *opt_csr_prefix(MsArena *arena, uint32_t *start, uint32_t n);
bool opt_propagate_param_vals(const MirFunc *f, const OptIncoming *in, uint32_t *map);
void opt_drop_block_params(MirModule *m, MirFunc *f, const uint32_t *base, const bool *drop);
bool *opt_non_load_uses(MsArena *arena, const MirFunc *f);

typedef struct OptDom {
  MirPreds preds;
  MirBlock *order, *idom;
  uint32_t reachable;
} OptDom;

OptDom opt_dom_build(MsArena *arena, const MirFunc *f);

enum { OPT_CACHE_KEYS = 7 };
typedef struct OptCacheEntry {
  uint64_t k[OPT_CACHE_KEYS];
  uint32_t val;
} OptCacheEntry;

typedef struct OptCache {
  OptCacheEntry *v;
  uint32_t n, cap;
} OptCache;

uint32_t opt_cache_get(const OptCache *c, const uint64_t *k, uint32_t nk);
void opt_cache_put(MsArena *a, OptCache *c, const uint64_t *k, uint32_t nk, uint32_t val);

typedef struct OptFieldTab {
  uint32_t mask;
  bool *used;
  uint32_t *type, *field, *val;
} OptFieldTab;

OptFieldTab opt_field_tab_new(MsArena *arena, uint32_t bound);
void opt_field_tab_note(OptFieldTab *t, uint32_t type, uint32_t field, uint32_t val, bool overwrite);
uint32_t opt_field_tab_get(const OptFieldTab *t, uint32_t type, uint32_t field);
uint32_t opt_field_tab_first(OptFieldTab *t, uint32_t type, uint32_t field, uint32_t val);
uint32_t opt_fields_bound(const MirModule *m);

/* ---- passes ---- */

bool opt_unwind_sites(MirModule *m);
bool opt_unwind_pairs(MirModule *m);
bool opt_unwind_tails(MirModule *m);
bool opt_unwind_thread(MirModule *m);
bool opt_bytetake(MirModule *m);
bool opt_strfuse(MirModule *m);
bool opt_fuse(MirModule *m);
bool opt_copyelim_func(MirModule *m, MirFunc *f);
bool opt_copyelim_takes(MirModule *m);
bool opt_lastuse_func(MirModule *m, MirFunc *f);
bool opt_range_func(MirModule *m, MirFunc *f);
bool opt_entry_ranges(MirModule *m);
bool opt_simplify_func(MirModule *m, MirFunc *f);
uint32_t opt_sortgen_drift(MirModule *m, uint32_t g, MirTy elem);
bool opt_sortgen(MirModule *m);
bool opt_viewfast(MirModule *m);
bool opt_strfast(MirModule *m);
bool opt_pushreserve(MirModule *m);
bool opt_bytesfast(MirModule *m);
bool opt_splitview(MirModule *m);
bool opt_probe(MirModule *m);
bool opt_appendfast(MirModule *m);
bool opt_exit_drops(MirModule *m);
bool opt_fieldload(MirModule *m);
bool opt_inline(MirModule *m);

/* ---- simplify sub-passes ---- */

bool opt_simplify_fold(MirModule *m, MirFunc *f);
bool opt_simplify_phis_func(MirModule *m, MirFunc *f);
bool opt_simplify_branches(MirModule *m, MirFunc *f);
bool opt_simplify_cse(MirModule *m, MirFunc *f);

/* ---- inliner ---- */

#define OPT_INLINE_BASE_THRESHOLD 60u
#define OPT_INLINE_COMPACT_THRESHOLD 15u
#define OPT_INLINE_GROWTH_FACTOR 4u
#define OPT_INLINE_GROWTH_SLACK 200u
#define OPT_INLINE_SPECIALIZE_MAX_SIZE 400u
#define OPT_INLINE_SPECIALIZE_BUDGET 16384u

typedef struct OptInlineGraph {
  uint32_t n;
  uint32_t *off, *to;
  const bool *indirect;
  const uint32_t *itargets;
  uint32_t nit;
} OptInlineGraph;

uint32_t opt_inline_degree(const OptInlineGraph *g, uint32_t v);
uint32_t opt_inline_edge(const OptInlineGraph *g, uint32_t v, uint32_t k);
OptInlineGraph opt_inline_direct_graph(MsArena *arena, const MirModule *m);
bool *opt_inline_cyclic(MsArena *arena, const OptInlineGraph *g);
bool opt_inline_always(MirModule *m);
uint32_t opt_inline_at(MirModule *m, MirFunc *f, uint32_t bi, uint32_t ii, const MirFunc *callee, bool ret_own);
bool opt_inline_remove_dead(MirModule *m);
void opt_external_roots(const MirModule *m, bool *out);
bool opt_inline_specialize_sort_thunks(MirModule *m);
bool opt_inline_specialize_closure_args(MirModule *m);
bool opt_inline_closures(MirModule *m);
bool opt_inline_fuse_captured(MirModule *m);
MirValue *opt_inline_origin(MsArena *arena, const MirModule *m, const MirFunc *f);
bool opt_inline_ifaces(MirModule *m);
bool opt_inline_specialize_iface_args(MirModule *m);

typedef struct IcKnown {
  uint32_t n;
  uint32_t *code;
  const MirValue **caps;
  uint32_t *ncaps;
  uint32_t count;
} IcKnown;

bool ic_known_has(const IcKnown *k, MirValue v);
IcKnown ic_known_aliased(MsArena *arena, const MirModule *m, const MirFunc *f);
bool ic_delete_unused(MirModule *m, uint32_t fi);
bool ic_closure_usable(const MirFunc *f);

/* ---- fast-path builder helpers ---- */

enum {
  OPT_STR_WORD = 8,
  OPT_STR_TAG_SHIFT = 62,
  OPT_STR_INLINE_LEN_SHIFT = 56,
  OPT_STR_INLINE_MAX = 15,
  OPT_STR_SPARE_SHIFT = 31,
  OPT_STR_LEN_MASK = 0x7fffffff,
};
#define OPT_STR_SPARE_FIELD ((INT64_C(1) << 30) - 1)
#define OPT_STR_ASCII (INT64_C(1) << 61)

static inline MirValue ob_past(MirBuilder *b, MirValue p, MirValue by) {
  return mir_b_emit2(b, MOP_PtrAdd, p, by, mir_imm_none(), MIR_PTR);
}

static inline MirValue ob_add(MirBuilder *b, MirValue p, int64_t at) {
  return at == 0 ? p : ob_past(b, p, mir_b_iconst(b, at));
}

static inline MirValue ob_load(MirBuilder *b, MirValue base, int64_t at, MirTy ty) {
  return mir_b_load(b, ob_add(b, base, at), ty);
}

/* A load or store of a field of a list or bytes header through a pointer. The emitter tags it as header memory, which no
 * element store aliases, so a loop that stores bytes keeps the length and data pointer in registers. */
static inline MirValue ob_load_header(MirBuilder *b, MirValue base, int64_t at, MirTy ty) {
  MirImm imm = mir_imm_ty(ty);
  imm.b = 2;
  return mir_b_emit1(b, MOP_Load, ob_add(b, base, at), imm, ty);
}

static inline void ob_store_header(MirBuilder *b, MirValue addr, MirValue v) {
  MirImm imm = mir_imm_none();
  imm.b = 2;
  (void)mir_b_emit2(b, MOP_Store, addr, v, imm, MIR_NONE);
}

static inline MirValue ob_loadu(MirBuilder *b, MirValue p, int64_t width) {
  return mir_b_emit1(b, MOP_PtrLoadU, p, (MirImm){.tag = MI_INT, .i = width}, MIR_INT);
}

static inline void ob_storeu(MirBuilder *b, MirValue p, MirValue v, int64_t width) {
  (void)mir_b_emit2(b, MOP_PtrStoreU, p, v, (MirImm){.tag = MI_INT, .i = width}, MIR_NONE);
}

static inline MirValue ob_int(MirBuilder *b, MirOp op, MirValue x, int64_t y) {
  return mir_b_binop(b, op, x, mir_b_iconst(b, y));
}

static inline MirValue ob_and(MirBuilder *b, MirValue x, MirValue y) { return mir_b_binop(b, MOP_And, x, y); }

static inline MirValue ob_or(MirBuilder *b, MirValue x, MirValue y) { return mir_b_binop(b, MOP_Or, x, y); }

static inline MirValue ob_all(MirBuilder *b, const MirValue *xs, uint32_t n) {
  MirValue acc = xs[0];
  for (uint32_t i = 1; i < n; i++) {
    acc = ob_and(b, acc, xs[i]);
  }
  return acc;
}

static inline MirValue ob_icmp_k(MirBuilder *b, MirCc cc, MirValue x, int64_t y) {
  return mir_b_icmp(b, cc, x, mir_b_iconst(b, y));
}

static inline MirValue ob_flag(MirBuilder *b, MirTy ty, int64_t v) {
  if (ty == MIR_BOOL) {
    return mir_b_bconst(b, v != 0);
  }
  const MirValue n = mir_b_iconst(b, v);
  return ty == MIR_INT ? n : mir_b_emit1(b, MOP_Conv, n, mir_imm_none(), ty);
}

static inline MirVar ob_var(MirBuilder *b, MirTy ty, MirValue init) {
  const MirVar v = mir_b_declare_var(b, ty, MM_BORROW);
  mir_b_def_var(b, v, init);
  return v;
}

static inline MirVar ob_ivar(MirBuilder *b, MirValue init) { return ob_var(b, MIR_INT, init); }

static inline MirBlock ob_if(MirBuilder *b, MirValue cond) {
  const MirBlock t = mir_b_new_block(b), join = mir_b_new_block(b);
  mir_b_cond(b, cond, t, join);
  mir_b_enter(b, t);
  return join;
}

static inline MirBlock ob_if_ret(MirBuilder *b, MirValue cond) {
  const MirBlock t = mir_b_new_block(b), rest = mir_b_new_block(b);
  mir_b_cond_enter(b, cond, t, rest);
  return rest;
}

typedef struct ObPick {
  MirBlock other, join;
  MirValue out;
} ObPick;

static inline ObPick ob_pick(MirBuilder *b, MirTy ty, MirValue cond) {
  const MirBlock ta = mir_b_new_block(b), tc = mir_b_new_block(b), join = mir_b_new_block(b);
  const MirValue out = mir_b_add_block_param(b, join, ty, MM_BORROW);
  mir_b_cond_enter(b, cond, ta, tc);
  return (ObPick){tc, join, out};
}

static inline void ob_pick_else(MirBuilder *b, const ObPick *p, MirValue first) {
  mir_b_br(b, p->join, &first, 1);
  mir_b_switch_to(b, p->other);
}

static inline MirValue ob_pick_end(MirBuilder *b, const ObPick *p, MirValue second) {
  mir_b_br(b, p->join, &second, 1);
  mir_b_enter(b, p->join);
  return p->out;
}

typedef struct ObLoop {
  MirBlock head, exit;
} ObLoop;

static inline ObLoop ob_loop(MirBuilder *b) {
  const MirBlock head = mir_b_new_block(b), exit = mir_b_new_block(b);
  mir_b_jmp(b, head);
  mir_b_switch_to(b, head);
  return (ObLoop){head, exit};
}

static inline void ob_loop_end(MirBuilder *b, const ObLoop *l) {
  mir_b_jmp(b, l->head);
  mir_b_seal_block(b, l->head);
  mir_b_enter(b, l->exit);
}

static inline void ob_brk_if(MirBuilder *b, MirValue cond, MirBlock exit) {
  const MirBlock go = mir_b_new_block(b);
  mir_b_cond(b, cond, exit, go);
  mir_b_enter(b, go);
}

static inline MirValue ob_mem_slot(MirBuilder *b, MirValue v, MirTy ty) {
  return ty == MIR_PTR ? v : mir_b_slot_with(b, ty, v, false);
}

static inline void ob_store_pair(MirBuilder *b, MirValue out, MirValue lo, MirValue hi) {
  mir_b_store(b, out, lo);
  mir_b_store(b, ob_add(b, out, OPT_STR_WORD), hi);
}

static inline MirValue ob_byte_at(MirBuilder *b, MirValue p, MirValue i) { return ob_loadu(b, ob_past(b, p, i), 1); }

static inline MirValue ob_str_tag(MirBuilder *b, MirValue w1) { return ob_int(b, MOP_Ushr, w1, OPT_STR_TAG_SHIFT); }
static inline MirValue ob_str_is_inline(MirBuilder *b, MirValue w1) {
  return ob_icmp_k(b, MCC_EQ, ob_str_tag(b, w1), 1);
}
static inline MirValue ob_str_inline_len(MirBuilder *b, MirValue w1) {
  return ob_int(b, MOP_And, ob_int(b, MOP_Ushr, w1, OPT_STR_INLINE_LEN_SHIFT), OPT_STR_INLINE_MAX);
}
static inline MirValue ob_str_flat_len(MirBuilder *b, MirValue w1) { return ob_int(b, MOP_And, w1, OPT_STR_LEN_MASK); }

typedef struct ObStrBytes {
  MirValue data, len;
} ObStrBytes;

static inline ObStrBytes ob_str_bytes(MirBuilder *b, MirValue slot) {
  const MirValue w0 = ob_load(b, slot, 0, MIR_PTR), w1 = ob_load(b, slot, OPT_STR_WORD, MIR_INT);
  const MirValue inl = ob_str_is_inline(b, w1);
  return (ObStrBytes){mir_b_select(b, inl, slot, w0),
                      mir_b_select(b, inl, ob_str_inline_len(b, w1), ob_str_flat_len(b, w1))};
}

static inline uint32_t ob_finish(MirBuilder *b) {
  uint32_t id = MIR_NONE;
  return mir_b_finish(b, &id) ? id : MIR_NONE;
}

#endif
