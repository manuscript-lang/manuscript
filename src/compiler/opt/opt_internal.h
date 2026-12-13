/* compiler/opt/opt_internal.h: internal optimizer passes, shared IR/range helpers, and fast-path builders. */
#ifndef MS_COMPILER_OPT_OPT_INTERNAL_H
#define MS_COMPILER_OPT_OPT_INTERNAL_H

#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_builder.h"
#include "compiler/mir/mir_pass.h"
#include "compiler/opt/opt.h"

/* ---- switches & containers ---- */

bool opt_pass_off(const char *name);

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
bool opt_imm_eq(const MirImm *a, const MirImm *b);
bool opt_op_commutative(const MirInst *inst);
MirTarget opt_target_clone(MirModule *m, const MirTarget *t);
bool opt_target_eq(const MirTarget *a, const MirTarget *b);
void opt_term_set_br(MirTerm *t, MirTarget target);
MirInst opt_inst_make(MirModule *m, MirOp op, const MirValue *args, uint32_t nargs, MirImm imm, MirValue res, MirLoc loc);
void opt_func_deep_clone(MirModule *m, const MirFunc *f, MirFunc *out);
bool opt_for_each_func(MirModule *m, bool (*pass)(MirModule *view, MirFunc *f));
int64_t opt_cmp_u32(uint8_t *env, const uint8_t *a, const uint8_t *b);
int64_t opt_cmp_u64(uint8_t *env, const uint8_t *a, const uint8_t *b);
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

static inline void opt_call_set_fn(MirInst *in, uint32_t fn_id) {
  in->op = MOP_Call;
  in->imm = (MirImm){.tag = MI_FUNC, .a = fn_id};
}

static inline bool opt_is_ic(const MirInst *const *defs, MirValue v, int64_t *out) {
  const MirInst *d = v != MIR_NONE ? defs[v] : NULL;
  if (d == NULL || !mir_const_int(d)) return false;
  *out = d->imm.i;
  return true;
}

static inline bool opt_is_ic_eq(const MirInst *const *defs, MirValue v, int64_t want) {
  int64_t x = 0;
  return opt_is_ic(defs, v, &x) && x == want;
}

static inline bool opt_is_bc(const MirInst *const *defs, MirValue v, bool *out) {
  const MirInst *d = v != MIR_NONE ? defs[v] : NULL;
  if (d == NULL || !mir_const_bool(d)) return false;
  *out = d->imm.a != 0;
  return true;
}

static inline bool opt_inst_uses(const MirInst *inst, MirValue v) {
  for (uint32_t i = 0; i < inst->nargs; i++) if (inst->args[i] == v) return true;
  return false;
}

bool opt_term_uses(const MirTerm *term, MirValue v);
void opt_mark_term_values(const MirTerm *t, bool *flags);
bool opt_func_has_op(const MirFunc *f, MirOp op);
void opt_defs(MsArena *arena, const MirFunc *f, const MirInst ***insts_out, MirBlock **blocks_out);
void opt_block_replace_val(MirBlockData *b, MirValue from, MirValue to);
bool *opt_blocks_between(MsArena *arena, const MirFunc *f, const MirPreds *preds, MirBlock from, MirBlock to);
bool *opt_loop_body(MsArena *a, const MirFunc *f, const MirPreds *preds, MirBlock header, const MirBlock *seeds, uint32_t nseeds);

static inline const MirInst **opt_def_insts(MsArena *a, const MirFunc *f) { const MirInst **d = NULL; opt_defs(a, f, &d, NULL); return d; }
static inline MirBlock *opt_def_blocks(MsArena *a, const MirFunc *f) { MirBlock *b = NULL; opt_defs(a, f, NULL, &b); return b; }

