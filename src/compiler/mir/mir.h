/* compiler/mir/mir.h: MIR, the mid-level IR every back-end pass reads and writes.
 *
 * A function is a control-flow graph of basic blocks in SSA form; joins use block parameters. Every value
 * has one monomorphic type. Ids are indices into flat arrays of the module or the function. Lowering builds a
 * MirModule in memory and the optimizer, emitter and linker take that same module: there is no text between
 * passes (the text form is a dump format only).
 *
 * Ownership: a MirModule owns everything it points at. Fixed-size arrays (operands, parameters, fields)
 * live in the module arena; growable arrays are base lists that mir_module_free releases. Names are
 * interned in module tables, so equal names are equal ids. */
#ifndef MS_COMPILER_MIR_MIR_H
#define MS_COMPILER_MIR_MIR_H

#include <stdatomic.h>

#include "base/arena.h"
#include "base/intern.h"
#include "base/list.h"
#include "base/safe.h"

#define MIR_NONE UINT32_MAX /* no value, no function, unknown file */

/* The counter rule: no loop runs 2^62 steps (at one step a nanosecond that is over 140 years), so a counter that
   starts at or below a small value never reaches this limit. The range pass bounds every counter by it, and range
   lowering relies on it to clamp an unsigned bound; both read this one definition so they cannot disagree. */
#define MIR_COUNTER_LIMIT (INT64_MAX / 2)

typedef struct MsStrBuild MsStrBuild;

typedef uint32_t MirTy; /* an id in the module's type table; the high bits hold an implementation scope */
typedef uint32_t MirValue;
typedef uint32_t MirBlock;

/* ---- types ---- */

enum {
  MIR_VOID = 0, MIR_BOOL, MIR_INT, MIR_FLOAT, MIR_STR, MIR_BYTES, MIR_PTR, MIR_INT8, MIR_INT16,
  MIR_INT32, MIR_FLOAT32, MIR_UINT8, MIR_UINT16, MIR_UINT32, MIR_UINT64,
  MIR_BUILTIN_TYPES
};

#define MIR_SCOPE_SHIFT 20

static inline MirTy mir_ty_unscoped(MirTy type) {
  return type & ((UINT32_C(1) << MIR_SCOPE_SHIFT) - 1);
}

static inline uint32_t mir_ty_scope(MirTy type) {
  return type >> MIR_SCOPE_SHIFT;
}

typedef enum MirTyKind {
  MK_VOID, MK_BOOL, MK_INT, MK_FLOAT, MK_INT8, MK_INT16, MK_INT32, MK_FLOAT32, MK_UINT8, MK_UINT16,
  MK_UINT32, MK_UINT64, MK_STR, MK_BYTES, MK_PTR,
  MK_TYPE,  /* id: a record declaration */
  MK_ALT,   /* id: an alternative declaration */
  MK_LIST,  /* elem */
  MK_OBJ,   /* name, args: a runtime object such as Map[K, V] */
  MK_FN,    /* args are the parameters, elem the result, `owned` bit i set: parameter i moves in */
  MK_IFACE, /* id: an interface declaration */
  MK_ARRAY, /* elem, id: the length. One pointer word to inline storage the front end allocates (a frame Slot) */
  MK_REF,   /* elem: a stored borrow `&T`. One pointer word, the address of an `elem` some other place owns */
  MK_VEC    /* elem (a number or bool type), id: the lane count. One SIMD register of plain data (`Simd[T, N]`) */
} MirTyKind;

/* What a runtime object is, derived from its name when its type is made: a handle is one shared word; a
 * collection (Map, Set) keeps its contents in its own layout; a value object (BigInt) is raw bytes that copy
 * like plain data. */
typedef enum MirObjClass { MIR_OBJ_HANDLE = 0, MIR_OBJ_COLLECTION, MIR_OBJ_VALUE } MirObjClass;

typedef struct MirTyData {
  uint8_t kind;             /* a MirTyKind */
  uint8_t obj_class;        /* MK_OBJ: a MirObjClass */
  bool ret_borrowed;        /* MK_FN: the function returns a `&` view rather than an owned value */
  bool is_opt;              /* MK_ALT: the alternative is `elem?` (MSTD_OPTION), and elem is its payload type */
  _Atomic uint8_t drop_cache; /* 0 = unknown, 1 = no drop, 2 = needs drop */
  uint32_t id;              /* MK_TYPE, MK_ALT, MK_IFACE */
  MirTy elem;               /* MK_LIST, MK_ARRAY, MK_REF, an optional MK_ALT; the result of MK_FN */
  MsName name;              /* MK_OBJ: the runtime's name */
  const MirTy *args;        /* MK_OBJ, MK_FN: in the module arena */
  uint32_t nargs;
  uint64_t owned;
} MirTyData;

MS_LIST_DEFINE(MirTyDataList, mir_tydata_list, MirTyData *)
MS_LIST_DEFINE(MirTyList, mir_tylist, MirTy)
MS_LIST_DEFINE(MirIdList, mir_idlist, uint32_t)
MS_LIST_DEFINE(MirInt64List, mir_int64list, int64_t)

/* The interned types: each distinct MirTyData is one id, found through a name table keyed by its packed
 * bytes. Id 0 is the empty key, which is the void type. */
typedef struct MirTyTable {
  MsNames keys;        /* owned: packed MirTyData, id order */
  MirTyDataList kinds; /* owned: by id; each entry lives in the module arena, so a pointer from mir_ty_data stays
                          valid while later types are interned */
} MirTyTable;

/* ---- operations ---- */

enum {
  MIR_E_READS = 1, MIR_E_WRITES = 2, MIR_E_FAULTS = 4, MIR_E_OWNERSHIP = 8, MIR_E_ALLOC = 16, MIR_E_IO = 32,
  /* with MIR_E_FAULTS: the only fault is a refused allocation, which leaves every place the operands came from
   * holding its value, so a cleanup entry for such a place need not be retired around the instruction */
  MIR_E_OOM = 64
};

