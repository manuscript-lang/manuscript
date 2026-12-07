/* compiler/own/closers.c: fills the `closers` fact table (see closers.h). */
#include "compiler/own/closers.h"
#include "compiler/own/bind.h"
#include "compiler/own/callable.h"
#include "compiler/own/taken.h"
#include "compiler/own/result_borrows.h"

#include "base/sort.h"
#include "compiler/check/methods.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"

typedef struct Closers {
  MsCheckProgram *program;
  MsClassifier *classes;
  MsFacts *facts;
  uint32_t module;
  MsName close;
  size_t first;        /* the first closer of the callable being walked */
  uint32_t lambdas;    /* lambdas open around the node being visited */
  uint32_t escaping;   /* of those, the lambdas that outlive the statement: they take what they capture */
  MsBindingList own;   /* parameters of the lambdas visited: used in their body they are not captures */
} Closers;

static bool is_last_read(const Closers *pass, const MsExpr *expr) {
  return expr != NULL && expr->kind == MS_E_NAME && pass->facts->last != NULL &&
         expr->id < pass->facts->node_count && pass->facts->last[expr->id] != 0;
}

/* The `close()` method `ty` implements, or NULL. */
static const MsMethodEntry *close_method(Closers *pass, MsTy ty) {
  MsMethodMatchList found = {0};
  ms_check_find_method(pass->program, ty, pass->close, &found);
  const MsMethodEntry *entry = NULL;
  for (size_t index = 0; entry == NULL && index < found.len; index++) {
    const MsMethodEntry *candidate = found.ptr[index].entry;
    if (candidate != NULL && candidate->source->func.params.len == 0 && !candidate->source->func.external) {
      entry = candidate;
    }
  }
  ms_method_match_list_free(&found);
  return entry;
}

static uint16_t flags_of(const MsMethodEntry *entry) {
  return (uint16_t)((entry->source->consuming ? MS_CLOSER_CONSUMES : 0) |
                    (entry->source->mutating ? MS_CLOSER_WRITES_BACK : 0));
}

bool ms_own_closer_of(MsCheckProgram *program, MsTy ty, MsCloser *out) {
  Closers pass = {.program = program, .close = ms_names_intern(program->names, ms_span_of_text("close"))};
  if (ty == MS_TY_NONE) {
    return false;
  }
  if (ms_ty_kind(&program->types, ty) == MS_TY_CONTRACT) {
    /* An interface value closes through its own `close` operation, which takes it. */
    *out = (MsCloser){.flags = MS_CLOSER_CONSUMES};
    return ms_check_closeable(program, ty);
  }
  if (!ms_check_closeable(program, ty)) {
    /* A holder without a close of its own closes the resources it holds. */
    *out = (MsCloser){.flags = MS_CLOSER_PARTS | MS_CLOSER_CONSUMES};
    return ms_check_holds_resource(program, ty);
  }
  const MsMethodEntry *entry = close_method(&pass, ty);
  if (entry == NULL) {
    return false;
  }
  *out = (MsCloser){.method = {entry->module, entry->source->id}, .flags = flags_of(entry)};
  return true;
}

/* Records the closer of the binding site `node`, a binding `ref_kind`/`local` of type `ty`, when `ty` is closed
 * at scope end. A type variable may be closed in some instances, so it is recorded to be decided there. */
static void add_closer(Closers *pass, MsNode node, MsRefKind ref_kind, uint32_t local, MsTy ty) {
  MsCloser closer = {.node = node, .ref_kind = ref_kind, .local = local};
  if (ty != MS_TY_NONE && ms_ty_has_variable(&pass->program->types, ty)) {
    closer.flags = MS_CLOSER_GENERIC;
  } else if (!ms_own_closer_of(pass->program, ty, &closer)) {
    return;
  } else {
    closer.node = node;
    closer.ref_kind = ref_kind;
    closer.local = local;
  }
  ms_closer_list_push(&pass->facts->closers, closer);
}

