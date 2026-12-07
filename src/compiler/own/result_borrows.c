/* compiler/own/result_borrows.c: see borrows.h. */
#include "compiler/own/look_fields.h"
#include "compiler/own/result_borrows.h"
#include "compiler/own/entry.h"

#include "base/alloc.h"
#include "compiler/check/properties.h"
#include "compiler/natives/native_sigs.h"
#include "compiler/own/bind.h"
#include "compiler/own/class.h"
#include "compiler/syntax/walk.h"

MS_LIST_DEFINE(ExprPtrList, expr_ptr_list, const MsExpr *)

typedef struct Returns {
  ExprPtrList values;
  uint32_t lambdas; /* open closures: what they return is theirs */
} Returns;

static void collect_return(void *ctx, const MsStmt *stmt) {
  Returns *returns = ctx;
  if (stmt->kind != MS_S_RETURN || stmt->u.expr == NULL || returns->lambdas != 0) {
    return;
  }
  expr_ptr_list_push(&returns->values, stmt->u.expr);
}

static void enter_lambda(void *ctx, const MsExpr *expr) {
  Returns *returns = ctx;
  returns->lambdas += expr->kind == MS_E_LAMBDA ? 1u : 0u;
}

static void leave_lambda(void *ctx, const MsExpr *expr) {
  Returns *returns = ctx;
  returns->lambdas -= expr->kind == MS_E_LAMBDA ? 1u : 0u;
}

/* What a returned expression carries: the positions it borrows, or that it is something the callable owns. */
typedef struct Reach {
  uint64_t mask;
  bool owned;
} Reach;

MS_LIST_DEFINE(ReachList, reach_list, Reach)

/* A local that views another expression: an arm or `if` binding of a scrutinee, or `x := place`. */
typedef struct View {
  uint32_t local;
  const MsExpr *source;
} View;

MS_LIST_DEFINE(ViewList, view_list, View)

typedef struct Pass {
  ViewList views;
  uint32_t depth;
  MsCheckProgram *program;
  MsClassifier *classes;
  const MsFacts *facts;
  MsNode self_node;
  uint32_t self_module;
  bool method;
  bool call_views; /* the function answers a `&` result: a name bound from a call is a view of what the call borrows */
  bool look_receiver; /* the method's receiver is a look record: a `&` result keeps its sources, not the receiver */
  MsName self_name;
  const MsExpr *lambda; /* the closure being judged: only its own parameters are positions, a captured one is not */
  MsBindingList captures; /* the bindings the closure captures: a part of one stays with the closure */
  const MsTy *written; /* by node of this module: the type a written type resolved to (MS_TY_NONE, which is 0, if none) */
} Pass;

static Reach join(Reach left, Reach right) {
  return (Reach){.mask = left.mask | right.mask, .owned = left.owned || right.owned};
}

static const Reach NEUTRAL = {0, false};
static const Reach OWNED = {0, true};
#define CAPTURED (UINT64_C(1) << 62) /* a part of a value the closure captures */

static Reach classify(Pass *pass, const MsExpr *expr);

/* The position of a name that is the receiver or a parameter, or -1. */
static int position_of(const Pass *pass, const MsExpr *name) {
  const MsRef *ref = ms_facts_ref(pass->facts, name->id);
  if (ref == NULL || ref->kind != MS_REF_PARAM) {
    return -1;
  }
  if (pass->method && name->u.sym == pass->self_name) {
    return 0;
  }
  const MsParams *own = pass->lambda != NULL ? &pass->lambda->u.lambda.params : NULL;
  if (own != NULL && (ref->local >= own->len || own->ptr[ref->local]->name != name->u.sym)) {
    return -1;
  }
  const uint32_t position = ref->local + (pass->method ? 1u : 0u);
  return position < 62 ? (int)position : -1;
}

static void add_view(Pass *pass, uint32_t local, const MsExpr *source) {
  view_list_push(&pass->views, (View){local, source});
}

/* An element of a list or a value of a map is a part of its container. */
static bool is_element(const Pass *pass, const MsExpr *expr, const MsExpr **container) {
  MsExpr *base = NULL;
  MsExpr *position = NULL;
  if (!ms_expr_index(expr, &base, &position)) {
    return false;
  }
  const MsTy ty = ms_facts_type(pass->facts, base->id);
  *container = base;
  return ms_ty_is(&pass->program->types, ty, MS_BUILTIN_List) || ms_ty_is(&pass->program->types, ty, MS_BUILTIN_Map);
}

static bool is_list_element(const Pass *pass, const MsExpr *expr) {
  const MsExpr *container = NULL;
  return is_element(pass, expr, &container);
}

static void view_stmt(void *ctx, const MsStmt *stmt) {
  Pass *pass = ctx;
  if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.binding->kind == MS_P_NAME) {
    const MsRef *ref = ms_facts_ref(pass->facts, stmt->u.branch.binding->id);
    if (ref != NULL && ref->kind == MS_REF_LOCAL) {
      add_view(pass, ref->local, stmt->u.branch.cond);
    }
  } else if (stmt->kind == MS_S_FOR && (stmt->u.each.iter->kind == MS_E_NAME || stmt->u.each.iter->kind == MS_E_MEMBER)) {
    /* The loop variable of a walk over a place views one element of it. */
    const MsRef *ref = ms_facts_ref(pass->facts, stmt->id);
    if (ref != NULL && ref->kind == MS_REF_LOCAL) {
      add_view(pass, ref->local, stmt->u.each.iter);
    }
  } else if (stmt->kind == MS_S_BIND && !stmt->u.bind.is_mutable && stmt->u.bind.pattern->kind == MS_P_NAME &&
             (stmt->u.bind.value->kind == MS_E_NAME || stmt->u.bind.value->kind == MS_E_MEMBER || is_list_element(pass, stmt->u.bind.value) ||
              (pass->call_views && (stmt->u.bind.value->kind == MS_E_CALL ||
                                    (stmt->u.bind.value->kind == MS_E_UNARY && stmt->u.bind.value->op == MS_U_TRY)))) &&
             /* a field read the callable moves out (`old := self.f; self.f = g`) is owned by the name, not viewed */
             !(stmt->u.bind.value->kind == MS_E_MEMBER && ms_facts_use(pass->facts, stmt->u.bind.value->id) == MS_USE_MOVE)) {
    const MsRef *ref = ms_facts_ref(pass->facts, stmt->u.bind.pattern->id);
    if (ref != NULL && ref->kind == MS_REF_LOCAL) {
      add_view(pass, ref->local, stmt->u.bind.value);
    }
  }
}

