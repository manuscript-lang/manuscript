/* compiler/own/result_borrows.c: result-borrow masks, mixed return reporting, and borrowed error relays. */
#include "base/alloc.h"
#include "compiler/check/properties.h"
#include "compiler/own/own_internal.h"
#include "compiler/syntax/walk.h"

/* ---- result-borrow masks & mixed returns ---- */

typedef struct Returns { MsExprPtrList values; uint32_t lambdas; } Returns;

static void push_return(void *ctx, const MsExpr *value) { ms_expr_ptr_list_push(&((Returns *)ctx)->values, value); }
static void collect_return(void *ctx, const MsStmt *stmt) {
  Returns *r = ctx;
  if (stmt->kind == MS_S_RETURN && r->lambdas == 0) ms_each_returned(stmt->u.expr, push_return, r);
}
static void enter_lambda(void *ctx, const MsExpr *e) { ((Returns *)ctx)->lambdas += e->kind == MS_E_LAMBDA ? 1u : 0u; }
static void leave_lambda(void *ctx, const MsExpr *e) { ((Returns *)ctx)->lambdas -= e->kind == MS_E_LAMBDA ? 1u : 0u; }

typedef struct Reach { uint64_t mask; bool owned; } Reach;
MS_LIST_DEFINE(ReachList, reach_list, Reach)
typedef struct View { uint32_t local; const MsExpr *source; } View;
MS_LIST_DEFINE(ViewList, view_list, View)

typedef struct Pass {
  ViewList views;
  uint32_t depth, self_module;
  MsCheckProgram *program;
  MsClassifier *classes;
  const MsFacts *facts;
  bool method, look_receiver;
  MsName self_name;
  const MsExpr *lambda;
  MsBindIdList captures;
  const MsTy *written;
} Pass;

static Reach join(Reach l, Reach r) { return (Reach){.mask = l.mask | r.mask, .owned = l.owned || r.owned}; }
static const Reach NEUTRAL = {0, false}, OWNED = {0, true};
#define CAPTURED (UINT64_C(1) << 62)

static Reach classify(Pass *pass, const MsExpr *expr);

static int position_of(const Pass *pass, const MsExpr *name) {
  uint32_t local = 0;
  if (!ms_own_is_param(pass->facts, name->id, &local)) return -1;
  if (pass->method && name->u.sym == pass->self_name) return 0;
  const MsParams *own = pass->lambda != NULL ? &pass->lambda->u.lambda.params : NULL;
  if (own != NULL && (local >= own->len || own->ptr[local]->name != name->u.sym)) return -1;
  const uint32_t pos = local + (pass->method ? 1u : 0u);
  return pos < 62 ? (int)pos : -1;
}

static void add_view(Pass *pass, uint32_t local, const MsExpr *source) { view_list_push(&pass->views, (View){local, source}); }

static bool stored_as_borrow(const Pass *pass, const MsExpr *expr) {
  return ms_facts_conversion_of(pass->facts, expr->id, MS_CONV_REF) != NULL;
}

/* Whether `expr` is stored as a borrow or is a value that holds borrows: what stores it borrows what it does. */
static bool holds_borrows(const Pass *pass, const MsExpr *expr) {
  const MsTy ty = ms_facts_type(pass->facts, expr->id);
  return stored_as_borrow(pass, expr) || (ty != MS_TY_NONE && ms_own_look_record(pass->program, ty));
}

static bool is_element(const Pass *pass, const MsExpr *expr, const MsExpr **container) {
  MsExpr *base = NULL, *pos = NULL;
  if (!ms_expr_index(expr, &base, &pos)) return false;
  const MsTy ty = ms_facts_type(pass->facts, base->id);
  *container = base;
  return ms_ty_is(&pass->program->types, ty, MS_BUILTIN_List) || ms_ty_is(&pass->program->types, ty, MS_BUILTIN_Map);
}

static void view_stmt(void *ctx, const MsStmt *stmt) {
  Pass *pass = ctx;
  const MsExpr *dummy = NULL;
  uint32_t local = 0;
  if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.binding->kind == MS_P_NAME) {
    if (ms_own_is_local(pass->facts, stmt->u.branch.binding->id, &local)) add_view(pass, local, stmt->u.branch.cond);
  } else if (stmt->kind == MS_S_FOR && (stmt->u.each.iter->kind == MS_E_NAME || stmt->u.each.iter->kind == MS_E_MEMBER)) {
    if (ms_own_is_local(pass->facts, stmt->id, &local)) add_view(pass, local, stmt->u.each.iter);
  } else if (stmt->kind == MS_S_BIND && !stmt->u.bind.is_mutable && stmt->u.bind.pattern->kind == MS_P_NAME &&
             (stmt->u.bind.value->kind == MS_E_NAME || stmt->u.bind.value->kind == MS_E_MEMBER ||
              is_element(pass, stmt->u.bind.value, &dummy) ||
              stmt->u.bind.value->kind == MS_E_CALL || ms_own_is_try(stmt->u.bind.value)) &&
             !(stmt->u.bind.value->kind == MS_E_MEMBER && ms_facts_use(pass->facts, stmt->u.bind.value->id) == MS_USE_MOVE)) {
    if (ms_own_is_local(pass->facts, stmt->u.bind.pattern->id, &local)) add_view(pass, local, stmt->u.bind.value);
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.value != NULL && holds_borrows(pass, stmt->u.bind.value)) {
    /* A local that holds borrows reaches what every value stored in it reaches. */
    if (ms_own_is_local(pass->facts, stmt->u.bind.pattern->id, &local)) add_view(pass, local, stmt->u.bind.value);
  } else if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.value != NULL && holds_borrows(pass, stmt->u.assign.value)) {
    const MsExpr *root = stmt->u.assign.member_target && stmt->u.assign.target != NULL ? ms_own_place_root(stmt->u.assign.target, NULL) : NULL;
    if (stmt->u.assign.member_target ? ms_own_is_name(root) && ms_own_is_local(pass->facts, root->id, &local) : ms_own_is_local(pass->facts, stmt->id, &local)) {
      add_view(pass, local, stmt->u.assign.value);
    }
  }
}

static void view_expr(void *ctx, const MsExpr *expr) {
  Pass *pass = ctx;
  const MsExpr *recv = ms_own_call_receiver(expr);
  const MsCall *fact = recv != NULL ? ms_facts_call(pass->facts, expr->id) : NULL;
  uint32_t local = 0;
  if (fact != NULL && ms_own_is_name(recv) && ms_own_is_local(pass->facts, recv->id, &local)) {
    for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
      const MsExpr *value = expr->u.call.args.ptr[i].value;
      const MsCallArg *arg = ms_own_call_arg_for(fact, value, NULL);
      if (arg != NULL && (arg->flags & MS_PARAM_MOVE) != 0 &&
          ms_own_look_record(pass->program, ms_facts_type(pass->facts, value->id))) {
        add_view(pass, local, value);
      }
    }
  }
  /* A local passed as a `var` argument that can hold borrows keeps the ones the call hands it. */
  const MsCall *made = expr->kind == MS_E_CALL ? ms_facts_call(pass->facts, expr->id) : NULL;
  for (uint32_t at = 0; made != NULL && at < made->arg_count; at++) {
    const MsExpr *place = (made->args[at].flags & MS_PARAM_VAR) != 0 ? ms_own_call_arg_expr(expr, &made->args[at], NULL) : NULL;
    const MsExpr *root = place != NULL ? ms_own_place_root(place, NULL) : NULL;
    if (!ms_own_is_name(root) || !ms_own_is_local(pass->facts, root->id, &local) ||
        !ms_own_look_record(pass->program, ms_facts_type(pass->facts, place->id))) continue;
    for (uint32_t other = 0; other < made->arg_count; other++) {
      const MsExpr *given = other != at && (made->args[other].flags & MS_PARAM_VAR) == 0 ? ms_own_call_arg_expr(expr, &made->args[other], NULL) : NULL;
      if (given != NULL && (stored_as_borrow(pass, given) || (made->args[other].flags & MS_PARAM_HOLD) != 0)) add_view(pass, local, given);
    }
  }
  for (uint32_t arm = 0; expr->kind == MS_E_MATCH && arm < expr->u.match.arms.len; arm++) {
    const MsArm *one = expr->u.match.arms.ptr[arm];
    const MsRef *bound = ms_facts_ref(pass->facts, one->id);
    for (uint32_t at = 0; bound != NULL && bound->kind == MS_REF_CASE && at < one->bindings.len; at++) {
      add_view(pass, bound->local + at, expr->u.match.scrutinee);
    }
  }
}

