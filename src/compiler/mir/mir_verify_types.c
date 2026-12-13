/* compiler/mir/mir_verify_types.c: operand, immediate and result type rules for all MIR instructions. */
#include <stdarg.h>
#include <stddef.h>

#include "base/message.h"
#include "compiler/mir/mir_internal.h"

typedef struct MvtCx {
  const MirVerifyCx *v;
  const MirModule *m;
  const MirFunc *f;
  const MirInst *in;
  uint32_t n;
  bool has_res;
  MirTy res;
} MvtCx;

#define MVT_TRY(expr) do { const char *e_ = (expr); if (e_ != NULL) { return e_; } } while (0)

static const char *mvt_fmt_(MsArena *arena, const char *format, ...) {
  va_list ap;
  va_start(ap, format);
  MsSpan text = ms_message_vformat(arena, format, ap);
  va_end(ap);
  uint8_t *copy = ms_arena_alloc(arena, text.len + 1, 1);
  __builtin_memcpy(copy, text.ptr, text.len);
  copy[text.len] = 0;
  return (const char *)copy;
}
#define mvt_fmt(arena, ...) mvt_fmt_((arena), MS_FMT_ARGS(__VA_ARGS__))

static inline MirTy mvt_t(const MvtCx *c, uint32_t i) { return c->f->values.ptr[c->in->args[i]]; }
static inline MirTyKind mvt_kind(const MvtCx *c, MirTy t) { return (MirTyKind)mir_ty_data(c->m, t)->kind; }
static inline bool mvt_res_is(const MvtCx *c, MirTy t) { return c->has_res && c->res == t; }
static inline bool mvt_drop(const MvtCx *c, MirTy t) { return c->v->drops[t]; }
static inline const char *mvt_want(bool ok, const char *msg) { return ok ? NULL : msg; }
static inline bool mvt_borrows(const MirAltDef *a, uint32_t k) { return k < 64 && (a->borrowed >> k & 1); }

static const char *mvt_arity(const MvtCx *c, uint32_t k) {
  return c->n == k ? NULL : mvt_fmt(c->v->arena, "expected %u operands, found %u", k, c->n);
}
static const char *mvt_ty_name(const MvtCx *c, MirTy t) {
  MsStrBuild b = ms_strbuild_new();
  mir_print_ty(c->m, t, &b);
  const char *s = mvt_fmt(c->v->arena, "%S", ms_strbuild_span(&b));
  ms_strbuild_free(&b);
  return s;
}
static const char *mvt_name(const MvtCx *c, MsName s) { return mvt_fmt(c->v->arena, "%S", ms_names_span(&c->m->names, s)); }
static const char *mvt_mismatch(const MvtCx *c, const char *what, MirTy got, MirTy want) {
  return mvt_fmt(c->v->arena, "%s has type %s but %s is expected", what, mvt_ty_name(c, got), mvt_ty_name(c, want));
}
static uint32_t mvt_int_bits(const MvtCx *c, MirTy t) {
  switch (mvt_kind(c, t)) {
  case MK_INT: case MK_UINT64: return 64;
  case MK_INT32: case MK_UINT32: return 32;
  case MK_INT16: case MK_UINT16: return 16;
  case MK_INT8: case MK_UINT8: return 8;
  default: return 0;
  }
}
static inline bool mvt_is_int(const MvtCx *c, MirTy t) { return mvt_int_bits(c, t) != 0; }
static inline bool mvt_is_float(const MvtCx *c, MirTy t) { MirTyKind k = mvt_kind(c, t); return k == MK_FLOAT || k == MK_FLOAT32; }
static inline bool mvt_is_kind_id(const MvtCx *c, MirTy t, MirTyKind kind, uint32_t id) {
  const MirTyData *d = mir_ty_data(c->m, t);
  return d->kind == kind && d->id == id;
}
static inline bool mvt_elem_of(const MvtCx *c, MirTy t, MirTyKind kind, MirTy *elem) {
  const MirTyData *d = mir_ty_data(c->m, t);
  if (d->kind != kind) { return false; }
  *elem = d->elem;
  return true;
}

static inline bool mvt_opt_elem(const MvtCx *c, MirTy t, MirTy *elem) {
  if (!mir_ty_is_opt(c->m, t)) { return false; }
  *elem = mir_opt_elem(c->m, t);
  return true;
}

typedef enum MvtMode { MVT_UNSET = 0, MVT_TABLE = 1, MVT_CUSTOM = 2 } MvtMode;
typedef enum MvtTy {
  MT_ANY = 0, MT_NO_RES, MT_VOID, MT_BOOL, MT_INT, MT_UINT64, MT_PTR,
  MT_STR, MT_ANY_INT, MT_ANY_FLT, MT_INT_OR_BOOL, MT_DROP,
  MT_LIST, MT_SEQ, MT_ALT, MT_IFACE,
  MT_ARRAY, MT_SAME0, MT_ELEM, MT_OPT_INT, MT_OPT_ANY_INT, MT_IMM_TY
} MvtTy;
typedef struct MvtRule { uint8_t mode, arity, imm, a[3], res; } MvtRule;

#define R0(imm, res)           {MVT_TABLE, 0, (imm), {0, 0, 0}, (res)}
#define R1(imm, a0, res)       {MVT_TABLE, 1, (imm), {(a0), 0, 0}, (res)}
#define R2(imm, a0, a1, res)   {MVT_TABLE, 2, (imm), {(a0), (a1), 0}, (res)}
#define R3(imm, a0, a1, a2, r) {MVT_TABLE, 3, (imm), {(a0), (a1), (a2)}, (r)}
#define R_I2                   R2(0, MT_ANY_INT, MT_SAME0, MT_SAME0)
#define R_C                    {MVT_CUSTOM, 0, 0, {0, 0, 0}, 0}