/* A look moved into a local (`out.append(Ref(part, 0))`): the local looks at what the look does. */
static void view_kept_looks(Pass *pass, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || callee->kind != MS_E_MEMBER || callee->u.member.left->kind != MS_E_NAME) {
    return;
  }
  const MsRef *receiver = ms_facts_ref(pass->facts, callee->u.member.left->id);
  if (receiver == NULL || receiver->kind != MS_REF_LOCAL) {
    return;
  }
  for (uint32_t index = 0; index < call->u.call.args.len; index++) {
    const MsExpr *value = call->u.call.args.ptr[index].value;
    for (uint32_t at = 0; at < fact->arg_count; at++) {
      if (fact->args[at].source == MS_ARG_WRITTEN && fact->args[at].node.node == value->id &&
          (fact->args[at].flags & MS_PARAM_MOVE) != 0 && ms_own_look_record(pass->program, ms_facts_type(pass->facts, value->id))) {
        add_view(pass, receiver->local, value);
      }
    }
  }
}

static void view_expr(void *ctx, const MsExpr *expr) {
  Pass *pass = ctx;
  if (expr->kind == MS_E_CALL) {
    view_kept_looks(pass, expr);
  }
  for (uint32_t arm = 0; expr->kind == MS_E_MATCH && arm < expr->u.match.arms.len; arm++) {
    const MsArm *one = expr->u.match.arms.ptr[arm];
    const MsRef *bound = ms_facts_ref(pass->facts, one->id);
    for (uint32_t at = 0; bound != NULL && bound->kind == MS_REF_CASE && at < one->bindings.len; at++) {
      add_view(pass, bound->local + at, expr->u.match.scrutinee);
    }
  }
}

/* Whether `name` is bound outside the closure being judged. */
static bool captured(const Pass *pass, const MsExpr *name) {
  uint32_t binding = 0;
  return pass->lambda != NULL && name->kind == MS_E_NAME && ms_bind_of(pass->facts, name->id, &binding) &&
         ms_binding_list_contains(&pass->captures, binding) &&
         !ms_own_look_record(pass->program, ms_facts_type(pass->facts, name->id)); /* a captured look has its own report */
}

static Reach classify_place(Pass *pass, const MsExpr *expr) {
  const MsExpr *root = expr;
  for (;;) {
    const MsExpr *container = NULL;
    if (root->kind == MS_E_MEMBER) {
      root = root->u.member.left;
    } else if (is_element(pass, root, &container)) {
      root = container; /* an element of a list is a part of it */
    } else {
      break;
    }
  }
  if (root->kind != MS_E_NAME) {
    return OWNED;
  }
  const MsRef *ref = ms_facts_ref(pass->facts, root->id);
  if (ref != NULL && ref->kind != MS_REF_PARAM && ref->kind != MS_REF_LOCAL) {
    return NEUTRAL; /* a constant or a case such as `none` owns nothing */
  }
  if (root != expr && captured(pass, root)) {
    return (Reach){.mask = CAPTURED, .owned = false};
  }
  if (ref != NULL && ref->kind == MS_REF_LOCAL) {
    Reach joined = NEUTRAL;
    bool viewed = false;
    for (size_t index = 0; index < pass->views.len; index++) {
      if (pass->views.ptr[index].local == ref->local && pass->depth < 8) {
        pass->depth++;
        joined = join(joined, classify(pass, pass->views.ptr[index].source));
        pass->depth--;
        viewed = true;
      }
    }
    return viewed ? joined : OWNED;
  }
  const int position = position_of(pass, root);
  return position < 0 ? OWNED : (Reach){.mask = UINT64_C(1) << position, .owned = false};
}

static Reach classify_call(Pass *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL) {
    return OWNED;
  }
  const MsRefKind kind = fact->callee.kind;
  if (kind == MS_REF_CASE) {
    const MsTyTable *types = &pass->program->types;
    const MsTy made = ms_facts_type(pass->facts, call->id);
    if (made == MS_TY_NONE || (!ms_ty_is(types, made, MS_BUILTIN_Nullable) && !ms_ty_is(types, made, MS_BUILTIN_Result))) {
      return OWNED; /* a case of a user enum stores its payload: new storage */
    }
  }
  const MsTyTable *types = &pass->program->types;
  const bool fn_value = kind != MS_REF_CASE && kind != MS_REF_FUNCTION && kind != MS_REF_METHOD && kind != MS_REF_NATIVE &&
                        kind != MS_REF_TYPE && kind != MS_REF_OPERATION && fact->callee_ty != MS_TY_NONE &&
                        ms_ty_kind(types, fact->callee_ty) == MS_TY_FUNCTION && ms_ty_result_ref(types, fact->callee_ty);
  if (kind != MS_REF_CASE && kind != MS_REF_FUNCTION && kind != MS_REF_METHOD && kind != MS_REF_NATIVE && kind != MS_REF_TYPE &&
      kind != MS_REF_OPERATION && !fn_value) {
    return OWNED;
  }
  const MsExpr *callee = call->u.call.callee;
  const bool receiver = callee->kind == MS_E_MEMBER && kind != MS_REF_FUNCTION && kind != MS_REF_CASE && !fn_value;
  Reach out = NEUTRAL;
  uint32_t position = 0;
  if (receiver) {
    if (kind == MS_REF_CASE || ms_own_call_borrows(pass->program, fact, 0)) {
      out = join(out, classify(pass, callee->u.member.left));
    }
    position = 1;
  }
  for (uint32_t index = 0; index < call->u.call.args.len; index++, position++) {
    if (kind == MS_REF_CASE || ms_own_call_borrows(pass->program, fact, position)) {
      out = join(out, classify(pass, call->u.call.args.ptr[index].value));
    }
  }
  /* A result that keeps nothing of its arguments is a new value, such as the copy `Set.values()` builds: a part of it
   * dies with the statement, so it is no part of an argument. */
  return out.mask == 0 && !out.owned ? OWNED : out;
}