static bool captured(const Pass *pass, const MsExpr *name) {
  uint32_t binding = 0;
  return pass->lambda != NULL && ms_own_is_name(name) && ms_bind_of(pass->facts, name->id, &binding) &&
         ms_bind_id_list_contains(&pass->captures, binding) &&
         !ms_own_look_record(pass->program, ms_facts_type(pass->facts, name->id));
}

static Reach classify_place(Pass *pass, const MsExpr *expr) {
  const MsExpr *root = expr;
  for (;;) {
    const MsExpr *container = NULL;
    if (root->kind == MS_E_MEMBER) root = root->u.member.left;
    else if (is_element(pass, root, &container)) root = container;
    else break;
  }
  if (!ms_own_is_name(root)) return OWNED;
  const MsRef *ref = ms_facts_ref(pass->facts, root->id);
  if (ref != NULL && ref->kind != MS_REF_PARAM && ref->kind != MS_REF_LOCAL) return NEUTRAL;
  if (root != expr && captured(pass, root)) return (Reach){.mask = CAPTURED, .owned = false};
  if (ref != NULL && ref->kind == MS_REF_LOCAL) {
    Reach joined = NEUTRAL;
    bool viewed = false;
    for (size_t i = 0; i < pass->views.len; i++) {
      if (pass->views.ptr[i].local == ref->local && pass->depth < 8) {
        pass->depth++;
        joined = join(joined, classify(pass, pass->views.ptr[i].source));
        pass->depth--;
        viewed = true;
      }
    }
    /* A local that holds borrows is a new value: it reaches only what was stored in it. */
    const MsTy held = ms_facts_type(pass->facts, root->id);
    return viewed || (root == expr && held != MS_TY_NONE && ms_own_look_record(pass->program, held)) ? joined : OWNED;
  }
  const int pos = position_of(pass, root);
  return pos < 0 ? OWNED : (Reach){.mask = UINT64_C(1) << pos, .owned = false};
}

static Reach classify_call(Pass *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL) return OWNED;
  const MsRefKind kind = fact->callee.kind;
  if (kind == MS_REF_CASE) {
    const MsTyTable *types = &pass->program->types;
    const MsTy made = ms_facts_type(pass->facts, call->id);
    if (made == MS_TY_NONE || (!ms_ty_is(types, made, MS_BUILTIN_Nullable) && !ms_ty_is(types, made, MS_BUILTIN_Result))) {
      return OWNED;
    }
  }
  const bool fn_value = kind != MS_REF_CASE && !ms_own_is_value_ref(kind) &&
                        ms_own_fn_returns_ref(&pass->program->types, fact->callee_ty);
  if (kind != MS_REF_CASE && !ms_own_is_value_ref(kind) && !fn_value) return OWNED;
  const MsExpr *callee = call->u.call.callee;
  const bool receiver = callee->kind == MS_E_MEMBER && !ms_ref_is_namespace_target(&fact->callee) && kind != MS_REF_CASE && !fn_value;
  Reach out = NEUTRAL;
  uint32_t position = 0;
  /* A value that holds borrows hands them on to a result that can hold borrows, whatever the signature says. */
  const MsTy made = ms_facts_type(pass->facts, call->id);
  const bool carries = made != MS_TY_NONE && ms_own_look_record(pass->program, made);
  if (receiver) {
    const MsExpr *self = callee->u.member.left;
    if (kind == MS_REF_CASE || ms_own_call_borrows(pass->program, fact, 0) || (carries && holds_borrows(pass, self))) out = join(out, classify(pass, self));
    position = 1;
  }
  for (uint32_t i = 0; i < call->u.call.args.len; i++, position++) {
    const MsExpr *value = call->u.call.args.ptr[i].value;
    if (kind == MS_REF_CASE || ms_own_call_borrows(pass->program, fact, position) || (carries && holds_borrows(pass, value))) out = join(out, classify(pass, value));
  }
  if (out.mask != 0 || out.owned) return out;
  /* A call that borrows nothing answers a new value; one that only holds borrows reaches nothing yet. */
  return carries ? NEUTRAL : OWNED;
}

static Reach classify(Pass *pass, const MsExpr *expr) {
  if (!ms_class_owns_memory(pass->facts, pass->classes, expr) && !stored_as_borrow(pass, expr)) return NEUTRAL;
  if ((expr->kind == MS_E_LIST || expr->kind == MS_E_MAP) && holds_borrows(pass, expr) && !stored_as_borrow(pass, expr)) {
    Reach out = NEUTRAL; /* a new collection of borrows reaches what its items reach */
    for (uint32_t i = 0; expr->kind == MS_E_LIST && i < expr->u.list.len; i++) out = join(out, classify(pass, expr->u.list.ptr[i]));
    for (uint32_t i = 0; expr->kind == MS_E_MAP && i < expr->u.map.len; i++) {
      out = join(out, join(classify(pass, expr->u.map.ptr[i].key), classify(pass, expr->u.map.ptr[i].value)));
    }
    return out;
  }
  if (expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER) return classify_place(pass, expr);
  if (ms_own_is_try(expr)) return classify(pass, expr->u.bin.left);
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR &&
      ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, expr->u.bin.left->id), MS_BUILTIN_Nullable)) {
    const MsExpr *fallback = expr->u.bin.right;
    const Reach payload = classify(pass, expr->u.bin.left);
    return (fallback->kind == MS_E_NAME || fallback->kind == MS_E_MEMBER) && expr->u.bin.left->kind == MS_E_CALL &&
                   payload.mask != 0
               ? join(payload, classify(pass, fallback))
               : payload;
  }
  const MsExpr *container = NULL;
  if (is_element(pass, expr, &container)) {
    return captured(pass, container) ? (Reach){.mask = CAPTURED, .owned = false} : classify(pass, container);
  }
  return expr->kind == MS_E_CALL ? classify_call(pass, expr) : OWNED;
}

typedef struct Reached { Reach all; const MsExpr *borrowed, *fresh; bool known, mixed; } Reached;
enum { CASE_OK = 1, CASE_ERROR = 2, CASE_ALL = 3 };

static uint32_t case_of(const Pass *pass, const MsExpr *value) {
  const MsExpr *callee = value->kind == MS_E_CALL ? value->u.call.callee : NULL;
  if (!ms_own_is_name(callee)) return CASE_ALL;
  const MsSpan name = ms_names_span(pass->program->names, callee->u.sym);
  return ms_span_is_text(name, "ok") ? CASE_OK : ms_span_is_text(name, "error") ? CASE_ERROR : CASE_ALL;
}

