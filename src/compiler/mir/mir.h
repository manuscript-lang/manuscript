/* compiler/mir/mir.h: MIR, the typed SSA mid-level IR shared by lowering, optimizer, emitter, and linker. */
#ifndef MS_COMPILER_MIR_MIR_H
#define MS_COMPILER_MIR_MIR_H

#include <stdatomic.h>
#include "base/arena.h"
#include "base/intern.h"
#include "base/list.h"
#include "base/safe.h"

#define MIR_NONE UINT32_MAX
#define MIR_COUNTER_LIMIT (INT64_MAX / 2)
#define MIR_SCOPE_SHIFT 20

typedef struct MsStrBuild MsStrBuild;
typedef uint32_t MirTy;
typedef uint32_t MirValue;
typedef uint32_t MirBlock;

enum {
  MIR_VOID = 0, MIR_BOOL, MIR_INT, MIR_FLOAT, MIR_STR, MIR_PTR, MIR_INT8, MIR_INT16,
  MIR_INT32, MIR_FLOAT32, MIR_UINT8, MIR_UINT16, MIR_UINT32, MIR_UINT64, MIR_BUILTIN_TYPES
};

static inline MirTy mir_ty_unscoped(MirTy type) { return type & ((UINT32_C(1) << MIR_SCOPE_SHIFT) - 1); }
static inline uint32_t mir_ty_scope(MirTy type) { return type >> MIR_SCOPE_SHIFT; }

typedef enum MirTyKind {
  MK_VOID, MK_BOOL, MK_INT, MK_FLOAT, MK_INT8, MK_INT16, MK_INT32, MK_FLOAT32, MK_UINT8, MK_UINT16,
  MK_UINT32, MK_UINT64, MK_STR, MK_PTR,
  MK_TYPE, MK_ALTERNATIVE, MK_OBJ, MK_FN, MK_IFACE, MK_ARRAY, MK_REF, MK_VEC
} MirTyKind;

typedef enum MirObjClass { MIR_OBJ_HANDLE = 0, MIR_OBJ_COLLECTION, MIR_OBJ_VALUE } MirObjClass;

typedef struct MirTyData {
  uint8_t kind, obj_class;
  bool ret_borrowed, is_opt;
  _Atomic uint8_t drop_cache; /* 0 = unknown, 1 = no drop, 2 = needs drop */
  uint32_t id;
  MirTy elem;
  MsName name;
  const MirTy *args;
  uint32_t nargs;
  uint64_t owned;
} MirTyData;

MS_LIST_DEFINE(MirTyDataList, mir_tydata_list, MirTyData *)
MS_LIST_DEFINE(MirTyList, mir_tylist, MirTy)
MS_LIST_DEFINE(MirIdList, mir_idlist, uint32_t)
MS_LIST_DEFINE(MirInt64List, mir_int64list, int64_t)

typedef struct MirTyTable { MsNames keys; MirTyDataList kinds; } MirTyTable;

/* ---- operations ---- */

enum {
  MIR_E_READS = 1, MIR_E_WRITES = 2, MIR_E_FAULTS = 4, MIR_E_OWNERSHIP = 8,
  MIR_E_ALLOC = 16, MIR_E_IO = 32, MIR_E_OOM = 64
};

typedef enum MirOp {
#define MIR_OP(id, name, res, fx) MOP_##id,
#include "compiler/mir/mir_ops.def"
#undef MIR_OP
  MOP_COUNT,
  MOP_IAdd = MOP_COUNT, MOP_ISub, MOP_IMul, MOP_And, MOP_Or, MOP_Xor, MOP_SDiv, MOP_SRem,
  MOP_IAddChk, MOP_ISubChk, MOP_IMulChk, MOP_UAddChk, MOP_USubChk, MOP_UMulChk, MOP_SDivChk, MOP_SRemChk, MOP_UDivChk, MOP_URemChk, MOP_NarrowChk, MOP_BoundsChk
} MirOp;

typedef struct MirOpInfo { const char *name; uint8_t has_result, effects; } MirOpInfo;
extern const MirOpInfo mir_op_info[MOP_COUNT];

static inline bool mir_op_has_fault_site(MirOp op) { return op == MOP_Chk; }
static inline bool mir_op_is_call(MirOp op) { return op == MOP_Call; }