typedef enum MirOp {
#define MIR_OP(id, name, res, fx) MOP_##id,
#include "compiler/mir/mir_ops.def"
#undef MIR_OP
  MOP_COUNT,
  /* Names for the members of the `ibin` and `ibin.chk` families. They are never stored in an instruction: `mir_inst` and
   * `mir_set_op` split each into its op and kind, and `mir_key` joins them back for a `switch` or comparison. */
  MOP_IAdd = MOP_COUNT, MOP_ISub, MOP_IMul, MOP_And, MOP_Or, MOP_Xor, MOP_UMulHi, MOP_SDiv, MOP_SRem,
  MOP_IAddChk, MOP_ISubChk, MOP_IMulChk, MOP_UAddChk, MOP_USubChk, MOP_UMulChk, MOP_SDivChk, MOP_SRemChk, MOP_UDivChk, MOP_URemChk
} MirOp;

typedef struct MirOpInfo {
  const char *name;
  uint8_t has_result;
  uint8_t effects;    /* MIR_E_* */
} MirOpInfo;

extern const MirOpInfo mir_op_info[MOP_COUNT];

/* Whether `op` is a check whose fault leaves through a site of its own: the lowering follows it with a
 * `fault.site` instruction. */
static inline bool mir_op_has_fault_site(MirOp op) {
  switch (op) {
  case MOP_IBinChk:
  case MOP_NarrowChk: case MOP_BoundsChk:
    return true;
  default:
    return false;
  }
}

static inline bool mir_op_is_call(MirOp op) {
  return op == MOP_Call;
}

typedef enum MirCc { MCC_EQ, MCC_NE, MCC_LT, MCC_LE, MCC_GT, MCC_GE, MCC_ULT, MCC_ULE, MCC_UGT, MCC_UGE } MirCc;

/* Whether `a cc b` holds for two integers. */
static inline bool mir_cc_holds(MirCc cc, int64_t a, int64_t b) {
  switch (cc) {
  case MCC_EQ: return a == b;
  case MCC_NE: return a != b;
  case MCC_LT: return a < b;
  case MCC_LE: return a <= b;
  case MCC_GT: return a > b;
  case MCC_GE: return a >= b;
  case MCC_ULT: return (uint64_t)a < (uint64_t)b;
  case MCC_ULE: return (uint64_t)a <= (uint64_t)b;
  case MCC_UGT: return (uint64_t)a > (uint64_t)b;
  case MCC_UGE: return (uint64_t)a >= (uint64_t)b;
  }
  return false;
}

/* The condition that holds exactly when `cc` does not (for integers). */
static inline MirCc mir_cc_negated(MirCc cc) {
  switch (cc) {
  case MCC_EQ: return MCC_NE;
  case MCC_NE: return MCC_EQ;
  case MCC_LT: return MCC_GE;
  case MCC_LE: return MCC_GT;
  case MCC_GT: return MCC_LE;
  case MCC_GE: return MCC_LT;
  case MCC_ULT: return MCC_UGE;
  case MCC_ULE: return MCC_UGT;
  case MCC_UGT: return MCC_ULE;
  case MCC_UGE: return MCC_ULT;
  }
  return cc;
}

/* The condition that gives the same answer with the operands exchanged. */
static inline MirCc mir_cc_swapped(MirCc cc) {
  switch (cc) {
  case MCC_LT: return MCC_GT;
  case MCC_LE: return MCC_GE;
  case MCC_GT: return MCC_LT;
  case MCC_GE: return MCC_LE;
  case MCC_ULT: return MCC_UGT;
  case MCC_ULE: return MCC_UGE;
  case MCC_UGT: return MCC_ULT;
  case MCC_UGE: return MCC_ULE;
  default: return cc;
  }
}

/* Maps signed ordering predicates to unsigned ordering on MOP_ICmp. */
static inline MirCc mir_cc_unsigned(MirCc cc) {
  switch (cc) {
  case MCC_LT: return MCC_ULT;
  case MCC_LE: return MCC_ULE;
  case MCC_GT: return MCC_UGT;
  case MCC_GE: return MCC_UGE;
  default: return cc;
  }
}

/* The member of a family of ops that differ only in the arithmetic they apply: the op names the family, the
 * immediate (MI_KIND, in `a`) names the member. The list gives each member's MIR text name. */
#define MIR_FBIN_LIST(X) X(ADD, "add") X(SUB, "sub") X(MUL, "mul") X(DIV, "div")
#define MIR_FUN_LIST(X) X(NEG, "neg") X(SQRT, "sqrt") X(ABS, "abs") X(FLOOR, "floor") X(CEIL, "ceil") X(TRUNC, "trunc")
#define MIR_SHIFT_LIST(X) X(SHL, "shl") X(SSHR, "sshr") X(USHR, "ushr") X(ROTL, "rotl") X(ROTR, "rotr")
#define MIR_CAST_LIST(X) \
  X(I2F, "i2f") X(U2F, "u2f") X(F2I_OPT, "f2i.opt") X(NARROW_OPT, "inarrow.opt") X(B2I, "b2i") X(FBITS, "f.bits") X(BITSF, "bits.f")
#define MIR_WORD_LIST(X) X(LEN, "len") X(CAP, "cap") X(DATA, "data") X(TABLE, "table")
#define MIR_IBIN_LIST(X) \
  X(ADD, "add") X(SUB, "sub") X(MUL, "mul") X(AND, "and") X(OR, "or") X(XOR, "xor") X(UMULHI, "umulhi") X(SDIV, "sdiv") X(SREM, "srem")
#define MIR_ICHK_LIST(X) \
  X(IADD, "iadd") X(ISUB, "isub") X(IMUL, "imul") X(UADD, "uadd") X(USUB, "usub") X(UMUL, "umul") X(SDIV, "sdiv") X(SREM, "srem") \
  X(UDIV, "udiv") X(UREM, "urem")
#define MIR_BITCOUNT_LIST(X) X(CLZ, "clz") X(CTZ, "ctz") X(POPCNT, "popcnt")
/* Lane-wise arithmetic on two vectors of one type. Wrapping, never faulting; min and max name their signedness. A shift takes
 * counts in 0 to the lane width - 1 in every lane of its second operand, which lowering has already checked. */