static uint64_t moved_positions(const Pass *pass, MsParams params) {
  uint64_t mask = 0;
  for (uint32_t i = 0; i < params.len; i++) {
    const uint32_t pos = i + (pass->method ? 1u : 0u);
    if (params.ptr[i]->moving && pos < 63) mask |= UINT64_C(1) << pos;
  }
  return mask;
}

static uint64_t function_positions(const Pass *pass, MsParams params) {
  uint64_t mask = 0;
  for (uint32_t i = 0; i < params.len; i++) {
    const uint32_t pos = i + (pass->method ? 1u : 0u);
    const MsTy ty = ms_facts_type(pass->facts, params.ptr[i]->id);
    if (pos < 63 && ty != MS_TY_NONE && ms_ty_kind(&pass->program->types, ty) == MS_TY_FUNCTION) mask |= UINT64_C(1) << pos;
  }
  return mask;
}

static MsExprPtrList collect_returns(Pass *pass, MsParams params, MsStmts body) {
  pass->views.len = 0;
  pass->depth = 0;
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = view_stmt, .expr = view_expr}, params, body);
  Returns returns = {0};
  ms_walk_block(&(MsVisitor){.ctx = &returns, .stmt = collect_return, .expr = enter_lambda, .leave_expr = leave_lambda}, body);
  return returns.values;
}

static Reached reached_by(Pass *pass, MsParams params, const MsExprPtrList *values, MsTy result) {
  Reached out = {.all = NEUTRAL, .known = values->len != 0};
  ReachList reaches = {0};
  for (size_t i = 0; out.known && i < values->len; i++) {
    const Reach r = classify(pass, values->ptr[i]);
    reach_list_push(&reaches, r);
    out.all = join(out.all, r);
    out.mixed = out.mixed || (r.owned && r.mask != 0);
  }
  const uint64_t owned_params = moved_positions(pass, params);
  const bool view_result = result != MS_TY_NONE && ms_ty_kind(&pass->program->types, result) == MS_TY_CONTRACT;
  for (size_t fresh = 0; out.known && !view_result && fresh < values->len && out.fresh == NULL; fresh++) {
    if (!reaches.ptr[fresh].owned || reaches.ptr[fresh].mask != 0) continue;
    for (size_t borrowed = 0; borrowed < values->len; borrowed++) {
      if (result != MS_TY_NONE && ms_facts_type(pass->facts, values->ptr[borrowed]->id) != result) continue;
      if ((reaches.ptr[borrowed].mask & ~owned_params) != 0 &&
          (case_of(pass, values->ptr[fresh]) & case_of(pass, values->ptr[borrowed])) != 0) {
        out.fresh = values->ptr[fresh];
        out.borrowed = values->ptr[borrowed];
        break;
      }
    }
  }
  reach_list_free(&reaches);
  return out;
}

static MsTy written_type(const Pass *pass, const MsTypeRef *ref) {
  return ref != NULL && ref->id < pass->facts->node_count ? pass->written[ref->id] : MS_TY_NONE;
}

static bool ref_result(const Pass *pass, const MsTypeRef *t) {
  if (t == NULL) return false;
  if (t->is_ref || (pass->written != NULL && ms_own_look_record(pass->program, written_type(pass, t)))) return true;
  return t->args.len >= 1 && (ms_own_type_named(pass->program, t, "Nullable") || ms_own_type_named(pass->program, t, "Result")) &&
         ref_result(pass, t->args.ptr[0]);
}

static bool receiver_flows(const MsFunc *func, const MsMethod *method) {
  for (uint32_t i = 0; i < method->receiver_args.len; i++) {
    if (ms_own_writes_name(func->result, method->receiver_args.ptr[i]->name)) return true;
  }
  return false;
}

static uint64_t declared_mask(const Pass *pass, const MsFunc *func, const MsMethod *method) {
  const bool receiver_holds = method != NULL && (method->holding || (pass->look_receiver && ref_result(pass, func->result)));
  uint64_t mask = receiver_holds && pass->method ? UINT64_C(1) : 0;
  uint64_t flows = (method != NULL && method->consuming && receiver_flows(func, method)) ? UINT64_C(1) : 0;
  for (uint32_t i = 0; i < func->params.len; i++) {
    const uint32_t pos = i + (pass->method ? 1u : 0u);
    if (pos < 63 && func->params.ptr[i]->holding) mask |= UINT64_C(1) << pos;
  }
  const MsTypeRef *result = func->result;
  const bool bare = result != NULL && result->kind == MS_TYPE_NAMED && result->args.len == 0 && !result->is_ref;
  return mask | flows | ((flows != 0 && bare) || ref_result(pass, result) ? MS_RESULT_BORROWED : 0);
}

static bool holds_interface(const MsTyTable *types, MsTy ty) {
  if (ms_ty_kind(types, ty) == MS_TY_CONTRACT) return true;
  for (size_t i = 0; i < ms_ty_arg_count(types, ty); i++) if (holds_interface(types, ms_ty_args(types, ty)[i])) return true;
  return false;
}

static void report_declared(Pass *pass, uint32_t module, MsPos pos, const MsFunc *func, const MsMethod *method,
                            const Reached *found) {
  const MsParams params = func->params;
  const uint64_t declared = declared_mask(pass, func, method), holds = declared & ~MS_RESULT_BORROWED;
  /* A result that holds borrows without being one (`List[&T]`, a record with a `&` field) is a new value. */
  const MsTypeRef *made = func->result;
  const bool wraps = made != NULL && (ms_own_type_named(pass->program, made, "Nullable") || ms_own_type_named(pass->program, made, "Result"));
  const bool carries = made != NULL && !made->is_ref && !(wraps && ms_own_written_ok_is_ref(pass->program, made));
  if ((declared & MS_RESULT_BORROWED) != 0 && holds == 0 && !(carries && found->known && found->all.mask == 0)) {
    ms_own_reportf(pass->program, module, pos, MS_CHECK_TYPE, "a `&` result points into an argument; mark that argument `hold`, or return an owned value");
    return;
  }
  const Reached reached = *found;
  if (!reached.known) return;
  const uint64_t moved = moved_positions(pass, params) | (method != NULL && method->consuming ? UINT64_C(1) : 0);
  const uint64_t used = reached.all.mask & ~moved & ~function_positions(pass, params) & ~MS_RESULT_BORROWED;
  for (uint32_t position = 0; position < 63; position++) {
    if (!ms_own_bit(used, position) || ms_own_bit(holds, position)) continue;
    const bool is_self = pass->method && position == 0;
    MsSpan param_name = ms_span_of_text("self");
    if (!is_self) {
      const uint32_t index = position - (pass->method ? 1u : 0u);
      if (index >= params.len) return;
      param_name = ms_names_span(pass->program->names, params.ptr[index]->name);
    }
    ms_own_reportf(pass->program, module, pos, MS_CHECK_TYPE,
                   "the result is a part of `%S`, so the signature must say `hold` for it; write `hold` before it and `&` before the result type so the caller borrows it, or build a new value",
                   param_name);
    return;
  }
  if ((declared & MS_RESULT_BORROWED) == 0 && (used & holds) != 0 &&
      !holds_interface(&pass->program->types, written_type(pass, func->result))) {
    ms_own_reportf(pass->program, module, pos, MS_CHECK_TYPE,
                   "the result is a part of a `hold` argument but its type is an owned value; write `&` before the "
                   "result type to return the part as a borrow, or build a new value");
    return;
  }
  if ((declared & MS_RESULT_BORROWED) != 0 && used == 0 && !reached.all.owned) return;
  if ((declared & MS_RESULT_BORROWED) != 0 && reached.mixed && (used & holds) != 0) {
    ms_own_reportf(pass->program, module, pos, MS_CHECK_TYPE,
                   "a `&` result must be a part of a `hold` argument, but this body also puts a value it owns "
                   "into the result; keep only parts of the held argument in the result, or return a new value built from them");
    return;
  }
  if ((declared & MS_RESULT_BORROWED) != 0 && carries && reached.all.owned) {
    ms_own_reportf(pass->program, module, pos, MS_CHECK_TYPE,
                   "the result keeps a borrow of a value this function owns, and that value is gone when the function returns; "
                   "borrow from a `hold` parameter, or return values the result owns");
    return;
  }
  if ((declared & MS_RESULT_BORROWED) != 0 && (used & holds) == 0) {
    ms_own_reportf(pass->program, module, pos, MS_CHECK_TYPE,
                   "a `&` result must be a part of a `hold` argument, but this body returns a new value; "
                   "remove the `&` or return a part of the held argument");
  }
}