typedef struct OptIncoming { uint32_t *base, *off; MirValue *args; } OptIncoming;
OptIncoming opt_incoming_args(MsArena *arena, const MirFunc *f);
bool opt_param_single_val(const OptIncoming *in, uint32_t row, MirValue p, const uint32_t *map, uint32_t *out);
uint32_t *opt_csr_prefix(MsArena *arena, uint32_t *start, uint32_t n);
void opt_drop_block_params(MirModule *m, MirFunc *f, const uint32_t *base, const bool *drop);

typedef struct OptDom { MirPreds preds; MirBlock *order, *idom; uint32_t reachable; } OptDom;
OptDom opt_dom_build(MsArena *arena, const MirFunc *f);

enum { OPT_CACHE_KEYS = 7 };
typedef struct OptCacheEntry { uint64_t k[OPT_CACHE_KEYS]; uint32_t val; } OptCacheEntry;
typedef struct OptCache { OptCacheEntry *v; uint32_t n, cap; } OptCache;
uint32_t opt_cache_get(const OptCache *c, const uint64_t *k, uint32_t nk);
void opt_cache_put(MsArena *a, OptCache *c, const uint64_t *k, uint32_t nk, uint32_t val);

typedef bool (*OptRewriteFn)(MirModule *m, MsArena *a, OptCache *cache, uint32_t fi, uint32_t bi, uint32_t ii);
bool opt_rewrite_ext_calls(MirModule *m, OptRewriteFn fn);

/* ---- passes ---- */

bool opt_unwind_sites(MirModule *m);
bool opt_bytetake(MirModule *m);
bool opt_strfuse(MirModule *m);
bool opt_fuse(MirModule *m);
bool opt_copyelim_func(MirModule *m, MirFunc *f);
bool opt_copyelim_takes(MirModule *m);
bool opt_lastuse_func(MirModule *m, MirFunc *f);
bool opt_range_func(MirModule *m, MirFunc *f);
bool opt_entry_ranges(MirModule *m);
bool opt_simplify_func(MirModule *m, MirFunc *f);
bool opt_closure_spec(MirModule *m);
bool opt_viewfast(MirModule *m);
bool opt_strfast(MirModule *m);
bool opt_pushreserve(MirModule *m);
bool opt_bytesfast(MirModule *m);
bool opt_splitview(MirModule *m);
bool opt_probe(MirModule *m);
bool opt_appendfast(MirModule *m);
bool opt_exit_drops(MirModule *m);
bool opt_leafinline(MirModule *m);
bool opt_strip_depth(MirModule *m);
bool opt_remove_dead(MirModule *m);
void opt_external_roots(const MirModule *m, bool *out);

/* ---- range analysis shared state (opt_range.c / opt_range_prove.c) ---- */

__extension__ typedef __int128 RgWide;
#define RG_ZNEW(a, T, n) MS_ARENA_NEW_ARRAY((a), T, (n))
#define RG_NEW(a, T, n) MS_ARENA_NEW_ARRAY_UNINIT((a), T, (n))

typedef struct RgItv { int64_t lo, hi; } RgItv;
#define RG_TOP ((RgItv){INT64_MIN, INT64_MAX})
#define RG_BOOL ((RgItv){0, 1})

static inline RgItv rg_point(int64_t v) { return (RgItv){v, v}; }
static inline bool rg_is_point(RgItv x) { return x.lo == x.hi; }
static inline RgItv rg_join(RgItv x, RgItv y) { return (RgItv){x.lo < y.lo ? x.lo : y.lo, x.hi > y.hi ? x.hi : y.hi}; }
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
static inline RgItv rg_exact_itv(RgWide lo, RgWide hi) { return rg_fits(lo, hi) ? (RgItv){(int64_t)lo, (int64_t)hi} : RG_TOP; }