#define MIR_VBIN_LIST(X) \
  X(ADD, "add") X(SUB, "sub") X(MUL, "mul") X(DIV, "div") X(AND, "and") X(OR, "or") X(XOR, "xor") X(SMIN, "smin") X(SMAX, "smax") \
  X(UMIN, "umin") X(UMAX, "umax") X(FMIN, "fmin") X(FMAX, "fmax") X(SHL, "shl") X(LSHR, "lshr") X(ASHR, "ashr")
/* A bool vector folded to one bool (some lane, or every lane, holds) or to one Int (bit `i` is lane `i`). */
/* How a shuffle picks its lanes from the two vectors `a`, `b` read as one run of 2N lanes: rotate `a` left by `imm.i` lanes, the
 * even and odd lanes of the run, the lanes of both halves interleaved (low halves, high halves), or `a` reversed. */
#define MIR_VSHUF_LIST(X) X(ROT, "rot") X(ZIP_LO, "zip_lo") X(ZIP_HI, "zip_hi") X(EVEN, "even") X(ODD, "odd") X(REVERSE, "reverse")
#define MIR_VRED_LIST(X) X(ANY, "any") X(ALL, "all") X(MASK, "mask")
typedef enum MirFBin {
#define X(id, name) MFB_##id,
  MIR_FBIN_LIST(X)
#undef X
  MFB_COUNT
} MirFBin;
typedef enum MirFUn {
#define X(id, name) MFU_##id,
  MIR_FUN_LIST(X)
#undef X
  MFU_COUNT
} MirFUn;
typedef enum MirShift {
#define X(id, name) MSH_##id,
  MIR_SHIFT_LIST(X)
#undef X
  MSH_COUNT
} MirShift;
typedef enum MirCast {
#define X(id, name) MCA_##id,
  MIR_CAST_LIST(X)
#undef X
  MCA_COUNT
} MirCast;
typedef enum MirWord {
#define X(id, name) MWD_##id,
  MIR_WORD_LIST(X)
#undef X
  MWD_COUNT
} MirWord;
typedef enum MirIBin {
#define X(id, name) MIB_##id,
  MIR_IBIN_LIST(X)
#undef X
  MIB_COUNT
} MirIBin;
typedef enum MirIChk {
#define X(id, name) MIC_##id,
  MIR_ICHK_LIST(X)
#undef X
  MIC_COUNT
} MirIChk;
typedef enum MirBitCount {
#define X(id, name) MBC_##id,
  MIR_BITCOUNT_LIST(X)
#undef X
  MBC_COUNT
} MirBitCount;

typedef enum MirVBin {
#define X(id, name) MVB_##id,
  MIR_VBIN_LIST(X)
#undef X
  MVB_COUNT
} MirVBin;
typedef enum MirVShuf {
#define X(id, name) MVS_##id,
  MIR_VSHUF_LIST(X)
#undef X
  MVS_COUNT
} MirVShuf;
/* The lane of the run `a` then `b` that lane `i` of an `lanes`-lane shuffle of `kind` (rotation by `amount`) reads. */
uint32_t mir_vec_shuffle_source(MirVShuf kind, int64_t amount, uint32_t lanes, uint32_t i);
typedef enum MirVRed {
#define X(id, name) MVR_##id,
  MIR_VRED_LIST(X)
#undef X
  MVR_COUNT
} MirVRed;

/* Whether `kind` names a member of the family `op` (FBin, FUn, Shift, Cast, BitCount, Leaf, IBin, IBinChk, VecBin, VecShuffle, VecReduce) heads. */
bool mir_kind_valid(MirOp op, uint32_t kind);
/* The text name of member `kind` of `op`'s family. */
const char *mir_kind_name(MirOp op, uint32_t kind);
/* The value of a float family member on constants (Float64 arithmetic; the caller rounds to Float32). */
double mir_fbin_eval(MirFBin kind, double a, double b);
double mir_fun_eval(MirFUn kind, double a);

/* The member of a `scope.mark` (its integer immediate): hand-close, refill and lend a slot owner, or tell the
 * elaborator an owner was disowned or unpinned. Every one dies in `mir_elab`. */
/* The low bits of an interface's table word hold its ownership tag: read with `iface.table` and the mask. */
enum { MIR_IFACE_TAG_OWNED = 0, MIR_IFACE_TAG_BOX = 1, MIR_IFACE_TAG_VIEW = 2, MIR_IFACE_TAG_MASK = 3 };

typedef enum MirScopeMark { MSM_CLOSE = 1, MSM_REFILL, MSM_LEND, MSM_DISOWN, MSM_UNPIN } MirScopeMark;

typedef enum MirImmTag {
  MI_NONE, MI_INT, MI_FLOAT, MI_BOOL, MI_STR, MI_FUNC, MI_EXT, MI_TY, MI_TYPE, MI_FIELD, MI_CASE, MI_ALTFIELD,
  MI_ALTMASK, MI_TYPEMASK, MI_VTABLE, MI_METHOD, MI_CC, MI_IDX, MI_SCOPE, MI_KIND
} MirImmTag;

/* An immediate: `i` holds an integer or the bits of a float; `a`, `b`, `c` hold ids as the tag says
 * (FIELD: type, field; a `PtrField` with `c` set is field `c - 1` of the record that field holds; CASE: alt, case; ALTFIELD: alt, case, field; ALTMASK: alt, case, mask; TYPEMASK: type,
 * inline 32-bit mask when `c == 0` else start word `b` and word count `c` in `module->field_masks`; METHOD: iface, method; SCOPE: two numbers; the single-id tags use `a`; BOOL and CC use `a`). */
typedef struct MirImm {
  uint8_t tag;
  uint32_t a, b, c;
  int64_t i;
} MirImm;

typedef enum MirFault {
  MF_POSTED /* a fault already posted that nothing can leave by: the program ends with its report */
} MirFault;