static bool report_mixed(Pass *pass, uint32_t module, MsNode node, Reached reached) {
  if (!reached.known || reached.borrowed == NULL || reached.fresh == NULL) return false;
  ms_own_reportf(pass->program, module, reached.fresh->pos, MS_CHECK_TYPE,
                 "this function returns a reference into its arguments at %u:%u but a new value here; return "
                 "a new value on every path, or a borrow on every path (`&` result)",
                 reached.borrowed->pos.line, reached.borrowed->pos.column);
  if (node < pass->facts->node_count) pass->facts->result_borrows[node] = 0;
  return true;
}

static void report_lambda(void *ctx, const MsExpr *expr) {
  Pass *pass = ctx;
  const MsTyTable *types = &pass->program->types;
  const MsTy ty = expr->kind == MS_E_LAMBDA ? ms_facts_type(pass->facts, expr->id) : MS_TY_NONE;
  if (ty == MS_TY_NONE || ms_ty_kind(types, ty) != MS_TY_FUNCTION) return;
  const bool returns_ref = ms_ty_result_ref(types, ty);
  const MsParams params = expr->u.lambda.params;
  const MsExpr *outer = pass->lambda;
  const MsBindIdList outer_captures = pass->captures;
  pass->lambda = expr;
  pass->captures = ms_bind_captures(pass->facts, expr);
  MsExprPtrList values = collect_returns(pass, params, expr->u.lambda.body);
  uint64_t used = 0;
  /* A call's result is a new value, unless it is one that holds borrows of what it was given. */
  for (size_t i = 0; i < values.len; i++) used |= values.ptr[i]->kind == MS_E_CALL && !holds_borrows(pass, values.ptr[i]) ? 0 : classify(pass, values.ptr[i]).mask;
  ms_expr_ptr_list_free(&values);
  ms_bind_id_list_free(&pass->captures);
  pass->lambda = outer;
  pass->captures = outer_captures;
  uint64_t handed = function_positions(pass, params);
  for (uint32_t i = 0; i < params.len && i < ms_ty_param_count(types, ty) && i < 63; i++) {
    const uint8_t flags = ms_ty_params(types, ty)[i].flags;
    handed |= (flags & MS_PARAM_MOVE) != 0 ? UINT64_C(1) << i : 0;
    handed |= returns_ref && (flags & MS_PARAM_HOLD) != 0 ? UINT64_C(1) << i : 0;
  }
  used &= ~handed & ~MS_RESULT_BORROWED;
  if ((used & CAPTURED) != 0) {
    ms_own_reportf(pass->program, pass->self_module, expr->pos, MS_CHECK_TYPE,
                   "the closure's result is a part of a value it captures, but a closure returns a new value; build one from the part, or use the part in place without returning it");
    return;
  }
  for (uint32_t i = 0; i < params.len && i < 63; i++) {
    if (!ms_own_bit(used, i)) continue;
    ms_own_reportf(pass->program, pass->self_module, expr->pos, MS_CHECK_TYPE,
                   returns_ref ? "the closure's result is a part of `%N`, which is not marked `hold`; mark the parameter `hold` so the result borrows it"
                               : "the closure's result is a part of `%N`, but a closure returns a new value; build one from the part, or use the part in place",
                   params.ptr[i]->name);
    return;
  }
}

static void enter_callable(Pass *pass, const MsOwnCallable *c) {
  pass->method = c->method != NULL;
  pass->look_receiver = c->method != NULL && c->decl->kind == MS_D_IMPL && pass->written != NULL &&
                        ms_own_look_record(pass->program, written_type(pass, c->decl->u.impl.receiver));
}

/* ---- address results ---- */

/* The call a returned place is read out of when that call hands back a value rather than an address: a value that
 * carries borrows in its fields, or a borrow from a function value, an interface operation or a declaration with
 * no body. Such a value lives in this function's frame, so nothing in it can be the address a `&` result is.
 * `inside`: the returned place is a part of the value, not the whole of it. */
static const MsExpr *carrier_of(Pass *pass, const MsExpr *expr, bool inside) {
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR) {
    const MsExpr *left = carrier_of(pass, expr->u.bin.left, inside);
    return left != NULL ? left : carrier_of(pass, expr->u.bin.right, inside);
  }
  const MsExpr *root = expr, *container = NULL;
  for (;;) {
    if (root->kind == MS_E_MEMBER) root = root->u.member.left;
    else if (is_element(pass, root, &container)) root = container;
    else break;
  }
  if (root->kind == MS_E_CALL) {
    const MsCall *fact = ms_facts_call(pass->facts, root->id);
    if (fact == NULL || fact->callee.kind == MS_REF_CASE || ms_own_call_place(pass->program, pass->facts, root) != MS_PLACE_NONE ||
        ms_own_native_get(pass->program, pass->facts, root) == MS_NATIVE_GET_MAP) return NULL;
    if (ms_own_is_fn_or_method(fact->callee.kind) && fact->callee.decl.module < pass->program->modules.len &&
        ms_span_is_text(ms_names_span(pass->program->names, pass->program->modules.ptr[fact->callee.decl.module].id), "@std/internal/runtime/raw.ms")) return NULL;
    /* A value that is the whole result is not read out of: the checks on keeping a borrow answer for it. */
    inside = inside || root != expr;
    return ms_own_fn_returns_ref(&pass->program->types, fact->callee_ty) || (inside && classify_call(pass, root).mask != 0) ? root : NULL;
  }
  uint32_t local = 0;
  if (!ms_own_is_name(root) || !ms_own_is_local(pass->facts, root->id, &local) || pass->depth >= 8) return NULL;
  for (size_t i = 0; i < pass->views.len; i++) {
    if (pass->views.ptr[i].local != local) continue;
    pass->depth++;
    const MsExpr *found = carrier_of(pass, pass->views.ptr[i].source, inside || root != expr);
    pass->depth--;
    if (found != NULL) return found;
  }
  return NULL;
}