typedef struct RgEnt { MirValue v; RgItv itv; } RgEnt;
typedef struct RgRel { MirValue a, b; bool strict, uns; } RgRel;
typedef struct RgEnv { MsArena *arena; RgEnt *ent; uint32_t nent, cent; RgRel *rel; uint32_t nrel, crel; } RgEnv;
typedef enum RgEdgeKind { RG_PLAIN, RG_THEN, RG_ELSE, RG_CASE, RG_DEFAULT } RgEdgeKind;
typedef struct RgEdge { uint32_t pred; uint8_t kind; int64_t key; const MirValue *args; uint32_t nargs; } RgEdge;
typedef struct RgSquare { uint32_t block, index, next; } RgSquare;
typedef struct RgAccess { uint32_t block, index, next; MirValue origin; } RgAccess;

typedef struct RgFa {
  const MirModule *m;
  const MirFunc *f;
  uint32_t nv, nb, nrpo, nsq, csq, nacc, cacc, round;
  MirBlock *rpo, *idom, *def_blk;
  MirDomTree dom;
  uint32_t *rpo_pos, *param_blk, *param_idx, *sq_head, *acc_head, *in_start, *widen, *last_read;
  const MirInst **def_inst;
  RgSquare *squares;
  RgAccess *accesses;
  RgEdge *in;
  RgItv *base;
  uint8_t *has_base;
  RgEnv *envs;
  MirValue *lenof, *lengths;
  MsArena arena, gen[2], tmp;
} RgFa;

static inline MsArena *rg_tmp(RgFa *fa) { return &fa->tmp; }
static inline void rg_tmp_reset(RgFa *fa) { ms_arena_reset(&fa->tmp); }
static inline const MirInst *rg_def_inst(const RgFa *fa, MirValue v) { return v < fa->nv ? fa->def_inst[v] : NULL; }
static inline uint32_t rg_class(const RgFa *fa, MirValue v) { return fa->lenof[v] != MIR_NONE ? fa->lenof[v] : fa->lengths[v]; }
static inline bool rg_tracked(MirTy ty) { return ty == MIR_INT || ty == MIR_BOOL || ty == MIR_UINT64; }
static inline MirValue rg_unconv(const RgFa *fa, MirValue v) {
  for (const MirInst *d = rg_def_inst(fa, v);
       d != NULL && d->op == MOP_Conv && d->nargs == 1 && rg_tracked(fa->f->values.ptr[d->res]) && rg_tracked(fa->f->values.ptr[d->args[0]]);
       d = rg_def_inst(fa, v)) v = d->args[0];
  return v;
}
static inline bool rg_same_value(const RgFa *fa, MirValue a, MirValue b) {
  a = rg_unconv(fa, a); b = rg_unconv(fa, b);
  return a == b || (fa->lenof[a] != MIR_NONE && fa->lenof[b] == fa->lenof[a]);
}

typedef enum RgArith { RG_MUL, RG_DIV } RgArith;
void rg_fa_init(RgFa *fa, const MirModule *m, const MirFunc *f);
bool rg_fa_solve(RgFa *fa);
void rg_fa_free(RgFa *fa);
void rg_corners(RgArith op, RgItv x, RgItv y, RgWide *lo, RgWide *hi);
void rg_env_narrow(RgEnv *e, MirValue v, RgWide lo, RgWide hi);
RgEnv rg_edge_env(RgFa *fa, MsArena *arena, const RgEdge *e);
bool rg_get(const RgFa *fa, MirValue v, const RgEnv *env, RgItv *out);
bool rg_list_length(const RgFa *fa, MirValue v, int64_t *out);
MirValue *rg_length_origins(MsArena *arena, const MirModule *m, const MirFunc *f);
void rg_rel_known(const RgFa *fa, MirValue a, MirValue b, const RgEnv *env, bool *lt, bool *le);
bool rg_flat_index_fits(const RgFa *fa, const MirInst *inst, uint32_t bi, uint32_t ii, const RgEnv *env);
bool rg_index_in_bounds(RgFa *fa, MirValue idx, MirValue list, uint32_t bi, uint32_t ii, const RgEnv *env);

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

