/* compiler/syntax/ast.h: untyped syntax tree nodes, slices, and declaration helpers. */
#ifndef MS_SYNTAX_AST_H
#define MS_SYNTAX_AST_H

#include "compiler/syntax/pos.h"

#define MS_SLICE(T) struct { T *ptr; uint32_t len; }

typedef struct MsTypeRef MsTypeRef;
typedef struct MsExpr MsExpr;
typedef struct MsStmt MsStmt;
typedef struct MsParam MsParam;
typedef struct MsPattern MsPattern;
typedef MS_SLICE(MsTypeRef *) MsTypeRefs;
typedef MS_SLICE(MsParam *) MsParams;
typedef MS_SLICE(MsStmt *) MsStmts;
typedef MS_SLICE(MsExpr *) MsExprs;
typedef MS_SLICE(MsPattern *) MsPatterns;

typedef struct MsTypeParam { uint32_t id; MsPos pos; MsName name; MsTypeRefs bounds; MsTypeRef *def; bool borrowed; } MsTypeParam;
typedef MS_SLICE(MsTypeParam *) MsTypeParams;

typedef enum MsTypeKind { MS_TYPE_NAMED, MS_TYPE_FN, MS_TYPE_ARRAY } MsTypeKind;
struct MsTypeRef {
  uint32_t id; MsPos pos; uint8_t kind; MsName name;
  MsTypeRefs args; MsParams params; MsTypeRef *result;
  uint32_t array_len; bool simd, is_ref;
};

struct MsParam {
  uint32_t id; MsPos pos; MsName name; MsTypeRef *ty; MsExpr *def;
  bool implied_default, is_mutable, moving, borrowing, holding;
};

typedef enum MsExprKind {
  MS_E_NUMBER, MS_E_BOOL, MS_E_VOID, MS_E_TEXT, MS_E_NAME, MS_E_MEMBER, MS_E_APPLY, MS_E_INDEX,
  MS_E_PROBE, MS_E_LIST, MS_E_MAP, MS_E_UNARY, MS_E_BINARY, MS_E_LAMBDA, MS_E_CALL, MS_E_MATCH
} MsExprKind;

typedef enum MsUnaryOp { MS_U_NOT, MS_U_NEG, MS_U_PLUS, MS_U_TRY, MS_U_BITNOT } MsUnaryOp;
typedef enum MsBinaryOp {
  MS_B_OR, MS_B_AND, MS_B_EQ, MS_B_NE, MS_B_LT, MS_B_GT, MS_B_LE, MS_B_GE,
  MS_B_ADD, MS_B_SUB, MS_B_MUL, MS_B_DIV, MS_B_REM, MS_B_BITAND, MS_B_BITOR, MS_B_BITXOR,
  MS_B_SHL, MS_B_SHR, MS_B_USHR
} MsBinaryOp;

const char *ms_unary_str(MsUnaryOp op);
const char *ms_binary_str(MsBinaryOp op);
int ms_binary_precedence(MsBinaryOp op);

typedef struct MsTextPart { MsSpan lit; MsExpr *expr; } MsTextPart;
typedef struct MsArg { MsPos pos; bool has_name; MsName name; MsExpr *value; } MsArg;
typedef struct MsMapEntry { MsExpr *key, *value; } MsMapEntry;
typedef struct MsArmBinding { MsName name; MsPos pos; uint32_t id; } MsArmBinding;
typedef MS_SLICE(MsArmBinding) MsArmBindings;
typedef struct MsArmPat {
  uint32_t id; MsPos pos; MsExpr *path, *range_end; MsArmBindings bindings;
  bool bare, range_inclusive;
} MsArmPat;
typedef struct MsArm {
  uint32_t id; MsPos pos; MsExpr *path, *range_end; MsArmBindings bindings;
  MS_SLICE(MsArmPat) alts;
  MsStmts body; MsExpr *value; bool from_if, bare, range_inclusive;
} MsArm;

static inline uint32_t ms_arm_pat_count(const MsArm *a) { return a->alts.len > 0 ? a->alts.len : 1u; }
static inline MsArmPat ms_arm_pat_at(const MsArm *a, uint32_t i) {
  if (a->alts.len > 0) return a->alts.ptr[i];
  return (MsArmPat){a->id, a->pos, a->path, a->range_end, a->bindings, a->bare, a->range_inclusive};
}

struct MsExpr {
  uint32_t id; MsPos pos, end; uint8_t kind, op;
  union {
    MsName sym;
    bool flag;
    MS_SLICE(MsTextPart) text;
    struct { MsExpr *left; MsName name; } member;
    struct { MsExpr *left; MsTypeRefs types; MsExpr *value; } apply;
    struct { MsExpr *left, *right; } bin;
    MsExprs list;
    MS_SLICE(MsMapEntry) map;
    struct { MsParams params; MsTypeRef *result; MsStmts body; } lambda;
    struct { MsExpr *callee; MS_SLICE(MsArg) args; } call;
    struct { MsExpr *scrutinee; MS_SLICE(MsArm *) arms; } match;
  } u;
};

static inline bool ms_expr_index(const MsExpr *e, MsExpr **left, MsExpr **index) {
  if (e->kind == MS_E_INDEX) { *left = e->u.bin.left; *index = e->u.bin.right; return true; }
  if (e->kind == MS_E_APPLY && e->u.apply.value != NULL && e->u.apply.types.len == 1) {
    *left = e->u.apply.left; *index = e->u.apply.value; return true;
  }
  return false;
}