static Reach classify(Pass *pass, const MsExpr *expr) {
  if (!ms_class_owns_memory(pass->facts, pass->classes, expr)) {
    return NEUTRAL;
  }
  if (expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER) {
    return classify_place(pass, expr);
  }
  if (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY) {
    return classify(pass, expr->u.bin.left);
  }
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR &&
      ms_ty_is(&pass->program->types, ms_facts_type(pass->facts, expr->u.bin.left->id), MS_BUILTIN_Nullable)) {
    /* `x or d` hands out the payload of `x`, which stays where `x` keeps it, or `d` where `d` is a place that stays too */
    const MsExpr *fallback = expr->u.bin.right;
    const bool place = fallback->kind == MS_E_NAME || fallback->kind == MS_E_MEMBER;
    const Reach payload = classify(pass, expr->u.bin.left);
    return place && expr->u.bin.left->kind == MS_E_CALL && payload.mask != 0 ? join(payload, classify(pass, fallback)) : payload;
  }
  const MsExpr *container = NULL;
  if (is_element(pass, expr, &container)) {
    /* an element of a list is a part of it */
    return captured(pass, container) ? (Reach){.mask = CAPTURED, .owned = false} : classify(pass, container);
  }
  return expr->kind == MS_E_CALL ? classify_call(pass, expr) : OWNED;
}

/* What a callable's returns carry: the joined reach, and the first pair of returns that hand out the same case of the
 * result as a part of an argument and as a new value. A `Result` or a nullable keeps its cases apart, so
 * `ok(part)` beside `error(new)` is not a mix. */
typedef struct Reached {
  Reach all;
  const MsExpr *borrowed;
  const MsExpr *fresh;
  bool known;
  bool mixed; /* one returned value joins a part of an argument with a value the body owns */
} Reached;

enum { CASE_OK = 1, CASE_ERROR = 2, CASE_ALL = 3 };

static uint32_t case_of(const Pass *pass, const MsExpr *value) {
  const MsExpr *callee = value->kind == MS_E_CALL ? value->u.call.callee : NULL;
  if (callee == NULL || callee->kind != MS_E_NAME) {
    return CASE_ALL;
  }
  const MsSpan name = ms_names_span(pass->program->names, callee->u.sym);
  return ms_span_is_text(name, "ok") ? CASE_OK : ms_span_is_text(name, "error") ? CASE_ERROR : CASE_ALL;
}

/* The bit of every `move` parameter: what it holds is the callable's own, not a borrow. */
static uint64_t moved_positions(const Pass *pass, MsParams params) {
  uint64_t mask = 0;
  for (uint32_t index = 0; index < params.len; index++) {
    const uint32_t position = index + (pass->method ? 1u : 0u);
    if (params.ptr[index]->moving && position < 63) {
      mask |= UINT64_C(1) << position;
    }
  }
  return mask;
}

/* The bit of every parameter of function type: a function is not an owned value, so what a result makes of it is not
 * a part of an argument and no signature marks it. */
static uint64_t function_positions(const Pass *pass, MsParams params) {
  uint64_t mask = 0;
  for (uint32_t index = 0; index < params.len; index++) {
    const uint32_t position = index + (pass->method ? 1u : 0u);
    const MsTy ty = ms_facts_type(pass->facts, params.ptr[index]->id);
    if (position < 63 && ty != MS_TY_NONE && ms_ty_kind(&pass->program->types, ty) == MS_TY_FUNCTION) {
      mask |= UINT64_C(1) << position;
    }
  }
  return mask;
}

static Reached reached_by(Pass *pass, MsParams params, MsStmts body, MsTy result) {
  pass->views.len = 0;
  pass->depth = 0;
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = view_stmt, .expr = view_expr}, params, body);
  Returns returns = {0};
  const MsVisitor visitor = {.ctx = &returns, .stmt = collect_return, .expr = enter_lambda, .leave_expr = leave_lambda};
  ms_walk_block(&visitor, body);
  Reached out = {.all = NEUTRAL, .known = returns.values.len != 0};
  ReachList reaches = {0};
  for (size_t index = 0; out.known && index < returns.values.len; index++) {
    const Reach r = classify(pass, returns.values.ptr[index]);
    reach_list_push(&reaches, r);
    out.all = join(out.all, r);
    out.mixed = out.mixed || (r.owned && r.mask != 0);
  }
  const uint64_t owned_params = moved_positions(pass, params);
  /* An interface result is a view every path builds; a value converted on the way out (a type as its interface, a value as
   * its nullable) is a new value, not a reference. */
  const bool view_result = result != MS_TY_NONE && ms_ty_kind(&pass->program->types, result) == MS_TY_CONTRACT;
  for (size_t fresh = 0; out.known && !view_result && fresh < returns.values.len && out.fresh == NULL; fresh++) {
    if (!reaches.ptr[fresh].owned || reaches.ptr[fresh].mask != 0) {
      continue;
    }
    for (size_t borrowed = 0; borrowed < returns.values.len; borrowed++) {
      const MsTy shown = ms_facts_type(pass->facts, returns.values.ptr[borrowed]->id);
      if (result != MS_TY_NONE && shown != result) {
        continue;
      }
      if ((reaches.ptr[borrowed].mask & ~owned_params) != 0 &&
          (case_of(pass, returns.values.ptr[fresh]) & case_of(pass, returns.values.ptr[borrowed])) != 0) {
        out.fresh = returns.values.ptr[fresh];
        out.borrowed = returns.values.ptr[borrowed];
        break;
      }
    }
  }
  reach_list_free(&reaches);
  expr_ptr_list_free(&returns.values);
  return out;
}