typedef enum MirCc { MCC_EQ, MCC_NE, MCC_LT, MCC_LE, MCC_GT, MCC_GE, MCC_ULT, MCC_ULE, MCC_UGT, MCC_UGE } MirCc;

static inline bool mir_cc_holds(MirCc cc, int64_t a, int64_t b) {
  switch (cc) {
  case MCC_EQ: return a == b;   case MCC_NE: return a != b;
  case MCC_LT: return a < b;    case MCC_LE: return a <= b;
  case MCC_GT: return a > b;    case MCC_GE: return a >= b;
  case MCC_ULT: return (uint64_t)a < (uint64_t)b; case MCC_ULE: return (uint64_t)a <= (uint64_t)b;
  case MCC_UGT: return (uint64_t)a > (uint64_t)b; case MCC_UGE: return (uint64_t)a >= (uint64_t)b;
  }
  return false;
}

static inline MirCc mir_cc_negated(MirCc cc) {
  static const MirCc t[] = {MCC_NE, MCC_EQ, MCC_GE, MCC_GT, MCC_LE, MCC_LT, MCC_UGE, MCC_UGT, MCC_ULE, MCC_ULT};
  return (uint32_t)cc < MS_COUNT_OF(t) ? t[cc] : cc;
}
static inline MirCc mir_cc_unsigned(MirCc cc) {
  static const MirCc t[] = {MCC_EQ, MCC_NE, MCC_ULT, MCC_ULE, MCC_UGT, MCC_UGE, MCC_ULT, MCC_ULE, MCC_UGT, MCC_UGE};
  return (uint32_t)cc < MS_COUNT_OF(t) ? t[cc] : cc;
}

#define MIR_UNARY_LIST(X) X(NEG, "neg") X(SQRT, "sqrt") X(ABS, "abs") X(FLOOR, "floor") X(CEIL, "ceil") X(TRUNC, "trunc") X(CLZ, "clz") X(CTZ, "ctz") X(POPCNT, "popcnt") X(NOT, "not")
#define MIR_CAST_LIST(X) X(I2F, "i2f") X(U2F, "u2f") X(F2I_OPT, "f2i.opt") X(NARROW_OPT, "inarrow.opt") X(B2I, "b2i") X(FBITS, "f.bits") X(BITSF, "bits.f") X(ALT_PLAIN, "alt.plain") X(ALT_BORROW, "alt.borrow")
#define MIR_WORD_LIST(X) X(LEN, "len") X(CAP, "cap") X(DATA, "data") X(TABLE, "table")
#define MIR_BIN_LIST(X) X(ADD, "add") X(SUB, "sub") X(MUL, "mul") X(AND, "and") X(OR, "or") X(XOR, "xor") X(SDIV, "sdiv") X(SREM, "srem") \
  X(FDIV, "div") X(SMIN, "smin") X(SMAX, "smax") X(UMIN, "umin") X(UMAX, "umax") X(FMIN, "fmin") X(FMAX, "fmax") X(SHL, "shl") X(LSHR, "lshr") X(ASHR, "ashr") X(ROTL, "rotl") X(ROTR, "rotr")
#define MIR_ICHK_LIST(X) X(IADD, "iadd") X(ISUB, "isub") X(IMUL, "imul") X(UADD, "uadd") X(USUB, "usub") X(UMUL, "umul") X(SDIV, "sdiv") X(SREM, "srem") X(UDIV, "udiv") X(UREM, "urem") X(NARROW, "narrow") X(BOUNDS, "bounds")
#define MIR_VEC_LIST(X) X(SPLAT, "splat") X(LANE, "lane") X(ROT, "rot") X(ZIP_LO, "zip_lo") X(ZIP_HI, "zip_hi") X(EVEN, "even") X(ODD, "odd") X(REVERSE, "reverse") X(ANY, "any") X(ALL, "all") X(MASK, "mask")

