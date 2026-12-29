/* compiler/hir/hir.h: polymorphic typed Place-CFG intermediate representation (HIR). */
#ifndef MS_COMPILER_HIR_HIR_H
#define MS_COMPILER_HIR_HIR_H

#include <stdbool.h>
#include <stdint.h>
#include "base/arena.h"
#include "base/intern.h"
#include "base/list.h"
#include "base/strbuild.h"
#include "compiler/check/facts.h"
#include "compiler/check/program.h"
#include "compiler/syntax/ast.h"

typedef uint32_t HirLocal;
typedef uint32_t HirBlock;
typedef uint32_t HirPlaceId;

#define HIR_NO_LOCAL ((HirLocal)UINT32_MAX)
#define HIR_NO_BLOCK ((HirBlock)UINT32_MAX)
#define HIR_NO_PLACE ((HirPlaceId)UINT32_MAX)
#define HIR_NO_FUNC  ((uint32_t)UINT32_MAX)

enum {
  HIR_LF_PARAM = 1u << 0,
  HIR_LF_VAR   = 1u << 1,
  HIR_LF_MOVE  = 1u << 2,
  HIR_LF_HOLD  = 1u << 3,
  HIR_LF_TEMP  = 1u << 4,
  HIR_LF_FLAG  = 1u << 5,
  HIR_LF_SELF   = 1u << 6,
  HIR_LF_INT    = 1u << 7,
  HIR_LF_ALIAS     = 1u << 8,
  HIR_LF_BY_REF    = 1u << 9,
  HIR_LF_DEFAULTED = 1u << 10
};

typedef struct HirLocalInfo {
  MsName name;
  MsTy ty;
  MsPos pos;
  MsNode ast;
  uint32_t check_local; /* MsRef.local for user locals/params, UINT32_MAX for temps/flags */
  uint32_t root_place1, first_proj1; /* 1-based place index cache for O(1) hir_place_intern */
  uint16_t flags;
} HirLocalInfo;
MS_LIST_DEFINE(HirLocalList, hir_local_list, HirLocalInfo)

typedef enum HirProjKind {
  HP_FIELD,       /* .field_index */
  HP_SET_FIELD,   /* .field_name (MsName, resolved via monomorphized type at lowering) */
  HP_CASE,        /* downcast to alt case_index */
  HP_INDEX,       /* [index_local] dynamic element access */
  HP_CONST_INDEX, /* [const_index] static element access */
  HP_DEREF        /* *ptr / &T read-through */
} HirProjKind;

typedef struct HirProj {
  uint8_t kind;
  uint32_t idx;
} HirProj;
MS_LIST_DEFINE(HirProjList, hir_proj_list, HirProj)

typedef struct HirPlace {
  HirLocal root;
  uint32_t proj_at, proj_len;
  uint32_t next_proj1;
  MsTy ty;
} HirPlace;
MS_LIST_DEFINE(HirPlaceList, hir_place_list, HirPlace)

typedef enum HirOpMode { HIR_COPY, HIR_BORROW, HIR_MOVE, HIR_CLONE } HirOpMode;

typedef struct HirOperand {
  HirPlaceId place;
  uint8_t mode;
  MsNode ast;
} HirOperand;

typedef enum HirRvalueKind {
  HRV_USE,         /* single operand copy/borrow/move/clone */
  HRV_CONST_INT,   /* integer / numeric literal (ast points to MS_E_NUMBER) */
  HRV_CONST_BOOL,  /* boolean literal */
  HRV_CONST_VOID,  /* void / unit value */
  HRV_CONST_TEXT,  /* plain string literal (no interpolation) */
  HRV_REF,         /* non-local symbol reference (const, fn, type, native, case) */
  HRV_UNARY,       /* unary op (op = MsUnaryOp) */
  HRV_BINARY,      /* binary op (op = MsBinaryOp) */
  HRV_CONVERT,     /* explicit/implicit conversion (conv = MsConversionKind) */
  HRV_ADDR_OF,     /* borrow/address of place (is_var = mutable borrow) */
  HRV_MAKE_LIST,   /* list literal [args...] */
  HRV_MAKE_MAP,    /* map literal {k0: v0, ...} (2*n entries in args) */
  HRV_MAKE_TEXT,   /* interpolated text (args = interpolated expressions) */
  HRV_MAKE_CLOSURE,/* lambda closure (func = child HirFunc index) */
  HRV_PROBE,       /* map/optional probe expression */
  HRV_TAG,         /* discriminant / presence check of operand */
  HRV_LEN,         /* list/bytes element count (MIR_INT) */
  HRV_ITER_INIT,   /* iterator cursor init via iterate() or move */
  HRV_ITER_NEXT,   /* iterator cursor advance via next() */
  HRV_BENCH_SINK   /* black-box sink for final bench expression */
} HirRvalueKind;