/* The names a destructuring binds close like a plain binding of the same type, when the part is taken from the
 * record or list the pattern reads; lowering decides which parts it takes. */
static void add_pattern_closers(Closers *pass, const MsPattern *pattern, bool is_var) {
  if (pattern->kind == MS_P_NAME) {
    const MsRef *ref = ms_facts_ref(pass->facts, pattern->id);
    if (ref != NULL && ref->kind == MS_REF_LOCAL) {
      const size_t before = pass->facts->closers.len;
      add_closer(pass, pattern->id, MS_REF_LOCAL, ref->local, ms_facts_type(pass->facts, pattern->id));
      if (is_var && pass->facts->closers.len > before) {
        pass->facts->closers.ptr[before].flags |= MS_CLOSER_VAR;
      }
    }
  } else if (pattern->kind == MS_P_LIST) {
    for (uint32_t at = 0; at < pattern->u.list.len; at++) {
      add_pattern_closers(pass, pattern->u.list.ptr[at], is_var);
    }
  } else {
    for (uint32_t at = 0; at < pattern->u.fields.len; at++) {
      add_pattern_closers(pass, pattern->u.fields.ptr[at].pattern, is_var);
    }
  }
}

/* `xs.first()` or `xs.last()` on a list: the element is read in place, so the list keeps and closes it. */
static bool reads_list_end(const Closers *pass, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (call->u.call.args.len != 0 || callee->kind != MS_E_MEMBER || ms_facts_call(pass->facts, call->id) == NULL) {
    return false;
  }
  const MsSpan name = ms_names_span(pass->program->names, callee->u.member.name);
  const MsTy held = ms_facts_type(pass->facts, callee->u.member.left->id);
  return (ms_span_is_text(name, "first") || ms_span_is_text(name, "last")) && held != MS_TY_NONE &&
         ms_ty_is(&pass->program->types, held, MS_BUILTIN_List);
}