#define MIR_KIND_ENUM(Type, Pfx, List) typedef enum Type { List(MIR_KE_##Pfx) Pfx##_COUNT } Type;
#define MIR_KE_MU(id, s) MU_##id,
#define MIR_KE_MCA(id, s) MCA_##id,
#define MIR_KE_MWD(id, s) MWD_##id,
#define MIR_KE_MB(id, s) MB_##id,
#define MIR_KE_MIC(id, s) MIC_##id,
#define MIR_KE_MV(id, s) MV_##id,
MIR_KIND_ENUM(MirUnary, MU, MIR_UNARY_LIST)
MIR_KIND_ENUM(MirCast, MCA, MIR_CAST_LIST)
MIR_KIND_ENUM(MirWord, MWD, MIR_WORD_LIST)     MIR_KIND_ENUM(MirBin, MB, MIR_BIN_LIST)
MIR_KIND_ENUM(MirIChk, MIC, MIR_ICHK_LIST)
MIR_KIND_ENUM(MirVec, MV, MIR_VEC_LIST)
#undef MIR_KIND_ENUM

uint32_t mir_vec_shuffle_source(MirVec kind, int64_t amount, uint32_t lanes, uint32_t i);
const char *mir_kind_name(MirOp op, uint32_t kind);

enum { MIR_IFACE_TAG_OWNED = 0, MIR_IFACE_TAG_BOX = 1, MIR_IFACE_TAG_VIEW = 2, MIR_IFACE_TAG_MASK = 3 };
typedef enum MirImmTag {
  MI_NONE, MI_INT, MI_FLOAT, MI_BOOL, MI_STR, MI_FUNC, MI_EXT, MI_TY, MI_TYPE, MI_FIELD, MI_CASE, MI_ALTFIELD,
  MI_ALTMASK, MI_TYPEMASK, MI_VTABLE, MI_METHOD, MI_CC, MI_IDX, MI_KIND
} MirImmTag;
typedef struct MirImm { uint8_t tag; uint32_t a, b, c; int64_t i; } MirImm;
typedef enum MirFault { MF_POSTED } MirFault;
typedef struct MirLoc { uint32_t file, line, col, scope; } MirLoc;
#define MIR_LOC_NONE ((MirLoc){MIR_NONE, 0, 0, 0})
static inline bool mir_loc_none(MirLoc loc) { return loc.file == MIR_NONE; }

typedef enum MirMode { MM_BORROW, MM_MOVE, MM_VAR } MirMode;
typedef struct MirParam { MirTy ty; uint8_t mode; } MirParam;
typedef struct MirBlockParam { MirValue value; uint8_t mode; } MirBlockParam;
MS_LIST_DEFINE(MirBlockParamList, mir_block_param_list, MirBlockParam)

typedef struct MirInst { MirValue *args; MirImm imm; MirValue res; uint32_t nargs; MirLoc loc; uint8_t op; } MirInst;
MS_LIST_DEFINE(MirInstList, mir_inst_list, MirInst)