static bool named_as(const Pass *pass, const MsTypeRef *t, const char *text) {
  return t->kind == MS_TYPE_NAMED && ms_span_is_text(ms_names_span(pass->program->names, t->name), text);
}

/* Whether a written type has a `&` anywhere inside it. */
static bool has_ref(const MsTypeRef *t) {
  if (t == NULL) {
    return false;
  }
  if (t->is_ref) {
    return true;
  }
  for (uint32_t index = 0; t->kind == MS_TYPE_NAMED && index < t->args.len; index++) {
    if (has_ref(t->args.ptr[index])) {
      return true;
    }
  }
  return false;
}

/* Whether the written result is `&T` or wraps one at its top. */
static bool ref_written(const MsTypeRef *t) {
  return t != NULL && (t->is_ref || (t->args.len >= 1 && ref_written(t->args.ptr[0])));
}

static MsTy written_type(const Pass *pass, const MsTypeRef *ref) {
  return ref != NULL && ref->id < pass->facts->node_count ? pass->written[ref->id] : MS_TY_NONE;
}

/* Whether the result itself is a reference: `&T`, or the payload of `&T?` and `&T!`. */
static bool ref_result(const Pass *pass, const MsTypeRef *t) {
  if (t == NULL) {
    return false;
  }
  if (t->is_ref || (pass->written != NULL && ms_own_look_record(pass->program, written_type(pass, t)))) {
    return true; /* a record with a `&` field looks at what built it */
  }
  return t->args.len >= 1 && (named_as(pass, t, "Nullable") || named_as(pass, t, "Result")) && ref_result(pass, t->args.ptr[0]);
}

static bool mentions(const MsTypeRef *t, MsName name) {
  if (t == NULL) {
    return false;
  }
  if (t->kind == MS_TYPE_FN) {
    for (uint32_t index = 0; index < t->params.len; index++) {
      if (mentions(t->params.ptr[index]->ty, name)) {
        return true;
      }
    }
    return mentions(t->result, name);
  }
  if (t->kind == MS_TYPE_ARRAY) {
    return mentions(t->result, name);
  }
  for (uint32_t index = 0; index < t->args.len; index++) {
    if (mentions(t->args.ptr[index], name)) {
      return true;
    }
  }
  return t->name == name;
}

/* Whether a type parameter of the receiver also builds the result: a receiver handed over (`move`) carries what it
 * borrows into the result, as `Nullable[&List]`'s payload stays a part of the list. */
static bool receiver_flows(const MsFunc *func, const MsMethod *method) {
  for (uint32_t index = 0; index < method->receiver_args.len; index++) {
    if (mentions(func->result, method->receiver_args.ptr[index]->name)) {
      return true;
    }
  }
  return false;
}

/* The mask a signature states: the positions it holds, the positions handed over whose type the result is built from,
 * and the borrowed-result bit when the result is a reference. */
static uint64_t declared_mask(const Pass *pass, const MsFunc *func, const MsMethod *method) {
  const bool receiver_holds = method != NULL && (method->holding || (pass->look_receiver && ref_result(pass, func->result)));
  uint64_t mask = receiver_holds && pass->method ? UINT64_C(1) : 0;
  uint64_t flows = 0;
  if (method != NULL && method->consuming && receiver_flows(func, method)) {
    flows |= UINT64_C(1);
  }
  for (uint32_t index = 0; index < func->params.len; index++) {
    const uint32_t position = index + (pass->method ? 1u : 0u);
    const MsParam *param = func->params.ptr[index];
    if (position < 63 && param->holding) {
      mask |= UINT64_C(1) << position;
    }
  }
  /* What flows through a type parameter is a reference exactly when the value handed over is one; a result that is the
   * bare parameter hands that value back, a wrapper around it holds a new owner. */
  const MsTypeRef *result = func->result;
  const bool bare = result != NULL && result->kind == MS_TYPE_NAMED && result->args.len == 0 && !result->is_ref;
  return mask | flows | ((flows != 0 && bare) || ref_result(pass, result) ? MS_RESULT_BORROWED : 0);
}

/* A signature's `hold` and `&` against its body: the body may return a part of a held argument only, and a `&` result
 * must be a part of one. */

/* Whether a type is or wraps an interface: converting a part to one builds a new box, which is an owned value. */
static bool holds_interface(const MsTyTable *types, MsTy ty) {
  if (ms_ty_kind(types, ty) == MS_TY_CONTRACT) {
    return true;
  }
  for (size_t index = 0; index < ms_ty_arg_count(types, ty); index++) {
    if (holds_interface(types, ms_ty_args(types, ty)[index])) {
      return true;
    }
  }
  return false;
}