static bool report_carried(Pass *pass, const MsOwnCallable *c, const MsExprPtrList *values) {
  if (ms_own_place_result(pass->program, pass->self_module, c->node, c->func) == MS_PLACE_NONE) return false;
  const MsExpr *carrier = NULL, *value = NULL;
  for (size_t i = 0; carrier == NULL && i < values->len; i++) carrier = carrier_of(pass, value = values->ptr[i], false);
  if (carrier == NULL) return false;
  ms_own_reportf(pass->program, pass->self_module, value->pos, MS_CODE(3000, 23),
                 "a `&` result is the address of a part of a `hold` argument, but the call `%S(...)` at %u:%u hands its "
                 "result back as a value, so this function has no address to return; return a field or entry of the "
                 "argument, or the result of a named function or method that returns `&`",
                 ms_own_place_text(pass->program->modules.ptr[pass->self_module].source, carrier->u.call.callee), carrier->pos.line, carrier->pos.column);
  return true;
}

static void mixed_callable(void *ctx, const MsOwnCallable *c) {
  Pass *pass = ctx;
  enter_callable(pass, c);
  const MsPos pos = c->method != NULL ? c->method->pos : c->decl->pos;
  MsExprPtrList values = collect_returns(pass, c->params, c->body);
  /* the result type narrows only the fresh/borrowed pair report_mixed names; report_declared reads the rest */
  if (!report_carried(pass, c, &values)) {
    const Reached reached = reached_by(pass, c->params, &values, written_type(pass, c->func->result));
    if (!report_mixed(pass, pass->self_module, c->node, reached)) {
      report_declared(pass, pass->self_module, pos, c->func, c->method, &reached);
    }
  }
  ms_expr_ptr_list_free(&values);
}

static void result_borrow_callable(void *ctx, const MsOwnCallable *c) {
  Pass *pass = ctx;
  enter_callable(pass, c);
  if (c->node < pass->facts->node_count) pass->facts->result_borrows[c->node] = declared_mask(pass, c->func, c->method);
}

MsTy **ms_own_declared_borrows(MsCheckProgram *program) {
  MsTy **written = ms_alloc_zeroed((program->modules.len + 1) * sizeof *written);
  for (uint32_t m = 0; m < program->modules.len; m++) {
    written[m] = ms_alloc_zeroed(((size_t)program->modules.ptr[m].facts.node_count + 1) * sizeof *written[m]);
  }
  for (size_t i = 0; i < program->type_refs.len; i++) {
    const MsTypeRefRecord *r = &program->type_refs.ptr[i];
    if (r->module < program->modules.len && r->node < program->modules.ptr[r->module].facts.node_count) {
      written[r->module][r->node] = r->ty;
    }
  }
  const MsName self_name = ms_names_intern(program->names, ms_span_of_text("self"));
  for (uint32_t m = 0; m < program->modules.len; m++) {
    if (program->modules.ptr[m].facts.result_borrows == NULL) continue;
    Pass pass = {.program = program, .facts = &program->modules.ptr[m].facts,
                 .self_module = m, .self_name = self_name, .written = written[m]};
    ms_own_module_callables(program->modules.ptr[m].tree, MS_OWN_CALL_DEFERRED, result_borrow_callable, &pass);
  }
  return written;
}

void ms_own_declared_free(MsCheckProgram *program, MsTy **written) {
  for (uint32_t m = 0; m < program->modules.len; m++) ms_free(written[m]);
  ms_free(written);
}

void ms_own_result_mixed(MsCheckProgram *program, MsClassifier *classes, MsTy **written, uint32_t m) {
  const MsName self_name = ms_names_intern(program->names, ms_span_of_text("self"));
  if (m >= program->user_modules || !ms_check_is_user_module(program, m) || program->modules.ptr[m].facts.result_borrows == NULL) return;
  const MsModule *tree = program->modules.ptr[m].tree;
  Pass pass = {.program = program, .classes = classes, .facts = &program->modules.ptr[m].facts,
               .self_module = m, .self_name = self_name, .written = written[m]};
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    pass.method = false;
    ms_walk_decl(&(MsVisitor){.ctx = &pass, .expr = report_lambda}, tree->decls[i]);
    (void)ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_DEFERRED, mixed_callable, &pass);
  }
  view_list_free(&pass.views);
}

/* ---- escaping closures & parameter transfer modes ---- */

typedef struct EscCallable { MsParams params; MsStmts body; } EscCallable;
typedef struct EscTie { MsNode lambda, call; } EscTie;
typedef struct EscAlias { uint32_t binding; MsNode rhs; uint32_t target; } EscAlias;
typedef struct EscBound { const MsExpr *lambda; MsNode binding; } EscBound;
MS_LIST_DEFINE(EscCallableList, esc_callable_list, EscCallable)
MS_LIST_DEFINE(EscTieList, esc_tie_list, EscTie)
MS_LIST_DEFINE(EscAliasList, esc_alias_list, EscAlias)
MS_LIST_DEFINE(EscBoundList, esc_bound_list, EscBound)

enum {
  EF_OK = 1u << 0, EF_BAD = 1u << 1, EF_KEPT = 1u << 2, EF_HELD = 1u << 3,
  EF_MOVED = 1u << 4, EF_HOLDN = 1u << 5, EF_KEPT_RES = 1u << 6,
  EF_SEEN = 1u << 7, /* the node is in `EscMod.flagged`; never cleared */
};

/* `flagged` lists each node that has ever had a flag set, so a settling round clears those instead of every node. */
typedef struct EscMod {
  EscCallableList callables; EscTieList stored, ties; uint8_t *flags; MsBindIdList flagged;
} EscMod;

static void esc_set(EscMod *mod, MsNode node, uint8_t bits) {
  if (mod->flags[node] == 0) ms_bind_id_list_push(&mod->flagged, node);
  mod->flags[node] |= (uint8_t)(bits | EF_SEEN);
}
static void esc_clear(EscMod *mod, uint8_t bits) {
  for (size_t i = 0; i < mod->flagged.len; i++) mod->flags[mod->flagged.ptr[i]] &= (uint8_t)~bits;
}
typedef struct EscLoop { MsBindIdList declared; MsExprPtrList lambdas; } EscLoop;
/* A statement or expression the settling rounds read, in walk order: they replay this list instead of walking. */
typedef struct EscItem { const MsStmt *stmt; const MsExpr *expr; } EscItem;
MS_LIST_DEFINE(EscItemList, esc_item_list, EscItem)
MS_LIST_DEFINE(EscLoopList, esc_loop_list, EscLoop)

typedef struct EscScan {
  const MsFacts *facts;
  EscLoopList loops;
  EscBoundList bound, call_bound;
  EscAliasList aliases;
  MsExprPtrList lambdas;
  EscItemList items; /* returns, bindings and assignments; calls and names */
} EscScan;

typedef struct Escapes { MsCheckProgram *program; EscMod mod; uint32_t module; } Escapes;

static void esc_collect_cb(void *ctx, const MsOwnCallable *c) {
  esc_callable_list_push(ctx, (EscCallable){c->params, c->body});
}

/* Whether the call's result holds the callback moved into position `arg`: the result is a resource, which owns what
 * was moved into it until it closes, as a closure value owns its captures. The callback then escapes only if the
 * result does. */
static bool esc_holds(const Escapes *p, const MsExpr *call_expr, const MsCall *call, const MsCallArg *arg, const MsExpr *val) {
  const MsFacts *facts = &p->program->modules.ptr[p->module].facts;
  const MsTy vty = ms_facts_type(facts, ms_own_unwrap_callable(val)->id);
  if ((arg->flags & MS_PARAM_MOVE) == 0 || !ms_own_is_fn_or_method(call->callee.kind) || vty == MS_TY_NONE ||
      ms_ty_kind(&p->program->types, vty) != MS_TY_FUNCTION) {
    return false;
  }
  /* a `var` argument is another place the callee can put the callback, and it may outlive the result */
  for (uint32_t i = 0; i < call->arg_count; i++) if ((call->args[i].flags & MS_PARAM_VAR) != 0) return false;
  const MsFunc *f = call->callee.kind == MS_REF_FUNCTION ? ms_own_find_func(p->program, &call->callee) : NULL;
  const MsTy result = ms_facts_type(facts, call_expr->id);
  return (f == NULL || !f->external) && result != MS_TY_NONE && ms_check_holds_resource(p->program, result);
}