static inline MirOp mir_key(const MirInst *inst) {
  /* Only the first eight operators have builder aliases. Later members must never map into checked keys. */
  if (inst->op == MOP_Bin && inst->imm.a <= MB_SREM) return (MirOp)(MOP_IAdd + inst->imm.a);
  return inst->op == MOP_Chk ? (MirOp)(MOP_IAddChk + inst->imm.a) : (MirOp)inst->op;
}
static inline void mir_set_op(MirInst *inst, MirOp op, MirImm imm) {
  if (op >= MOP_IAddChk) { inst->op = MOP_Chk; imm = (MirImm){.tag = MI_KIND, .a = (uint32_t)(op - MOP_IAddChk)}; }
  else if (op >= MOP_IAdd) { inst->op = MOP_Bin; imm = (MirImm){.tag = MI_KIND, .a = (uint32_t)(op - MOP_IAdd)}; }
  else inst->op = (uint8_t)op;
  inst->imm = imm;
}
static inline bool mir_call_fn(const MirInst *i) { return i->op == MOP_Call && i->imm.tag == MI_FUNC; }
static inline bool mir_call_ext(const MirInst *i) { return i->op == MOP_Call && i->imm.tag == MI_EXT; }
static inline bool mir_call_method(const MirInst *i) { return i->op == MOP_Call && i->imm.tag == MI_METHOD; }
static inline bool mir_call_ind(const MirInst *i) { return i->op == MOP_Call && i->imm.tag == MI_NONE; }
static inline bool mir_const_int(const MirInst *i) { return i->op == MOP_Const && i->imm.tag == MI_INT && i->imm.a == 0; }
static inline bool mir_const_bool(const MirInst *i) { return i->op == MOP_Const && i->imm.tag == MI_BOOL; }
static inline bool mir_const_is_undef(const MirInst *i) { return i->op == MOP_Const && i->imm.tag == MI_NONE && i->imm.a != 0; }
static inline bool mir_const_is_undef_owned(const MirInst *i) { return i->op == MOP_Const && i->imm.tag == MI_NONE && i->imm.a == 1; }
static inline bool mir_release_alt(const MirInst *i) { return i->op == MOP_Release && i->imm.tag == MI_ALTMASK; }
static inline bool mir_release_is_mask(const MirInst *i) { return i->op == MOP_Release && (i->imm.tag == MI_TYPEMASK || i->imm.tag == MI_ALTMASK); }
static inline bool mir_release_is_forget(const MirInst *i) { return i->op == MOP_Release && i->imm.tag == MI_NONE && i->imm.a == 0; }
static inline bool mir_release_is_iface_destroy(const MirInst *i) { return i->op == MOP_Release && i->imm.tag == MI_NONE && i->imm.a == 1; }
static inline bool mir_word_is(const MirInst *i, MirWord k) { return i->op == MOP_Leaf && i->imm.tag == MI_KIND && i->imm.a == k; }
static inline bool mir_lit_str(const MirInst *i) { return i->op == MOP_Const && i->imm.tag == MI_STR; }
static inline bool mir_lit_bytes(const MirInst *i) { return i->op == MOP_Const && i->imm.tag == MI_INT && i->imm.a == 1; }
static inline bool mir_lit_view(const MirInst *i) { return i->op == MOP_Const && i->imm.tag == MI_INT && i->imm.a == 2; }
static inline bool mir_drop_plain(const MirInst *i) { return i->op == MOP_Drop && i->nargs == 1; }
static inline bool mir_drop_cond(const MirInst *i) { return i->op == MOP_Drop && i->nargs == 2; }
static inline bool mir_alt_is_view(const MirInst *i) { return i->op == MOP_AltNew && i->imm.c != 0; }
static inline bool mir_alt_is_tag(const MirInst *i) { return i->op == MOP_AltGet && i->imm.tag == MI_NONE; }
static inline bool mir_alt_is_take(const MirInst *i) { return i->op == MOP_AltGet && i->imm.tag == MI_ALTFIELD && i->imm.i != 0; }
static inline bool mir_conv_alt_plain(const MirInst *i) { return i->op == MOP_Conv && i->imm.tag == MI_KIND && i->imm.a == MCA_ALT_PLAIN; }
static inline bool mir_conv_alt_borrow(const MirInst *i) { return i->op == MOP_Conv && i->imm.tag == MI_KIND && i->imm.a == MCA_ALT_BORROW; }
static inline bool mir_iface_is_borrow(const MirInst *i) { return i->op == MOP_IfaceNew && i->imm.tag == MI_VTABLE && i->imm.b == 1; }
static inline bool mir_iface_is_is(const MirInst *i) { return i->op == MOP_IfaceNew && i->imm.tag == MI_VTABLE && i->imm.b == 2; }
static inline bool mir_iface_is_view(const MirInst *i) { return i->op == MOP_IfaceNew && i->imm.tag == MI_VTABLE && i->imm.b == 3; }
static inline bool mir_iface_is_own(const MirInst *i) { return i->op == MOP_IfaceNew && i->imm.tag == MI_NONE; }
static inline bool mir_load_is_take(const MirInst *i) { return i->op == MOP_Load && i->imm.c != 0; }
static inline bool mir_store_is_put(const MirInst *i) { return i->op == MOP_Store && i->imm.c != 0; }
static inline uint8_t mir_inst_effects(const MirInst *i) {
  if (i->op == MOP_PtrField && i->imm.tag == MI_ALTFIELD) return MIR_E_READS;
  if (mir_alt_is_view(i)) return 0;
  if (mir_alt_is_take(i)) return MIR_E_WRITES | MIR_E_OWNERSHIP;
  if (mir_load_is_take(i)) return MIR_E_READS | MIR_E_WRITES;
  if (mir_iface_is_own(i)) return MIR_E_ALLOC | MIR_E_READS;
  if (mir_iface_is_is(i) || mir_iface_is_view(i)) return 0;
  if (i->op == MOP_IfaceNew && i->imm.b == 0) return 0;
  if (mir_release_is_iface_destroy(i)) return MIR_E_READS | MIR_E_WRITES | MIR_E_OWNERSHIP;
  return mir_op_info[i->op].effects;
}