typedef struct HirRvalue {
  uint8_t kind;
  uint8_t op;       /* MsUnaryOp / MsBinaryOp / MsConversionKind */
  bool flag;        /* bool value, or is_var for HRV_ADDR_OF */
  MsTy ty;
  uint32_t ref_id;  /* child HirFunc index for HRV_MAKE_CLOSURE, or MsNode for HRV_REF */
  const MsExpr *expr;
  HirOperand a, b;
  HirOperand *args;
  uint32_t nargs;
} HirRvalue;

typedef enum HirStmtKind {
  HS_ASSIGN,       /* dst = rvalue */
  HS_STORAGE_LIVE, /* local enters scope */
  HS_STORAGE_DEAD, /* local leaves scope */
  HS_DROP,         /* drop place (optional flag_local != HIR_NO_LOCAL) */
  HS_RELEASE_BOX,  /* free boxed enum shell of dst for case local after partial field drops */
  HS_SET_FLAG,     /* flag_local = flag_val */
  HS_NOP
} HirStmtKind;

typedef struct HirStmt {
  uint8_t kind;
  bool flag_val;
  MsNode ast;
  MsPos pos;
  HirPlaceId dst;
  HirLocal local;      /* for STORAGE_LIVE/DEAD, or drop flag_local */
  HirRvalue rvalue;
  HirLocal *unwind_drops; /* live non-resource locals to drop if this stmt faults/unwinds */
  uint32_t nunwind_drops;
} HirStmt;
MS_LIST_DEFINE(HirStmtList, hir_stmt_list, HirStmt)

typedef enum HirTermKind {
  HT_UNSET,
  HT_GOTO,
  HT_BRANCH,      /* cond ? target : alt */
  HT_SWITCH,      /* match / multi-way switch on discr */
  HT_CALL,        /* dst = callee(args...) -> target (normal), unwind (cleanup) */
  HT_RETURN,      /* return operand (place == HIR_NO_PLACE for void) */
  HT_UNREACHABLE
} HirTermKind;

typedef struct HirSwitchArm {
  uint32_t arm_index;
  uint32_t alt_index; /* UINT32_MAX when one target covers every alternative of arm_index */
  HirBlock target;
} HirSwitchArm;

typedef struct HirTerm {
  uint8_t kind;
  MsNode ast;
  MsPos pos;
  const MsExpr *expr;
  HirBlock target, alt; /* target = next/then/default; alt = else/unwind */
  HirPlaceId dst;       /* HT_CALL destination (or HIR_NO_PLACE) */
  HirOperand value;     /* HT_BRANCH cond, HT_SWITCH discr, HT_CALL callee, HT_RETURN val */
  HirOperand *args;     /* HT_CALL arguments */
  uint32_t nargs;
  HirSwitchArm *arms;   /* HT_SWITCH arms */
  uint32_t narms;
  HirLocal *unwind_drops; /* HT_CALL live non-resource locals to drop on unwind */
  uint32_t nunwind_drops;
} HirTerm;

typedef struct HirBlockData {
  HirStmtList stmts;
  HirTerm term;
  bool cold;
} HirBlockData;
MS_LIST_DEFINE(HirBlockList, hir_block_list, HirBlockData)

typedef struct HirCapture {
  HirLocal outer_local;
  HirLocal inner_local;
  MsTy ty;
  bool moves;
} HirCapture;
MS_LIST_DEFINE(HirCaptureList, hir_capture_list, HirCapture)

typedef struct HirMetaLoop {
  HirBlock head_bb, body_bb, step_bb, exit_bb;
  HirLocal loop_var;
  MsTy iter_ty;
  MsTy elem_ty;
  bool is_cases;
} HirMetaLoop;
MS_LIST_DEFINE(HirMetaLoopList, hir_meta_loop_list, HirMetaLoop)

typedef struct HirFunc {
  uint32_t id;
  uint32_t module;
  MsNode node;
  MsName name;
  MsTy ret;
  uint32_t nparams;
  uint32_t parent_func; /* HIR_NO_FUNC for top-level/method/test */
  const MsTypeRef *lambda_result;
  bool is_method, is_test, is_lambda;
  HirLocalList locals;
  HirCaptureList captures;
  HirProjList projs;
  HirPlaceList places;
  HirBlockList blocks;
  HirMetaLoopList meta_loops;
} HirFunc;
MS_LIST_DEFINE(HirFuncList, hir_func_list, HirFunc)