typedef struct MirLoc {
  uint32_t file; /* MIR_NONE when unknown */
  uint32_t line, col, scope;
} MirLoc;

#define MIR_LOC_NONE ((MirLoc){MIR_NONE, 0, 0, 0})

static inline bool mir_loc_none(MirLoc loc) {
  return loc.file == MIR_NONE;
}

typedef enum MirMode { MM_BORROW, MM_MOVE, MM_VAR } MirMode;

typedef struct MirParam {
  MirTy ty;
  uint8_t mode; /* a MirMode */
} MirParam;

typedef struct MirBlockParam {
  MirValue value;
  uint8_t mode; /* a MirMode */
} MirBlockParam;

MS_LIST_DEFINE(MirBlockParamList, mir_block_param_list, MirBlockParam)

typedef struct MirInst {
  MirValue *args; /* in the module arena; passes edit it in place or replace it */
  MirImm imm;
  MirValue res;   /* MIR_NONE when the op defines nothing */
  uint32_t nargs;
  MirLoc loc;
  uint8_t op;     /* a MirOp */
} MirInst;

MS_LIST_DEFINE(MirInstList, mir_inst_list, MirInst)

/* A `call` names its callee by its immediate: a function (MI_FUNC), a runtime function (MI_EXT), an interface
 * method (MI_METHOD), or nothing, in which case the first operand is the function value. */
/* The op of `inst` with its family member folded in: the family names above (MOP_IAdd, MOP_UDivChk, ...) for the
 * integer arithmetic families, the op otherwise. Switch on it and compare it to see which operation an instruction is. */
static inline MirOp mir_key(const MirInst *inst) {
  return inst->op == MOP_IBin ? (MirOp)(MOP_IAdd + inst->imm.a) : inst->op == MOP_IBinChk ? (MirOp)(MOP_IAddChk + inst->imm.a) : (MirOp)inst->op;
}
/* The effects of the operation `key` names (`mir_key`'s result, or a family name). */
static inline uint32_t mir_key_effects(MirOp key) {
  return key >= MOP_IAddChk ? MIR_E_FAULTS : key >= MOP_IAdd ? 0u : (uint32_t)mir_op_info[key].effects;
}
/* Set `inst` to `op`: a family name becomes its op and kind (the immediate is replaced), any other op keeps `imm`. */
static inline void mir_set_op(MirInst *inst, MirOp op, MirImm imm) {
  if (op >= MOP_IAddChk) { inst->op = MOP_IBinChk; imm = (MirImm){.tag = MI_KIND, .a = (uint32_t)(op - MOP_IAddChk)}; }
  else if (op >= MOP_IAdd) { inst->op = MOP_IBin; imm = (MirImm){.tag = MI_KIND, .a = (uint32_t)(op - MOP_IAdd)}; }
  else inst->op = (uint8_t)op;
  inst->imm = imm;
}
static inline bool mir_call_fn(const MirInst *inst) { return inst->op == MOP_Call && inst->imm.tag == MI_FUNC; }
static inline bool mir_call_ext(const MirInst *inst) { return inst->op == MOP_Call && inst->imm.tag == MI_EXT; }
static inline bool mir_call_method(const MirInst *inst) { return inst->op == MOP_Call && inst->imm.tag == MI_METHOD; }
static inline bool mir_call_ind(const MirInst *inst) { return inst->op == MOP_Call && inst->imm.tag == MI_NONE; }

static inline bool mir_const_int(const MirInst *inst) { return inst->op == MOP_Const && inst->imm.tag == MI_INT; }
static inline bool mir_const_float(const MirInst *inst) { return inst->op == MOP_Const && inst->imm.tag == MI_FLOAT; }
static inline bool mir_const_bool(const MirInst *inst) { return inst->op == MOP_Const && inst->imm.tag == MI_BOOL; }
static inline bool mir_release_alt(const MirInst *inst) { return inst->op == MOP_Release && inst->imm.tag == MI_ALTMASK; }
static inline bool mir_word_is(const MirInst *inst, MirWord kind) {
  return inst->op == MOP_Leaf && inst->imm.tag == MI_KIND && inst->imm.a == kind;
}
static inline bool mir_lit_str(const MirInst *inst) { return inst->op == MOP_Lit && inst->imm.tag == MI_STR; }
static inline bool mir_lit_bytes(const MirInst *inst) { return inst->op == MOP_Lit && inst->imm.tag == MI_INT; }
typedef enum MirScopeOp { MSO_BEGIN, MSO_OWN, MSO_END } MirScopeOp;
static inline bool mir_is_scope_op(const MirInst *inst, MirScopeOp kind) {
  return inst->op == MOP_Scope && inst->imm.i == kind;
}
static inline bool mir_is_scope_mark(const MirInst *inst, MirScopeMark kind) {
  return inst->op == MOP_ScopeMark && inst->imm.i == (int64_t)kind;
}
/* A mark that says its operand's owner no longer owns it (disown or unpin). */
static inline bool mir_is_scope_release(const MirInst *inst) {
  return mir_is_scope_mark(inst, MSM_DISOWN) || mir_is_scope_mark(inst, MSM_UNPIN);
}

typedef struct MirTarget {
  MirBlock block;
  MirValue *args; /* in the module arena */
  uint32_t nargs;
} MirTarget;

typedef struct MirCase {
  int64_t value;
  MirTarget target;
} MirCase;

typedef enum MirTermKind { MT_BR, MT_CONDBR, MT_SWITCH, MT_RET, MT_FAULT, MT_UNREACHABLE } MirTermKind;

typedef struct MirTerm {
  uint8_t kind;        /* a MirTermKind */
  MirValue value;      /* CONDBR condition, SWITCH scrutinee, RET value (MIR_NONE for none) */
  MirTarget a, b;      /* BR: a. CONDBR: a then, b else. SWITCH: b is the default */
  MirCase *cases;      /* SWITCH: in the module arena */
  uint32_t ncases;
  uint8_t fault;       /* a MirFault */
} MirTerm;