typedef struct MirTarget { MirBlock block; MirValue *args; uint32_t nargs; } MirTarget;
typedef struct MirCase { int64_t value; MirTarget target; } MirCase;
typedef enum MirTermKind { MT_BR, MT_CONDBR, MT_SWITCH, MT_RET, MT_FAULT, MT_UNREACHABLE } MirTermKind;
typedef struct MirTerm { uint8_t kind; MirValue value; MirTarget a, b; MirCase *cases; uint32_t ncases; uint8_t fault; } MirTerm;
typedef struct MirBlockData { MirBlockParamList params; MirInstList insts; MirTerm term; MirLoc term_loc; bool cold; } MirBlockData;
MS_LIST_DEFINE(MirBlockList, mir_block_list, MirBlockData)

typedef enum MirLinkage { ML_INTERNAL, ML_EXPORT, ML_IMPORT } MirLinkage;
typedef enum MirInline { MINL_AUTO, MINL_ALWAYS, MINL_NEVER } MirInline;
typedef enum MirFuncKind { MFK_NORMAL, MFK_CLOSURE, MFK_METHOD } MirFuncKind;
typedef struct MirCaptureCloser { uint32_t capture, func; } MirCaptureCloser;
typedef struct MirScope { MsName name; uint32_t file, parent, call_line; } MirScope;
MS_LIST_DEFINE(MirScopeList, mir_scope_list, MirScope)
typedef struct MirNamedValue { MirValue value; MsName name; bool param; uint32_t scope; } MirNamedValue;
MS_LIST_DEFINE(MirNamedValueList, mir_named_value_list, MirNamedValue)

typedef struct MirFunc {
  MsName name, display;
  MirParam *params;
  MirTy *var_pointees;
  uint32_t nparams;
  MirTy ret;
  bool ret_borrowed, ret_view, closer, has_slot_result;
  uint32_t slot_result;
  MirCaptureCloser *capture_closers;
  uint32_t ncapture_closers;
  bool scoped, keeps_scoped, glue, depth_check, deny_clone, c_abi;
  uint8_t linkage, kind, inline_hint;
  MirTy *captures;
  uint32_t ncaptures;
  MirLoc loc;
  MirScopeList scopes;
  MirNamedValueList names;
  MirTyList values;
  MirBlockList blocks;
} MirFunc;
MS_LIST_DEFINE(MirFuncList, mir_func_list, MirFunc)

/* ---- module declarations ---- */

typedef struct MirField { MsName name; MirTy ty; uint32_t default_fn1; bool borrowed; } MirField;
typedef struct MirTypeDef {
  MsName name; MirField *fields; uint32_t nfields;
  MirField *union_members; uint32_t nunion_members;
  bool opaque, native, decimal, bytes, ip, cidr, c_struct, c_packed, c_union, c_array;
  uint32_t seq_elem1, map_key1, map_val1, map_slot1, shared_elem1, text_fn1, json_fn1, drop_fn1, clone_fn1;
} MirTypeDef;
MS_LIST_DEFINE(MirTypeDefList, mir_type_def_list, MirTypeDef)

typedef enum MirStd { MSTD_NONE, MSTD_RESULT, MSTD_JSON_VALUE, MSTD_OPTION } MirStd;
typedef struct MirCaseDef { MsName name; MirField *fields; uint32_t nfields; } MirCaseDef;
typedef struct MirAltDef {
  MsName name; uint8_t std; MirCaseDef *cases; uint32_t ncases;
  uint64_t borrowed; bool opaque; uint32_t text_fn1, json_fn1, tree_fn1, clone_fn1;
} MirAltDef;
MS_LIST_DEFINE(MirAltDefList, mir_alt_def_list, MirAltDef)

typedef struct MirObjHook { MirTy ty; uint32_t text_fn1, json_fn1; } MirObjHook;
MS_LIST_DEFINE(MirObjHookList, mir_obj_hook_list, MirObjHook)