/* The operand and result of each Cast kind, by MirCast. */
static const MvtRule mvt_cast_rules[MCA_COUNT] = {
  [MCA_I2F] = R1(0, MT_ANY_INT, MT_ANY_FLT), [MCA_U2F] = R1(0, MT_UINT64, MT_ANY_FLT),
  [MCA_F2I_OPT] = R1(0, MT_ANY_FLT, MT_OPT_INT), [MCA_NARROW_OPT] = R1(0, MT_ANY_INT, MT_OPT_ANY_INT),
  [MCA_B2I] = R1(0, MT_BOOL, MT_INT), [MCA_FBITS] = R1(0, MT_ANY_FLT, MT_INT), [MCA_BITSF] = R1(0, MT_INT, MT_ANY_FLT),
};

/* The operand-free rule of each kind of constant, by its immediate tag. */
static const MvtRule mvt_str_lit = R0(MI_STR, MT_STR);
static const MvtRule mvt_float_const = R0(MI_FLOAT, MT_ANY_FLT), mvt_bool_const = R0(MI_BOOL, MT_BOOL), mvt_void_const = R0(0, MT_VOID);

/* The operands and result of each `ibin` kind (And, Or and Xor also take bools) and of every `ibin.chk` kind. */
static const MvtRule mvt_ibin_int = R2(MI_KIND, MT_ANY_INT, MT_SAME0, MT_SAME0), mvt_ibin_bits = R2(MI_KIND, MT_INT_OR_BOOL, MT_SAME0, MT_SAME0);

static const MvtRule mvt_rules[MOP_COUNT] = {
  [MOP_Const] = R_C,
  [MOP_Undef] = R0(0, MT_ANY), [MOP_Lit] = R_C,
  [MOP_FaultSite] = R1(0, MT_ANY, MT_BOOL), [MOP_IBin] = R_C, [MOP_IBinChk] = R_C,
  [MOP_NarrowChk] = R_C, [MOP_BoundsChk] = R_I2,
  [MOP_Conv] = R_C, [MOP_Cast] = R_C,
  [MOP_Shift] = R2(MI_KIND, MT_ANY_INT, MT_SAME0, MT_SAME0),
  [MOP_Not] = R1(0, MT_BOOL, MT_BOOL), [MOP_ICmp] = R_C,
  [MOP_BitCount] = R1(MI_KIND, MT_INT, MT_INT),
  [MOP_FCmp] = R2(MI_CC, MT_ANY_FLT, MT_SAME0, MT_BOOL),
  [MOP_FBin] = R2(MI_KIND, MT_ANY_FLT, MT_SAME0, MT_SAME0), [MOP_FUn] = R1(MI_KIND, MT_ANY_FLT, MT_SAME0),
  [MOP_Select] = R_C,
  [MOP_VecSplat] = R_C, [MOP_VecBin] = R_C, [MOP_VecCmp] = R_C, [MOP_VecSelect] = R_C, [MOP_VecLoad] = R_C,
  [MOP_VecStore] = R_C, [MOP_VecLane] = R_C, [MOP_VecReduce] = R_C, [MOP_VecShuffle] = R_C,
  [MOP_TypeNew] = R_C, [MOP_TypeGet] = R_C, [MOP_TypeSet] = R_C, [MOP_Release] = R_C,
  [MOP_AltNew] = R_C, [MOP_AltView] = R_C, [MOP_AltPlain] = R_C, [MOP_AltBorrow] = R_C,
  [MOP_AltTag] = R1(0, MT_ALT, MT_INT), [MOP_AltGet] = R_C, [MOP_AltUnbox] = R_C, [MOP_AltTake] = R_C,
  [MOP_Free] = R1(0, MT_ANY, MT_NO_RES), [MOP_ListNew] = R1(0, MT_INT, MT_LIST),
  [MOP_ListLit] = R_C, [MOP_ConstView] = R_C, [MOP_Leaf] = R_C,
  [MOP_ListGetU] = R2(0, MT_SEQ, MT_INT, MT_ELEM), [MOP_ListTake] = R2(0, MT_SEQ, MT_INT, MT_ELEM),
  [MOP_ListSetU] = R3(0, MT_LIST, MT_INT, MT_ELEM, MT_SAME0), [MOP_ListPush] = R2(0, MT_LIST, MT_ELEM, MT_SAME0),
  [MOP_ListDropLast] = R1(0, MT_LIST, MT_SAME0), [MOP_ListRelease] = R2(0, MT_LIST, MT_INT, MT_NO_RES),
  [MOP_ListGrow] = R2(0, MT_LIST, MT_INT, MT_SAME0),
  [MOP_ListPushU] = R2(0, MT_LIST, MT_ELEM, MT_SAME0),
  [MOP_StrBytes] = R1(0, MT_STR, MT_INT),
  [MOP_StrData] = R1(0, MT_STR, MT_PTR), [MOP_MemCopy] = R3(0, MT_PTR, MT_PTR, MT_INT, MT_NO_RES),
  [MOP_ClosureNew] = R_C, [MOP_ClosureCap] = R_C,
  [MOP_ClosureCapAddr] = R_C, [MOP_IfaceNew] = R_C, [MOP_IfaceBorrow] = R_C, [MOP_IfaceOwn] = R1(0, MT_IFACE, MT_SAME0),
  [MOP_IfaceIs] = R_C,
  [MOP_IfaceDestroy] = R1(0, MT_IFACE, MT_NO_RES), [MOP_Clone] = R_C, [MOP_Drop] = R1(0, MT_DROP, MT_NO_RES),
  [MOP_DropIf] = R2(0, MT_BOOL, MT_DROP, MT_NO_RES), [MOP_MoveOut] = R1(0, MT_DROP, MT_SAME0),
  [MOP_Forget] = R1(0, MT_ANY, MT_NO_RES), [MOP_Slot] = R_C, [MOP_Load] = R1(MI_TY, MT_PTR, MT_IMM_TY),
  [MOP_Take] = R1(MI_TY, MT_PTR, MT_IMM_TY), [MOP_Store] = R2(0, MT_PTR, MT_ANY, MT_NO_RES), [MOP_Put] = R2(0, MT_PTR, MT_ANY, MT_NO_RES),
  [MOP_ArrayGet] = R2(0, MT_ARRAY, MT_INT, MT_ELEM), [MOP_ArraySet] = R3(0, MT_ARRAY, MT_INT, MT_ELEM, MT_NO_RES),
  [MOP_ListAddrU] = R2(0, MT_SEQ, MT_INT, MT_PTR),
  [MOP_PtrField] = R1(MI_FIELD, MT_PTR, MT_PTR), [MOP_PtrAlt] = R1(MI_ALTFIELD, MT_PTR, MT_PTR),
  [MOP_PtrAdd] = R2(0, MT_PTR, MT_INT, MT_PTR), [MOP_PtrOf] = R1(0, MT_ANY, MT_PTR), [MOP_PtrLoadU] = R_C, [MOP_PtrStoreU] = R_C,
  [MOP_Call] = R_C, [MOP_StackNear] = R_C, [MOP_Scope] = R_C,
  [MOP_TypeDesc] = R0(MI_TY, MT_PTR), [MOP_Shape] = R0(MI_TY, MT_PTR), [MOP_FuncAddr] = R0(MI_FUNC, MT_PTR),
  [MOP_DepthEnter] = R0(0, MT_NO_RES),
  [MOP_ScopeMark] = R1(MI_INT, MT_ANY, MT_NO_RES),
};