static bool esc_keeps(const Escapes *p, const MsCall *call, const MsCallArg *arg) {
  if ((arg->flags & MS_PARAM_MOVE) != 0) return true;
  const MsRefKind k = call->callee.kind;
  if (k == MS_REF_NATIVE || k == MS_REF_LOCAL || k == MS_REF_PARAM || k == MS_REF_NONE) return false;
  if (k != MS_REF_FUNCTION && k != MS_REF_METHOD) return true;
  const MsFunc *f = k == MS_REF_FUNCTION ? ms_own_find_func(p->program, &call->callee) : NULL;
  return f != NULL && f->external;
}

static bool esc_joins(const Escapes *p, const MsCall *call, const MsCallArg *arg, const MsExpr *val) {
  const MsTy vty = ms_facts_type(&p->program->modules.ptr[p->module].facts, val->id);
  const bool callback = vty != MS_TY_NONE && ms_ty_kind(&p->program->types, vty) == MS_TY_FUNCTION;
  if (!ms_own_is_fn_or_method(call->callee.kind) || (callback && (arg->flags & MS_PARAM_MOVE) != 0)) return false;
  const MsFunc *f = call->callee.kind == MS_REF_FUNCTION ? ms_own_find_func(p->program, &call->callee) : NULL;
  return f == NULL || !f->external;
}

static void esc_flag(Escapes *p, MsNode node, uint8_t bit) {
  if (node < p->program->modules.ptr[p->module].facts.node_count) esc_set(&p->mod, node, bit);
}

static void esc_mark_res_kept(Escapes *p, const MsExpr *e);
static void esc_mark_returned(void *ctx, const MsExpr *e) { esc_mark_res_kept(ctx, e); }

static void esc_mark_res_kept(Escapes *p, const MsExpr *e) {
  if (e->kind == MS_E_CALL) esc_flag(p, e->id, EF_KEPT_RES);
  for (uint32_t i = 0; e->kind == MS_E_LIST && i < e->u.list.len; i++) esc_mark_res_kept(p, e->u.list.ptr[i]);
}

static void esc_roles_stmt(void *ctx, const MsStmt *stmt) {
  Escapes *p = ctx;
  if (stmt->kind == MS_S_RETURN) ms_each_returned(stmt->u.expr, esc_mark_returned, p);
  else if (stmt->kind == MS_S_BIND && stmt->u.bind.value != NULL &&
           (stmt->u.bind.is_mutable || stmt->u.bind.value->kind == MS_E_LIST)) {
    esc_mark_res_kept(p, stmt->u.bind.value);
  } else if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.value != NULL) esc_mark_res_kept(p, stmt->u.assign.value);
  else if (stmt->kind == MS_S_CALL && stmt->u.expr->kind == MS_E_CALL) esc_flag(p, stmt->u.expr->id, EF_OK); /* dropped here */
}

static void esc_mark_elems_ok(Escapes *p, const MsExpr *list) {
  for (uint32_t i = 0; i < list->u.list.len; i++) {
    const MsExpr *el = list->u.list.ptr[i];
    if (el->kind == MS_E_CALL || el->kind == MS_E_LAMBDA || el->kind == MS_E_NAME) esc_flag(p, el->id, EF_OK);
  }
}

static bool esc_is_holder(const EscMod *m, const MsFacts *facts, const MsExpr *name) {
  uint32_t b = 0;
  if (!ms_bind_of(facts, name->id, &b)) return false;
  for (size_t i = 0; i < m->stored.len; i++) if (m->stored.ptr[i].lambda == b) return true;
  return false;
}

static void esc_visit_call(Escapes *p, const MsExpr *call) {
  const MsExpr *callee = ms_own_unwrap_callable(call->u.call.callee);
  if (callee->kind == MS_E_NAME || callee->kind == MS_E_LAMBDA || callee->kind == MS_E_MEMBER) esc_flag(p, callee->id, EF_OK);
  const MsFacts *facts = &p->program->modules.ptr[p->module].facts;
  EscMod *mod = &p->mod;
  const MsCall *fact = ms_facts_call(facts, call->id);
  /* a call result that is only the receiver of a call that borrows it is dropped when the statement ends */
  if (fact != NULL && fact->arg_count != 0 && callee->kind == MS_E_MEMBER && callee->u.member.left->kind == MS_E_CALL &&
      fact->args[0].source == MS_ARG_WRITTEN && fact->args[0].node.node == callee->u.member.left->id &&
      (fact->args[0].flags & MS_PARAM_MOVE) == 0 && !ms_own_consuming_method(p->program, &fact->callee)) {
    esc_flag(p, callee->u.member.left->id, EF_OK);
  }
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsExpr *val = call->u.call.args.ptr[at].value;
    uint32_t idx = 0;
    const MsCallArg *arg = fact == NULL ? NULL : ms_own_call_arg_for(fact, val, &idx);
    if (arg != NULL && val->kind == MS_E_NAME && esc_is_holder(mod, facts, val) && esc_joins(p, fact, arg, val)) {
      esc_flag(p, val->id, EF_OK);
    } else if (arg != NULL && val->kind == MS_E_LIST && esc_joins(p, fact, arg, val)) {
      esc_mark_elems_ok(p, val);
    } else if (arg == NULL || (esc_keeps(p, fact, arg) && !esc_holds(p, call, fact, arg, val))) {
      const MsRef *recv = callee->kind == MS_E_MEMBER && callee->u.member.left->kind == MS_E_NAME
                              ? ms_facts_ref(facts, callee->u.member.left->id) : NULL;
      uint32_t holder = 0;
      if (val->kind == MS_E_CALL && fact != NULL && (fact->callee.kind == MS_REF_METHOD || fact->callee.kind == MS_REF_NATIVE) &&
          recv != NULL && recv->kind == MS_REF_LOCAL && idx > 0 && ms_bind_of(facts, callee->u.member.left->id, &holder)) {
        esc_tie_list_push(&mod->stored, (EscTie){holder, val->id});
        esc_flag(p, callee->u.member.left->id, EF_OK);
      } else esc_mark_res_kept(p, val);
    } else {
      const bool holding = esc_holds(p, call, fact, arg, val);
      const MsExpr *unwrapped = ms_own_unwrap_callable(val);
      if (val->kind == MS_E_LIST && !holding) esc_mark_elems_ok(p, val);
      else if (holding && (unwrapped->kind == MS_E_LAMBDA || ms_own_is_method_value(facts, unwrapped))) {
        esc_tie_list_push(&mod->ties, (EscTie){unwrapped->id, call->id});
      } else if (holding && val->kind == MS_E_NAME && val->id < facts->node_count) {
        esc_set(mod, val->id, EF_HOLDN);
        esc_tie_list_push(&mod->ties, (EscTie){val->id, call->id});
      } else if (val->kind == MS_E_NAME || unwrapped->kind == MS_E_LAMBDA || ms_own_is_method_value(facts, unwrapped)) {
        esc_flag(p, unwrapped->id, EF_OK);
      } else if (val->kind == MS_E_CALL && esc_joins(p, fact, arg, val)) {
        esc_flag(p, val->id, EF_OK); /* borrowed for the call, then dropped */
      }
    }
  }
}