static void visit_stmt(void *ctx, const MsStmt *stmt) {
  Closers *pass = ctx;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind != MS_P_NAME) {
    add_pattern_closers(pass, stmt->u.bind.pattern, stmt->u.bind.is_mutable);
    return;
  }
  if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.binding->kind == MS_P_NAME &&
      (!stmt->u.branch.is_mutable || stmt->u.branch.cond->kind == MS_E_CALL)) {
    /* `if r := value { ... }` owns the payload it binds, and so does `if var r = call() { ... }`, whose result has no place to
     * write back to. */
    const MsRef *bound = ms_facts_ref(pass->facts, stmt->u.branch.binding->id);
    /* A read that answers a part of its receiver in place (`m.get(k)`) lends the payload: its owner closes it. */
    const bool lent = !stmt->u.branch.is_mutable && stmt->u.branch.cond->kind == MS_E_CALL &&
                      (ms_own_native_get(pass->program, pass->facts, stmt->u.branch.cond) != MS_NATIVE_GET_NONE ||
                       reads_list_end(pass, stmt->u.branch.cond));
    if (bound != NULL && bound->kind == MS_REF_LOCAL && !lent) {
      const size_t before = pass->facts->closers.len;
      add_closer(pass, stmt->u.branch.binding->id, MS_REF_LOCAL, bound->local, ms_facts_type(pass->facts, stmt->u.branch.binding->id));
      if (stmt->u.branch.is_mutable && pass->facts->closers.len > before) {
        pass->facts->closers.ptr[before].flags |= MS_CLOSER_VAR;
      }
    }
    return;
  }
  if (stmt->kind == MS_S_FOR &&
      (ms_facts_use(pass->facts, stmt->u.each.iter->id) == MS_USE_MOVE || is_last_read(pass, stmt->u.each.iter))) {
    /* A loop that consumes its list owns each element in its round. */
    const MsRef *item = ms_facts_ref(pass->facts, stmt->id);
    const MsTyTable *types = &pass->program->types;
    const MsTy list = ms_facts_type(pass->facts, stmt->u.each.iter->id);
    if (list != MS_TY_NONE && ms_ty_is(types, list, MS_BUILTIN_List)) {
      if (item != NULL && item->kind == MS_REF_LOCAL && ms_ty_arg_count(types, list) == 1) {
        add_closer(pass, stmt->id, MS_REF_LOCAL, item->local, ms_ty_args(types, list)[0]);
      }
      return;
    }
  }
  if (stmt->kind == MS_S_FOR) {
    /* An iterator hands each item to the loop, which owns it for the round. */
    const MsRef *item = ms_facts_ref(pass->facts, stmt->id);
    const MsTyTable *types = &pass->program->types;
    const MsTy source = ms_facts_type(pass->facts, stmt->u.each.iter->id);
    const bool collection = source == MS_TY_NONE || ms_ty_is(types, source, MS_BUILTIN_List) ||
                            ms_ty_is(types, source, MS_BUILTIN_Set) || ms_ty_is(types, source, MS_BUILTIN_Map);
    if (item != NULL && item->kind == MS_REF_LOCAL && !collection && ms_ty_kind(types, source) == MS_TY_TYPE) {
      add_closer(pass, stmt->id, MS_REF_LOCAL, item->local, ms_facts_type(pass->facts, stmt->id));
    }
    return;
  }
  if (stmt->kind != MS_S_BIND || stmt->u.bind.pattern->kind != MS_P_NAME) {
    return;
  }
  const MsNode node = stmt->u.bind.pattern->id;
  const MsRef *ref = ms_facts_ref(pass->facts, node);
  if (ref == NULL || ref->kind != MS_REF_LOCAL) {
    return;
  }
  const MsNativeGet read = !stmt->u.bind.is_mutable && stmt->u.bind.value->kind == MS_E_CALL
                               ? ms_own_native_get(pass->program, pass->facts, stmt->u.bind.value)
                               : MS_NATIVE_GET_NONE;
  const bool list_end = !stmt->u.bind.is_mutable && stmt->u.bind.value->kind == MS_E_CALL && reads_list_end(pass, stmt->u.bind.value);
  if (read == MS_NATIVE_GET_LIST || read == MS_NATIVE_GET_MAP || list_end) {
    return; /* a read that answers a part of its receiver in place (`xs.get(i)`, `xs.first()`) lends it: its owner closes it */
  }
  const size_t before = pass->facts->closers.len;
  add_closer(pass, node, MS_REF_LOCAL, ref->local, ms_facts_type(pass->facts, node));
  if (stmt->u.bind.is_mutable && pass->facts->closers.len > before) {
    pass->facts->closers.ptr[before].flags |= MS_CLOSER_VAR;
  }
  if (stmt->u.bind.is_mutable && pass->facts->closers.len == before) {
    /* A `var` holds its value in a slot that drops it, so that a move out of the `var` leaves nothing to drop. */
    const MsCloser drop = {.node = node, .ref_kind = MS_REF_LOCAL, .local = ref->local,
                           .flags = MS_CLOSER_DROP | MS_CLOSER_CONSUMES};
    ms_closer_list_push(&pass->facts->closers, drop);
  }
}

/* The type of what binding `at` of an arm over the case `kase` of `scrutinee` binds. */
static MsTy bound_type(const Closers *pass, MsTy scrutinee, uint32_t kase, uint32_t at) {
  const MsTyTable *types = &pass->program->types;
  const bool result = ms_ty_is(types, scrutinee, MS_BUILTIN_Result);
  if (result || ms_ty_is(types, scrutinee, MS_BUILTIN_Nullable)) {
    const uint32_t which = result ? kase : 0; /* `ok` and `error` carry the first and second argument, `some` its only one */
    return at == 0 && ms_ty_arg_count(types, scrutinee) > which ? ms_ty_args(types, scrutinee)[which] : MS_TY_NONE;
  }
  const MsDef *def = ms_check_def_of(pass->program, scrutinee);
  if (def == NULL || ms_ty_kind(types, scrutinee) != MS_TY_ALTERNATIVE || kase >= def->cases.len ||
      at >= def->cases.ptr[kase].fields.len) {
    return MS_TY_NONE;
  }
  return ms_check_part_type(pass->program, scrutinee, def, def->cases.ptr[kase].fields.ptr[at].ty);
}