static bool mvt_check_ty(const MvtCx *c, uint8_t spec, MirTy t, MirTy *elem) {
  MirTy inner = 0;
  switch ((MvtTy)spec) {
  case MT_ANY: return true;                   case MT_NO_RES: return false;
  case MT_VOID: return t == MIR_VOID;         case MT_BOOL: return t == MIR_BOOL;
  case MT_INT: return t == MIR_INT;           case MT_UINT64: return t == MIR_UINT64;
  case MT_STR: return t == MIR_STR;           case MT_PTR: return t == MIR_PTR || mvt_kind(c, t) == MK_ARRAY || mvt_kind(c, t) == MK_REF; /* an array is the address of its storage, a stored borrow the address of its value */
  case MT_DROP: return mvt_drop(c, t);
  case MT_ANY_INT: return mvt_is_int(c, t);   case MT_ANY_FLT: return mvt_is_float(c, t);
  case MT_INT_OR_BOOL: return mvt_is_int(c, t) || t == MIR_BOOL;
  case MT_LIST: return mvt_elem_of(c, t, MK_LIST, elem);
  case MT_SEQ: if (mvt_kind(c, t) == MK_BYTES) { *elem = MIR_UINT8; return true; } return mvt_elem_of(c, t, MK_LIST, elem);
  case MT_ARRAY: return mvt_elem_of(c, t, MK_ARRAY, elem);
  case MT_ALT: return mvt_kind(c, t) == MK_ALT; case MT_IFACE: return mvt_kind(c, t) == MK_IFACE;
  case MT_SAME0: return t == mvt_t(c, 0);     case MT_ELEM: return t == *elem;
  case MT_OPT_INT: return mvt_opt_elem(c, t, &inner) && inner == MIR_INT;
  case MT_OPT_ANY_INT: return mvt_opt_elem(c, t, &inner) && mvt_is_int(c, inner);
  case MT_IMM_TY: return t == c->in->imm.a;
  }
  return false;
}

static const char *mvt_table(const MvtCx *c, const MvtRule *r) {
  MVT_TRY(mvt_arity(c, r->arity));
  const MirImm *im = &c->in->imm;
  if (r->imm != 0 && im->tag != r->imm) { return "missing immediate"; }
  if (r->imm == MI_CC && im->a > MCC_GE) { return "bad condition"; }
  if (r->imm == MI_KIND && !mir_kind_valid((MirOp)c->in->op, im->a)) { return "bad operation kind"; }
  if (r->imm == MI_STR && im->a >= ms_names_count(&c->m->strings)) { return "bad string literal"; }
  if (r->imm == MI_FUNC && im->a >= c->m->funcs.len) { return "bad function"; }
  if (r->imm == MI_FIELD && (im->a >= c->m->type_defs.len || im->b >= c->m->type_defs.ptr[im->a].nfields)) {
    return "bad field";
  }
  MirTy elem = 0;
  for (uint32_t i = 0; i < r->arity; i++) {
    if (!mvt_check_ty(c, r->a[i], mvt_t(c, i), &elem)) {
      return mvt_fmt(c->v->arena, "operand %u has invalid type %s", i, mvt_ty_name(c, mvt_t(c, i)));
    }
  }
  if (r->res == MT_NO_RES) { return mvt_want(!c->has_res, "unexpected result"); }
  if (!c->has_res || !mvt_check_ty(c, r->res, c->res, &elem)) {
    return c->has_res ? mvt_fmt(c->v->arena, "result has invalid type %s", mvt_ty_name(c, c->res)) : "missing result";
  }
  return NULL;
}