static void esc_uses_expr(void *ctx, const MsExpr *e) {
  Escapes *p = ctx;
  EscMod *mod = &p->mod;
  const MsFacts *facts = &p->program->modules.ptr[p->module].facts;
  uint32_t b = 0;
  if (e->kind != MS_E_NAME || !ms_bind_of(facts, e->id, &b) || b >= facts->node_count || e->id >= facts->node_count) return;
  const uint8_t f = mod->flags[e->id];
  if (facts->uses[e->id] == MS_USE_MOVE) esc_set(mod, b, EF_MOVED);
  if ((f & EF_HOLDN) != 0) esc_set(mod, b, EF_HELD);
  else if ((f & EF_OK) == 0) esc_set(mod, b, (EF_BAD | EF_KEPT));
}

static void esc_loop_stmt(void *ctx, const MsStmt *stmt) {
  EscLoop *l = ctx;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME) ms_bind_id_list_push(&l->declared, stmt->u.bind.pattern->id);
  else if (stmt->kind == MS_S_FOR) ms_bind_id_list_push(&l->declared, stmt->id);
  else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.binding->kind == MS_P_NAME) {
    ms_bind_id_list_push(&l->declared, stmt->u.branch.binding->id);
  }
}
static void esc_loop_expr(void *ctx, const MsExpr *e) { if (e->kind == MS_E_LAMBDA) ms_expr_ptr_list_push(&((EscLoop *)ctx)->lambdas, e); }

static void esc_scan_stmt(void *ctx, const MsStmt *stmt) {
  EscScan *scan = ctx;
  if (stmt->kind == MS_S_RETURN || stmt->kind == MS_S_BIND || stmt->kind == MS_S_ASSIGN || stmt->kind == MS_S_CALL) {
    esc_item_list_push(&scan->items, (EscItem){.stmt = stmt});
  }
  if (stmt->kind == MS_S_WHILE || stmt->kind == MS_S_FOR) {
    EscLoop loop = {0};
    ms_walk_block(&(MsVisitor){.ctx = &loop, .stmt = esc_loop_stmt, .expr = esc_loop_expr},
                  stmt->kind == MS_S_WHILE ? stmt->u.loop.body : stmt->u.each.body);
    if (stmt->kind == MS_S_FOR) ms_bind_id_list_push(&loop.declared, stmt->id);
    esc_loop_list_push(&scan->loops, loop);
  }
  const MsExpr *rhs = stmt->kind == MS_S_BIND ? ms_own_unwrap_callable(stmt->u.bind.value) : NULL;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME && rhs != NULL &&
      (rhs->kind == MS_E_LAMBDA || ms_own_is_method_value(scan->facts, rhs))) {
    esc_bound_list_push(&scan->bound, (EscBound){rhs, stmt->u.bind.pattern->id});
  }
  if (stmt->kind == MS_S_BIND && !stmt->u.bind.is_mutable && stmt->u.bind.pattern->kind == MS_P_NAME &&
      stmt->u.bind.value != NULL && stmt->u.bind.value->kind == MS_E_NAME &&
      ms_facts_conversion(scan->facts, stmt->u.bind.value->id) == NULL) {
    uint32_t b = 0, t = 0;
    if (ms_bind_of(scan->facts, stmt->u.bind.pattern->id, &b) && ms_bind_of(scan->facts, stmt->u.bind.value->id, &t)) {
      esc_alias_list_push(&scan->aliases, (EscAlias){b, stmt->u.bind.value->id, t});
    }
  }
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.value != NULL &&
      stmt->u.bind.value->kind == MS_E_CALL) {
    esc_bound_list_push(&scan->call_bound, (EscBound){stmt->u.bind.value, stmt->u.bind.pattern->id});
  }
}

static void esc_scan_expr(void *ctx, const MsExpr *e) {
  EscScan *scan = ctx;
  if (e->kind == MS_E_CALL || e->kind == MS_E_NAME || e->kind == MS_E_MEMBER) esc_item_list_push(&scan->items, (EscItem){.expr = e});
  if (e->kind == MS_E_LAMBDA || (e->kind == MS_E_MEMBER && ms_own_is_method_value(scan->facts, e))) {
    ms_expr_ptr_list_push(&scan->lambdas, e);
  }
}

static bool esc_captures_loop_local(const MsFacts *facts, const EscScan *scan, const MsExpr *lambda) {
  bool found = false;
  MsBindIdList caps = ms_bind_captures(facts, lambda);
  for (size_t at = 0; !found && at < scan->loops.len; at++) {
    const EscLoop *l = &scan->loops.ptr[at];
    bool inside = false;
    for (size_t i = 0; i < l->lambdas.len; i++) inside = inside || l->lambdas.ptr[i] == lambda;
    for (size_t i = 0; inside && !found && i < caps.len; i++) {
      for (size_t one = 0; one < l->declared.len; one++) found = found || l->declared.ptr[one] == caps.ptr[i];
    }
  }
  ms_bind_id_list_free(&caps);
  return found;
}

static MsNode esc_bound_binding(const EscScan *scan, const MsExpr *lambda) {
  for (size_t i = 0; i < scan->bound.len; i++) if (scan->bound.ptr[i].lambda == lambda) return scan->bound.ptr[i].binding;
  return MS_NO_NODE;
}

static bool esc_result_escapes(const EscMod *st, const MsFacts *facts, const EscScan *scan, MsNode call) {
  if (call >= facts->node_count || (st->flags[call] & EF_OK) != 0) return false;
  if ((st->flags[call] & EF_KEPT_RES) != 0) return true;
  for (size_t i = 0; i < st->stored.len; i++) if (st->stored.ptr[i].call == call) return (st->flags[st->stored.ptr[i].lambda] & EF_BAD) != 0;
  for (size_t i = 0; i < scan->call_bound.len; i++) {
    if (scan->call_bound.ptr[i].lambda->id != call) continue;
    const MsNode binding = scan->call_bound.ptr[i].binding;
    for (size_t a = 0; a < scan->aliases.len; a++) if (scan->aliases.ptr[a].target == binding) return true;
    return (st->flags[binding] & EF_MOVED) != 0;
  }
  return true; /* any other place a result goes (`?`, `or`, a branch value, a consuming receiver) may outlive the scope */
}

static bool esc_expr_escapes(const EscMod *st, const MsFacts *facts, const EscScan *scan, const MsExpr *e) {
  const EscTie *tie = NULL;
  for (size_t i = 0; i < st->ties.len && tie == NULL; i++) if (st->ties.ptr[i].lambda == e->id) tie = &st->ties.ptr[i];
  if (tie != NULL) return esc_result_escapes(st, facts, scan, tie->call) || esc_captures_loop_local(facts, scan, e);
  const MsNode b = esc_bound_binding(scan, e);
  return (st->flags[e->id] & EF_OK) == 0 && (b == MS_NO_NODE || (st->flags[b] & EF_BAD) != 0);
}