static void report_declared(Pass *pass, uint32_t module, MsPos pos, const MsFunc *func, const MsMethod *method) {
  const MsParams params = func->params;
  const MsStmts body = func->body;
  const uint64_t declared = declared_mask(pass, func, method);
  const uint64_t holds = declared & ~MS_RESULT_BORROWED;
  if ((declared & MS_RESULT_BORROWED) != 0 && holds == 0) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "a `&` result points into an argument; mark that argument `hold`, or return an owned value");
    ms_check_report(pass->program, module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    return;
  }
  const Reached reached = reached_by(pass, params, body, MS_TY_NONE);
  if (!reached.known) {
    return;
  }
  const uint64_t moved = moved_positions(pass, params) | (method != NULL && method->consuming ? UINT64_C(1) : 0); /* a `move` receiver is the body's */
  const uint64_t used = reached.all.mask & ~moved & ~function_positions(pass, params) & ~MS_RESULT_BORROWED;
  for (uint32_t position = 0; position < 63; position++) {
    const uint64_t bit = UINT64_C(1) << position;
    if ((used & bit) == 0 || (holds & bit) != 0) {
      continue;
    }
    const bool is_self = pass->method && position == 0;
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "the result is a part of `");
    ms_strbuild_append_text(&text, is_self ? "self" : "");
    if (!is_self) {
      const uint32_t index = position - (pass->method ? 1u : 0u);
      if (index >= params.len) {
        ms_strbuild_free(&text);
        return;
      }
      ms_strbuild_append(&text, ms_names_span(pass->program->names, params.ptr[index]->name));
    }
    ms_strbuild_append_text(&text, "`, so the signature must say `hold` for it; write `hold` before it, or return a `.clone()`");
    ms_check_report(pass->program, module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    return;
  }
  if ((declared & MS_RESULT_BORROWED) == 0 && (used & holds) != 0 &&
      !holds_interface(&pass->program->types, written_type(pass, func->result))) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "the result is a part of a `hold` argument but its type is an owned value; write `&` before the "
                                   "result type to return the part, or return a `.clone()`");
    ms_check_report(pass->program, module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    return;
  }
  if ((declared & MS_RESULT_BORROWED) != 0 && used == 0 && !reached.all.owned) {
    return;
  }
  if ((declared & MS_RESULT_BORROWED) != 0 && reached.mixed && (used & holds) != 0) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "a `&` result must be a part of a `hold` argument, but this body also puts a value it owns "
                                   "into the result; clone the part of the argument or keep only parts of the held argument");
    ms_check_report(pass->program, module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    return;
  }
  if ((declared & MS_RESULT_BORROWED) != 0 && (used & holds) == 0) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "a `&` result must be a part of a `hold` argument, but this body returns a new value; "
                                   "remove the `&` or return a part of the held argument");
    ms_check_report(pass->program, module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
  }
}

/* A callable that returns a part of its arguments on one path and a new value on another cannot say who owns its result. */

/* Whether it reported a mixed return, which already says what to fix. */
static bool report_mixed(Pass *pass, uint32_t module, MsNode node, MsParams params, MsStmts body, const MsTypeRef *result_ref) {
  const MsTy result = written_type(pass, result_ref);
  const Reached reached = reached_by(pass, params, body, result);
  if (!reached.known || reached.borrowed == NULL || reached.fresh == NULL) {
    return false;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "this function returns a reference into its arguments at ");
  ms_strbuild_append_u64(&text, reached.borrowed->pos.line);
  ms_strbuild_append_text(&text, ":");
  ms_strbuild_append_u64(&text, reached.borrowed->pos.column);
  ms_strbuild_append_text(&text, " but a new value here; return `.clone()` of the part there, or build a new value on every path");
  ms_check_report(pass->program, module, reached.fresh->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
  if (node < pass->facts->node_count) {
    pass->facts->result_borrows[node] = 0; /* callers see an owner, so one mistake is reported once */
  }
  return true;
}

/* A closure returns a new value unless its function type writes `&`; when it writes `&`, it may return a part of a
 * `hold` parameter (and always of a `move` parameter). Captures are never held by a call's result. */
static void report_lambda(void *ctx, const MsExpr *expr) {
  Pass *pass = ctx;
  const MsTyTable *types = &pass->program->types;
  const MsTy ty = expr->kind == MS_E_LAMBDA ? ms_facts_type(pass->facts, expr->id) : MS_TY_NONE;
  if (ty == MS_TY_NONE || ms_ty_kind(types, ty) != MS_TY_FUNCTION) {
    return;
  }
  const bool returns_ref = ms_ty_result_ref(types, ty);
  const MsParams params = expr->u.lambda.params;
  const MsExpr *outer = pass->lambda;
  const MsBindingList outer_captures = pass->captures;
  pass->lambda = expr;
  pass->captures = ms_bind_captures(pass->facts, expr);
  pass->views.len = 0;
  pass->depth = 0;
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = view_stmt, .expr = view_expr}, params, expr->u.lambda.body);
  Returns returns = {0};
  ms_walk_block(&(MsVisitor){.ctx = &returns, .stmt = collect_return, .expr = enter_lambda, .leave_expr = leave_lambda},
                expr->u.lambda.body);
  uint64_t used = 0;
  for (size_t index = 0; index < returns.values.len; index++) {
    const MsExpr *value = returns.values.ptr[index];
    /* a call's borrowed result (`line.trim()`) has its own report, which names the view */
    used |= value->kind == MS_E_CALL ? 0 : classify(pass, value).mask;
  }
  expr_ptr_list_free(&returns.values);
  ms_binding_list_free(&pass->captures);
  pass->lambda = outer;
  pass->captures = outer_captures;
  uint64_t handed = function_positions(pass, params);
  for (uint32_t index = 0; index < params.len && index < ms_ty_param_count(types, ty) && index < 63; index++) {
    const uint8_t flags = ms_ty_params(types, ty)[index].flags;
    handed |= (flags & MS_PARAM_MOVE) != 0 ? UINT64_C(1) << index : 0;
    handed |= returns_ref && (flags & MS_PARAM_HOLD) != 0 ? UINT64_C(1) << index : 0;
  }
  used &= ~handed & ~MS_RESULT_BORROWED;
  if ((used & CAPTURED) != 0) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "the closure's result is a part of a value it captures, but a closure returns a new value; return a "
                                   "`.clone()` of the part");
    ms_check_report(pass->program, pass->self_module, expr->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    return;
  }
  for (uint32_t index = 0; index < params.len && index < 63; index++) {
    if ((used & (UINT64_C(1) << index)) == 0) {
      continue;
    }
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "the closure's result is a part of `");
    ms_strbuild_append(&text, ms_names_span(pass->program->names, params.ptr[index]->name));
    ms_strbuild_append_text(&text, returns_ref ? "`, which is not marked `hold`; mark the parameter `hold` or return a `.clone()` of the part"
                                               : "`, but a closure returns a new value; return a `.clone()` of the part");
    ms_check_report(pass->program, pass->self_module, expr->pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
    return;
  }
}