static MsSpan mvt_base_name(const MvtCx *c, MsName s) {
  MsSpan n = ms_names_span(&c->m->names, s);
  size_t end = n.len;
  while (end > 0 && n.ptr[end - 1] >= '0' && n.ptr[end - 1] <= '9') { end--; }
  if (end > 0 && end < n.len && n.ptr[end - 1] == '$') { n.len = end - 1; }
  return n;
}
static bool mvt_same_alt_name(const MvtCx *c, MsName a, MsName b) {
  return a == b || ms_span_equal(mvt_base_name(c, a), mvt_base_name(c, b));
}

static bool mvt_plain_of(const MvtCx *c) {
  const MirTyData *from = mir_ty_data(c->m, mvt_t(c, 0)), *to = mir_ty_data(c->m, c->res);
  if (from->kind != MK_ALT || to->kind != MK_ALT) { return false; }
  const MirAltDef *dx = &c->m->alts.ptr[from->id], *dy = &c->m->alts.ptr[to->id];
  if (dx->borrowed == 0 || dy->borrowed != 0 || !mvt_same_alt_name(c, dx->name, dy->name) || dx->ncases < dy->ncases) {
    return false;
  }
  for (uint32_t i = 0; i < dy->ncases; i++) {
    const MirCaseDef *a = &dx->cases[i], *b = &dy->cases[i];
    if (a->name != b->name || a->nfields != b->nfields) { return false; }
    for (uint32_t k = 0; k < a->nfields; k++) {
      if (a->fields[k].name != b->fields[k].name || a->fields[k].ty != b->fields[k].ty) { return false; }
    }
  }
  return true;
}

static const char *mvt_alt_case(const MvtCx *c, MirImmTag tag, const MirAltDef **ao, const MirCaseDef **ko) {
  const MirImm *im = &c->in->imm;
  if (im->tag != tag || im->a >= c->m->alts.len || im->b >= c->m->alts.ptr[im->a].ncases) { return "bad case"; }
  *ao = &c->m->alts.ptr[im->a];
  *ko = &(*ao)->cases[im->b];
  return NULL;
}

static const char *mvt_vtable(const MvtCx *c, const MirVtable **vo) {
  if (c->in->imm.tag != MI_VTABLE || c->in->imm.a >= c->m->vtables.len) { return "bad vtable"; }
  *vo = &c->m->vtables.ptr[c->in->imm.a];
  return NULL;
}

static const char *mvt_args_match(const MvtCx *c, const char *callee, uint32_t first,
                                  const void *base, size_t offset, size_t stride, uint32_t count) {
  if (c->n < first || c->n - first != count) {
    return mvt_fmt(c->v->arena, "%s takes %u arguments, found %u", callee, count, c->n < first ? 0 : c->n - first);
  }
  for (uint32_t i = 0; i < count; i++) {
    MirTy want = 0;
    __builtin_memcpy(&want, (const uint8_t *)base + offset + (size_t)i * stride, sizeof(MirTy));
    if (mvt_t(c, first + i) != want) {
      return mvt_mismatch(c, mvt_fmt(c->v->arena, "%s argument %u", callee, i), mvt_t(c, first + i), want);
    }
  }
  return NULL;
}

static const char *mvt_closure_new(const MvtCx *c) {
  const MirImm *im = &c->in->imm;
  if (im->tag != MI_FUNC || im->a >= c->m->funcs.len) { return "bad function"; }
  const MirFunc *callee = &c->m->funcs.ptr[im->a];
  if (callee->kind != MFK_CLOSURE) { return mvt_fmt(c->v->arena, "%s is not a closure", mvt_name(c, callee->name)); }
  MVT_TRY(mvt_args_match(c, mvt_name(c, callee->name), 0, callee->captures, 0, sizeof(MirTy), callee->ncaptures));
  if (!c->has_res || mvt_kind(c, c->res) != MK_FN) { return "closure.new yields a function type"; }
  const MirTyData *fn = mir_ty_data(c->m, c->res);
  uint32_t vis = callee->nparams > 0 ? callee->nparams - 1 : 0;
  if (fn->nargs != vis || fn->elem != callee->ret) { return "closure.new function type mismatch"; }
  for (uint32_t i = 0; i < vis; i++) {
    if (fn->args[i] != callee->params[i + 1].ty) { return "closure.new function type mismatch"; }
    if ((callee->params[i + 1].mode == MM_MOVE) != mir_owns(fn->owned, i)) {
      return mvt_fmt(c->v->arena, "%s parameter %u mode mismatch", mvt_name(c, callee->name), i);
    }
  }
  if (mir_needs_drop(c->m, callee->ret) && fn->ret_borrowed != callee->ret_borrowed) {
    return mvt_fmt(c->v->arena, "%s return borrow mismatch", mvt_name(c, callee->name));
  }
  return NULL;
}