static inline MirValue ob_past(MirBuilder *b, MirValue p, MirValue by) { return mir_b_emit2(b, MOP_PtrAdd, p, by, mir_imm_none(), MIR_PTR); }
static inline MirValue ob_add(MirBuilder *b, MirValue p, int64_t at) { return at == 0 ? p : ob_past(b, p, mir_b_iconst(b, at)); }
static inline MirValue ob_load(MirBuilder *b, MirValue base, int64_t at, MirTy ty) { return mir_b_load(b, ob_add(b, base, at), ty); }
static inline MirValue ob_load_header(MirBuilder *b, MirValue base, int64_t at, MirTy ty) { MirImm imm = mir_imm_ty(ty); imm.b = 2; return mir_b_emit1(b, MOP_Load, ob_add(b, base, at), imm, ty); }
static inline void ob_store_header(MirBuilder *b, MirValue addr, MirValue v) { MirImm imm = mir_imm_none(); imm.b = 2; (void)mir_b_emit2(b, MOP_Store, addr, v, imm, MIR_NONE); }
static inline MirValue ob_loadu(MirBuilder *b, MirValue p, int64_t width) { return mir_b_emit1(b, MOP_PtrLoadU, p, (MirImm){.tag = MI_INT, .i = width}, MIR_INT); }
static inline void ob_storeu(MirBuilder *b, MirValue p, MirValue v, int64_t width) { (void)mir_b_emit2(b, MOP_PtrStoreU, p, v, (MirImm){.tag = MI_INT, .i = width}, MIR_NONE); }
static inline MirValue ob_int(MirBuilder *b, MirOp op, MirValue x, int64_t y) { return mir_b_binop(b, op, x, mir_b_iconst(b, y)); }
static inline MirValue ob_shift(MirBuilder *b, MirShift kind, MirValue x, int64_t y) { return mir_b_shift(b, kind, x, mir_b_iconst(b, y)); }
static inline MirValue ob_and(MirBuilder *b, MirValue x, MirValue y) { return mir_b_binop(b, MOP_And, x, y); }
static inline MirValue ob_or(MirBuilder *b, MirValue x, MirValue y) { return mir_b_binop(b, MOP_Or, x, y); }
static inline MirValue ob_all(MirBuilder *b, const MirValue *xs, uint32_t n) { MirValue acc = xs[0]; for (uint32_t i = 1; i < n; i++) acc = ob_and(b, acc, xs[i]); return acc; }
static inline MirValue ob_icmp_k(MirBuilder *b, MirCc cc, MirValue x, int64_t y) { return mir_b_icmp(b, cc, x, mir_b_iconst(b, y)); }
static inline bool ob_is_word(MirTy ty) { return ty == MIR_INT || ty == MIR_UINT64; }
static inline MirValue ob_word(MirBuilder *b, MirValue v, MirTy ty) { return ty == MIR_INT ? v : mir_b_emit1(b, MOP_Conv, v, mir_imm_none(), MIR_INT); }
static inline MirValue ob_flag(MirBuilder *b, MirTy ty, int64_t v) {
  if (ty == MIR_BOOL) return mir_b_bconst(b, v != 0);
  const MirValue n = mir_b_iconst(b, v);
  return ty == MIR_INT ? n : mir_b_emit1(b, MOP_Conv, n, mir_imm_none(), ty);
}
static inline MirVar ob_var(MirBuilder *b, MirTy ty, MirValue init) { const MirVar v = mir_b_declare_var(b, ty, MM_BORROW); mir_b_def_var(b, v, init); return v; }
static inline MirVar ob_ivar(MirBuilder *b, MirValue init) { return ob_var(b, MIR_INT, init); }
static inline MirBlock ob_if(MirBuilder *b, MirValue cond) { const MirBlock t = mir_b_new_block(b), join = mir_b_new_block(b); mir_b_cond(b, cond, t, join); mir_b_enter(b, t); return join; }
#define OB_RET_IF(b, cond, val)                                                                               \
  do {                                                                                                        \
    const MirBlock _hit = mir_b_new_block(b), _rest = mir_b_new_block(b);                                     \
    mir_b_cond_enter((b), (cond), _hit, _rest);                                                               \
    mir_b_ret((b), (val));                                                                                    \
    mir_b_enter((b), _rest);                                                                                  \
  } while (0)