typedef struct MirBlockData {
  MirBlockParamList params;
  MirInstList insts;
  MirTerm term;
  MirLoc term_loc;
  bool cold; /* laid out of line, branches to it unlikely; not in the text form */
} MirBlockData;

MS_LIST_DEFINE(MirBlockList, mir_block_list, MirBlockData)

typedef enum MirLinkage { ML_INTERNAL, ML_EXPORT, ML_IMPORT } MirLinkage;
typedef enum MirInline { MINL_AUTO, MINL_ALWAYS, MINL_NEVER } MirInline;
typedef enum MirFuncKind { MFK_NORMAL, MFK_CLOSURE, MFK_METHOD } MirFuncKind;
typedef enum MirSort { MSORT_NONE, MSORT_GENERIC, MSORT_SPECIALIZED } MirSort;

typedef struct MirCaptureCloser {
  uint32_t capture, func;
} MirCaptureCloser;

/* A callee body inlined into a function: fault traces and profiles show it as its own frame, called from
 * `call_line` of the enclosing scope. `MirLoc.scope` is one plus an index into `MirFunc.scopes` (0 is the
 * function itself). */
typedef struct MirScope {
  MsName name;
  uint32_t file;   /* MIR_NONE when unknown */
  uint32_t parent; /* enclosing scope number */
  uint32_t call_line;
} MirScope;

MS_LIST_DEFINE(MirScopeList, mir_scope_list, MirScope)

/* A value a debugger shows under its source name; `scope` is the `MirLoc.scope` of the body declaring it. */
typedef struct MirNamedValue {
  MirValue value;
  MsName name;
  bool param; /* a parameter of the body that holds it, not a local */
  uint32_t scope;
} MirNamedValue;

MS_LIST_DEFINE(MirNamedValueList, mir_named_value_list, MirNamedValue)

/* A block parameter the range pass bounded: LLVM is told the interval, since the pass may have removed the test that
 * showed it. */
typedef struct MirFact {
  MirValue value;
  int64_t lo, hi;
} MirFact;

typedef struct MirFunc {
  MsName name;
  MsName display; /* what a fault trace calls the function, when that is not `name`: MS_NAME_EMPTY otherwise */
  MirParam *params; /* in the module arena */
  uint32_t nparams;
  MirTy ret;
  bool ret_borrowed, ret_view;
  /* Set by passes: a function made only to run while a cancellation unwinds; one whose lists are raw slot
   * copies (they own no elements). */
  bool raw_scratch;
  bool closer; /* a consuming `close` method: its callers run it shielded, so it runs to its end and has no exit sites */
  /* On a `slot_close` thunk, the function running the same close for its result; on a function with fallible
   * closing owners, the (plain, pending) functions that turn a close error into its result. */
  bool has_slot_result;
  uint32_t slot_result;
  bool has_close_exit;
  uint32_t close_exit[2];
  /* Set by lowering: a closure function whose environment owns resources lists the capture index and the
   * function that closes it; a cleanup thunk that closes a value in place names the type of that value. */
  MirCaptureCloser *capture_closers; /* in the module arena */
  uint32_t ncapture_closers;
  bool has_slot_close;
  MirTy slot_close;
  bool scoped, keeps_scoped; /* a closure into its maker's frame; a function that keeps such closures */
  bool runs_once;            /* set by lowering: the body of a test block, which runs once, so a copy of a callee into it buys no speed */
  bool glue;                 /* compiler-generated drop/clone glue: never appears in user fault traces */
  /* Set by the range pass: a bit set (`nexact` words) of the results of unchecked integer arithmetic it
   * proved cannot wrap. Values are never reused, so a bit stays true as the function is rewritten; the pass
   * replaces the array instead of editing it, so a copy of the function may share it. */
  uint64_t *exact; /* in the module arena */
  uint32_t nexact;
  /* Set by the entry-ranges step: `lo, hi` for every parameter, then every capture, that holds on every call and
   * closure construction (`nentry` slots, 2 words each); null when nothing is known. Read only by the range pass. */
  int64_t *entry; /* in the module arena */
  uint32_t nentry;
  MirFact *facts; /* set by the range pass, ascending by value; in the module arena */
  uint32_t nfacts;
  uint8_t linkage, kind, inline_hint, sort; /* MirLinkage, MirFuncKind, MirInline, MirSort */
  MirTy *captures; /* MFK_CLOSURE: in the module arena */
  uint32_t ncaptures;
  MirLoc loc;
  MirScopeList scopes;
  MirNamedValueList names;
  MirTyList values;     /* the type of every value */
  MirBlockList blocks;  /* block 0 is the entry */
} MirFunc;

MS_LIST_DEFINE(MirFuncList, mir_func_list, MirFunc)

/* ---- module declarations ---- */

typedef struct MirField {
  MsName name;
  MirTy ty;
  uint32_t default_fn1; /* 1 + the function that builds the field's default in place, `fn(out, record)`; 0 for none */
  bool borrowed;        /* written `&T`: it points at a value another owner frees, so releasing the record leaves it */
} MirField;

typedef struct MirTypeDef {
  MsName name;
  MirField *fields; /* in the module arena */
  uint32_t nfields;
  bool indirect; /* one pointer to a heap block */
  bool opaque;   /* declared `opaque`: its text is the type name only */
  bool native;   /* an extern type the runtime reads and writes by address (`@repr=inline<N>`): words, no fields to name */
  bool decimal;  /* the standard `Decimal`: its shape is a number written and read as digits */
  bool c_struct; /* an `extern type` with fields: C lays it out and it crosses a C call by value (mir_c_abi.h) */
  bool c_packed; /* `extern packed type`: fields are laid out at alignment 1 with no padding */
  bool c_union;  /* `extern union`: backed by word-aligned storage; all C fields sit at offset 0 */
  uint32_t text_fn1; /* 1 + the function `fn(slot, out)` that writes the type's own `to_string` text, for its shape; 0 for none */
  uint32_t json_fn1; /* 1 + the function `fn(slot, writer) -> u8` that writes its own `to_json` document; 0 for none */
  uint32_t drop_fn1; /* 1 + the type's own `fn move drop()`, which takes a value at the end of its life; 0 for none */
  uint32_t clone_fn1; /* 1 + the type's own `clone()`, which replaces the field-by-field clone; 0 for none */
} MirTypeDef;