typedef struct HirProgram {
  MsArena arena;
  HirFuncList funcs;
} HirProgram;

/* Builds polymorphic Place-CFG HIR for all checked functions/methods/tests/lambdas in `program`. */
HirProgram *ms_hir_build_program(const MsCheckProgram *program);

/* Builds, analyzes, and retains HIR on `program` (freed automatically by ms_check_program_free). */
HirProgram *ms_hir_attach(MsCheckProgram *program);

/* Finds a built HirFunc by (module, decl/expr node), or returns NULL if absent. */
const HirFunc *ms_hir_find_func(const HirProgram *hir, uint32_t module, MsNode node);

/* Build (or reuse cached) a 0-param HIR function in `module` evaluating `expr` and returning it. */
uint32_t ms_hir_build_expr_func(HirProgram *hir, const MsCheckProgram *prog, uint32_t module, const MsExpr *expr);
uint32_t ms_hir_build_default_func(HirProgram *hir, const MsCheckProgram *prog, uint32_t module,
                                   MsParams prev_params, const MsDef *rec_def, MsTy self_ty, const MsExpr *expr);

/* Releases a built HirProgram and all its arenas/lists. */
void ms_hir_program_free(HirProgram *hir);

/* Verifies structural CFG, place, local, and terminator invariants. */
bool ms_hir_verify_func(const HirFunc *fn, MsStrBuild *err);
bool ms_hir_verify_program(const HirProgram *hir, MsStrBuild *err);

/* Formats a human-readable HIR dump for debugging and tests. */
void ms_hir_print_func(const HirFunc *fn, const MsNames *names, MsStrBuild *out);

/* Interns a canonical HirPlaceId inside `fn` (reuses an existing entry with identical root + projections). */
HirPlaceId hir_place_intern(HirFunc *fn, HirLocal root, const HirProj *projs, uint32_t proj_len, MsTy ty);

/* Place overlap query (true if places share a root and agree on their common projection prefix). */
bool hir_place_overlaps(const HirFunc *fn, HirPlaceId a, HirPlaceId b);
bool hir_place_is_strict_ancestor(const HirFunc *fn, HirPlaceId ancestor, HirPlaceId descendant);