static void esc_settle(Escapes *p, uint32_t mod, EscScan *scan) {
  EscMod *st = &p->mod;
  MsFacts *facts = &p->program->modules.ptr[mod].facts;
  p->module = mod;
  esc_clear(st, EF_OK | EF_HOLDN | EF_KEPT_RES);
  esc_tie_list_clear(&st->ties);
  esc_tie_list_clear(&st->stored);
  for (size_t i = 0; i < scan->items.len; i++) {
    const EscItem *item = &scan->items.ptr[i];
    if (item->stmt != NULL) esc_roles_stmt(p, item->stmt);
    else if (item->expr->kind == MS_E_CALL) esc_visit_call(p, item->expr);
  }
  for (size_t i = 0; i < scan->aliases.len; i++) if (scan->aliases.ptr[i].rhs < facts->node_count) esc_set(st, scan->aliases.ptr[i].rhs, EF_OK);
  for (bool again = true; again;) {
    again = false;
    esc_clear(st, EF_BAD | EF_KEPT | EF_HELD | EF_MOVED);
    for (size_t i = 0; i < scan->items.len; i++) {
      const MsExpr *e = scan->items.ptr[i].expr;
      if (e != NULL && e->kind == MS_E_NAME) esc_uses_expr(p, e);
      uint32_t owner = 0; /* moving a part out of a binding moves what the binding holds */
      if (e != NULL && e->kind == MS_E_MEMBER && e->id < facts->node_count && facts->uses[e->id] == MS_USE_MOVE &&
          ms_own_is_name(ms_own_member_root(e)) && ms_bind_of(facts, ms_own_member_root(e)->id, &owner) && owner < facts->node_count) {
        esc_set(st, owner, EF_MOVED);
      }
    }
    for (size_t at = 0; at < scan->lambdas.len; at++) {
      const MsExpr *cl = scan->lambdas.ptr[at];
      if (cl->id >= facts->node_count || facts->uses[cl->id] != MS_USE_MOVE) continue;
      if (cl->kind == MS_E_MEMBER) {
        uint32_t recv = 0;
        if (cl->u.member.left->kind == MS_E_NAME && ms_bind_of(facts, cl->u.member.left->id, &recv) && recv < facts->node_count) {
          esc_set(st, recv, (EF_BAD | EF_HELD));
        }
        continue;
      }
      MsBindIdList caps = ms_bind_captures(facts, cl);
      for (size_t i = 0; i < caps.len; i++) if (caps.ptr[i] < facts->node_count) esc_set(st, caps.ptr[i], EF_BAD | EF_HELD);
      ms_bind_id_list_free(&caps);
    }
    for (size_t i = 0; i < st->ties.len; i++) {
      uint32_t b = 0;
      if (ms_bind_of(facts, st->ties.ptr[i].lambda, &b) && b < facts->node_count && (st->flags[b] & EF_KEPT) == 0 &&
          esc_result_escapes(st, facts, scan, st->ties.ptr[i].call)) {
        esc_set(st, b, (EF_KEPT | EF_BAD));
      }
    }
    for (bool prop = true; prop;) {
      prop = false;
      for (size_t i = 0; i < scan->aliases.len; i++) {
        const EscAlias a = scan->aliases.ptr[i];
        if (a.binding >= facts->node_count || a.target >= facts->node_count) continue;
        const uint8_t bf = st->flags[a.binding], tf = st->flags[a.target];
        if ((bf & EF_KEPT) != 0 && (tf & EF_KEPT) == 0) { esc_set(st, a.target, (EF_KEPT | EF_BAD)); prop = true; }
        if ((bf & EF_HELD) != 0 && (tf & EF_HELD) == 0) { esc_set(st, a.target, (EF_HELD | EF_BAD)); prop = true; }
        if ((bf & EF_BAD) != 0 && (tf & EF_BAD) == 0) { esc_set(st, a.target, EF_BAD); prop = true; }
      }
    }
    for (size_t i = 0; i < scan->lambdas.len; i++) {
      const MsExpr *lam = scan->lambdas.ptr[i];
      const bool esc = esc_expr_escapes(st, facts, scan, lam);
      const uint8_t use = esc ? MS_USE_MOVE : MS_USE_BORROW;
      if (facts->uses[lam->id] != use && !(!esc && facts->uses[lam->id] == MS_USE_MOVE)) {
        facts->uses[lam->id] = use;
        again = true;
      }
    }
  }
}

static void esc_report_kept_fn_params(const Escapes *p, uint32_t mod) {
  if (p->program->diagnostics.len != 0) return;
  const EscMod *st = &p->mod;
  const MsFacts *facts = &p->program->modules.ptr[mod].facts;
  for (size_t at = 0; at < st->callables.len; at++) {
    const EscCallable *c = &st->callables.ptr[at];
    for (uint32_t i = 0; i < c->params.len; i++) {
      const MsParam *param = c->params.ptr[i];
      const MsTy ty = ms_facts_type(facts, param->id);
      if (param->moving || param->id >= facts->node_count || ty == MS_TY_NONE ||
          ms_ty_kind(&p->program->types, ty) != MS_TY_FUNCTION) {
        continue;
      }
      if ((st->flags[param->id] & (EF_KEPT | EF_HELD)) == 0) continue;
      ms_own_reportf(p->program, mod, param->pos, MS_CHECK_TYPE,
                     "the body keeps `%N`, so the signature must say so: write `move %N fn(...) Type`",
                     param->name, param->name);
    }
  }
}

bool ms_own_escapes(MsCheckProgram *program, uint32_t m) {
  MsFacts *facts = &program->modules.ptr[m].facts;
  if (facts->uses == NULL) return false;
  MsArena arena = ms_arena_new();
  Escapes pass = {.program = program, .mod = {.flags = MS_ARENA_NEW_ARRAY(&arena, uint8_t, facts->node_count + 1)}};
  EscMod *st = &pass.mod;
  EscScan scan = {.facts = facts};
  ms_own_module_callables(program->modules.ptr[m].tree, MS_OWN_CALL_TESTS, esc_collect_cb, &st->callables);
  for (size_t at = 0; at < st->callables.len; at++) {
    ms_walk_callable(&(MsVisitor){.ctx = &scan, .stmt = esc_scan_stmt, .expr = esc_scan_expr},
                     st->callables.ptr[at].params, st->callables.ptr[at].body);
  }
  esc_settle(&pass, m, &scan);
  esc_report_kept_fn_params(&pass, m);
  bool moved_method = false;
  for (size_t at = 0; at < scan.lambdas.len; at++) {
    const MsExpr *expr = scan.lambdas.ptr[at];
    if (expr->kind == MS_E_MEMBER && ms_facts_use(facts, expr->id) == MS_USE_MOVE && ms_own_is_method_value(facts, expr)) {
      moved_method = true;
    }
    if (expr->kind != MS_E_MEMBER || !esc_expr_escapes(st, facts, &scan, expr) ||
        !ms_own_method_mutates(program, facts, expr, false)) {
      continue;
    }
    ms_own_reportf(program, m, expr->pos, MS_CODE(3000, 18),
                   "this method value changes `%E`, so it cannot be returned, stored or passed to a moving parameter; keep "
                   "it local, or write a closure that returns a new value instead of changing `%E`",
                   expr->u.member.left, expr->u.member.left);
  }
  esc_callable_list_free(&st->callables);
  esc_tie_list_free(&st->ties);
  esc_tie_list_free(&st->stored);
  ms_bind_id_list_free(&st->flagged);
  esc_bound_list_free(&scan.call_bound);
  esc_alias_list_free(&scan.aliases);
  esc_bound_list_free(&scan.bound);
  ms_expr_ptr_list_free(&scan.lambdas);
  esc_item_list_free(&scan.items);
  for (size_t at = 0; at < scan.loops.len; at++) {
    ms_bind_id_list_free(&scan.loops.ptr[at].declared);
    ms_expr_ptr_list_free(&scan.loops.ptr[at].lambdas);
  }
  esc_loop_list_free(&scan.loops);
  ms_arena_free(&arena);
  return moved_method;
}