static MsTy **all_written_types(const MsCheckProgram *program) {
  MsTy **written = ms_alloc_zeroed((program->modules.len + 1) * sizeof *written);
  for (uint32_t module = 0; module < program->modules.len; module++) {
    const uint32_t count = program->modules.ptr[module].facts.node_count;
    written[module] = ms_alloc_zeroed(((size_t)count + 1) * sizeof *written[module]);
  }
  for (size_t index = 0; index < program->type_refs.len; index++) {
    const MsTypeRefRecord *record = &program->type_refs.ptr[index];
    if (record->module < program->modules.len &&
        record->node < program->modules.ptr[record->module].facts.node_count) {
      written[record->module][record->node] = record->ty;
    }
  }
  return written;
}

static void free_all_written_types(const MsCheckProgram *program, MsTy **written) {
  for (uint32_t module = 0; module < program->modules.len; module++) {
    ms_free(written[module]);
  }
  ms_free(written);
}

void ms_own_mixed_returns(MsCheckProgram *program, MsClassifier *classes) {
  MsTy **all_written = all_written_types(program);
  const MsName self_name = ms_names_intern(program->names, ms_span_of_text("self"));
  for (uint32_t module = 0; module < program->user_modules && module < program->modules.len; module++) {
    if (!ms_check_is_user_module(program, module)) {
      continue;
    }
    MsFacts *facts = &program->modules.ptr[module].facts;
    const MsModule *tree = program->modules.ptr[module].tree;
    Pass pass = {.program = program, .classes = classes, .facts = facts, .self_module = module,
                 .self_name = self_name, .written = all_written[module]};
    for (uint32_t index = 0; facts->result_borrows != NULL && index < tree->ndecls; index++) {
      const MsDecl *decl = tree->decls[index];
      pass.method = false;
      pass.call_views = true;
      ms_walk_decl(&(MsVisitor){.ctx = &pass, .expr = report_lambda}, decl);
      if (decl->kind == MS_D_FN) {
        pass.method = false;
        pass.call_views = true;
        pass.self_node = decl->id;
        if (!report_mixed(&pass, module, decl->id, decl->u.fn.params, decl->u.fn.body, decl->u.fn.result)) {
          report_declared(&pass, module, decl->pos, &decl->u.fn, NULL);
        }
      }
      for (uint32_t at = 0; decl->kind == MS_D_IMPL && at < decl->u.impl.methods.len; at++) {
        const MsMethod *method = decl->u.impl.methods.ptr[at];
        pass.method = true;
        pass.call_views = true;
        pass.look_receiver = pass.written != NULL && ms_own_look_record(program, written_type(&pass, decl->u.impl.receiver));
        pass.self_node = method->id;
        if (!report_mixed(&pass, module, method->id, method->func.params, method->func.body, method->func.result)) {
          report_declared(&pass, module, method->pos, &method->func, method);
        }
      }
    }
    view_list_free(&pass.views);
  }
  free_all_written_types(program, all_written);
}

static void store(MsFacts *facts, MsNode node, uint64_t mask) {
  if (node < facts->node_count) {
    facts->result_borrows[node] = mask;
  }
}

void ms_own_result_borrows(MsCheckProgram *program) {
  MsTy **written = all_written_types(program);
  const MsName self_name = ms_names_intern(program->names, ms_span_of_text("self"));
  for (uint32_t module = 0; module < program->modules.len; module++) {
    MsFacts *facts = &program->modules.ptr[module].facts;
    const MsModule *tree = program->modules.ptr[module].tree;
    Pass pass = {.program = program, .facts = facts, .self_module = module,
                 .self_name = self_name, .written = written[module]};
    for (uint32_t index = 0; facts->result_borrows != NULL && index < tree->ndecls; index++) {
      const MsDecl *decl = tree->decls[index];
      if (decl->kind == MS_D_FN) {
        pass.method = false;
        pass.call_views = true;
        pass.self_node = decl->id;
        store(facts, decl->id, declared_mask(&pass, &decl->u.fn, NULL));
      }
      for (uint32_t at = 0; decl->kind == MS_D_IMPL && at < decl->u.impl.methods.len; at++) {
        const MsMethod *method = decl->u.impl.methods.ptr[at];
        pass.method = true;
        pass.call_views = true;
        pass.look_receiver = pass.written != NULL && ms_own_look_record(program, written_type(&pass, decl->u.impl.receiver));
        pass.self_node = method->id;
        store(facts, method->id, declared_mask(&pass, &method->func, method));
      }
    }
  }
  free_all_written_types(program, written);
}

uint64_t ms_own_result_borrow_mask(const MsCheckProgram *program, uint32_t module, MsNode node) {
  if (module >= program->modules.len) {
    return 0;
  }
  const MsFacts *facts = &program->modules.ptr[module].facts;
  return facts->result_borrows != NULL && node < facts->node_count ? facts->result_borrows[node] : 0;
}

/* Whether an argument is flat data: a scalar, a String or Bytes holds no part another value could share. */
static bool flat_argument(const MsCheckProgram *program, MsTy ty) {
  const MsTyTable *types = &program->types;
  return ty != MS_TY_NONE && (ms_ty_is(types, ty, MS_BUILTIN_String) || ms_ty_is(types, ty, MS_BUILTIN_Bytes) ||
                              ms_ty_is(types, ty, MS_BUILTIN_Int) || ms_ty_is(types, ty, MS_BUILTIN_Bool) ||
                              ms_ty_is(types, ty, MS_BUILTIN_Float));
}

/* Whether the callee's declared result is a view (`&T`) into an argument. */
static bool callee_returns_view(const MsCheckProgram *program, const MsCall *call) {
  return call->callee_ty != MS_TY_NONE && ms_ty_kind(&program->types, call->callee_ty) == MS_TY_FUNCTION &&
         ms_ty_result_ref(&program->types, call->callee_ty);
}