MS_LIST_DEFINE(MirTypeDefList, mir_type_def_list, MirTypeDef)

/* MSTD_OPTION is `T?`: case 0 `none` holds nothing, case 1 `some` holds one `T`. */
typedef enum MirStd { MSTD_NONE, MSTD_RESULT, MSTD_JSON_VALUE, MSTD_OPTION } MirStd;

typedef struct MirCaseDef {
  MsName name;
  MirField *fields; /* in the module arena */
  uint32_t nfields;
} MirCaseDef;

typedef struct MirAltDef {
  MsName name;
  uint8_t std; /* a MirStd */
  MirCaseDef *cases; /* in the module arena */
  uint32_t ncases;
  uint64_t borrowed;
  bool opaque; /* as for MirTypeDef */
  uint32_t text_fn1; /* as for MirTypeDef */
  uint32_t json_fn1;
  uint32_t tree_fn1; /* 1 + the constructor thunk of the untyped tree (`JsonValue`) for its shape; 0 for none */
} MirAltDef;

MS_LIST_DEFINE(MirAltDefList, mir_alt_def_list, MirAltDef)

/* The own text and JSON form of a native object type (an IP address): its shape names these functions like a record's. */
typedef struct MirObjHook {
  MirTy ty;
  uint32_t text_fn1;
  uint32_t json_fn1;
} MirObjHook;

MS_LIST_DEFINE(MirObjHookList, mir_obj_hook_list, MirObjHook)

typedef struct MirMethodSig {
  MsName name;
  MirTy *params; /* in the module arena */
  uint32_t nparams;
  uint64_t owned;
  bool consumes; /* a `move fn` operation: it takes the interface value itself */
  bool ret_borrowed; /* the operation is written with a `&` result: the call answers a view of the payload */
  MirTy ret;
} MirMethodSig;

typedef struct MirIfaceDef {
  MsName name;
  uint8_t std; /* a MirStd */
  MirMethodSig *methods; /* in the module arena */
  uint32_t nmethods;
} MirIfaceDef;

MS_LIST_DEFINE(MirIfaceDefList, mir_iface_def_list, MirIfaceDef)

typedef enum MirRole {
  MR_NONE, MR_BORROWS_ARGUMENT, MR_STRING_CONCAT,
  MR_STRING_JOIN, MR_STRING_JOIN_GROW, MR_STRING_APPEND, MR_INT_TO_STRING, MR_LIST_SORTED, MR_RAW_SLOTS, MR_RAW_FREE,
  MR_LIST_SORT_INTS, MR_LIST_SORTED_BY_DIFFERENCE, MR_STRING_EQ,
  MR_BYTES_APPEND, MR_BYTES_CONCAT, MR_BYTES_CONCAT_GROW, MR_VIEW_RESULT, MR_TAKES_DYING, MR_SHIELD_ENTER,
  MR_SHIELD_EXIT, MR_UNWINDING, MR_MAP_PROBE_INT, MR_MAP_PROBE_STR, MR_SET_PROBE_INT, MR_STRING_SLICE,
  MR_BYTES_READ_WORD, MR_BYTES_INDEX_OF_BYTE, MR_STRING_PARSE_INT, MR_STRING_CONTAINS,
  MR_STRING_STARTS_WITH, MR_STRING_ENDS_WITH, MR_STRING_COMPARE,
  MR_STRING_SCALAR_AT, MR_SET_PROBE_STR, MR_STRING_SCALAR_TEXT, MR_STRING_TO_BYTES,
  MR_LIST_SORT_IN_PLACE, MR_BYTES_RESERVE,
  MR_POSTS_FAULT /* posts a fault: the block then leaves by its exit, and each post keeps its own location */
} MirRole;

typedef struct MirExtern {
  MsName name;
  MirParam *params; /* in the module arena */
  uint32_t nparams;
  MirTy ret;
  bool noreturn, pure, fresh, leaf, reads;
  bool views; /* `@borrows`: a result of its first argument's type is a view of it and owns nothing */
  bool variadic; /* a C variadic function: the first `nfixed` params are declared, the rest are this call's arguments */
  uint32_t nfixed;
  bool indirect; /* a call through a `CFn`: parameter 0 is the address called, the rest are the C function's */
  bool c_abi; /* a C function the program declares: a record of C values passes by value as a C struct (mir_c_abi.h) */
  uint8_t role; /* a MirRole */
} MirExtern;

MS_LIST_DEFINE(MirExternList, mir_extern_list, MirExtern)

/* A constant collection (a list or map literal of literals, nested to any depth), read as static data. Its
 * recipe is `words` int64 words from `start` in the module's `list_const_values`, a prefix tree read against the
 * type of the value: a scalar is its bits (a Float its double bits), a String its string id, a list its element
 * count then its elements, a map its entry count then key and value of each entry. `count` is the number of
 * elements or entries of the top node. */
typedef struct MirListConst {
  uint32_t start, words, count;
  MirTy ty; /* the type the recipe is read against */
} MirListConst;

MS_LIST_DEFINE(MirListConstList, mir_list_const_list, MirListConst)

/* The equality and hash functions (`fn(ptr, ptr) -> bool`, `fn(ptr) -> int`) the descriptor of an aggregate
 * type points to. */
typedef struct MirDescGlue {
  MirTy ty;
  uint32_t eq, hash; /* function ids */
} MirDescGlue;

MS_LIST_DEFINE(MirDescGlueList, mir_desc_glue_list, MirDescGlue)

typedef struct MirVtable {
  MsName name;
  uint32_t iface;
  uint32_t *methods; /* function ids, in the module arena */
  uint32_t nmethods;
  MirTy data_ty;
  uint32_t close_drop; /* function id + 1 of the payload drop that closes a resource, or 0 for the type's plain drop */
  uint64_t type_id;    /* module-qualified (iface, receiver) hash for cross-object MOP_IfaceIs; 0 falls back to pointer eq */
} MirVtable;