/* `match call() { ... }` over an alternative: an arm that binds a part of a call's result owns it, so a resource it holds
 * closes where the arm ends unless the arm moves it on. The closer is keyed on the arm and names the first binding
 * that holds a resource. */
static void visit_match(void *ctx, const MsExpr *expr) {
  Closers *pass = ctx;
  const MsExpr *subject = expr->kind == MS_E_MATCH ? expr->u.match.scrutinee : NULL;
  const bool owned = subject != NULL && (subject->kind == MS_E_CALL ||
                                         (subject->kind == MS_E_NAME && ms_facts_use(pass->facts, subject->id) == MS_USE_MOVE));
  const MsTy scrutinee = owned ? ms_facts_type(pass->facts, subject->id) : MS_TY_NONE;
  if (scrutinee == MS_TY_NONE) {
    return;
  }
  for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
    const MsArm *arm = expr->u.match.arms.ptr[index];
    const MsRef *bound = ms_facts_ref(pass->facts, arm->id);
    if (bound == NULL || bound->kind != MS_REF_CASE) {
      continue;
    }
    for (uint32_t at = 0; at < arm->bindings.len; at++) {
      const MsTy ty = bound_type(pass, scrutinee, bound->index, at);
      if (ty != MS_TY_NONE && (ms_check_holds_resource(pass->program, ty) || ms_ty_has_variable(&pass->program->types, ty))) {
        add_closer(pass, arm->id, MS_REF_LOCAL, bound->local + at, ty);
        break;
      }
    }
  }
}

/* A `move` parameter is owned by its body. */
static void add_params(Closers *pass, MsParams params, uint64_t taken) {
  for (uint32_t index = 0; index < params.len; index++) {
    const MsNode node = params.ptr[index]->id;
    const MsRef *ref = ms_facts_ref(pass->facts, node);
    if ((params.ptr[index]->moving || (index < 64 && (taken >> index & UINT64_C(1)) != 0)) && ref != NULL && ref->kind == MS_REF_PARAM) {
      add_closer(pass, node, MS_REF_PARAM, ref->local, ms_facts_type(pass->facts, node));
    }
  }
}

static const MsMethodEntry *entry_of(const Closers *pass, const MsMethod *method) {
  return ms_check_method_at(pass->program, pass->module, method->id);
}

/* Whether a field of `ty` holds a resource. */
static bool fields_hold_resource(Closers *pass, MsTy ty) {
  const MsDef *def = ms_check_def_of(pass->program, ty);
  for (size_t index = 0; def != NULL && ms_ty_kind(&pass->program->types, ty) == MS_TY_TYPE && index < def->fields.len; index++) {
    if (ms_check_holds_resource(pass->program, ms_check_part_type(pass->program, ty, def, def->fields.ptr[index].ty))) {
      return true;
    }
  }
  return false;
}

/* The receiver of a method that consumes it is owned by the body; in `close` itself it only closes its fields. */
static void add_receiver(Closers *pass, const MsMethod *method) {
  const MsMethodEntry *entry = entry_of(pass, method);
  if (method->consuming && entry != NULL && method->func.name == pass->close && fields_hold_resource(pass, entry->receiver) &&
      !ms_ty_has_variable(&pass->program->types, entry->receiver)) {
    ms_closer_list_push(&pass->facts->closers, (MsCloser){.node = method->id, .ref_kind = MS_REF_PARAM, .local = 0,
                                                            .flags = MS_CLOSER_PARTS | MS_CLOSER_CONSUMES | MS_CLOSER_FIELDS});
    return;
  }
  if (!method->consuming || entry == NULL || method->func.name == pass->close) {
    return;
  }
  add_closer(pass, method->id, MS_REF_PARAM, 0, entry->receiver);
}