/* A free function the runtime provides (`msstd_fs_create_directory`): its result is fresh when its signature
 * does not say `@borrows` and every argument is flat. */
static bool external_function_is_fresh(const MsCheckProgram *program, const MsCall *call, const MsFunc *func) {
  const MsNativeSig *sig = ms_native_sig_find(ms_names_span(program->names, func->name));
  const bool view = callee_returns_view(program, call);
  /* A result that holds only plain data (`Void!`, `Int`) cannot hold a part of an argument. */
  const MsTyTable *types = &program->types;
  MsTy result = ms_ty_result(types, call->callee_ty);
  if (result != MS_TY_NONE && ms_ty_is(types, result, MS_BUILTIN_Result) && ms_ty_arg_count(types, result) == 2) {
    result = ms_ty_args(types, result)[0];
  }
  if (sig != NULL && !view && result != MS_TY_NONE &&
      (ms_ty_is(types, result, MS_BUILTIN_Void) || ms_ty_is(types, result, MS_BUILTIN_Int) ||
       ms_ty_is(types, result, MS_BUILTIN_Bool) || ms_ty_is(types, result, MS_BUILTIN_Float))) {
    return true;
  }
  for (uint32_t index = 0; sig != NULL && index < call->arg_count; index++) {
    const MsCallArg *arg = &call->args[index];
    const bool known = arg->node.node != 0 && arg->node.module < program->modules.len;
    if (!known || !flat_argument(program, ms_facts_type(&program->modules.ptr[arg->node.module].facts, arg->node.node))) {
      return false;
    }
  }
  return sig != NULL && !view;
}

/* Whether the runtime native behind a bodiless declaration says its result is a fresh owner (no `@borrows`): a copy,
 * not a view into an argument. False when the table does not know the native. */
static bool native_result_is_fresh(const MsCheckProgram *program, const MsCall *call) {
  MsTy receiver = MS_TY_NONE;
  MsName name = 0;
  const MsFunc *func = ms_own_find_func(program, &call->callee);
  const MsMethodEntry *method = ms_check_method_at(program, call->callee.decl.module, call->callee.decl.node);
  if (method != NULL) {
    receiver = method->receiver;
    name = method->name;
  }
  if (func != NULL && receiver == MS_TY_NONE && func->external) {
    return external_function_is_fresh(program, call, func);
  }
  if (func != NULL && receiver == MS_TY_NONE) { /* an operation of an interface: the receiver is the first argument */
    const MsCallArg *first = call->arg_count > 0 ? &call->args[0] : NULL;
    if (first != NULL && first->node.node != 0 && first->node.module < program->modules.len) {
      receiver = ms_facts_type(&program->modules.ptr[first->node.module].facts, first->node.node);
      name = func->name;
    }
  }
  if (receiver == MS_TY_NONE) {
    return false;
  }
  /* The declaration's receiver names type variables (`List[T]`); the call's own receiver says the element. */
  const MsCallArg *first = call->arg_count > 0 ? &call->args[0] : NULL;
  if (first != NULL && first->source == MS_ARG_WRITTEN && first->node.node != 0 && first->node.module < program->modules.len) {
    const MsTy actual = ms_facts_type(&program->modules.ptr[first->node.module].facts, first->node.node);
    receiver = actual != MS_TY_NONE ? actual : receiver;
  }
  const char *type_name = ms_builtin_name(ms_ty_builtin(&program->types, receiver));
  const MsSpan operation = ms_names_span(program->names, name);
  const MsNativeSig *sig = ms_native_sig_find_method(ms_span_of_text(type_name), operation);
  (void)sig;
  return !callee_returns_view(program, call); /* a native whose declaration answers `&T` is a view */
}

/* The method or interface operation a callee ref declares, or NULL for a function. */
static const MsMethod *find_method(const MsCheckProgram *program, const MsRef *ref) {
  const MsMethodEntry *entry = ms_check_method_at(program, ref->decl.module, ref->decl.node);
  if (entry != NULL) {
    return entry->source;
  }
  const MsModule *tree = program->modules.ptr[ref->decl.module].tree;
  for (uint32_t index = 0; index < tree->ndecls; index++) {
    const MsDecl *decl = tree->decls[index];
    for (uint32_t at = 0; decl->kind == MS_D_INTERFACE && at < decl->u.iface.methods.len; at++) {
      if (decl->u.iface.methods.ptr[at]->id == ref->decl.node) {
        return decl->u.iface.methods.ptr[at];
      }
    }
  }
  return NULL;
}

