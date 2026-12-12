/* The untyped syntax tree. Node shapes, positions and node ids (dense per module, allocated in the same order).
 * Nodes live in the parse arena and are referenced by pointer; lists are (pointer, length) slices. */
#ifndef MS_SYNTAX_AST_H
#define MS_SYNTAX_AST_H

#include "compiler/syntax/pos.h"

#define MS_SLICE(T)                                                                                                   \
  struct {                                                                                                            \
    T *ptr;                                                                                                           \
    uint32_t len;                                                                                                     \
  }

typedef struct MsTypeRef MsTypeRef;
typedef struct MsExpr MsExpr;
typedef struct MsStmt MsStmt;
typedef struct MsParam MsParam;
typedef struct MsPattern MsPattern;

typedef MS_SLICE(MsTypeRef *) MsTypeRefs;

typedef struct MsTypeParam {
  uint32_t id;
  MsPos pos;
  MsName name;
  MsTypeRefs bounds;
  MsTypeRef *def; /* default type argument, or NULL */
  bool borrowed;  /* a method receiver's `[&T Bound]`: the receiver's argument is the borrow `&T` */
} MsTypeParam;

typedef MS_SLICE(MsParam *) MsParams;
typedef MS_SLICE(MsStmt *) MsStmts;
typedef MS_SLICE(MsExpr *) MsExprs;
typedef MS_SLICE(MsPattern *) MsPatterns;
typedef MS_SLICE(MsTypeParam *) MsTypeParams;

/* ---- types ---- */

typedef enum MsTypeKind { MS_TYPE_NAMED, MS_TYPE_FN, MS_TYPE_ARRAY } MsTypeKind;

struct MsTypeRef {
  uint32_t id;
  MsPos pos;
  uint8_t kind;
  MsName name;        /* named: possibly dotted */
  MsTypeRefs args;    /* named */
  MsParams params;    /* fn */
  MsTypeRef *result;  /* fn result, or array element type */
  uint32_t array_len; /* MS_TYPE_ARRAY: fixed length N in `Array[T, N]` */
  bool simd;          /* MS_TYPE_ARRAY: written `Simd[T, N]`, a register vector, not an `Array` in memory */
  bool is_ref;        /* written `&T`: a reference to a value owned elsewhere (`&T?` marks the payload) */
};

struct MsParam {
  uint32_t id;
  MsPos pos;
  MsName name;
  MsTypeRef *ty; /* NULL only for lambda parameters with inferred types */
  MsExpr *def;   /* default value or NULL */
  bool implied_default; /* `def` is the `null` a `T?` parameter or field gets without a written default */
  bool is_mutable;
  bool moving;
  bool borrowing; /* written `x &T`: the callee reads the caller's value and the caller keeps it */
  bool holding; /* `hold x T`: the result keeps using the argument */
};

/* ---- expressions ---- */

typedef enum MsExprKind {
  MS_E_NUMBER,
  MS_E_BOOL,
  MS_E_VOID,
  MS_E_TEXT,
  MS_E_NAME,
  MS_E_MEMBER,
  MS_E_APPLY,
  MS_E_INDEX,
  MS_E_PROBE,
  MS_E_LIST,
  MS_E_MAP,
  MS_E_UNARY,
  MS_E_BINARY,
  MS_E_LAMBDA,
  MS_E_CALL,
  MS_E_MATCH
} MsExprKind;

typedef enum MsUnaryOp { MS_U_NOT, MS_U_NEG, MS_U_PLUS, MS_U_TRY, MS_U_BITNOT } MsUnaryOp;
typedef enum MsBinaryOp {
  MS_B_OR,
  MS_B_AND,
  MS_B_EQ,
  MS_B_NE,
  MS_B_LT,
  MS_B_GT,
  MS_B_LE,
  MS_B_GE,
  MS_B_ADD,
  MS_B_SUB,
  MS_B_MUL,
  MS_B_DIV,
  MS_B_REM,
  MS_B_BITAND,
  MS_B_BITOR,
  MS_B_BITXOR,
  MS_B_SHL,
  MS_B_SHR,
  MS_B_USHR
} MsBinaryOp;

const char *ms_unary_str(MsUnaryOp op);
const char *ms_binary_str(MsBinaryOp op);
int ms_binary_precedence(MsBinaryOp op);

typedef struct MsTextPart {
  MsSpan lit;   /* literal text with escapes decoded; unused when expr is set */
  MsExpr *expr; /* interpolated expression, or NULL for a literal */
} MsTextPart;