static int64_t compare(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const MsNode left = ((const MsCloser *)(const void *)a)->node;
  const MsNode right = ((const MsCloser *)(const void *)b)->node;
  return left < right ? -1 : left > right;
}

/* Whether `node` is the parameter of a lambda visited: its index is its own, so an outer parameter of the same index is not it. */
static bool is_lambda_param(const Closers *pass, MsNode node) {
  for (size_t index = 0; index < pass->own.len; index++) {
    if (pass->own.ptr[index] == node) {
      return true;
    }
  }
  return false;
}

static MsCloser *find_ref(Closers *pass, const MsRef *ref) {
  for (size_t index = pass->first; index < pass->facts->closers.len; index++) {
    MsCloser *closer = &pass->facts->closers.ptr[index];
    if (closer->ref_kind == ref->kind && closer->local == ref->local &&
        !(ref->kind == MS_REF_PARAM && closer->node != ref->decl.node && is_lambda_param(pass, closer->node))) {
      return closer;
    }
  }
  return NULL;
}

static void flag(Closers *pass, const MsRef *ref, uint16_t flags) {
  MsCloser *closer = ref == NULL ? NULL : find_ref(pass, ref);
  if (closer != NULL) {
    closer->flags = (uint16_t)(closer->flags | flags);
  }
}

/* A member assigned in a closed `var`, and a `var` argument or receiver, change the binding in place. */
static void flag_root(Closers *pass, const MsExpr *place, uint16_t flags) {
  const MsExpr *root = place;
  while (root->kind == MS_E_MEMBER) {
    root = root->u.member.left;
  }
  if (root->kind == MS_E_NAME) {
    flag(pass, ms_facts_ref(pass->facts, root->id), flags);
  }
}

/* A call that returns a value which may hold a resource (or whose type is not known yet) may take a part out of
 * a holder it is given, or called on: a holder closes whole only when no call does. */
/* Whether `call` leaves the holder `value` whole: its result is a view of it, or the callee changes it in place (a
 * `var` argument, a mutating method), so what it hands out leaves the holder consistent. */
static bool keeps_holder(const Closers *pass, const MsExpr *call, const MsExpr *value) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  for (uint32_t index = 0; fact != NULL && index < fact->arg_count; index++) {
    if (fact->args[index].source != MS_ARG_WRITTEN || fact->args[index].node.node != value->id) {
      continue;
    }
    if (ms_own_call_borrows(pass->program, fact, index) || (fact->args[index].flags & MS_PARAM_VAR) != 0) {
      return true;
    }
    if (fact->callee.kind == MS_REF_METHOD) {
      const MsMethodEntry *entry = ms_check_method_at(pass->program, fact->callee.decl.module, fact->callee.decl.node);
      if (entry != NULL && entry->source->mutating && !entry->source->consuming) {
        return true;
      }
    }
  }
  return false;
}

/* A parameter the callable owns (`move`) hands its payload out through a view of it at its last use; a borrowed
 * parameter has no closer, so flagging it changes nothing. */
static bool names_param(const Closers *pass, const MsExpr *place) {
  const MsRef *ref = place->kind == MS_E_NAME ? ms_facts_ref(pass->facts, place->id) : NULL;
  return ref != NULL && ref->kind == MS_REF_PARAM;
}