MS_LIST_DEFINE(MirVtableList, mir_vtable_list, MirVtable)

typedef struct MirModule {
  MsArena arena;
  MsNames names;   /* every declaration name */
  MsNames strings; /* string literals; a string id is its name in this table */
  MsName name;
  MsSpanList files; /* source file names, by file id (arena text) */
  MirTyTable types;
  MirTypeDefList type_defs;
  MirAltDefList alts;
  MirObjHookList obj_hooks;
  MirIfaceDefList ifaces;
  MirVtableList vtables;
  MirDescGlueList desc_glue;
  MsSpanList blobs;                /* constant byte strings, by blob id (arena text) */
  MirListConstList list_consts;    /* constant lists, by id */
  MirInt64List list_const_values;  /* the recipe words of every constant collection */
  MirIdList field_masks;           /* multi-word field masks for MI_TYPEMASK when a skipped field index >= 32 */
  MirExternList externs;
  MirFuncList funcs;
  uint32_t entry; /* function id or MIR_NONE */
  bool drops_cached; /* true once type_defs and alts are populated, so mir_needs_drop may memoize declaration types */
  bool scalar_vectors; /* the back end has no vector registers (Cranelift): a vector is one scalar leaf per lane */
  bool inline_leaves; /* the back end inlines nothing (Cranelift), so the optimiser copies small leaf bodies itself */
  bool single_thread; /* true when mir_optimize runs inside an outer parallel worker (no nested thread pool) */
  /* Declaration index by name id, MIR_NONE where the name declares nothing; the first declaration wins. */
  MirIdList by_func, by_type, by_extern;
  /* The optional alternative of each element type: `opt_keys` interns the element, `opt_alts` is by that name. */
  MsNames opt_keys;
  MirIdList opt_alts;
} MirModule;

void mir_module_init(MirModule *module);
void mir_module_free(MirModule *module);

/* Whether field `field` is set in a `MI_TYPEMASK` immediate. */
bool mir_type_mask_has(const MirModule *module, const MirImm *imm, uint32_t field);
/* Builds a `MI_TYPEMASK` immediate for `type` from `nwords` 32-bit mask words (inline when all bits are < 32). */
MirImm mir_type_mask_make(MirModule *module, uint32_t type, const uint32_t *words, uint32_t nwords);
/* Builds a `MI_TYPEMASK` immediate for `type` with `low_mask` (fields 0..31) plus one extra `field` of any index. */
MirImm mir_type_mask_one(MirModule *module, uint32_t type, uint32_t low_mask, uint32_t field);

/* ---- type table ---- */

/* The id of the type equal to `data`, adding it when new; `args` is copied. */
MirTy mir_ty_intern(MirModule *module, const MirTyData *data);

/* The id of the type equal to `data` when the table holds one (nothing is added). */
MS_NODISCARD MS_NONNULL bool mir_ty_find(const MirModule *module, const MirTyData *data, MirTy *out);

MirTy mir_ty_list(MirModule *module, MirTy elem);
MirTy mir_ty_ref(MirModule *module, MirTy elem);
/* Whether a value of `ty` keeps a stored borrow anywhere inside it. */
bool mir_ty_holds_ref(const MirModule *module, MirTy ty);
/* The type `elem?`: an alternative with std MSTD_OPTION, made on first use. */
MirTy mir_ty_opt(MirModule *module, MirTy elem);
/* The type `elem?` when the module has one (nothing is added). */
MS_NODISCARD MS_NONNULL bool mir_ty_opt_find(const MirModule *module, MirTy elem, MirTy *out);
MirTy mir_ty_array(MirModule *module, MirTy elem, uint32_t len);
/* `Simd[elem, lanes]`: `elem` is a number or bool builtin type; `lanes` a power of two from 2 to 64. */
MirTy mir_ty_vec(MirModule *module, MirTy elem, uint32_t lanes);
/* How a lane of this builtin kind is held in a vector register and in memory: Bool, 1, 2, 4 and 8-byte integers, Float32, Float. */
static inline uint32_t mir_vec_lane_kind(MirTyKind lane) {
  switch (lane) {
  case MK_BOOL: return 0;
  case MK_INT8: case MK_UINT8: return 1;
  case MK_INT16: case MK_UINT16: return 2;
  case MK_INT32: case MK_UINT32: return 3;
  case MK_FLOAT32: return 5;
  case MK_FLOAT: return 6;
  default: return 4;
  }
}
MirTy mir_ty_type(MirModule *module, uint32_t id);
MirTy mir_ty_alt(MirModule *module, uint32_t id);
/* The interning key of alternative `id`'s type. */
MirTyData mir_ty_alt_key(const MirModule *module, uint32_t id);
MirTy mir_ty_iface(MirModule *module, uint32_t id);
MirTy mir_ty_obj(MirModule *module, MirObjClass obj_class, MsName name, const MirTy *args, uint32_t nargs);
MirTy mir_ty_fn(MirModule *module, const MirTy *params, uint32_t count, MirTy ret, uint64_t owned, bool ret_borrowed);

static inline const MirTyData *mir_ty_data(const MirModule *module, MirTy type) {
  return module->types.kinds.ptr[type];
}

/* Whether `type` is `T?` (an alternative with std MSTD_OPTION); its `elem` is the `T`. */
static inline bool mir_ty_is_opt(const MirModule *module, MirTy type) { return mir_ty_data(module, type)->is_opt; }
/* An alternative that is not `T?`. */
static inline bool mir_tydata_is_alt(const MirTyData *data) { return data->kind == MK_ALT && !data->is_opt; }
static inline MirTy mir_opt_elem(const MirModule *module, MirTy opt) { return mir_ty_data(module, opt)->elem; }

/* Whether dropping a value of `type` does anything. */
bool mir_needs_drop(const MirModule *module, MirTy type);

