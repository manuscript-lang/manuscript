/* Source-order walker over executable syntax. Fill an
 * MsVisitor with the hooks you need (the rest stay NULL) and call ms_walk_decl; the walk goes
 * through parameter defaults, interpolation, closures, branches and match arms. Types and
 * patterns are not executable and are not visited.
 *
 * Order: for a statement, `stmt`, then the assignment target, the value, the body, the else body.
 * For an expression, `expr`, then left/right, arguments, list/map elements, text interpolations,
 * lambda parameter defaults and body, arms (body, then value), and finally `leave_expr`. */
#ifndef MS_SYNTAX_WALK_H
#define MS_SYNTAX_WALK_H

#include "compiler/syntax/ast.h"

typedef struct MsVisitor {
  void *ctx;
  void (*block)(void *ctx, MsStmts body); /* every non-empty statement list, before its statements */
  void (*stmt)(void *ctx, const MsStmt *stmt);
  bool (*enter_stmt)(void *ctx, const MsStmt *stmt); /* return true to skip default child walk */
  void (*expr)(void *ctx, const MsExpr *expr);
  bool (*enter_expr)(void *ctx, const MsExpr *expr); /* return true to skip children and leave_expr */
  void (*leave_expr)(void *ctx, const MsExpr *expr); /* after the children, arm bodies included */
  void (*params)(void *ctx, MsParams params);        /* parameter lists and enum payloads when set */
} MsVisitor;

void ms_walk_decl(const MsVisitor *v, const MsDecl *decl);
void ms_walk_callable(const MsVisitor *v, MsParams params, MsStmts body);
void ms_walk_block(const MsVisitor *v, MsStmts body);
void ms_walk_stmt(const MsVisitor *v, const MsStmt *stmt);
/* Calls `each` with what a `return` hands back: its value, or for `return match ...` each arm value, as a `return` in the arm would. */
void ms_each_returned(const MsExpr *value, void (*each)(void *ctx, const MsExpr *value), void *ctx);
void ms_walk_expr(const MsVisitor *v, const MsExpr *expr);
void ms_walk_pattern(const MsPattern *pattern, void (*on_name)(void *ctx, const MsPattern *name), void *ctx);

/* The position where the written expression starts: the leftmost operand of a member, index, binary
 * or call chain (an expression's own position is its operator or its call). */
MsPos ms_expr_start(const MsExpr *e);

#endif