static inline bool mvt_is_vec(const MvtCx *c, MirTy t) { return mvt_kind(c, t) == MK_VEC; }
static inline bool mvt_is_mask(const MvtCx *c, MirTy t) { return mvt_is_vec(c, t) && mir_ty_data(c->m, t)->elem == MIR_BOOL; }
static inline bool mvt_same_lanes(const MvtCx *c, MirTy a, MirTy b) { return mir_ty_data(c->m, a)->id == mir_ty_data(c->m, b)->id; }

/* The vector instructions: lanes are plain data, so a vector is never dropped or borrowed. */
static const char *mvt_vector(const MvtCx *c) {
  const MirImm *im = &c->in->imm;
  switch ((MirOp)c->in->op) {
  case MOP_VecSplat: MVT_TRY(mvt_arity(c, 1));
    return mvt_want(c->has_res && mvt_is_vec(c, c->res) && mvt_t(c, 0) == mir_ty_data(c->m, c->res)->elem, "vec.splat takes one lane of the result's lane type");
  case MOP_VecBin: MVT_TRY(mvt_arity(c, 2));
    if (im->tag != MI_KIND || !mir_kind_valid(MOP_VecBin, im->a)) { return "bad operation kind"; }
    return mvt_want(mvt_is_vec(c, mvt_t(c, 0)) && mvt_t(c, 1) == mvt_t(c, 0) && mvt_res_is(c, mvt_t(c, 0)), "vec.bin takes two vectors of one type");
  case MOP_VecCmp: MVT_TRY(mvt_arity(c, 2));
    if (im->tag != MI_CC || im->a > MCC_UGE) { return "missing condition"; }
    return mvt_want(mvt_is_vec(c, mvt_t(c, 0)) && mvt_t(c, 1) == mvt_t(c, 0) && c->has_res && mvt_is_mask(c, c->res) && mvt_same_lanes(c, c->res, mvt_t(c, 0)),
                    "vec.cmp takes two vectors of one type and yields a bool vector of the same lanes");
  case MOP_VecSelect: MVT_TRY(mvt_arity(c, 3));
    return mvt_want(mvt_is_mask(c, mvt_t(c, 0)) && mvt_is_vec(c, mvt_t(c, 1)) && mvt_t(c, 2) == mvt_t(c, 1) && mvt_same_lanes(c, mvt_t(c, 0), mvt_t(c, 1)) &&
                    mvt_res_is(c, mvt_t(c, 1)), "vec.select takes a bool vector and two vectors of one type");
  case MOP_VecLoad: MVT_TRY(mvt_arity(c, 1));
    return mvt_want(mvt_t(c, 0) == MIR_PTR && c->has_res && mvt_is_vec(c, c->res), "vec.load takes an address and yields a vector");
  case MOP_VecStore: MVT_TRY(mvt_arity(c, 2));
    return mvt_want(mvt_t(c, 0) == MIR_PTR && mvt_is_vec(c, mvt_t(c, 1)) && !c->has_res, "vec.store takes an address and a vector");
  case MOP_VecLane: MVT_TRY(mvt_arity(c, 2));
    return mvt_want(mvt_is_vec(c, mvt_t(c, 0)) && mvt_t(c, 1) == MIR_INT && mvt_res_is(c, mir_ty_data(c->m, mvt_t(c, 0))->elem), "vec.lane takes a vector and a lane index");
  case MOP_VecShuffle: MVT_TRY(mvt_arity(c, 2));
    if (im->tag != MI_KIND || !mir_kind_valid(MOP_VecShuffle, im->a) || im->i < 0) { return "bad operation kind"; }
    return mvt_want(mvt_is_vec(c, mvt_t(c, 0)) && mvt_t(c, 1) == mvt_t(c, 0) && mvt_res_is(c, mvt_t(c, 0)), "vec.shuffle takes two vectors of one type");
  case MOP_VecReduce: MVT_TRY(mvt_arity(c, 1));
    if (im->tag != MI_KIND || !mir_kind_valid(MOP_VecReduce, im->a)) { return "bad operation kind"; }
    if (!mvt_is_vec(c, mvt_t(c, 0))) { return "vec.reduce takes a vector"; }
    return mvt_want(mvt_is_mask(c, mvt_t(c, 0)) && mvt_res_is(c, im->a == MVR_MASK ? MIR_INT : MIR_BOOL),
                    "vec.reduce takes a bool vector and yields a bool, or for mask an Int");
  default: return "missing vector rule";
  }
}