static void flag_taken_by(Closers *pass, const MsExpr *call) {
  /* `value.get()` handed on takes the payload out of `value` at that call, which lowering does on the path that
   * reaches it: the paths that do not still close `value`. */
  if (ms_facts_use(pass->facts, call->id) == MS_USE_MOVE &&
      ms_own_native_get(pass->program, pass->facts, call) == MS_NATIVE_GET_PAYLOAD) {
    return;
  }
  const MsTy result = ms_facts_type(pass->facts, call->id);
  if (result == MS_TY_NONE ||
      !(ms_ty_has_variable(&pass->program->types, result) || ms_check_holds_resource(pass->program, result))) {
    return;
  }
  /* A constructor (`error(cause)`, `Pair(a, b)`) stores each argument whole: no part of one leaves it, and the use that
   * moves a name flags it moved. */
  const MsRef *callee = ms_facts_ref(pass->facts, call->u.call.callee->id);
  const bool constructor = callee != NULL && (callee->kind == MS_REF_TYPE || callee->kind == MS_REF_CASE);
  for (uint32_t index = 0; index < call->u.call.args.len; index++) {
    const MsExpr *arg = call->u.call.args.ptr[index].value;
    if (constructor && arg->kind == MS_E_NAME) {
      continue;
    }
    const MsTy arg_ty = ms_facts_type(pass->facts, arg->id);
    /* An argument that holds no resource has none to hand to the result. */
    if (arg_ty != MS_TY_NONE && !ms_ty_has_variable(&pass->program->types, arg_ty) &&
        !ms_check_holds_resource(pass->program, arg_ty)) {
      continue;
    }
    if (!keeps_holder(pass, call, arg) || names_param(pass, arg)) {
      flag_root(pass, arg, MS_CLOSER_TAKEN);
    }
  }
  if (call->u.call.callee->kind == MS_E_MEMBER &&
      (!keeps_holder(pass, call, call->u.call.callee->u.member.left) || names_param(pass, call->u.call.callee->u.member.left))) {
    flag_root(pass, call->u.call.callee->u.member.left, MS_CLOSER_TAKEN);
  }
}

static void visit_call_changes(Closers *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL) {
    return;
  }
  const MsMethodEntry *method_entry =
      fact->callee.kind == MS_REF_METHOD
          ? ms_check_method_at(pass->program, fact->callee.decl.module, fact->callee.decl.node)
          : NULL;
  for (uint32_t index = 0; index < fact->arg_count; index++) {
    const MsCallArg *arg = &fact->args[index];
    const MsExpr *written = NULL;
    if (arg->source != MS_ARG_WRITTEN) {
      continue;
    }
    for (uint32_t at = 0; at < call->u.call.args.len; at++) {
      if (call->u.call.args.ptr[at].value->id == arg->node.node) {
        written = call->u.call.args.ptr[at].value;
      }
    }
    if (written == NULL && call->u.call.callee->kind == MS_E_MEMBER && call->u.call.callee->u.member.left->id == arg->node.node) {
      written = call->u.call.callee->u.member.left;
    }
    const MsMethodEntry *entry = index == 0 ? method_entry : NULL;
    if (written != NULL && ((arg->flags & MS_PARAM_VAR) != 0 || (entry != NULL && entry->source->mutating))) {
      flag_root(pass, written, MS_CLOSER_MUTATED);
    }
  }
}

static void visit_stmt_changes(void *ctx, const MsStmt *stmt) {
  Closers *pass = ctx;
  if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.member_target && stmt->u.assign.target != NULL) {
    flag_root(pass, stmt->u.assign.target, MS_CLOSER_MUTATED);
    if (stmt->u.assign.target->kind == MS_E_MEMBER && !stmt->u.assign.has_compound) {
      /* A field that holds a resource closes the value an assignment replaces. */
      add_closer(pass, stmt->u.assign.target->id, MS_REF_LOCAL, 0, ms_facts_type(pass->facts, stmt->u.assign.target->id));
    }
  } else if (stmt->kind == MS_S_FOR && is_last_read(pass, stmt->u.each.iter)) {
    const MsTyTable *types = &pass->program->types;
    const MsTy list = ms_facts_type(pass->facts, stmt->u.each.iter->id);
    if (list != MS_TY_NONE && ms_ty_is(types, list, MS_BUILTIN_List) && ms_ty_arg_count(types, list) == 1) {
      const MsTy elem = ms_ty_args(types, list)[0];
      if (ms_ty_has_variable(types, elem) || ms_class_of(pass->classes, elem) != MS_CLASS_COPY) {
        flag(pass, ms_facts_ref(pass->facts, stmt->u.each.iter->id), MS_CLOSER_MOVED);
      }
    }
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && !stmt->u.branch.is_mutable &&
             is_last_read(pass, stmt->u.branch.cond)) {
    flag(pass, ms_facts_ref(pass->facts, stmt->u.branch.cond->id), MS_CLOSER_MOVED);
  }
}