typedef struct MirMethodSig { MsName name; MirTy *params; uint32_t nparams; uint64_t owned; bool consumes, ret_borrowed, ret_view; MirTy ret; } MirMethodSig;
typedef struct MirIfaceDef { MsName name; uint8_t std; MirMethodSig *methods; uint32_t nmethods; } MirIfaceDef;
MS_LIST_DEFINE(MirIfaceDefList, mir_iface_def_list, MirIfaceDef)

typedef enum MirRole {
  MR_NONE, MR_BORROWS_ARGUMENT, MR_STRING_CONCAT, MR_STRING_JOIN, MR_STRING_JOIN_GROW, MR_STRING_APPEND,
  MR_BYTES_CONCAT, MR_BYTES_CONCAT_GROW, MR_VIEW_RESULT, MR_TAKES_DYING, MR_SHIELD_ENTER, MR_SHIELD_EXIT,
  MR_UNWINDING, MR_POSTS_FAULT
} MirRole;

typedef struct MirExtern {
  MsName name; MirParam *params; uint32_t nparams; MirTy ret;
  bool noreturn, pure, fresh, leaf, reads, views, variadic;
  uint32_t nfixed;
  bool indirect, c_abi;
  uint8_t role;
} MirExtern;
MS_LIST_DEFINE(MirExternList, mir_extern_list, MirExtern)

/* Immutable arena recipe. The first word is always the element count. */
typedef struct MirListConst { const int64_t *recipe; uint32_t words; MirTy ty; } MirListConst;
MS_LIST_DEFINE(MirListConstList, mir_list_const_list, MirListConst)
static inline uint32_t mir_const_view_count(const MirListConst *view) { return (uint32_t)view->recipe[0]; }

typedef struct MirDescGlue { MirTy ty; uint32_t eq, hash; } MirDescGlue;
MS_LIST_DEFINE(MirDescGlueList, mir_desc_glue_list, MirDescGlue)

typedef struct MirVtable {
  MsName name; uint32_t iface, *methods, nmethods; MirTy data_ty; uint32_t close_drop; uint64_t type_id; bool deny_clone;
} MirVtable;
MS_LIST_DEFINE(MirVtableList, mir_vtable_list, MirVtable)

typedef struct MirModule {
  MsArena arena;
  MsNames names, strings;
  MsName name;
  MsSpanList files;
  MirTyTable types;
  MirTypeDefList type_defs;
  MirAltDefList alts;
  MirObjHookList obj_hooks;
  MirIfaceDefList ifaces;
  MirVtableList vtables;
  MirDescGlueList desc_glue;
  MsSpanList blobs;
  MirListConstList list_consts;
  MirIdList field_masks;
  MirExternList externs;
  MirFuncList funcs;
  uint32_t entry;
  bool drops_cached, scalar_vectors, inline_leaves, single_thread;
  MirIdList by_func, by_type, by_extern;
  MsNames opt_keys;
  MirIdList opt_alts;
} MirModule;

void mir_module_init(MirModule *module);
void mir_module_free(MirModule *module);
bool mir_type_mask_has(const MirModule *module, const MirImm *imm, uint32_t field);
MirImm mir_type_mask_make(MirModule *module, uint32_t type, const uint32_t *words, uint32_t nwords);

MirTy mir_ty_intern(MirModule *module, const MirTyData *data);
MS_NODISCARD MS_NONNULL bool mir_ty_find(const MirModule *module, const MirTyData *data, MirTy *out);
MirTy mir_ty_ref(MirModule *module, MirTy elem);
bool mir_ty_holds_ref(const MirModule *module, MirTy ty);
bool mir_ty_holds_borrow_or_ref(const MirModule *module, MirTy ty);
MirTy mir_ty_opt(MirModule *module, MirTy elem);
MS_NODISCARD MS_NONNULL bool mir_ty_opt_find(const MirModule *module, MirTy elem, MirTy *out);
MirTy mir_ty_array(MirModule *module, MirTy elem, uint32_t len);
MirTy mir_ty_vec(MirModule *module, MirTy elem, uint32_t lanes);
static inline uint32_t mir_vec_lane_kind(MirTyKind lane) {
  switch (lane) {
  case MK_BOOL: return 0; case MK_INT8: case MK_UINT8: return 1; case MK_INT16: case MK_UINT16: return 2;
  case MK_INT32: case MK_UINT32: return 3; case MK_FLOAT32: return 5; case MK_FLOAT: return 6; default: return 4;
  }
}
MirTy mir_ty_type(MirModule *module, uint32_t id);
MirTy mir_ty_alt(MirModule *module, uint32_t id);
MirTyData mir_ty_alt_key(const MirModule *module, uint32_t id);
MirTy mir_ty_iface(MirModule *module, uint32_t id);
MirTy mir_ty_obj(MirModule *module, MirObjClass obj_class, MsName name, const MirTy *args, uint32_t nargs);
MirTy mir_ty_fn(MirModule *module, const MirTy *params, uint32_t count, MirTy ret, uint64_t owned, bool ret_borrowed);

