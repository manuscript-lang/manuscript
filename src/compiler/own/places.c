/* compiler/own/places.c: which borrowing calls give the address of a part of their held arguments (a place).
 *
 * The answer is read from the callee's signature alone: a function, method or interface operation whose written
 * result is `&T` or `&T?` returns the address of a part of a `hold` argument (null for `null`), and its own
 * body check (result_borrows.c) proves that on every path. A declaration with no Manuscript body (`extern`,
 * `{ ... }`), a `&T!` result and a call through a function value still carry the part by value. */
#include "compiler/own/own_internal.h"
#include "compiler/syntax/walk.h"

/* Text, bytes and interface values are views by nature: a `String` or `Bytes` value is a pointer and a length, and
 * a borrowed one may name a range of another (`trim`, `view`); a borrowed interface value is a pointer to the
 * value behind it and its method table, made where a value is seen as the interface. So a result written
 * `&String`, `&Bytes` or `&I` is that view, by value: it holds the address, and is not itself kept at one. */
static bool is_view(const MsCheckProgram *program, MsTy declared, const MsTypeRef *part) {
  if (ms_own_type_named(program, part, "String") || ms_own_type_named(program, part, "Bytes")) return true;
  if (declared == MS_TY_NONE || ms_ty_kind(&program->types, declared) != MS_TY_FUNCTION) return false;
  const MsTy result = ms_ty_result(&program->types, declared);
  return ms_ty_kind(&program->types, ms_ty_is(&program->types, result, MS_BUILTIN_Nullable) ? ms_ty_unwrap_nullable(&program->types, result) : result) == MS_TY_CONTRACT;
}

MsPlaceResult ms_own_written_place(const MsCheckProgram *program, MsTy declared, const MsTypeRef *result) {
  if (result == NULL) return MS_PLACE_NONE;
  if (result->is_ref) return is_view(program, declared, result) ? MS_PLACE_NONE : MS_PLACE_PART;
  return result->kind == MS_TYPE_NAMED && result->args.len == 1 && result->args.ptr[0]->is_ref && ms_own_type_named(program, result, "Nullable") &&
         !is_view(program, declared, result->args.ptr[0]) ? MS_PLACE_NULLABLE : MS_PLACE_NONE;
}

/* The declared type of the function or method at `node`. */
static MsTy declared_type(const MsCheckProgram *program, uint32_t module, uint32_t node) {
  const MsMethodEntry *method = ms_check_method_at(program, module, node);
  if (method != NULL) return method->ty;
  if (program->decl_symbols == NULL || module >= program->decl_modules_len || node >= program->decl_base[module + 1] - program->decl_base[module]) return MS_TY_NONE;
  const MsSymbolId symbol = program->decl_symbols[program->decl_base[module] + node];
  return symbol != 0 && symbol < program->symbols.len ? program->symbols.ptr[symbol].ty : MS_TY_NONE;
}

MsPlaceResult ms_own_place_result(const MsCheckProgram *program, uint32_t module, uint32_t node, const MsFunc *func) {
  if (func == NULL || !ms_func_has_body(func)) return MS_PLACE_NONE;
  return ms_own_written_place(program, declared_type(program, module, node), func->result);
}

MsPlaceResult ms_own_call_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  if (call == NULL || call->kind != MS_E_CALL) return MS_PLACE_NONE;
  const MsCall *fact = ms_facts_call(facts, call->id);
  if (fact == NULL) return MS_PLACE_NONE;
  if (fact->callee.kind == MS_REF_OPERATION) {
    /* An interface operation has no body to ask: every type that has it follows its signature. */
    const MsFunc *op = ms_own_operation_func(program, &fact->callee);
    return op != NULL ? ms_own_written_place(program, fact->callee_ty, op->result) : MS_PLACE_NONE;
  }
  if (!ms_own_is_fn_or_method(fact->callee.kind) || fact->callee.decl.module >= program->modules.len) return MS_PLACE_NONE;
  return ms_own_place_result(program, fact->callee.decl.module, fact->callee.decl.node, ms_own_find_func(program, &fact->callee));
}

bool ms_own_call_is_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  return ms_own_call_place(program, facts, call) == MS_PLACE_PART;
}

typedef struct WholeReturn {
  const MsFacts *facts;
  uint32_t returns, params, local, npayloads, payload_returns;
  bool same;
  MsName payloads[8];
  const MsExpr *receiver;
} WholeReturn;

static void note_payload_match(void *ctx, const MsExpr *expr) {
  WholeReturn *c = ctx;
  const MsRef *ref = expr->kind == MS_E_MATCH && expr->u.match.scrutinee->kind == MS_E_NAME ? ms_facts_ref(c->facts, expr->u.match.scrutinee->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_PARAM || ref->local != 0 || c->receiver != NULL) return;
  c->receiver = expr->u.match.scrutinee;
  for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) {
    for (uint32_t b = 0; b < expr->u.match.arms.ptr[arm]->bindings.len && c->npayloads < 8; b++) c->payloads[c->npayloads++] = expr->u.match.arms.ptr[arm]->bindings.ptr[b].name;
  }
}

static void count_whole_return(void *ctx, const MsExpr *value) {
  WholeReturn *c = ctx;
  c->returns++;
  const MsRef *ref = value->kind == MS_E_NAME ? ms_facts_ref(c->facts, value->id) : NULL;
  if (ref != NULL && ref->kind == MS_REF_LOCAL) {
    for (uint32_t at = 0; at < c->npayloads; at++) c->payload_returns += c->payloads[at] == value->u.sym ? 1u : 0u;
  }
  if (ref != NULL && ref->kind == MS_REF_PARAM) { c->same = c->params == 0 || c->local == ref->local; c->local = ref->local; c->params++; }
}

