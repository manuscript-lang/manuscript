/* compiler/own/places.c: which borrowing calls name a real part of their held arguments (a place).
 *
 * A `&T` result is a place when every return path of the callee gives a field path of a held parameter, or
 * another place call on held parameters. A result an extern builds (a view of a map's keys, a slice) has no
 * part behind it and is not a place. The answer is read from the callee's definition, behind this one
 * predicate, until signatures say it (issue 8750). */
#include "compiler/own/own_internal.h"
#include "compiler/syntax/walk.h"

typedef struct Seen { const MsFunc *func; const struct Seen *outer; } Seen;
typedef struct Returns { const MsCheckProgram *program; const MsFacts *facts; const Seen *seen; uint32_t lambdas, total, places; } Returns;

static bool place_call(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call, const Seen *seen);

/* A field path of a parameter, or a place call whose held arguments are such paths. A `&` result is checked to
 * be a part of a `hold` argument on every path (result_borrows.c), so a parameter root is a held one. */
static bool place_expr(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *expr, const Seen *seen) {
  const MsRef *ref = expr->kind == MS_E_MEMBER || expr->kind == MS_E_NAME ? ms_facts_ref(facts, expr->id) : NULL;
  if (expr->kind == MS_E_NAME) return ref != NULL && ref->kind == MS_REF_PARAM;
  if (expr->kind == MS_E_MEMBER) return ref != NULL && ref->kind == MS_REF_FIELD && place_expr(program, facts, expr->u.member.left, seen);
  return expr->kind == MS_E_CALL && place_call(program, facts, expr, seen);
}

static void note_return(void *ctx, const MsStmt *stmt) {
  Returns *r = ctx;
  if (stmt->kind != MS_S_RETURN || r->lambdas != 0) return;
  r->total++;
  if (stmt->u.expr != NULL && place_expr(r->program, r->facts, stmt->u.expr, r->seen)) r->places++;
}
static void enter_lambda(void *ctx, const MsExpr *e) { ((Returns *)ctx)->lambdas += e->kind == MS_E_LAMBDA ? 1u : 0u; }
static void leave_lambda(void *ctx, const MsExpr *e) { ((Returns *)ctx)->lambdas -= e->kind == MS_E_LAMBDA ? 1u : 0u; }

static bool place_call(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call, const Seen *seen) {
  const MsCall *fact = ms_facts_call(facts, call->id);
  if (fact == NULL || !ms_own_is_fn_or_method(fact->callee.kind) || fact->callee.decl.module >= program->modules.len) return false;
  const MsFunc *func = ms_own_find_func(program, &fact->callee);
  if (func == NULL || func->external || func->bodiless || func->deferred || func->result == NULL || !func->result->is_ref) return false;
  for (const Seen *at = seen; at != NULL; at = at->outer) if (at->func == func) return false;
  const Seen here = {func, seen};
  Returns r = {program, &program->modules.ptr[fact->callee.decl.module].facts, &here, 0, 0, 0};
  ms_walk_block(&(const MsVisitor){.ctx = &r, .stmt = note_return, .expr = enter_lambda, .leave_expr = leave_lambda}, func->body);
  return r.total != 0 && r.total == r.places;
}

bool ms_own_call_is_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  return call != NULL && call->kind == MS_E_CALL && place_call(program, facts, call, NULL);
}