static inline const MirTyData *mir_ty_data(const MirModule *m, MirTy type) { return m->types.kinds.ptr[type]; }
static inline bool mir_ty_is_opt(const MirModule *m, MirTy type) { return mir_ty_data(m, type)->is_opt; }
static inline bool mir_ty_is_list(const MirModule *m, MirTy type, MirTy *elem_out) {
  const MirTyData *d = mir_ty_data(m, type);
  if (d->kind != MK_TYPE) return false;
  const uint32_t e1 = m->type_defs.ptr[d->id].seq_elem1;
  if (e1 == 0) return false;
  if (elem_out != NULL) *elem_out = e1 - 1;
  return true;
}
static inline bool mir_ty_is_map(const MirModule *m, MirTy type, MirTy *key_out, MirTy *val_out) {
  const MirTyData *d = mir_ty_data(m, type);
  if (d->kind != MK_TYPE) return false;
  const MirTypeDef *td = &m->type_defs.ptr[d->id];
  if (td->map_key1 == 0 || td->map_val1 == 0) return false;
  if (key_out != NULL) *key_out = td->map_key1 - 1;
  if (val_out != NULL) *val_out = td->map_val1 - 1;
  return true;
}
static inline bool mir_ty_is_set(const MirModule *m, MirTy type, MirTy *key_out) {
  const MirTyData *d = mir_ty_data(m, type);
  if (d->kind != MK_TYPE) return false;
  const MirTypeDef *td = &m->type_defs.ptr[d->id];
  if (td->map_key1 == 0 || td->map_val1 != 0) return false;
  if (key_out != NULL) *key_out = td->map_key1 - 1;
  return true;
}
static inline bool mir_tydata_is_alt(const MirTyData *d) { return d->kind == MK_ALTERNATIVE && !d->is_opt; }
static inline MirTy mir_opt_elem(const MirModule *m, MirTy opt) { return mir_ty_data(m, opt)->elem; }
bool mir_needs_drop(const MirModule *module, MirTy type);
bool mir_needs_clone(const MirModule *module, MirTy type);
bool mir_clone_is_pure(const MirModule *module, MirTy type);
bool mir_clone_can_unwind(const MirModule *module, MirTy type);

enum { MIR_FN_VAR_SHIFT = 32 };
static inline bool mir_owns(uint64_t owned, uint32_t i) { return i < 32 && ((owned >> i) & 1) != 0; }
static inline bool mir_param_is_var(uint64_t owned, uint32_t i) { return i < 32 && ((owned >> (MIR_FN_VAR_SHIFT + i)) & 1) != 0; }

MsName mir_name(MirModule *module, MsSpan text);
uint32_t mir_add_string(MirModule *module, MsSpan text);
uint32_t mir_add_file(MirModule *module, MsSpan path);
uint32_t mir_add_func(MirModule *module, const MirFunc *func);
uint32_t mir_add_type(MirModule *module, MsName name);
uint32_t mir_add_alt(MirModule *module, MsName name);
uint32_t mir_add_iface(MirModule *module, MsName name);
uint32_t mir_add_vtable(MirModule *module, const MirVtable *vtable);
uint32_t mir_add_extern(MirModule *module, const MirExtern *external);
void mir_add_desc_glue(MirModule *module, MirTy type, uint32_t eq, uint32_t hash);
void mir_funcs_reindex(MirModule *module);
uint32_t mir_func_by_name(const MirModule *module, MsName name);
uint32_t mir_type_by_name(const MirModule *module, MsName name);
uint32_t mir_extern_by_name(const MirModule *module, MsName name);