typedef struct MsArg {
  MsPos pos;
  bool has_name;
  MsName name;
  MsExpr *value;
} MsArg;

typedef struct MsMapEntry {
  MsExpr *key, *value;
} MsMapEntry;

typedef struct MsArmBinding {
  MsName name;
  MsPos pos;
  uint32_t id; /* the binding's own node: each payload name is a binding of its own */
} MsArmBinding;

typedef struct MsArm {
  uint32_t id;
  MsPos pos;
  MsExpr *path;
  MS_SLICE(MsArmBinding) bindings;
  MsStmts body;
  MsExpr *value; /* final expression, or NULL (yields Void) */
  bool from_if;
  bool bare;
} MsArm;

struct MsExpr {
  uint32_t id;
  MsPos pos, end;
  uint8_t kind; /* MsExprKind */
  uint8_t op;   /* MsUnaryOp or MsBinaryOp */
  union {
    MsName sym; /* NUMBER (spelling), NAME */
    bool flag;  /* BOOL */
    MS_SLICE(MsTextPart) text;
    struct {
      MsExpr *left;
      MsName name;
    } member;
    struct {
      MsExpr *left;
      MsTypeRefs types;
      MsExpr *value; /* value reading of a single type argument, or NULL */
    } apply;
    struct {
      MsExpr *left, *right; /* INDEX (left, index), BINARY; PROBE and UNARY use left */
    } bin;
    MsExprs list;
    MS_SLICE(MsMapEntry) map;
    struct {
      MsParams params;
      MsTypeRef *result;
      MsStmts body;
    } lambda;
    struct {
      MsExpr *callee;
      MS_SLICE(MsArg) args;
    } call;
    struct {
      MsExpr *scrutinee;
      MS_SLICE(MsArm *) arms;
    } match;
  } u;
};

/* The receiver and index of `left[index]`, however the bracket was parsed. False for any other expression. */
static inline bool ms_expr_index(const MsExpr *e, MsExpr **left, MsExpr **index) {
  if (e->kind == MS_E_INDEX) {
    *left = e->u.bin.left;
    *index = e->u.bin.right;
    return true;
  }
  if (e->kind == MS_E_APPLY && e->u.apply.value != NULL && e->u.apply.types.len == 1) {
    *left = e->u.apply.left;
    *index = e->u.apply.value;
    return true;
  }
  return false;
}

/* ---- patterns and statements ---- */

typedef enum MsPatternKind { MS_P_NAME, MS_P_LIST, MS_P_TYPE } MsPatternKind;

typedef struct MsPatternField {
  MsPos pos;
  MsName name;
  MsPattern *pattern;
} MsPatternField;

struct MsPattern {
  uint32_t id;
  MsPos pos;
  uint8_t kind;
  union {
    MsName name;
    MsPatterns list;
    MS_SLICE(MsPatternField) fields;
  } u;
};

typedef enum MsStmtKind {
  MS_S_BIND,
  MS_S_ASSIGN,
  MS_S_CALL,
  MS_S_RETURN,
  MS_S_BREAK,
  MS_S_CONTINUE,
  MS_S_IF,
  MS_S_WHILE,
  MS_S_FOR
} MsStmtKind;

struct MsStmt {
  uint32_t id;
  MsPos pos;
  uint8_t kind;
  union {
    struct {
      bool is_mutable;
      MsPattern *pattern;
      MsTypeRef *ty;
      MsExpr *value;
      bool has_group;
      MsPos group;
    } bind;
    struct {
      bool member_target; /* target is a member expression, else the name */
      MsName name;
      MsExpr *target;
      bool has_compound;
      uint8_t compound; /* MsBinaryOp */
      MsExpr *value;
    } assign;
    MsExpr *expr; /* CALL; RETURN (NULL for a bare return) */
    struct {
      MsPattern *binding;
      bool is_mutable;
      MsExpr *cond;
      MsStmts body, else_body;
    } branch;
    struct {
      MsExpr *cond;
      MsStmts body;
    } loop;
    struct {
      MsName name;
      MsPos name_pos; /* the loop variable; unset when the loop destructures */
      MsExpr *iter;
      MsStmts body;
    } each;
  } u;
};

/* ---- declarations ---- */

typedef struct MsBodyRange {
  uint32_t start, end;
  uint32_t line;             /* lines before the one holding `start` */
  uint32_t first_id, end_id; /* the body's nodes are numbered first_id..end_id */
  bool arrow;                /* written `=> expression` */
} MsBodyRange;