static void count_whole_returns(void *ctx, const MsStmt *stmt) {
  if (stmt->kind == MS_S_RETURN) ms_each_returned(stmt->u.expr, count_whole_return, ctx);
}

/* What a call's callee hands back, read from its `return`s: `whole` when each returns the same parameter (`local`),
 * `payload` when a method returns only what a `match` on its receiver binds. */
bool ms_own_call_answers(const MsCheckProgram *program, const MsCall *call, bool *whole, bool *payload, uint32_t *local) {
  *whole = *payload = false;
  if (call == NULL || (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD)) return false;
  const MsFunc *callee = ms_own_find_func(program, &call->callee);
  if (callee == NULL || callee->bodiless || callee->external) return false;
  WholeReturn c = {.facts = &program->modules.ptr[call->callee.decl.module].facts, .same = true};
  ms_walk_block(&(const MsVisitor){.ctx = &c, .stmt = count_whole_returns, .expr = note_payload_match}, callee->body);
  *whole = c.returns != 0 && c.returns == c.params && c.same;
  *payload = c.returns != 0 && c.returns == c.payload_returns && call->callee.kind == MS_REF_METHOD;
  *local = c.local;
  return *whole || *payload;
}

/* Whether `call` answers the payload of a receiver named at its last use: the result takes the payload out of the
 * dying receiver and owns it, so nothing is borrowed. */
bool ms_own_call_takes_receiver(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  bool whole = false, payload = false;
  uint32_t local = 0;
  const MsExpr *callee = call != NULL && call->kind == MS_E_CALL ? call->u.call.callee : NULL;
  const MsExpr *recv = callee != NULL && callee->kind == MS_E_MEMBER ? callee->u.member.left : NULL;
  if (recv == NULL || recv->kind != MS_E_NAME) return false;
  const MsRef *ref = ms_facts_ref(facts, recv->id);
  const bool dies = ms_facts_use(facts, recv->id) == MS_USE_MOVE || (facts->last != NULL && facts->last[recv->id] != 0);
  return ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM) && dies &&
         ms_own_call_answers(program, ms_facts_call(facts, call->id), &whole, &payload, &local) && payload && !whole;
}

/* The first step of the place `place` that reads through a stored borrow (`holder.big`, `refs[0]`), or NULL. A
 * stored borrow only reads what it points at, so a change that reaches through one is refused. `whole` counts
 * `place` itself, for a change made in place; an assignment to it replaces the borrow instead. */
const MsExpr *ms_own_through_stored_borrow(const MsFacts *facts, const MsExpr *place, bool whole) {
  for (const MsExpr *at = place; at != NULL;) {
    if ((whole || at != place) && ms_facts_conversion_of(facts, at->id, MS_CONV_DEREF) != NULL) return at;
    MsExpr *left = NULL, *index = NULL;
    if (at->kind == MS_E_MEMBER) at = at->u.member.left;
    else if (ms_expr_index(at, &left, &index)) at = left;
    else break;
  }
  return NULL;
}

typedef struct Span { uint32_t from, to; bool found; } Span;

static void span_reach(void *ctx, const MsExpr *expr) { Span *span = ctx; if (expr->pos.offset > span->to) span->to = expr->pos.offset; }
static void span_reach_stmt(void *ctx, const MsStmt *stmt) { Span *span = ctx; if (stmt->pos.offset > span->to) span->to = stmt->pos.offset; }

static void span_loop(void *ctx, const MsStmt *stmt) {
  Span *span = ctx;
  if (span->found || (stmt->kind != MS_S_FOR && stmt->kind != MS_S_WHILE) || stmt->pos.offset > span->from) return;
  Span reach = {.to = 0};
  ms_walk_stmt(&(MsVisitor){.ctx = &reach, .stmt = span_reach_stmt, .expr = span_reach}, stmt);
  span->found = reach.to >= span->to;
}

bool ms_own_loop_holds(MsStmts body, uint32_t from, uint32_t to) {
  Span span = {.from = from, .to = to};
  ms_walk_block(&(MsVisitor){.ctx = &span, .stmt = span_loop}, body);
  return span.found;
}

/* `p` when `value` is `p.read()` of a C struct through a named `Ptr` or `ConstPtr`: the binding borrows C memory. */
const MsExpr *ms_own_c_read_pointer(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *value) {
  const MsExpr *callee = value->kind == MS_E_CALL ? value->u.call.callee : NULL;
  if (callee == NULL || callee->kind != MS_E_MEMBER || !ms_own_is_name(callee->u.member.left) ||
      !ms_span_is_text(ms_names_span(program->names, callee->u.member.name), "read") ||
      ms_ty_kind(&program->types, ms_facts_type(facts, value->id)) != MS_TY_TYPE) {
    return NULL;
  }
  MsTy pointer = ms_facts_type(facts, callee->u.member.left->id);
  if (ms_ty_is(&program->types, pointer, MS_BUILTIN_Nullable)) pointer = ms_ty_args(&program->types, pointer)[0];
  return ms_ty_is(&program->types, pointer, MS_BUILTIN_Ptr) || ms_ty_is(&program->types, pointer, MS_BUILTIN_ConstPtr)
             ? callee->u.member.left : NULL;
}

/* Whether `value` names a place rather than building a value that holds borrows (`text.split("\n")`). */
bool ms_own_names_place(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *value) {
  value = value != NULL ? ms_own_strip_try(value) : NULL;
  if (value == NULL) return false;
  MsExpr *left = NULL, *index = NULL;
  if (value->kind == MS_E_NAME || value->kind == MS_E_MEMBER || ms_expr_index(value, &left, &index)) return true;
  return value->kind == MS_E_CALL && ms_own_call_is_place(program, facts, value);
}