/* The uses of a closed binding that decide how its scope may close it. */
static void visit_expr(void *ctx, const MsExpr *expr) {
  Closers *pass = ctx;
  if (expr->kind == MS_E_LAMBDA) {
    pass->lambdas++;
    pass->escaping += ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE ? 1u : 0u;
    for (size_t index = 0; index < expr->u.lambda.params.len; index++) {
      ms_binding_list_push(&pass->own, expr->u.lambda.params.ptr[index]->id);
    }
    /* A parameter the lambda's function type takes by `move` is owned by its body, as a function's is. */
    const MsTy fn_ty = ms_facts_type(pass->facts, expr->id);
    const MsTyTable *types = &pass->program->types;
    for (uint32_t index = 0; fn_ty != MS_TY_NONE && ms_ty_kind(types, fn_ty) == MS_TY_FUNCTION &&
                             index < expr->u.lambda.params.len && index < ms_ty_param_count(types, fn_ty);
         index++) {
      const MsNode node = expr->u.lambda.params.ptr[index]->id;
      const MsRef *ref = ms_facts_ref(pass->facts, node);
      if ((ms_ty_params(types, fn_ty)[index].flags & MS_PARAM_MOVE) != 0 && ref != NULL && ref->kind == MS_REF_PARAM) {
        add_closer(pass, node, MS_REF_PARAM, ref->local, ms_facts_type(pass->facts, node));
      }
    }
    return;
  }
  if (expr->kind == MS_E_CALL) {
    visit_call_changes(pass, expr);
    flag_taken_by(pass, expr);
  }
  if (expr->kind == MS_E_MATCH && is_last_read(pass, expr->u.match.scrutinee)) {
    const MsTy scrut = ms_facts_type(pass->facts, expr->u.match.scrutinee->id);
    if (scrut != MS_TY_NONE && (ms_ty_is(&pass->program->types, scrut, MS_BUILTIN_Nullable) ||
                                ms_ty_kind(&pass->program->types, scrut) == MS_TY_ALTERNATIVE)) {
      flag(pass, ms_facts_ref(pass->facts, expr->u.match.scrutinee->id), MS_CLOSER_MOVED);
    }
  }
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR && is_last_read(pass, expr->u.bin.left)) {
    const MsTy left = ms_facts_type(pass->facts, expr->u.bin.left->id);
    if (left != MS_TY_NONE && ms_ty_is(&pass->program->types, left, MS_BUILTIN_Nullable)) {
      flag(pass, ms_facts_ref(pass->facts, expr->u.bin.left->id), MS_CLOSER_MOVED);
    }
  }
  if (expr->kind == MS_E_CALL && expr->u.call.callee->kind == MS_E_MEMBER && expr->u.call.args.len == 0 &&
      expr->u.call.callee->u.member.left->kind == MS_E_NAME && is_last_read(pass, expr->u.call.callee->u.member.left) &&
      ms_own_native_get(pass->program, pass->facts, expr) == MS_NATIVE_GET_PAYLOAD) { /* `r.get()` at the last read of `r` may take the payload out of it: a `var` then moves */
    flag(pass, ms_facts_ref(pass->facts, expr->u.call.callee->u.member.left->id), MS_CLOSER_MOVED);
  }
  if (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY && expr->u.bin.left->kind == MS_E_NAME &&
      ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE) { /* `r?` moves the payload out of the Result `r` */
    flag(pass, ms_facts_ref(pass->facts, expr->u.bin.left->id), MS_CLOSER_PARTIAL);
  }
  const MsExpr *root = expr;
  while (root->kind == MS_E_MEMBER) {
    root = root->u.member.left;
  }
  if (expr->kind != MS_E_NAME && expr->kind != MS_E_MEMBER) {
    return;
  }
  const MsRef *ref = root->kind == MS_E_NAME ? ms_facts_ref(pass->facts, root->id) : NULL;
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM)) {
    return;
  }
  bool own_param = false;
  for (size_t index = 0; index < pass->own.len; index++) {
    own_param = own_param || pass->own.ptr[index] == ref->decl.node;
  }
  if (pass->lambdas != 0 && !own_param) { /* a lambda's own parameter is not a capture: its uses are its body's */
    /* A local a lambda that outlives the statement captures moves into it, on the paths that build the lambda, and its
     * scope closes it on the others; any other capture leaves the ownership to the closure. */
    if (pass->escaping != 0 && ref->kind == MS_REF_LOCAL) {
      flag(pass, ref, MS_CLOSER_MOVED);
    } else if (pass->escaping != 0 || ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE) {
      flag(pass, ref, MS_CLOSER_PARTIAL);
    } /* a lambda that stays in its maker only reads the capture in place: the scope still closes it */
  } else if (ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE) {
    const MsExpr *inner = ms_own_unwrap_callable(expr);
    /* A method value that leaves its maker carries its receiver along: the whole binding moves into the closure. */
    const bool method_value = ms_own_is_method_value(pass->facts, inner) && inner->u.member.left->kind == MS_E_NAME;
    flag(pass, ref, method_value || expr->kind == MS_E_NAME ? MS_CLOSER_MOVED : MS_CLOSER_PARTIAL);
  }
}