typedef struct MsFunc {
  MsName name;
  MsTypeParams type_params;
  MsParams params;
  MsTypeRef *result;
  MsStmts body;
  bool external;
  bool variadic; /* `extern fn f(a CInt, ...)`: C variadic */
  bool bodiless; /* declared with the body `...`: provided by runtime */
  bool deferred; /* body set aside until reached */
  MsBodyRange lazy;
} MsFunc;

static inline bool ms_func_has_body(const MsFunc *func) {
  return !func->external && (func->body.len > 0 || func->deferred);
}

typedef struct MsMethod {
  uint32_t id;
  MsPos pos;
  MsPos var_at;
  MsFunc func;
  bool mutating, consuming, holding;
  MsTypeRefs receiver_args;
} MsMethod;

static inline const MsMethod *ms_method_of_func(const MsFunc *func) {
  return __builtin_assume_aligned((const char *)func - offsetof(MsMethod, func), _Alignof(MsMethod));
}

typedef struct MsCase {
  uint32_t id;
  MsPos pos;
  MsName name;
  MsParams fields;
} MsCase;

typedef enum MsDeclKind {
  MS_D_FN,
  MS_D_CONST,
  MS_D_TYPE,
  MS_D_ENUM,
  MS_D_ALIAS,
  MS_D_INTERFACE,
  MS_D_IMPL,
  MS_D_TEST
} MsDeclKind;

typedef struct MsDecl {
  uint32_t id;
  MsPos pos;
  MsPos name_pos; /* where the declared name is written; unset for an impl or a test */
  bool is_exported;
  uint8_t kind;
  union {
    MsFunc fn;
    struct {
      MsName name;
      MsTypeRef *ty;
      MsExpr *value;
      MsPos init_pos;
    } konst;
    struct {
      MsName name;
      MsTypeParams type_params;
      MsParams fields;
      bool external, opaque, packed, is_union;
    } type;
    struct {
      MsName name;
      MsTypeParams type_params;
      MS_SLICE(MsCase *) cases;
      bool opaque;
    } enumeration;
    struct {
      MsName name;
      MsTypeParams type_params;
      MsTypeRefs targets;
    } alias;
    struct {
      MsName name;
      MsTypeParams type_params;
      MS_SLICE(MsMethod *) methods;
    } iface;
    struct {
      MsTypeRef *receiver;
      MsTypeParams bounds;
      MS_SLICE(MsMethod *) methods;
    } impl;
    struct {
      MsSpan name;
      MsStmts body;
      bool bench;
      int64_t per;
    } test;
  } u;
} MsDecl;

typedef struct MsImport {
  uint32_t id;
  MsPos pos, clause, name_pos, local_pos;
  MsName name, local;
  MsSpan path;
  bool is_namespace;
} MsImport;

typedef struct MsModule {
  MsImport *imports;
  uint32_t nimports;
  MsDecl **decls;
  uint32_t ndecls;
  uint32_t node_count;
  MsOffsetRange *omitted;
  uint32_t nomitted;
  MsOffsetRange *recovered;
  uint32_t nrecovered;
  MsOffsetRange *redundant_error;
  uint32_t nredundant_error;
} MsModule;

static inline bool ms_decl_name(const MsDecl *decl, MsName *name) {
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN: *name = decl->u.fn.name; return true;
  case MS_D_CONST: *name = decl->u.konst.name; return true;
  case MS_D_TYPE: *name = decl->u.type.name; return true;
  case MS_D_ENUM: *name = decl->u.enumeration.name; return true;
  case MS_D_ALIAS: *name = decl->u.alias.name; return true;
  case MS_D_INTERFACE: *name = decl->u.iface.name; return true;
  case MS_D_IMPL:
  case MS_D_TEST: return false;
  }
  return false;
}

static inline bool ms_decl_has_body(const MsDecl *decl) {
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN: return decl->u.fn.body.len > 0 || decl->u.fn.deferred || decl->u.fn.external;
  case MS_D_CONST:
  case MS_D_ALIAS: return true;
  case MS_D_TEST: return decl->u.test.body.len > 0;
  case MS_D_IMPL:
    for (uint32_t i = 0; i < decl->u.impl.methods.len; i++) {
      if (decl->u.impl.methods.ptr[i]->func.body.len > 0 || decl->u.impl.methods.ptr[i]->func.deferred) {
        return true;
      }
    }
    return false;
  case MS_D_TYPE:
  case MS_D_ENUM:
  case MS_D_INTERFACE: return false;
  }
  return false;
}

#endif