static inline uint32_t mir_term_ntargets(const MirTerm *t) {
  return t->kind == MT_BR ? 1u : t->kind == MT_CONDBR ? 2u : t->kind == MT_SWITCH ? t->ncases + 1u : 0u;
}
MirTarget *mir_term_target(MirTerm *term, uint32_t index);

void mir_func_init(MirModule *module, MirFunc *func, MsName name, const MirParam *params, uint32_t count, MirTy ret);
MirValue mir_new_value(MirFunc *func, MirTy type);
MirBlock mir_new_block(MirFunc *func);
MirBlockData mir_block_empty(void);
static inline MirTy mir_value_ty(const MirFunc *func, MirValue value) { return func->values.ptr[value]; }
static inline bool mir_scalar_shift(const MirModule *m, const MirFunc *f, const MirInst *inst) {
  return inst->op == MOP_Bin && inst->imm.a >= MB_SHL && inst->imm.a <= MB_ROTR && mir_ty_data(m, mir_value_ty(f, inst->res))->kind != MK_VEC;
}
static inline bool mir_operand_is_float(const MirModule *m, const MirFunc *f, const MirInst *inst) {
  const MirTy ty = mir_value_ty(f, inst->args[0]);
  const MirTyData *d = mir_ty_data(m, ty);
  const MirTy lane = d->kind == MK_VEC ? d->elem : ty;
  return lane == MIR_FLOAT || lane == MIR_FLOAT32;
}

static inline MirImm mir_imm_none(void) { return (MirImm){0}; }
static inline MirImm mir_imm_int(int64_t v) { return (MirImm){.tag = MI_INT, .i = v}; }
static inline MirImm mir_imm_cc(MirCc cc) { return (MirImm){.tag = MI_CC, .a = (uint32_t)cc}; }
static inline MirImm mir_imm_ext(uint32_t e) { return (MirImm){.tag = MI_EXT, .a = e}; }
static inline MirImm mir_imm_ty(MirTy ty) { return (MirImm){.tag = MI_TY, .a = ty}; }
static inline MirImm mir_imm_type(uint32_t d) { return (MirImm){.tag = MI_TYPE, .a = d}; }
static inline MirImm mir_imm_field(uint32_t d, uint32_t f) { return (MirImm){.tag = MI_FIELD, .a = d, .b = f}; }
static inline MirImm mir_imm_case(uint32_t a, uint32_t k) { return (MirImm){.tag = MI_CASE, .a = a, .b = k}; }
static inline MirImm mir_imm_altfield(uint32_t a, uint32_t k, uint32_t f) { return (MirImm){.tag = MI_ALTFIELD, .a = a, .b = k, .c = f}; }
static inline MirImm mir_imm_altmask(uint32_t a, uint32_t k, uint32_t m) { return (MirImm){.tag = MI_ALTMASK, .a = a, .b = k, .c = m}; }
static inline MirImm mir_imm_typemask(uint32_t d, uint32_t m) { return (MirImm){.tag = MI_TYPEMASK, .a = d, .b = m}; }
static inline MirImm mir_imm_str(uint32_t id) { return (MirImm){.tag = MI_STR, .a = id}; }
static inline MirImm mir_imm_func(uint32_t f) { return (MirImm){.tag = MI_FUNC, .a = f}; }
static inline MirImm mir_imm_kind(uint32_t k) { return (MirImm){.tag = MI_KIND, .a = k}; }
static inline MirImm mir_imm_cast(MirCast k, int64_t w) { return (MirImm){.tag = MI_KIND, .a = k, .i = w}; }
static inline MirImm mir_imm_idx(uint32_t i) { return (MirImm){.tag = MI_IDX, .a = i}; }

bool mir_json_tree_shape(const MirModule *module, MirTy ty);
uint32_t mir_json_tree_ctor(MirModule *module, MirTy ty);
void mir_print_module(const MirModule *module, MsStrBuild *out);
void mir_print_func(const MirModule *module, const MirFunc *func, MsStrBuild *out);
void mir_print_ty(const MirModule *module, MirTy type, MsStrBuild *out);

#endif