static const char *mvt_custom(const MvtCx *c) {
  const MirImm *im = &c->in->imm;
  const MirAltDef *alt = NULL;
  const MirCaseDef *kase = NULL;
  const MirVtable *vt = NULL;
  MirTy elem = 0;
  switch ((MirOp)c->in->op) {
  case MOP_Lit:
    if (im->tag == MI_STR) { return mvt_table(c, &mvt_str_lit); }
    MVT_TRY(mvt_arity(c, 0));
    return mvt_want(im->tag == MI_INT && (uint64_t)im->i < c->m->blobs.len && mvt_res_is(c, MIR_BYTES), "bad bytes literal");
  case MOP_Const:
    if (im->tag == MI_FLOAT) { return mvt_table(c, &mvt_float_const); }
    if (im->tag == MI_BOOL) { return mvt_table(c, &mvt_bool_const); }
    if (im->tag == MI_NONE) { return mvt_table(c, &mvt_void_const); }
    MVT_TRY(mvt_arity(c, 0));
    return mvt_want(c->has_res && im->tag == MI_INT && (mvt_is_int(c, c->res) || (im->i == 0 && c->res == MIR_PTR)),
                    "bad integer constant");
  case MOP_IBin: case MOP_IBinChk:
    if (im->tag != MI_KIND || !mir_kind_valid((MirOp)c->in->op, im->a)) { return "bad operation kind"; }
    return mvt_table(c, c->in->op == MOP_IBin && (im->a == MIB_AND || im->a == MIB_OR || im->a == MIB_XOR) ? &mvt_ibin_bits : &mvt_ibin_int);
  case MOP_Cast:
    if (im->tag != MI_KIND || !mir_kind_valid(MOP_Cast, im->a)) { return "bad operation kind"; }
    if (im->a == MCA_FBITS || im->a == MCA_BITSF ? im->i != 32 && im->i != 64 : im->i != 0) { return "bad float width"; }
    return mvt_table(c, &mvt_cast_rules[im->a]);
  case MOP_NarrowChk: { MVT_TRY(mvt_arity(c, 1));
    uint32_t bits = c->has_res ? mvt_int_bits(c, c->res) : 0;
    return mvt_want(mvt_t(c, 0) == MIR_INT && bits != 0 && bits < 64, "narrow.chk takes Int and yields a sized int");
  }
  case MOP_Conv: { MVT_TRY(mvt_arity(c, 1));
    MirTy from = mvt_t(c, 0);
    bool opt = c->has_res &&
               ((from == MIR_PTR && mvt_opt_elem(c, c->res, &elem) && mir_layouts_opt_boxed(c->v->layouts, elem)) ||
                (c->res == MIR_PTR && mvt_opt_elem(c, from, &elem) && mir_layouts_opt_boxed(c->v->layouts, elem)));
    bool ok = c->has_res && ((mvt_is_int(c, from) && mvt_is_int(c, c->res)) || (mvt_is_float(c, from) && mvt_is_float(c, c->res)) ||
                             (from == MIR_PTR && (c->res == MIR_UINT64 || mvt_kind(c, c->res) == MK_FN || mvt_kind(c, c->res) == MK_REF)) ||
                             (c->res == MIR_PTR && mvt_kind(c, from) == MK_REF) || opt);
    return mvt_want(ok, "conv takes matching int/float kinds or ptr/opt conversions");
  }
  case MOP_Slot: MVT_TRY(mvt_arity(c, 0));
    return mvt_want((mvt_res_is(c, MIR_PTR) || (c->has_res && mvt_kind(c, c->res) == MK_ARRAY)) && ((im->tag == MI_TY && im->a < c->m->types.kinds.len) || (im->tag == MI_INT && im->i > 0)),
                    "bad slot");
  case MOP_ICmp: { MVT_TRY(mvt_arity(c, 2));
    if (im->tag != MI_CC || im->a > MCC_UGE) { return "missing condition"; }
    MirTy t = mvt_t(c, 0);
    MirTyKind k = mvt_kind(c, t);
    bool id = t == MIR_BOOL || k == MK_PTR || k == MK_REF || k == MK_OBJ || k == MK_IFACE || k == MK_FN;
    return mvt_want(t == mvt_t(c, 1) && (mvt_is_int(c, t) || (id && (im->a == MCC_EQ || im->a == MCC_NE))) && mvt_res_is(c, MIR_BOOL),
                    "bad icmp");
  }
  case MOP_Select: MVT_TRY(mvt_arity(c, 3));
    return mvt_want(mvt_t(c, 0) == MIR_BOOL && mvt_t(c, 1) == mvt_t(c, 2) && mvt_res_is(c, mvt_t(c, 1)) && !mvt_drop(c, mvt_t(c, 1)),
                    "bad select");
  case MOP_TypeNew: {
    if (im->tag != MI_TYPE || im->a >= c->m->type_defs.len) { return "bad type"; }
    const MirTypeDef *d = &c->m->type_defs.ptr[im->a];
    MVT_TRY(mvt_args_match(c, mvt_name(c, d->name), 0, d->fields, offsetof(MirField, ty), sizeof(MirField), d->nfields));
    return mvt_want(c->has_res && mvt_is_kind_id(c, c->res, MK_TYPE, im->a), "type.new yields the type");
  }
  case MOP_TypeGet: case MOP_TypeSet: {
    if (im->tag != MI_FIELD || im->a >= c->m->type_defs.len || im->b >= c->m->type_defs.ptr[im->a].nfields) { return "bad field"; }
    const MirTypeDef *d = &c->m->type_defs.ptr[im->a];
    if (c->n == 0 || !mvt_is_kind_id(c, mvt_t(c, 0), MK_TYPE, im->a)) { return "bad type operand"; }
    if (c->in->op == MOP_TypeGet) { MVT_TRY(mvt_arity(c, 1)); return mvt_want(mvt_res_is(c, d->fields[im->b].ty), "type.get yields field type"); }
    MVT_TRY(mvt_arity(c, 2));
    return mvt_want(mvt_t(c, 1) == d->fields[im->b].ty && mvt_res_is(c, mvt_t(c, 0)), "bad type field store");
  }
  case MOP_Leaf: {
    MVT_TRY(mvt_arity(c, 1));
    if (im->tag != MI_KIND || !mir_kind_valid(MOP_Leaf, im->a)) { return "bad leaf kind"; }
    const MirWord kind = (MirWord)im->a;
    if (kind == MWD_DATA || kind == MWD_TABLE) {
      return mvt_want(mvt_kind(c, mvt_t(c, 0)) == MK_IFACE && mvt_res_is(c, kind == MWD_DATA ? MIR_PTR : MIR_INT), "bad iface leaf");
    }
    const uint32_t operand = mvt_kind(c, mvt_t(c, 0));
    return mvt_want(((operand == MK_LIST) || (operand == MK_BYTES && kind == MWD_LEN)) && mvt_res_is(c, MIR_INT), "bad list leaf");
  }
  case MOP_Release:
    MVT_TRY(mvt_arity(c, 1));
    if (im->tag == MI_ALTMASK) {
      MVT_TRY(mvt_alt_case(c, MI_ALTMASK, &alt, &kase));
      return mvt_want(!mvt_borrows(alt, im->b) && kase->nfields <= 32 && mvt_is_kind_id(c, mvt_t(c, 0), MK_ALT, im->a) && !c->has_res,
                      "bad release");
    }
    return mvt_want(im->tag == MI_TYPEMASK && im->a < c->m->type_defs.len && !c->has_res &&
                    mvt_is_kind_id(c, mvt_t(c, 0), MK_TYPE, im->a) && (im->c == 0 || (size_t)im->b + (size_t)im->c <= c->m->field_masks.len),
                    "bad release");
  case MOP_AltNew: case MOP_AltView:
    MVT_TRY(mvt_alt_case(c, MI_CASE, &alt, &kase));
    MVT_TRY(mvt_args_match(c, mvt_name(c, kase->name), 0, kase->fields, offsetof(MirField, ty), sizeof(MirField), kase->nfields));
    if (!c->has_res || !mvt_is_kind_id(c, c->res, MK_ALT, im->a)) { return "alt.new yields the alternative type"; }
    if (alt->borrowed != 0 && mvt_borrows(alt, im->b) != (c->in->op == MOP_AltView)) { return "bad borrowed alt case"; }
    return mvt_want(c->in->op == MOP_AltNew || !mir_layouts_alt_boxed(c->v->layouts, im->a), "alt.view cannot borrow boxed alt");
  case MOP_AltPlain: MVT_TRY(mvt_arity(c, 1));
    return mvt_want(mvt_kind(c, mvt_t(c, 0)) == MK_ALT && c->has_res && mvt_kind(c, c->res) == MK_ALT && mvt_plain_of(c), "bad alt.plain");
  case MOP_AltBorrow: { MVT_TRY(mvt_arity(c, 1));
    if (mvt_kind(c, mvt_t(c, 0)) != MK_ALT || !c->has_res || mvt_kind(c, c->res) != MK_ALT) { return "bad alt.borrow"; }
    const MirAltDef *p = &c->m->alts.ptr[mir_ty_data(c->m, mvt_t(c, 0))->id], *v = &c->m->alts.ptr[mir_ty_data(c->m, c->res)->id];
    return mvt_want(p->borrowed == 0 && v->borrowed != 0 && mvt_same_alt_name(c, p->name, v->name) &&
                    v->ncases == p->ncases + 1 && v->cases[p->ncases].nfields == p->cases[1].nfields, "bad alt.borrow");
  }
  case MOP_AltGet: case MOP_AltUnbox: case MOP_AltTake:
    MVT_TRY(mvt_arity(c, 1)); MVT_TRY(mvt_alt_case(c, MI_ALTFIELD, &alt, &kase));
    if (im->c >= kase->nfields) { return "bad field index"; }
    if ((c->in->op == MOP_AltTake || c->in->op == MOP_AltUnbox) && mvt_borrows(alt, im->b)) { return "a borrowed case cannot be taken"; }
    return mvt_want(mvt_is_kind_id(c, mvt_t(c, 0), MK_ALT, im->a) && mvt_res_is(c, kase->fields[im->c].ty), "bad alt field");
  case MOP_ListLit:
    if (!c->has_res || !mvt_elem_of(c, c->res, MK_LIST, &elem)) { return "list.lit yields a list"; }
    for (uint32_t i = 0; i < c->n; i++) { if (mvt_t(c, i) != elem) { return mvt_mismatch(c, "element", mvt_t(c, i), elem); } }
    return NULL;
  case MOP_ConstView: MVT_TRY(mvt_arity(c, 0));
    if (!c->has_res || !(mvt_elem_of(c, c->res, MK_LIST, &elem) || mir_ty_is_map_or_set(c->m, c->res))) { return "const.view yields a list or a map"; }
    return mvt_want(im->tag == MI_INT && (uint64_t)im->i < c->m->list_consts.len, "bad const.view");
  case MOP_ClosureNew: return mvt_closure_new(c);
  case MOP_ClosureCap: case MOP_ClosureCapAddr: MVT_TRY(mvt_arity(c, 1));
    if (im->tag != MI_IDX || c->f->kind != MFK_CLOSURE || im->a >= c->f->ncaptures) { return "bad closure cap"; }
    return mvt_want(mvt_t(c, 0) == MIR_PTR && mvt_res_is(c, c->in->op == MOP_ClosureCap ? c->f->captures[im->a] : MIR_PTR), "bad closure cap");
  case MOP_IfaceNew: case MOP_IfaceBorrow: MVT_TRY(mvt_arity(c, 1)); MVT_TRY(mvt_vtable(c, &vt));
    return mvt_want(mvt_t(c, 0) == vt->data_ty && c->has_res && mvt_is_kind_id(c, c->res, MK_IFACE, vt->iface), "bad iface");
  case MOP_IfaceIs: MVT_TRY(mvt_arity(c, 1)); MVT_TRY(mvt_vtable(c, &vt));
    return mvt_want(mvt_is_kind_id(c, mvt_t(c, 0), MK_IFACE, vt->iface) && mvt_res_is(c, MIR_BOOL), "bad iface.is");
  case MOP_Call:
    switch ((MirImmTag)im->tag) {
    case MI_FUNC: {
      if (im->a >= c->m->funcs.len) { return "bad callee"; }
      const MirFunc *fn = &c->m->funcs.ptr[im->a];
      const uint32_t start =
          (fn->kind == MFK_CLOSURE && fn->nparams > 0 && c->n > 0 && mvt_kind(c, mvt_t(c, 0)) == MK_FN) ? 1 : 0;
      MVT_TRY(mvt_args_match(c, mvt_name(c, fn->name), start, fn->params + start,
                             offsetof(MirParam, ty), sizeof(MirParam), fn->nparams - start));
      return mvt_want(mvt_res_is(c, fn->ret), "bad call result");
    }
    case MI_EXT:
      if (im->a >= c->m->externs.len) { return "bad runtime function"; }
      MVT_TRY(mvt_args_match(c, mvt_name(c, c->m->externs.ptr[im->a].name), 0, c->m->externs.ptr[im->a].params,
                             offsetof(MirParam, ty), sizeof(MirParam), c->m->externs.ptr[im->a].nparams));
      return mvt_want(mvt_res_is(c, c->m->externs.ptr[im->a].ret), "bad runtime call result");
    case MI_METHOD: {
      if (im->a >= c->m->ifaces.len || im->b >= c->m->ifaces.ptr[im->a].nmethods) { return "bad method"; }
      const MirMethodSig *sig = &c->m->ifaces.ptr[im->a].methods[im->b];
      if (c->n == 0 || !mvt_is_kind_id(c, mvt_t(c, 0), MK_IFACE, im->a)) { return "operand 0 must be the interface"; }
      MVT_TRY(mvt_args_match(c, mvt_name(c, sig->name), 1, sig->params, 0, sizeof(MirTy), sig->nparams));
      return mvt_want(mvt_res_is(c, sig->ret), "bad method call result");
    }
    case MI_NONE: {
      if (c->n == 0 || mvt_kind(c, mvt_t(c, 0)) != MK_FN) { return "an indirect call needs a closure"; }
      const MirTyData *fn = mir_ty_data(c->m, mvt_t(c, 0));
      MVT_TRY(mvt_args_match(c, "closure", 1, fn->args, 0, sizeof(MirTy), fn->nargs));
      return mvt_want(mvt_res_is(c, fn->elem), "bad indirect call result");
    }
    default: return "bad callee";
    }
  case MOP_Clone: { MVT_TRY(mvt_arity(c, 1));
    const MirTyData *d = mir_ty_data(c->m, mvt_t(c, 0));
    return mvt_want(mvt_res_is(c, mvt_t(c, 0)) && mvt_drop(c, mvt_t(c, 0)) &&
                    !(d->kind == MK_ALT && c->m->alts.ptr[d->id].borrowed != 0), "bad clone");
  }
  case MOP_PtrLoadU: case MOP_PtrStoreU: {
    bool store = c->in->op == MOP_PtrStoreU;
    MVT_TRY(mvt_arity(c, store ? 2 : 1));
    bool w = im->tag == MI_INT && (im->i == 1 || im->i == 2 || im->i == 4 || im->i == 8);
    bool ok = w && mvt_t(c, 0) == MIR_PTR && (store ? mvt_t(c, 1) == MIR_INT && !c->has_res : mvt_res_is(c, MIR_INT));
    return mvt_want(ok, store ? "bad ptr.storeu" : "bad ptr.loadu");
  }
  case MOP_VecSplat: case MOP_VecBin: case MOP_VecCmp: case MOP_VecSelect: case MOP_VecLoad: case MOP_VecStore: case MOP_VecLane:
  case MOP_VecShuffle: case MOP_VecReduce: return mvt_vector(c);
  case MOP_StackNear: MVT_TRY(mvt_arity(c, 0));
    return mvt_want(im->tag == MI_INT && im->i >= 0 && mvt_res_is(c, MIR_BOOL), "bad stack.near");
  case MOP_Scope:
    if (im->tag != MI_SCOPE || c->has_res || im->i < MSO_BEGIN || im->i > MSO_END) { return "bad scope marker"; }
    if (im->i != MSO_OWN) { return mvt_arity(c, 0); }
    MVT_TRY(mvt_arity(c, 1));
    return (im->b >= 2 && mvt_t(c, 0) == MIR_PTR) ? NULL : mvt_want(mvt_drop(c, mvt_t(c, 0)), "bad scope.own operand");
  default: return "missing custom type rule";
  }
}

MsSpan mir_verify_inst_types(const MirVerifyCx *cx, const MirInst *in) {
  MvtCx c = {.v = cx, .m = cx->m, .f = cx->f, .in = in, .n = in->nargs,
             .has_res = in->res != MIR_NONE, .res = in->res != MIR_NONE ? cx->f->values.ptr[in->res] : 0};
  const MvtRule *r = &mvt_rules[in->op];
  const char *why = r->mode == MVT_TABLE ? mvt_table(&c, r) : r->mode == MVT_CUSTOM ? mvt_custom(&c) : "missing type rule";
  return why == NULL ? ms_span_of(NULL, 0) : ms_span_of_text(why);
}