/* A callee whose signature writes `hold` or `&` says which arguments its result keeps using; nothing else is consulted. */
static bool declared_borrow(const MsCheckProgram *program, const MsCall *call, const MsFunc *declared, uint32_t position,
                            bool *answer) {
  const MsMethod *method = find_method(program, &call->callee);
  const bool receiver = method != NULL;
  const MsMethodEntry *entry = method != NULL ? ms_check_method_at(program, call->callee.decl.module, call->callee.decl.node) : NULL;
  /* a `&` result of a method on a look record keeps what the look keeps, so the receiver counts as held */
  const bool receiver_holds = method != NULL && (method->holding || (entry != NULL && ref_written(declared->result) &&
                                                                     ms_own_look_record(program, entry->receiver)));
  bool any = receiver_holds;
  bool holds = receiver_holds && position == 0;
  for (uint32_t index = 0; index < declared->params.len; index++) {
    if (declared->params.ptr[index]->holding) {
      any = true;
      holds = holds || position == index + (receiver ? 1u : 0u);
    }
  }
  const MsTypeRef *result = declared->result;
  if (has_ref(result)) {
    any = true;
  }
  *answer = holds;
  return any;
}
bool ms_own_call_borrows(const MsCheckProgram *program, const MsCall *call, uint32_t position) {
  const MsRefKind kind = call->callee.kind;
  if (kind == MS_REF_OPERATION) {
    /* an interface operation answers what its declaration says: a new value unless it writes `hold` or `&` */
    const MsMethod *operation = find_method(program, &call->callee);
    bool written = false;
    return operation != NULL && declared_borrow(program, call, &operation->func, position, &written) && written;
  }
  if (kind != MS_REF_FUNCTION && kind != MS_REF_METHOD && kind != MS_REF_NATIVE) {
    if (kind == MS_REF_CASE || (kind == MS_REF_TYPE && (ms_own_look_field(program, call, position) || ms_own_look_carrier(program, call, position)))) {
      return true;
    }
    const MsTyTable *types = &program->types;
    return call->callee_ty != MS_TY_NONE && ms_ty_kind(types, call->callee_ty) == MS_TY_FUNCTION &&
           ms_ty_result_ref(types, call->callee_ty) && position < ms_ty_param_count(types, call->callee_ty) &&
           (ms_ty_params(types, call->callee_ty)[position].flags & MS_PARAM_HOLD) != 0;
  }
  const MsFunc *declared = ms_own_find_func(program, &call->callee);
  if (declared == NULL) {
    return !native_result_is_fresh(program, call); /* a native the compiler provides itself: its table says */
  }
  bool written = false;
  if (declared_borrow(program, call, declared, position, &written)) {
    return written;
  }
  if (declared->external) {
    const MsNativeSig *sig = ms_native_sig_find(ms_names_span(program->names, declared->name));
    (void)sig;
    return callee_returns_view(program, call); /* a runtime function answers a view only when its declaration says `&T` */
  }
  if (kind == MS_REF_NATIVE || declared->bodiless) {
    /* a native the compiler provides: the name list still says which answer a view (see the native table) */
    return !native_result_is_fresh(program, call);
  }
  /* a signature that writes no `hold` and no `&` answers a new value, except what a consumed receiver hands back */
  return position < 63 && (ms_own_result_borrow_mask(program, call->callee.decl.module, call->callee.decl.node) >> position & UINT64_C(1)) != 0;
}

bool ms_own_result_is_borrowed(const MsCheckProgram *program, uint32_t module, MsNode node) {
  return (ms_own_result_borrow_mask(program, module, node) & MS_RESULT_BORROWED) != 0;
}

const MsFunc *ms_own_find_func(const MsCheckProgram *program, const MsRef *ref) {
  const MsMethodEntry *entry = ms_check_method_at(program, ref->decl.module, ref->decl.node);
  if (entry != NULL) {
    return &entry->source->func;
  }
  if (program->decl_symbols != NULL && ref->decl.module < program->decl_modules_len) {
    const uint32_t base = program->decl_base[ref->decl.module];
    if (ref->decl.node < program->decl_base[ref->decl.module + 1] - base) {
      const MsSymbolId sid = program->decl_symbols[base + ref->decl.node];
      if (sid != 0 && sid < program->symbols.len) {
        const MsSymbol *sym = &program->symbols.ptr[sid];
        if (sym->module == ref->decl.module && sym->decl != NULL && sym->decl->kind == MS_D_FN &&
            sym->decl->id == ref->decl.node) {
          return &sym->decl->u.fn;
        }
      }
    }
  }
  const MsModule *tree = program->modules.ptr[ref->decl.module].tree;
  for (uint32_t index = 0; index < tree->ndecls; index++) {
    const MsDecl *decl = tree->decls[index];
    if (decl->kind == MS_D_FN && decl->id == ref->decl.node) {
      return &decl->u.fn;
    }
    if (decl->kind != MS_D_INTERFACE) {
      continue;
    }
    for (uint32_t at = 0; at < decl->u.iface.methods.len; at++) {
      if (decl->u.iface.methods.ptr[at]->id == ref->decl.node) {
        return &decl->u.iface.methods.ptr[at]->func;
      }
    }
  }
  return NULL;
}

MsNativeGet ms_own_native_get(const MsCheckProgram *program, const MsFacts *facts, const MsExpr *call) {
  const MsExpr *callee = call->kind == MS_E_CALL ? call->u.call.callee : NULL;
  const MsCall *fact = callee != NULL ? ms_facts_call(facts, call->id) : NULL;
  if (fact == NULL || callee->kind != MS_E_MEMBER || !ms_span_is_text(ms_names_span(program->names, callee->u.member.name), "get")) {
    return MS_NATIVE_GET_NONE;
  }
  const MsTyTable *types = &program->types;
  const MsTy held = ms_own_read_type(facts, callee->u.member.left);
  if (held == MS_TY_NONE) {
    return MS_NATIVE_GET_NONE;
  }
  if (call->u.call.args.len == 1) {
    return ms_ty_is(types, held, MS_BUILTIN_Map) ? MS_NATIVE_GET_MAP
           : ms_ty_is(types, held, MS_BUILTIN_List) ? MS_NATIVE_GET_LIST
                                                    : MS_NATIVE_GET_NONE;
  }
  return call->u.call.args.len == 0 && (ms_ty_is(types, held, MS_BUILTIN_Nullable) || ms_ty_is(types, held, MS_BUILTIN_Result))
             ? MS_NATIVE_GET_PAYLOAD
             : MS_NATIVE_GET_NONE;
}

bool ms_own_declared_ref_result(const MsCheckProgram *program, const MsRef *callee) {
  const MsFunc *declared = ms_own_find_func(program, callee);
  return declared != NULL && declared->result != NULL && declared->result->is_ref;
}

bool ms_own_written_ok_is_ref(const MsCheckProgram *program, const MsTypeRef *result) {
  if (result == NULL || result->kind != MS_TYPE_NAMED || result->args.len < 1) {
    return false;
  }
  const MsTypeRef *ok = result->args.ptr[0];
  while (ok->kind == MS_TYPE_NAMED && !ok->is_ref && ok->args.len == 1 &&
         ms_span_is_text(ms_names_span(program->names, ok->name), "Nullable")) {
    ok = ok->args.ptr[0];
  }
  return ok->is_ref;
}