/* CFG traversal helpers shared by HIR verification, ownership, and lowering. */
uint32_t hir_term_succ_count(const HirTerm *t);
HirBlock hir_term_succ_at(const HirTerm *t, uint32_t i);
uint32_t hir_compute_rpo(const HirFunc *fn, HirBlock *rpo);
static inline bool hir_ty_is_scalar_copy(const MsCheckProgram *prog, MsTy ty) {
  if (prog == NULL || ty == MS_TY_NONE) return false;
  const MsTyTable *t = &prog->types;
  if (ms_ty_kind(t, ty) == MS_TY_PRIMITIVE) {
    const MsBuiltin bi = ms_ty_builtin(t, ty);
    return bi != MS_BUILTIN_String && bi != MS_BUILTIN_Bytes;
  }
  if (ms_ty_is(t, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(t, ty) == 1) {
    return hir_ty_is_scalar_copy(prog, ms_ty_args(t, ty)[0]);
  }
  return ms_builtin_is_meta_comptime(ms_ty_builtin(t, ty)) || ms_ty_is(t, ty, MS_BUILTIN_Ref) ||
         ms_ty_is(t, ty, MS_BUILTIN_Ptr) || ms_ty_is(t, ty, MS_BUILTIN_ConstPtr);
}

static inline bool hir_expr_may_mutate(const MsFacts *facts, const MsExpr *e) {
  if (e == NULL) return false;
  switch ((MsExprKind)e->kind) {
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: case MS_E_NAME: return false;
  case MS_E_TEXT:
    for (uint32_t i = 0; i < e->u.text.len; i++) if (hir_expr_may_mutate(facts, e->u.text.ptr[i].expr)) return true;
    return false;
  case MS_E_MEMBER: return hir_expr_may_mutate(facts, e->u.member.left);
  case MS_E_UNARY: return hir_expr_may_mutate(facts, e->u.bin.left);
  case MS_E_BINARY: case MS_E_PROBE: case MS_E_INDEX:
    return hir_expr_may_mutate(facts, e->u.bin.left) || hir_expr_may_mutate(facts, e->u.bin.right);
  case MS_E_LIST:
    for (uint32_t i = 0; i < e->u.list.len; i++) if (hir_expr_may_mutate(facts, e->u.list.ptr[i])) return true;
    return false;
  case MS_E_MAP:
    for (uint32_t i = 0; i < e->u.map.len; i++)
      if (hir_expr_may_mutate(facts, e->u.map.ptr[i].key) || hir_expr_may_mutate(facts, e->u.map.ptr[i].value)) return true;
    return false;
  case MS_E_CALL: {
    const MsCall *c = facts != NULL ? ms_facts_call(facts, e->id) : NULL;
    if (c == NULL) return true;
    for (uint32_t i = 0; i < c->arg_count; i++) if ((c->args[i].flags & MS_PARAM_VAR) != 0) return true;
    if (hir_expr_may_mutate(facts, e->u.call.callee)) return true;
    for (uint32_t i = 0; i < e->u.call.args.len; i++) if (hir_expr_may_mutate(facts, e->u.call.args.ptr[i].value)) return true;
    return false;
  }
  default: return true;
  }
}

bool hir_ty_references_def(const MsCheckProgram *prog, MsTy ty, const MsDef *target);
bool hir_def_is_self_recursive(const MsCheckProgram *prog, const MsDef *def);

typedef enum HirDiagKind {
  HDIAG_USE_AFTER_MOVE,
  HDIAG_PARTIAL_MOVE,
  HDIAG_MUTATE_WHILE_BORROWED,
  HDIAG_BORROW_CONFLICT
} HirDiagKind;

typedef struct HirDiag {
  uint8_t kind;
  uint32_t module;
  MsPos pos, conflict_pos;
  MsNode ast, conflict_ast;
  HirPlaceId place;
} HirDiag;
MS_LIST_DEFINE(HirDiagList, hir_diag_list, HirDiag)

typedef struct HirOwnStats {
  uint32_t funcs;
  uint32_t moves_marked;
  uint32_t drops_inserted;
  uint32_t flags_allocated;
  uint32_t move_errors;
  uint32_t borrow_errors;
} HirOwnStats;

/* Runs backward liveness, forward place-level move/borrow dataflow, and direct drop elaboration on HIR. */
bool ms_hir_own_program(const MsCheckProgram *prog, HirProgram *hir, HirOwnStats *stats, HirDiagList *diags);

#define HIR_RESULT_BORROWED UINT64_C(0x8000000000000000)

typedef enum HirNativeGet {
  HIR_NATIVE_GET_NONE,
  HIR_NATIVE_GET_LIST,
  HIR_NATIVE_GET_MAP,
  HIR_NATIVE_GET_PAYLOAD
} HirNativeGet;

typedef enum HirPlaceResult { HIR_PLACE_NONE, HIR_PLACE_PART, HIR_PLACE_NULLABLE } HirPlaceResult;

bool hir_closer_of(MsCheckProgram *program, MsTy ty, MsCloser *out);
const MsFunc *hir_find_func(const MsCheckProgram *program, const MsRef *ref);
uint64_t hir_result_borrow_mask(const MsCheckProgram *program, uint32_t module, MsNode node);
bool hir_result_is_borrowed(const MsCheckProgram *program, uint32_t module, MsNode node);
bool hir_written_ok_is_ref(const MsCheckProgram *program, const MsTypeRef *result);
bool hir_type_ref_has_ref(const MsTypeRef *t);
bool hir_declared_view_result(const MsCheckProgram *program, const MsRef *callee);
bool hir_declared_ref_result(const MsCheckProgram *program, const MsRef *callee);
HirNativeGet hir_native_get(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call);
HirPlaceResult hir_written_place(const MsCheckProgram *program, MsTy declared, const MsTypeRef *result);
HirPlaceResult hir_place_result(const MsCheckProgram *program, uint32_t module, uint32_t node, const MsFunc *func);
HirPlaceResult hir_call_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call);
static inline bool hir_call_is_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  return hir_call_place(program, facts, call) == HIR_PLACE_PART;
}

static inline uint32_t hir_call_param_index(const MsCall *call, HirOperand op, uint32_t fallback) {
  if (call == NULL) return UINT32_MAX;
  if (op.ast != 0) {
    for (uint32_t ci = 0; ci < call->arg_count; ci++) {
      if (call->args[ci].source == MS_ARG_WRITTEN && call->args[ci].node.node == op.ast) return ci;
    }
    return fallback < call->arg_count && call->args[fallback].node.node == 0 ? fallback : UINT32_MAX;
  }
  return fallback < call->arg_count ? fallback : UINT32_MAX;
}

void ms_hir_check(MsCheckProgram *program);
bool hir_moves_instance(MsCheckProgram *program, uint32_t module, MsNode node, const MsFunc *func, const MsTy *vars,
                        const MsTy *args, uint32_t count, MsPos *at, MsName *who, uint8_t *reason_out);

#endif