typedef enum MsPatternKind { MS_P_NAME, MS_P_LIST, MS_P_TYPE } MsPatternKind;
typedef struct MsPatternField { MsPos pos; MsName name; MsPattern *pattern; } MsPatternField;
struct MsPattern {
  uint32_t id; MsPos pos; uint8_t kind;
  union { MsName name; MsPatterns list; MS_SLICE(MsPatternField) fields; } u;
};

typedef enum MsStmtKind {
  MS_S_BIND, MS_S_ASSIGN, MS_S_CALL, MS_S_RETURN, MS_S_BREAK, MS_S_CONTINUE, MS_S_IF, MS_S_WHILE, MS_S_FOR
} MsStmtKind;

struct MsStmt {
  uint32_t id; MsPos pos; uint8_t kind;
  union {
    struct { bool is_mutable; MsPattern *pattern; MsTypeRef *ty; MsExpr *value; bool has_group; MsPos group; } bind;
    struct { bool member_target; MsName name; MsExpr *target; bool has_compound; uint8_t compound; MsExpr *value; } assign;
    MsExpr *expr;
    struct { MsPattern *binding; bool is_mutable; MsExpr *cond; MsStmts body, else_body; } branch;
    struct { MsExpr *cond; MsStmts body; } loop;
    struct { MsName name; MsPos name_pos; MsExpr *iter; MsStmts body; } each;
  } u;
};

typedef struct MsBodyRange { uint32_t start, end, line, first_id, end_id; bool arrow; } MsBodyRange;

typedef struct MsFunc {
  MsName name; MsTypeParams type_params; MsParams params; MsTypeRef *result; MsStmts body;
  bool external, variadic, bodiless, deferred; MsBodyRange lazy;
} MsFunc;

static inline bool ms_func_has_body(const MsFunc *func) { return !func->external && (func->body.len > 0 || func->deferred); }

typedef struct MsMethod {
  uint32_t id; MsPos pos, var_at; MsFunc func;
  bool mutating, consuming, holding; MsTypeRefs receiver_args;
} MsMethod;

static inline const MsMethod *ms_method_of_func(const MsFunc *func) {
  return __builtin_assume_aligned((const char *)func - offsetof(MsMethod, func), _Alignof(MsMethod));
}

typedef struct MsCase { uint32_t id; MsPos pos; MsName name; MsParams fields; } MsCase;

typedef enum MsDeclKind {
  MS_D_FN, MS_D_CONST, MS_D_TYPE, MS_D_ENUM, MS_D_ALIAS, MS_D_INTERFACE, MS_D_IMPL, MS_D_TEST
} MsDeclKind;

typedef struct MsDecl {
  uint32_t id; MsPos pos, name_pos; bool is_exported; uint8_t kind;
  union {
    MsFunc fn;
    struct { MsName name; MsTypeRef *ty; MsExpr *value; MsPos init_pos; } konst;
    struct { MsName name; MsTypeParams type_params; MsParams fields; bool external, opaque, packed, is_union; } type;
    struct { MsName name; MsTypeParams type_params; MS_SLICE(MsCase *) cases; bool opaque; } enumeration;
    struct { MsName name; MsTypeParams type_params; MsTypeRefs targets; } alias;
    struct { MsName name; MsTypeParams type_params; MS_SLICE(MsMethod *) methods; } iface;
    struct { MsTypeRef *receiver; MsTypeParams bounds; MS_SLICE(MsMethod *) methods; } impl;
    struct { MsSpan name; MsStmts body; bool bench, verify; int64_t per; } test;
  } u;
} MsDecl;

typedef struct MsImport {
  uint32_t id; MsPos pos, clause, name_pos, local_pos;
  MsName name, local; MsSpan path; bool is_namespace;
} MsImport;

typedef struct MsModule {
  MsImport *imports; uint32_t nimports;
  MsDecl **decls; uint32_t ndecls, node_count;
  MsOffsetRange *omitted; uint32_t nomitted;
  MsOffsetRange *recovered; uint32_t nrecovered;
  MsOffsetRange *redundant_error; uint32_t nredundant_error;
} MsModule;

static inline bool ms_decl_name(const MsDecl *decl, MsName *name) {
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN: *name = decl->u.fn.name; return true;
  case MS_D_CONST: *name = decl->u.konst.name; return true;
  case MS_D_TYPE: *name = decl->u.type.name; return true;
  case MS_D_ENUM: *name = decl->u.enumeration.name; return true;
  case MS_D_ALIAS: *name = decl->u.alias.name; return true;
  case MS_D_INTERFACE: *name = decl->u.iface.name; return true;
  case MS_D_IMPL: case MS_D_TEST: return false;
  }
  return false;
}

static inline bool ms_decl_has_body(const MsDecl *decl) {
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN: return decl->u.fn.body.len > 0 || decl->u.fn.deferred || decl->u.fn.external;
  case MS_D_CONST: case MS_D_ALIAS: return true;
  case MS_D_TEST: return decl->u.test.body.len > 0;
  case MS_D_IMPL:
    for (uint32_t i = 0; i < decl->u.impl.methods.len; i++)
      if (decl->u.impl.methods.ptr[i]->func.body.len > 0 || decl->u.impl.methods.ptr[i]->func.deferred) return true;
    return false;
  case MS_D_TYPE: case MS_D_ENUM: case MS_D_INTERFACE: return false;
  }
  return false;
}

#endif