static inline bool mir_owns(uint64_t owned, uint32_t index) {
  return index < 32 && ((owned >> index) & 1) != 0;
}

/* A function type's `var` parameters are the bits above its owned ones: such an argument is passed as the address
 * of a slot. */
enum { MIR_FN_VAR_SHIFT = 32 };
static inline bool mir_param_is_var(uint64_t owned, uint32_t index) {
  return index < 32 && ((owned >> (MIR_FN_VAR_SHIFT + index)) & 1) != 0;
}

/* ---- declarations; each add returns the new id and indexes the name ---- */

MsName mir_name(MirModule *module, MsSpan text);
bool mir_name_is(const MirModule *module, MsName name, const char *text);
uint32_t mir_add_string(MirModule *module, MsSpan text);
uint32_t mir_add_file(MirModule *module, MsSpan path);
uint32_t mir_add_func(MirModule *module, const MirFunc *func);
uint32_t mir_add_type(MirModule *module, MsName name);
uint32_t mir_add_alt(MirModule *module, MsName name);
uint32_t mir_add_iface(MirModule *module, MsName name);
uint32_t mir_add_vtable(MirModule *module, const MirVtable *vtable);
uint32_t mir_add_extern(MirModule *module, const MirExtern *external);
void mir_add_desc_glue(MirModule *module, MirTy type, uint32_t eq, uint32_t hash);

/* Rebuilds the function name index after functions were removed or moved. */
void mir_funcs_reindex(MirModule *module);
/* Rebuilds the by-name index of functions, types and externs from their lists (after a module is decoded). */
void mir_decls_reindex(MirModule *module);

/* Lookups by name; MIR_NONE when absent. */
uint32_t mir_func_by_name(const MirModule *module, MsName name);
uint32_t mir_type_by_name(const MirModule *module, MsName name);
uint32_t mir_extern_by_name(const MirModule *module, MsName name);

/* The targets of a terminator in order: br has one, condbr two (then, else), switch its cases then the default,
 * the rest none. */
static inline uint32_t mir_term_ntargets(const MirTerm *term) {
  switch ((MirTermKind)term->kind) {
  case MT_BR:
    return 1;
  case MT_CONDBR:
    return 2;
  case MT_SWITCH:
    return term->ncases + 1;
  case MT_RET: case MT_FAULT: case MT_UNREACHABLE:
    return 0;
  }
  return 0;
}
/* Removes argument `k` of the edge. */
MirTarget *mir_term_target(MirTerm *term, uint32_t index);

/* ---- functions ---- */

/* Starts `func` with an entry block whose parameters mirror `params`. */
void mir_func_init(MirModule *module, MirFunc *func, MsName name, const MirParam *params, uint32_t count,
                   MirTy ret);
MirValue mir_new_value(MirFunc *func, MirTy type);
MirBlock mir_new_block(MirFunc *func);
MirBlockData mir_block_empty(void); /* no parameters or instructions, ends in `unreachable` */

static inline MirTy mir_value_ty(const MirFunc *func, MirValue value) {
  return func->values.ptr[value];
}

/* ---- immediate constructors ---- */

static inline MirImm mir_imm_none(void) { return (MirImm){0}; }
static inline MirImm mir_imm_int(int64_t value) { return (MirImm){.tag = MI_INT, .i = value}; }
static inline MirImm mir_imm_cc(MirCc cc) { return (MirImm){.tag = MI_CC, .a = (uint32_t)cc}; }
static inline MirImm mir_imm_ext(uint32_t external) { return (MirImm){.tag = MI_EXT, .a = external}; }
static inline MirImm mir_imm_ty(MirTy ty) { return (MirImm){.tag = MI_TY, .a = ty}; }
static inline MirImm mir_imm_type(uint32_t def) { return (MirImm){.tag = MI_TYPE, .a = def}; }
static inline MirImm mir_imm_field(uint32_t def, uint32_t field_idx) {
  return (MirImm){.tag = MI_FIELD, .a = def, .b = field_idx};
}
static inline MirImm mir_imm_case(uint32_t alt, uint32_t kase) {
  return (MirImm){.tag = MI_CASE, .a = alt, .b = kase};
}
static inline MirImm mir_imm_altfield(uint32_t alt, uint32_t kase, uint32_t field_idx) {
  return (MirImm){.tag = MI_ALTFIELD, .a = alt, .b = kase, .c = field_idx};
}
static inline MirImm mir_imm_altmask(uint32_t alt, uint32_t kase, uint32_t mask) {
  return (MirImm){.tag = MI_ALTMASK, .a = alt, .b = kase, .c = mask};
}
static inline MirImm mir_imm_typemask(uint32_t def, uint32_t mask) {
  return (MirImm){.tag = MI_TYPEMASK, .a = def, .b = mask};
}
static inline MirImm mir_imm_str(uint32_t id) { return (MirImm){.tag = MI_STR, .a = id}; }
static inline MirImm mir_imm_func(uint32_t func) { return (MirImm){.tag = MI_FUNC, .a = func}; }
static inline MirImm mir_imm_kind(uint32_t kind) { return (MirImm){.tag = MI_KIND, .a = kind}; }
/* A Cast: `width` is 32 or 64 for the float bit-casts and 0 otherwise. */
static inline MirImm mir_imm_cast(MirCast kind, int64_t width) { return (MirImm){.tag = MI_KIND, .a = kind, .i = width}; }
static inline MirImm mir_imm_idx(uint32_t idx) { return (MirImm){.tag = MI_IDX, .a = idx}; }

/* ---- JSON tree constructor thunk (mir_glue.c) ---- */

bool mir_json_tree_shape(const MirModule *module, MirTy ty);
uint32_t mir_json_tree_ctor(MirModule *module, MirTy ty);

/* ---- text dump format (mir_print.c) ---- */

void mir_print_module(const MirModule *module, MsStrBuild *out);
void mir_print_func(const MirModule *module, const MirFunc *func, MsStrBuild *out);
void mir_print_ty(const MirModule *module, MirTy type, MsStrBuild *out);

#endif