typedef struct ObPick { MirBlock other, join; MirValue out; } ObPick;
static inline ObPick ob_pick(MirBuilder *b, MirTy ty, MirValue cond) {
  const MirBlock ta = mir_b_new_block(b), tc = mir_b_new_block(b), join = mir_b_new_block(b);
  const MirValue out = mir_b_add_block_param(b, join, ty, MM_BORROW);
  mir_b_cond_enter(b, cond, ta, tc);
  return (ObPick){tc, join, out};
}
static inline void ob_pick_else(MirBuilder *b, const ObPick *p, MirValue first) { mir_b_br(b, p->join, &first, 1); mir_b_switch_to(b, p->other); }
static inline MirValue ob_pick_end(MirBuilder *b, const ObPick *p, MirValue second) { mir_b_br(b, p->join, &second, 1); mir_b_enter(b, p->join); return p->out; }

typedef struct ObLoop { MirBlock head, exit; } ObLoop;
static inline ObLoop ob_loop(MirBuilder *b) { const MirBlock head = mir_b_new_block(b), exit = mir_b_new_block(b); mir_b_jmp(b, head); mir_b_switch_to(b, head); return (ObLoop){head, exit}; }
static inline void ob_loop_end(MirBuilder *b, const ObLoop *l) { mir_b_jmp(b, l->head); mir_b_seal_block(b, l->head); mir_b_enter(b, l->exit); }
static inline void ob_brk_if(MirBuilder *b, MirValue cond, MirBlock exit) { const MirBlock go = mir_b_new_block(b); mir_b_cond(b, cond, exit, go); mir_b_enter(b, go); }
static inline MirValue ob_mem_slot(MirBuilder *b, MirValue v, MirTy ty) { return ty == MIR_PTR ? v : mir_b_slot_with(b, ty, v, false); }
static inline void ob_store_pair(MirBuilder *b, MirValue out, MirValue lo, MirValue hi) { mir_b_store(b, out, lo); mir_b_store(b, ob_add(b, out, OPT_STR_WORD), hi); }
static inline MirValue ob_byte_at(MirBuilder *b, MirValue p, MirValue i) { return ob_loadu(b, ob_past(b, p, i), 1); }
static inline MirValue ob_str_tag(MirBuilder *b, MirValue w1) { return ob_shift(b, MSH_USHR, w1, OPT_STR_TAG_SHIFT); }
static inline MirValue ob_str_is_inline(MirBuilder *b, MirValue w1) { return ob_icmp_k(b, MCC_EQ, ob_str_tag(b, w1), 1); }
static inline MirValue ob_str_inline_len(MirBuilder *b, MirValue w1) { return ob_int(b, MOP_And, ob_shift(b, MSH_USHR, w1, OPT_STR_INLINE_LEN_SHIFT), OPT_STR_INLINE_MAX); }
static inline MirValue ob_str_flat_len(MirBuilder *b, MirValue w1) { return ob_int(b, MOP_And, w1, OPT_STR_LEN_MASK); }

typedef struct ObStrBytes { MirValue data, len; } ObStrBytes;
static inline ObStrBytes ob_str_bytes(MirBuilder *b, MirValue slot) {
  const MirValue w0 = ob_load(b, slot, 0, MIR_PTR), w1 = ob_load(b, slot, OPT_STR_WORD, MIR_INT), inl = ob_str_is_inline(b, w1);
  return (ObStrBytes){mir_b_select(b, inl, slot, w0), mir_b_select(b, inl, ob_str_inline_len(b, w1), ob_str_flat_len(b, w1))};
}
static inline uint32_t ob_finish(MirBuilder *b) { uint32_t id = MIR_NONE; return mir_b_finish(b, &id) ? id : MIR_NONE; }

#endif