static void leave_expr(void *ctx, const MsExpr *expr) {
  Closers *pass = ctx;
  if (expr->kind == MS_E_LAMBDA) {
    pass->lambdas--;
    pass->escaping -= ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE ? 1u : 0u;
  }
}

static void callable(Closers *pass, MsNode node, const MsMethod *method, MsParams params, MsStmts body) {
  pass->first = pass->facts->closers.len;
  pass->lambdas = 0;
  pass->escaping = 0;
  pass->own.len = 0;
  if (method != NULL) {
    add_receiver(pass, method);
  }
  add_params(pass, params, ms_own_taken_mask(pass->program, pass->module, node));
  const MsVisitor binds = {.ctx = pass, .stmt = visit_stmt, .expr = visit_match};
  ms_walk_callable(&binds, params, body);
  const MsVisitor uses = {.ctx = pass, .stmt = visit_stmt_changes, .expr = visit_expr, .leave_expr = leave_expr};
  ms_walk_callable(&uses, params, body);
}

void ms_own_closers(MsCheckProgram *program, MsClassifier *classes) {
  Closers pass = {.program = program, .classes = classes, .close = ms_names_intern(program->names, ms_span_of_text("close"))};
  for (uint32_t module = 0; module < program->modules.len; module++) {
    pass.facts = &program->modules.ptr[module].facts;
    pass.module = module;
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      const MsDecl *decl = tree->decls[index];
      if (decl->kind == MS_D_FN && !decl->u.fn.deferred) {
        callable(&pass, decl->id, NULL, decl->u.fn.params, decl->u.fn.body);
      }
      if (decl->kind == MS_D_TEST) {
        callable(&pass, decl->id, NULL, (MsParams){0}, decl->u.test.body);
      }
      for (uint32_t at = 0; decl->kind == MS_D_IMPL && at < decl->u.impl.methods.len; at++) {
        const MsMethod *method = decl->u.impl.methods.ptr[at];
        if (!method->func.deferred) {
          callable(&pass, method->id, method, method->func.params, method->func.body);
        }
      }
    }
    ms_sort((uint8_t *)(void *)pass.facts->closers.ptr, pass.facts->closers.len, sizeof(MsCloser), compare, NULL);
  }
}
