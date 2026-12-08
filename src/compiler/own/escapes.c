/* compiler/own/escapes.c: which closures escape and parameter transfer modes (see own_internal.h). */
#include "compiler/own/own_internal.h"

#include "base/map.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"

typedef struct Callable {
  MsParams params;
  MsStmts body;
  MsNode id;      /* the declaration node a call's callee names */
  uint32_t first; /* the index of the first written parameter (1 after a receiver) */
  bool returns_promise;
} Callable;

MS_LIST_DEFINE(CallableList, callable_list, Callable)
typedef struct Tie {
  MsNode lambda; /* a closure passed to a parameter that holds it in what the callee returns ... */
  MsNode call;   /* ... so it escapes when this call's result does */
} Tie;

typedef struct Alias {
  uint32_t binding; /* `body` in `body := work` */
  MsNode rhs;       /* node id of `work` */
  uint32_t target;  /* binding id of `work` */
} Alias;

MS_LIST_DEFINE(TieList, tie_list, Tie)
MS_LIST_DEFINE(AliasList, alias_list, Alias)
MS_MAP_DEFINE(KeptMap, kept_map, uint64_t, bool, ms_hash_u64_key, ms_equal_u64_key)

typedef struct Module {
  CallableList callables;
  TieList stored; /* a call whose result a local collection takes (`running.append(promise(..))`): `call` is the call, `lambda` the collection's binding */
  uint8_t *ok;  /* per node: a name or lambda consumed in place (called, or passed to a parameter not kept) */
  uint8_t *bad; /* per binding site: used where it may be kept, or captured by an escaping closure */
  uint8_t *kept; /* per binding site: used where it may be kept */
  uint8_t *held; /* per binding site: captured by an escaping closure, or handed to a parameter that holds it */
  uint8_t *moved; /* per binding site: read where ownership leaves it */
  uint8_t *holdn; /* per node: a name passed to a parameter that holds it */
  uint8_t *kept_result; /* per node: a call whose result is returned, stored, or passed to a keeping parameter */
  TieList ties;
} Module;

typedef struct Escapes {
  MsCheckProgram *program;
  Module *modules;
  KeptMap kept;
  KeptMap held; /* parameters a callee captures in a closure it keeps: the argument lives as long as the result */
  uint32_t module; /* the module being walked */
  bool changed;
} Escapes;

static uint64_t kept_key(uint32_t module, MsNode node, uint32_t index) {
  return ((uint64_t)module << 48) | ((uint64_t)node << 8) | (index & 0xffu);
}

static bool is_kept(const Escapes *pass, uint32_t module, MsNode node, uint32_t index) {
  const bool *kept = kept_map_get(&pass->kept, kept_key(module, node, index));
  return kept != NULL && *kept;
}

static bool is_held(const Escapes *pass, uint32_t module, MsNode node, uint32_t index) {
  const bool *held = kept_map_get(&pass->held, kept_key(module, node, index));
  return held != NULL && *held;
}

/* ---- collecting the callables ---- */

static bool result_is_promise(const MsCheckProgram *program, const MsTypeRef *result) {
  return result != NULL && result->kind == MS_TYPE_NAMED &&
         ms_span_is_text(ms_names_span(program->names, result->name), "Promise");
}

typedef struct CollectEscapes {
  Escapes *pass;
  CallableList *list;
} CollectEscapes;

static void collect_callable(void *ctx, const MsOwnCallable *c) {
  CollectEscapes *ce = ctx;
  callable_list_push(ce->list, (Callable){c->params, c->body, c->node, c->method != NULL ? 1u : 0u,
                                          c->func != NULL && result_is_promise(ce->pass->program, c->func->result)});
}

static void collect(Escapes *pass, uint32_t module) {
  CollectEscapes ce = {.pass = pass, .list = &pass->modules[module].callables};
  ms_own_module_callables(pass->program->modules.ptr[module].tree, MS_OWN_CALL_TESTS, collect_callable, &ce);
}

/* ---- roles: what a call does with its operands ---- */

/* Whether the callee keeps its parameter `index`: declared `move`, or a function that does keep it. A callee the
 * call does not name (a function value, an interface operation) is taken to keep everything. */
static bool keeps(const Escapes *pass, const MsCall *call, const MsCallArg *arg, uint32_t index) {
  if ((arg->flags & MS_PARAM_MOVE) != 0) {
    return true;
  }
  const MsRefKind kind = call->callee.kind;
  if (kind == MS_REF_NATIVE) {
    return false;
  }
  if (kind == MS_REF_LOCAL || kind == MS_REF_PARAM || kind == MS_REF_NONE) {
    return false; /* a function type carries no `move` */
  }
  if (kind != MS_REF_FUNCTION && kind != MS_REF_METHOD) {
    return true;
  }
  const MsFunc *func = kind == MS_REF_FUNCTION ? ms_own_find_func(pass->program, &call->callee) : NULL;
  if (func != NULL && func->external) {
    return true; /* the runtime keeps a closure it is handed (a started promise): nothing says when it lets go */
  }
  return is_kept(pass, call->callee.decl.module, call->callee.decl.node, index);
}

/* Whether the callee holds its parameter `index` in the value it returns: the argument must outlive the result. */
static bool holds(const Escapes *pass, const MsCall *call, uint32_t index) {
  const MsRefKind kind = call->callee.kind;
  return (kind == MS_REF_FUNCTION || kind == MS_REF_METHOD) &&
         is_held(pass, call->callee.decl.module, call->callee.decl.node, index);
}

/* Whether the callee takes parameter `index` and neither keeps it nor hands it on in its result: it only consumes it. */
static bool joins(const Escapes *pass, const MsCall *call, uint32_t index) {
  const MsRefKind kind = call->callee.kind;
  if (kind != MS_REF_FUNCTION && kind != MS_REF_METHOD) {
    return false;
  }
  const MsFunc *func = kind == MS_REF_FUNCTION ? ms_own_find_func(pass->program, &call->callee) : NULL;
  return (func == NULL || !func->external) && !is_kept(pass, call->callee.decl.module, call->callee.decl.node, index) &&
         !is_held(pass, call->callee.decl.module, call->callee.decl.node, index);
}

static void mark_ok(Escapes *pass, const MsExpr *expr) {
  if (expr->id < pass->program->modules.ptr[pass->module].facts.node_count) {
    pass->modules[pass->module].ok[expr->id] = 1;
  }
}

/* A call (or the calls in a list) in a position that keeps its result. */
static void mark_result_kept(Escapes *pass, const MsExpr *expr) {
  const MsFacts *facts = &pass->program->modules.ptr[pass->module].facts;
  if (expr->kind == MS_E_CALL && expr->id < facts->node_count) {
    pass->modules[pass->module].kept_result[expr->id] = 1;
  }
  for (uint32_t at = 0; expr->kind == MS_E_LIST && at < expr->u.list.len; at++) {
    mark_result_kept(pass, expr->u.list.ptr[at]);
  }
}

static void roles_stmt(void *ctx, const MsStmt *stmt) {
  Escapes *pass = ctx;
  if (stmt->kind == MS_S_RETURN && stmt->u.expr != NULL) {
    mark_result_kept(pass, stmt->u.expr);
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.value != NULL &&
             (stmt->u.bind.is_mutable || stmt->u.bind.value->kind == MS_E_LIST)) {
    mark_result_kept(pass, stmt->u.bind.value);
  } else if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.value != NULL) {
    mark_result_kept(pass, stmt->u.assign.value);
  }
}

static void mark_elements_ok(Escapes *pass, const MsExpr *list) {
  for (uint32_t at = 0; at < list->u.list.len; at++) {
    const MsExpr *element = list->u.list.ptr[at];
    if (element->kind == MS_E_CALL || element->kind == MS_E_LAMBDA || element->kind == MS_E_NAME) {
      mark_ok(pass, element);
    }
  }
}

static bool is_holder(const Module *module, const MsFacts *facts, const MsExpr *name) {
  uint32_t binding = 0;
  if (!ms_bind_of(facts, name->id, &binding)) {
    return false;
  }
  for (size_t at = 0; at < module->stored.len; at++) {
    if (module->stored.ptr[at].lambda == binding) {
      return true;
    }
  }
  return false;
}

static void visit_call(Escapes *pass, const MsExpr *call) {
  const MsExpr *callee = ms_own_unwrap_callable(call->u.call.callee);
  if (callee->kind == MS_E_NAME || callee->kind == MS_E_LAMBDA || callee->kind == MS_E_MEMBER) {
    mark_ok(pass, callee);
  }
  const MsFacts *facts = &pass->program->modules.ptr[pass->module].facts;
  Module *module = &pass->modules[pass->module];
  const MsCall *fact = ms_facts_call(facts, call->id);
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsExpr *value = call->u.call.args.ptr[at].value;
    uint32_t index = 0;
    const MsCallArg *arg = fact == NULL ? NULL : ms_own_call_arg_for(fact, value, &index);
    if (arg != NULL && value->kind == MS_E_NAME && is_holder(module, facts, value) && joins(pass, fact, index)) {
      mark_ok(pass, value); /* a collection of started promises handed to what only joins them stays in the function */
      continue;
    }
    if (arg != NULL && value->kind == MS_E_LIST && joins(pass, fact, index)) {
      mark_elements_ok(pass, value); /* promises started in a list literal only the callee joins stay in the function */
      continue;
    }
    if (arg == NULL || keeps(pass, fact, arg, index)) {
      /* A result a local collection takes stays in the function while the collection does. */
      const MsRef *receiver = callee->kind == MS_E_MEMBER && callee->u.member.left->kind == MS_E_NAME
                                  ? ms_facts_ref(facts, callee->u.member.left->id)
                                  : NULL;
      uint32_t holder = 0;
      if (value->kind == MS_E_CALL && fact != NULL && (fact->callee.kind == MS_REF_METHOD || fact->callee.kind == MS_REF_NATIVE) &&
          receiver != NULL && receiver->kind == MS_REF_LOCAL && index > 0 &&
          ms_bind_of(facts, callee->u.member.left->id, &holder)) {
        tie_list_push(&module->stored, (Tie){holder, value->id});
        mark_ok(pass, callee->u.member.left); /* the collection is only added to */
      } else {
        mark_result_kept(pass, value);
      }
      continue;
    }
    const bool holding = holds(pass, fact, index);
    const MsExpr *unwrapped = ms_own_unwrap_callable(value);
    if (value->kind == MS_E_LIST && !holding) {
      mark_elements_ok(pass, value); /* a list that is only read does not keep its elements */
    } else if (holding && (unwrapped->kind == MS_E_LAMBDA || ms_own_is_method_value(facts, unwrapped))) {
      tie_list_push(&module->ties, (Tie){unwrapped->id, call->id});
    } else if (holding && value->kind == MS_E_NAME && value->id < facts->node_count) {
      module->holdn[value->id] = 1;
      tie_list_push(&module->ties, (Tie){value->id, call->id}); /* kept when the call's result is */
    } else if (value->kind == MS_E_NAME || unwrapped->kind == MS_E_LAMBDA || ms_own_is_method_value(facts, unwrapped)) {
      mark_ok(pass, unwrapped);
    }
  }
}

static void roles_expr(void *ctx, const MsExpr *expr) {
  if (expr->kind == MS_E_CALL) {
    visit_call(ctx, expr);
  }
}

/* ---- uses of bindings ---- */

static void uses_expr(void *ctx, const MsExpr *expr) {
  Escapes *pass = ctx;
  Module *module = &pass->modules[pass->module];
  const MsFacts *facts = &pass->program->modules.ptr[pass->module].facts;
  uint32_t binding = 0;
  if (expr->kind != MS_E_NAME || !ms_bind_of(facts, expr->id, &binding) || binding >= facts->node_count ||
      expr->id >= facts->node_count) {
    return;
  }
  if (facts->uses[expr->id] == MS_USE_MOVE) {
    module->moved[binding] = 1;
  }
  if (module->holdn[expr->id]) {
    module->held[binding] = 1;
  } else if (!module->ok[expr->id]) {
    module->bad[binding] = 1;
    module->kept[binding] = 1;
  }
}

/* The binding a lambda is bound to: `f := fn ...`. */
typedef struct Bound {
  const MsExpr *lambda;
  MsNode binding;
} Bound;

MS_LIST_DEFINE(BoundList, bound_list, Bound)

MS_LIST_DEFINE(CallBindList, call_bind_list, Bound)

/* A loop body: what it declares dies with each round, so a promise made in it that captures one cannot borrow it. */
typedef struct Loop {
  MsBindIdList declared;
  LambdaList lambdas;
} Loop;
MS_LIST_DEFINE(LoopList, loop_list, Loop)

typedef struct Pass {
  const MsFacts *facts;
  LoopList loops;
  BoundList bound;
  CallBindList call_bound; /* `p := f(...)`: the call (in `lambda`) and the binding that holds its result */
  AliasList aliases;       /* `body := work`: immutable local alias of a name */
  LambdaList lambdas;
} Pass;

static void loop_stmt(void *ctx, const MsStmt *stmt) {
  Loop *loop = ctx;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME) {
    ms_bind_id_list_push(&loop->declared, stmt->u.bind.pattern->id);
  } else if (stmt->kind == MS_S_FOR) {
    ms_bind_id_list_push(&loop->declared, stmt->id);
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.binding->kind == MS_P_NAME) {
    ms_bind_id_list_push(&loop->declared, stmt->u.branch.binding->id);
  }
}

static void loop_expr(void *ctx, const MsExpr *expr) {
  Loop *loop = ctx;
  if (expr->kind == MS_E_LAMBDA) {
    lambda_list_push(&loop->lambdas, expr);
  }
}

static void scan_stmt(void *ctx, const MsStmt *stmt) {
  Pass *pass = ctx;
  if (stmt->kind == MS_S_WHILE || stmt->kind == MS_S_FOR) {
    Loop loop = {0};
    const MsStmts body = stmt->kind == MS_S_WHILE ? stmt->u.loop.body : stmt->u.each.body;
    ms_walk_block(&(MsVisitor){.ctx = &loop, .stmt = loop_stmt, .expr = loop_expr}, body);
    if (stmt->kind == MS_S_FOR) {
      ms_bind_id_list_push(&loop.declared, stmt->id); /* the loop variable is made for each round too */
    }
    loop_list_push(&pass->loops, loop);
  }
  const MsExpr *rhs = stmt->kind == MS_S_BIND ? ms_own_unwrap_callable(stmt->u.bind.value) : NULL;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME && rhs != NULL &&
      (rhs->kind == MS_E_LAMBDA || ms_own_is_method_value(pass->facts, rhs))) {
    bound_list_push(&pass->bound, (Bound){rhs, stmt->u.bind.pattern->id});
  }
  if (stmt->kind == MS_S_BIND && !stmt->u.bind.is_mutable && stmt->u.bind.pattern->kind == MS_P_NAME &&
      stmt->u.bind.value != NULL && stmt->u.bind.value->kind == MS_E_NAME &&
      ms_facts_conversion(pass->facts, stmt->u.bind.value->id) == NULL) {
    uint32_t binding = 0;
    uint32_t target = 0;
    if (ms_bind_of(pass->facts, stmt->u.bind.pattern->id, &binding) &&
        ms_bind_of(pass->facts, stmt->u.bind.value->id, &target)) {
      alias_list_push(&pass->aliases, (Alias){binding, stmt->u.bind.value->id, target});
    }
  }
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.value != NULL &&
      stmt->u.bind.value->kind == MS_E_CALL) {
    call_bind_list_push(&pass->call_bound, (Bound){stmt->u.bind.value, stmt->u.bind.pattern->id});
  }
}

static void scan_expr(void *ctx, const MsExpr *expr) {
  Pass *pass = ctx;
  if (expr->kind == MS_E_LAMBDA || (expr->kind == MS_E_MEMBER && ms_own_is_method_value(pass->facts, expr))) {
    lambda_list_push(&pass->lambdas, expr);
  }
}

/* Whether a lambda made in a loop captures a binding the loop declares: it is gone when the next round starts. */
static bool captures_loop_local(const MsFacts *facts, const Pass *pass, const MsExpr *lambda) {
  bool found = false;
  MsBindIdList captures = ms_bind_captures(facts, lambda);
  for (size_t at = 0; !found && at < pass->loops.len; at++) {
    const Loop *loop = &pass->loops.ptr[at];
    bool inside = false;
    for (size_t index = 0; index < loop->lambdas.len; index++) {
      inside = inside || loop->lambdas.ptr[index] == lambda;
    }
    for (size_t index = 0; inside && !found && index < captures.len; index++) {
      for (size_t one = 0; one < loop->declared.len; one++) {
        found = found || loop->declared.ptr[one] == captures.ptr[index];
      }
    }
  }
  ms_bind_id_list_free(&captures);
  return found;
}

static MsNode bound_binding(const Pass *pass, const MsExpr *lambda) {
  for (size_t index = 0; index < pass->bound.len; index++) {
    if (pass->bound.ptr[index].lambda == lambda) {
      return pass->bound.ptr[index].binding;
    }
  }
  return MS_NO_NODE;
}

static MsFacts *facts_of(Escapes *pass, uint32_t module) {
  return &pass->program->modules.ptr[module].facts;
}

/* Whether the result of `call` is kept: returned or stored, or bound to a name that is. */
static bool result_escapes(const Module *state, const MsFacts *facts, const Pass *scan, MsNode call) {
  if (call >= facts->node_count || state->ok[call]) {
    return false;
  }
  if (state->kept_result[call]) {
    return true;
  }
  for (size_t index = 0; index < state->stored.len; index++) {
    if (state->stored.ptr[index].call == call) {
      return state->bad[state->stored.ptr[index].lambda] != 0; /* the collection itself leaves the function */
    }
  }
  for (size_t index = 0; index < scan->call_bound.len; index++) {
    if (scan->call_bound.ptr[index].lambda->id == call) {
      return state->moved[scan->call_bound.ptr[index].binding] != 0;
    }
  }
  return false;
}

static const Tie *tie_of(const Module *state, MsNode lambda) {
  for (size_t index = 0; index < state->ties.len; index++) {
    if (state->ties.ptr[index].lambda == lambda) {
      return &state->ties.ptr[index];
    }
  }
  return NULL;
}

static bool escaping(const MsFacts *facts, const MsExpr *lambda) {
  return lambda->id < facts->node_count && facts->uses[lambda->id] == MS_USE_MOVE;
}

/* One module: the escape of every lambda and the keeping of every parameter, until nothing moves. */
static void settle(Escapes *pass, uint32_t module, Pass *scan) {
  Module *state = &pass->modules[module];
  MsFacts *facts = facts_of(pass, module);
  pass->module = module;
  for (uint32_t node = 0; node < facts->node_count; node++) {
    state->ok[node] = 0;
    state->holdn[node] = 0;
    state->kept_result[node] = 0;
  }
  tie_list_clear(&state->ties);
  tie_list_clear(&state->stored);
  for (size_t at = 0; at < state->callables.len; at++) {
    const Callable *callable = &state->callables.ptr[at];
    ms_walk_callable(&(MsVisitor){.ctx = pass, .expr = roles_expr, .stmt = roles_stmt}, callable->params, callable->body);
  }
  for (size_t at = 0; at < scan->aliases.len; at++) {
    if (scan->aliases.ptr[at].rhs < facts->node_count) {
      state->ok[scan->aliases.ptr[at].rhs] = 1; /* `body := work` keeps `work` only if `body` is kept */
    }
  }
  for (bool again = true; again;) {
    again = false;
    for (uint32_t node = 0; node < facts->node_count; node++) {
      state->bad[node] = 0;
      state->kept[node] = 0;
      state->held[node] = 0;
      state->moved[node] = 0;
    }
    for (size_t at = 0; at < state->callables.len; at++) {
      const Callable *callable = &state->callables.ptr[at];
      ms_walk_callable(&(MsVisitor){.ctx = pass, .expr = uses_expr}, callable->params, callable->body);
    }
    for (size_t at = 0; at < scan->lambdas.len; at++) { /* what an escaping closure captures is kept */
      const MsExpr *closure = scan->lambdas.ptr[at];
      if (!escaping(facts, closure)) {
        continue;
      }
      if (closure->kind == MS_E_MEMBER) {
        uint32_t recv = 0;
        if (closure->u.member.left->kind == MS_E_NAME && ms_bind_of(facts, closure->u.member.left->id, &recv) &&
            recv < facts->node_count) {
          state->bad[recv] = 1;
          state->held[recv] = 1;
        }
        continue;
      }
      MsBindIdList captures = ms_bind_captures(facts, closure);
      for (size_t index = 0; index < captures.len; index++) {
        if (captures.ptr[index] < facts->node_count) {
          state->bad[captures.ptr[index]] = 1;
          state->held[captures.ptr[index]] = 1;
        }
      }
      ms_bind_id_list_free(&captures);
    }
    for (size_t at = 0; at < state->ties.len; at++) { /* a name the callee holds in a result that is kept is kept */
      uint32_t binding = 0;
      const Tie *tie = &state->ties.ptr[at];
      if (ms_bind_of(facts, tie->lambda, &binding) && binding < facts->node_count && !state->kept[binding] &&
          result_escapes(state, facts, scan, tie->call)) {
        state->kept[binding] = 1;
        state->bad[binding] = 1;
      }
    }
    for (bool prop = true; prop;) {
      prop = false;
      for (size_t at = 0; at < scan->aliases.len; at++) {
        const Alias alias = scan->aliases.ptr[at];
        if (alias.binding >= facts->node_count || alias.target >= facts->node_count) {
          continue;
        }
        if (state->kept[alias.binding] && !state->kept[alias.target]) {
          state->kept[alias.target] = 1;
          state->bad[alias.target] = 1;
          prop = true;
        }
        if (state->held[alias.binding] && !state->held[alias.target]) {
          state->held[alias.target] = 1;
          state->bad[alias.target] = 1;
          prop = true;
        }
        if (state->bad[alias.binding] && !state->bad[alias.target]) {
          state->bad[alias.target] = 1;
          prop = true;
        }
      }
    }
    for (size_t at = 0; at < scan->lambdas.len; at++) {
      const MsExpr *lambda = scan->lambdas.ptr[at];
      const MsNode binding = bound_binding(scan, lambda);
      const Tie *tie = tie_of(state, lambda->id);
      const bool escapes = tie != NULL ? result_escapes(state, facts, scan, tie->call) || captures_loop_local(facts, scan, lambda)
                                       : !state->ok[lambda->id] && (binding == MS_NO_NODE || state->bad[binding]);
      const uint8_t use = escapes ? MS_USE_MOVE : MS_USE_BORROW;
      if (facts->uses[lambda->id] != use && !(escapes == false && facts->uses[lambda->id] == MS_USE_MOVE)) {
        facts->uses[lambda->id] = use;
        again = true;
        pass->changed = true;
      }
    }
  }
  for (size_t at = 0; at < state->callables.len; at++) {
    const Callable *callable = &state->callables.ptr[at];
    for (uint32_t index = 0; index < callable->params.len; index++) {
      const MsParam *param = callable->params.ptr[index];
      const MsTy ty = ms_facts_type(facts, param->id);
      if (param->id >= facts->node_count || ty == MS_TY_NONE ||
          ms_ty_kind(&pass->program->types, ty) != MS_TY_FUNCTION) {
        continue;
      }
      const uint32_t pos = callable->first + index;
      const uint64_t key = kept_key(module, callable->id, pos);
      if (state->kept[param->id] && !is_kept(pass, module, callable->id, pos)) {
        kept_map_put(&pass->kept, key, true);
        if (pos < 64 && facts->escape_kept != NULL && callable->id < facts->node_count) {
          facts->escape_kept[callable->id] |= UINT64_C(1) << pos;
        }
        pass->changed = true;
      }
      if (state->held[param->id] && !is_held(pass, module, callable->id, pos)) {
        kept_map_put(&pass->held, key, true);
        if (pos < 64 && facts->escape_held != NULL && callable->id < facts->node_count) {
          facts->escape_held[callable->id] |= UINT64_C(1) << pos;
        }
        pass->changed = true;
      }
      if (state->held[param->id] && index < 64 && facts->taken != NULL && callable->id < facts->node_count) {
        facts->taken[callable->id] |= UINT64_C(1) << index; /* a closure the body keeps owns the parameter: the caller hands it over */
      }
    }
  }
}

static void report_kept_fn_params(const Escapes *pass, uint32_t module) {
  const Module *state = &pass->modules[module];
  const MsFacts *facts = &pass->program->modules.ptr[module].facts;
  if (pass->program->diagnostics.len != 0) {
    return;
  }
  for (size_t at = 0; at < state->callables.len; at++) {
    const Callable *callable = &state->callables.ptr[at];
    for (uint32_t index = 0; index < callable->params.len; index++) {
      const MsParam *param = callable->params.ptr[index];
      const MsTy ty = ms_facts_type(facts, param->id);
      if (param->moving || param->id >= facts->node_count || ty == MS_TY_NONE ||
          ms_ty_kind(&pass->program->types, ty) != MS_TY_FUNCTION) {
        continue;
      }
      const uint32_t pos = callable->first + index;
      const bool kept = is_kept(pass, module, callable->id, pos);
      const bool held = is_held(pass, module, callable->id, pos);
      if (!kept && !(held && !callable->returns_promise)) {
        continue;
      }
      ms_own_reportf(pass->program, module, param->pos,
                     "the body keeps `%N`, so the signature must say so: write `move %N fn(...) Type`",
                     param->name, param->name);
    }
  }
}

static void seed_cached_escapes(Escapes *pass, uint32_t module, const MsFacts *facts) {
  for (uint32_t node = 0; node < facts->node_count; node++) {
    uint64_t km = facts->escape_kept != NULL ? facts->escape_kept[node] : 0;
    while (km != 0) {
      const uint32_t pos = (uint32_t)__builtin_ctzll(km);
      kept_map_put(&pass->kept, kept_key(module, node, pos), true);
      km &= km - 1;
    }
    uint64_t hm = facts->escape_held != NULL ? facts->escape_held[node] : 0;
    while (hm != 0) {
      const uint32_t pos = (uint32_t)__builtin_ctzll(hm);
      kept_map_put(&pass->held, kept_key(module, node, pos), true);
      hm &= hm - 1;
    }
  }
}

void ms_own_escapes(MsCheckProgram *program) {
  const size_t count = program->modules.len;
  MsArena arena = ms_arena_new();
  Escapes pass = {.program = program, .modules = MS_ARENA_NEW_ARRAY(&arena, Module, count + 1)};
  Pass *scans = MS_ARENA_NEW_ARRAY(&arena, Pass, count + 1);
  for (size_t module = 0; module < count; module++) {
    MsFacts *facts = facts_of(&pass, (uint32_t)module);
    pass.modules[module] = (Module){0};
    scans[module] = (Pass){.facts = facts};
    if (program->modules.ptr[module].own_cached) {
      seed_cached_escapes(&pass, (uint32_t)module, facts);
      continue;
    }
    if (facts->uses == NULL) {
      continue;
    }
    pass.modules[module].ok = MS_ARENA_NEW_ARRAY(&arena, uint8_t, facts->node_count + 1);
    pass.modules[module].bad = MS_ARENA_NEW_ARRAY(&arena, uint8_t, facts->node_count + 1);
    pass.modules[module].kept = MS_ARENA_NEW_ARRAY(&arena, uint8_t, facts->node_count + 1);
    pass.modules[module].held = MS_ARENA_NEW_ARRAY(&arena, uint8_t, facts->node_count + 1);
    pass.modules[module].moved = MS_ARENA_NEW_ARRAY(&arena, uint8_t, facts->node_count + 1);
    pass.modules[module].holdn = MS_ARENA_NEW_ARRAY(&arena, uint8_t, facts->node_count + 1);
    pass.modules[module].kept_result = MS_ARENA_NEW_ARRAY(&arena, uint8_t, facts->node_count + 1);
    collect(&pass, (uint32_t)module);
    for (size_t at = 0; at < pass.modules[module].callables.len; at++) {
      const Callable *callable = &pass.modules[module].callables.ptr[at];
      ms_walk_callable(&(MsVisitor){.ctx = &scans[module], .stmt = scan_stmt, .expr = scan_expr}, callable->params,
                       callable->body);
    }
  }
  do {
    pass.changed = false;
    for (size_t module = 0; module < count; module++) {
      if (pass.modules[module].ok != NULL) {
        settle(&pass, (uint32_t)module, &scans[module]);
      }
    }
  } while (pass.changed);
  for (size_t module = 0; module < count; module++) {
    const Module *state = &pass.modules[module];
    const MsFacts *facts = &program->modules.ptr[module].facts;
    if (state->ok == NULL) {
      continue;
    }
    report_kept_fn_params(&pass, (uint32_t)module);
    for (size_t at = 0; at < scans[module].lambdas.len; at++) {
      const MsExpr *expr = scans[module].lambdas.ptr[at];
      if (expr->kind != MS_E_MEMBER) {
        continue;
      }
      const MsNode binding = bound_binding(&scans[module], expr);
      const Tie *tie = tie_of(state, expr->id);
      const bool escapes = tie != NULL ? result_escapes(state, facts, &scans[module], tie->call) || captures_loop_local(facts, &scans[module], expr)
                                       : !state->ok[expr->id] && (binding == MS_NO_NODE || state->bad[binding]);
      if (!escapes || !ms_own_method_mutates(program, facts, expr, false)) {
        continue;
      }
      ms_own_reportf(program, (uint32_t)module, expr->pos,
                     "this method value changes `%E`, so it cannot be returned, stored or passed to a moving parameter; keep "
                     "it local, or write a closure that returns a new value instead of changing `%E`",
                     expr->u.member.left, expr->u.member.left);
    }
  }
  for (size_t module = 0; module < count; module++) {
    callable_list_free(&pass.modules[module].callables);
    tie_list_free(&pass.modules[module].ties);
    tie_list_free(&pass.modules[module].stored);
    call_bind_list_free(&scans[module].call_bound);
    alias_list_free(&scans[module].aliases);
    bound_list_free(&scans[module].bound);
    lambda_list_free(&scans[module].lambdas);
    for (size_t at = 0; at < scans[module].loops.len; at++) {
      ms_bind_id_list_free(&scans[module].loops.ptr[at].declared);
      lambda_list_free(&scans[module].loops.ptr[at].lambdas);
    }
    loop_list_free(&scans[module].loops);
  }
  kept_map_free(&pass.kept);
  kept_map_free(&pass.held);
  ms_arena_free(&arena);
}

/* ---- taken (moved from taken.c) ---- */

typedef struct TakenScan {
  const MsFacts *facts;
  MsNode param_nodes[64]; /* declaration node of each parameter position */
  uint32_t count;
  uint64_t closed_eligible; /* non-open eligible parameter bits */
  uint64_t open_eligible;   /* generic/container-of-generic eligible parameter bits */
  uint64_t found;
} TakenScan;

static uint64_t param_bit(const TakenScan *scan, const MsExpr *expr) {
  const MsRef *ref = expr != NULL && expr->kind == MS_E_NAME ? ms_facts_ref(scan->facts, expr->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_PARAM) {
    return 0;
  }
  for (uint32_t index = 0; index < scan->count; index++) {
    if (scan->param_nodes[index] == ref->decl.node) {
      return UINT64_C(1) << index;
    }
  }
  return 0;
}

static uint64_t roots_at_param(const TakenScan *scan, const MsExpr *expr) {
  return param_bit(scan, ms_own_member_root(expr));
}

/* `param.get()` or `param or d` handed on (the expression carries the move): the payload leaves the parameter. */
static void scan_payload(TakenScan *scan, const MsExpr *expr) {
  const uint64_t all = scan->closed_eligible | scan->open_eligible;
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE) {
    scan->found |= param_bit(scan, expr->u.bin.left) & all;
  }
  if (expr->kind == MS_E_CALL && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE &&
      expr->u.call.callee->kind == MS_E_MEMBER) {
    scan->found |= param_bit(scan, expr->u.call.callee->u.member.left) & all;
  }
}

static void taken_scan_expr(void *ctx, const MsExpr *expr) {
  TakenScan *scan = ctx;
  scan_payload(scan, expr);
  if (scan->closed_eligible != 0 && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE) {
    scan->found |= param_bit(scan, expr) & scan->closed_eligible;
    if (expr->kind == MS_E_MEMBER) {
      scan->found |= roots_at_param(scan, expr->u.member.left) & scan->closed_eligible;
    }
  }
  if (scan->open_eligible != 0 && expr->kind == MS_E_CALL) {
    const MsRef *callee = ms_facts_ref(scan->facts, expr->u.call.callee->id);
    for (uint32_t index = 0; callee != NULL && (callee->kind == MS_REF_TYPE || callee->kind == MS_REF_CASE) &&
                             index < expr->u.call.args.len;
         index++) {
      scan->found |= param_bit(scan, expr->u.call.args.ptr[index].value) & scan->open_eligible;
    }
  }
}

static void taken_scan_stmt(void *ctx, const MsStmt *stmt) {
  TakenScan *scan = ctx;
  const MsExpr *value = stmt->kind == MS_S_BIND ? stmt->u.bind.value : stmt->kind == MS_S_ASSIGN ? stmt->u.assign.value : NULL;
  scan->found |= param_bit(scan, value) & scan->closed_eligible;
}

static uint64_t mask_of(MsCheckProgram *program, const MsFacts *facts, MsParams params, MsStmts body) {
  TakenScan scan = {.facts = facts, .count = params.len < 64 ? params.len : 64};
  for (uint32_t index = 0; index < scan.count; index++) {
    const MsParam *param = params.ptr[index];
    scan.param_nodes[index] = param->id;
    const MsRef *ref = ms_facts_ref(facts, param->id);
    const MsTy ty = ms_facts_type(facts, param->id);
    if (param->moving || ref == NULL || ref->kind != MS_REF_PARAM || ty == MS_TY_NONE ||
        (ms_ty_kind(&program->types, ty) != MS_TY_VARIABLE && ms_ty_kind(&program->types, ty) != MS_TY_FUNCTION &&
         !ms_ty_has_variable(&program->types, ty) && !ms_check_holds_resource(program, ty))) {
      continue;
    }
    const bool generic = ms_ty_kind(&program->types, ty) == MS_TY_VARIABLE;
    const bool open = generic || (ms_ty_has_variable(&program->types, ty) && !ms_check_holds_resource(program, ty));
    if (open) {
      scan.open_eligible |= UINT64_C(1) << index;
    } else {
      scan.closed_eligible |= UINT64_C(1) << index;
    }
  }
  if (scan.closed_eligible == 0 && scan.open_eligible == 0) {
    return 0;
  }
  const MsVisitor visitor = {.ctx = &scan, .stmt = scan.closed_eligible != 0 ? taken_scan_stmt : NULL, .expr = taken_scan_expr};
  ms_walk_callable(&visitor, params, body);
  return scan.found;
}

static bool taken_set(MsFacts *facts, MsNode node, uint64_t mask) {
  if (node >= facts->node_count) {
    return false;
  }
  const uint64_t next = facts->taken[node] | mask;
  const bool changed = facts->taken[node] != next;
  facts->taken[node] = next;
  return changed;
}

typedef struct TakenCtx {
  MsCheckProgram *program;
  uint32_t module;
  MsFacts *facts;
  bool changed;
} TakenCtx;

static void take_callable(void *ctx, const MsOwnCallable *c) {
  TakenCtx *tc = ctx;
  tc->changed |= taken_set(tc->facts, c->node, mask_of(tc->program, tc->facts, c->params, c->body));
}

bool ms_own_taken(MsCheckProgram *program) {
  TakenCtx tc = {.program = program};
  for (uint32_t module = 0; module < program->modules.len; module++) {
    if (program->modules.ptr[module].own_cached) {
      continue;
    }
    tc.facts = &program->modules.ptr[module].facts;
    if (tc.facts->taken != NULL) {
      ms_own_module_callables(program->modules.ptr[module].tree, MS_OWN_CALL_DEFERRED, take_callable, &tc);
    }
  }
  return tc.changed;
}

uint64_t ms_own_taken_mask(const MsCheckProgram *program, uint32_t module, MsNode node) {
  if (module >= program->modules.len) {
    return 0;
  }
  const MsFacts *facts = &program->modules.ptr[module].facts;
  return facts->taken != NULL && node < facts->node_count ? facts->taken[node] : 0;
}

bool ms_own_call_takes(const MsCheckProgram *program, const MsCall *call, uint32_t index) {
  const bool method = call->callee.kind == MS_REF_METHOD;
  if ((call->callee.kind != MS_REF_FUNCTION && !method) || (method && index == 0)) {
    return false;
  }
  const uint32_t position = method ? index - 1 : index;
  if (position >= 64) {
    return false;
  }
  return (ms_own_taken_mask(program, call->callee.decl.module, call->callee.decl.node) >> position & UINT64_C(1)) != 0;
}

/* ---- taken report ---- */

static void report_function_modes(MsCheckProgram *program, uint32_t module, MsParams params) {
  for (uint32_t index = 0; index < params.len; index++) {
    const MsParam *param = params.ptr[index];
    const MsTy ty = ms_facts_type(&program->modules.ptr[module].facts, param->id);
    if (!param->holding || ty == MS_TY_NONE || ms_ty_kind(&program->types, ty) != MS_TY_FUNCTION) {
      continue;
    }
    ms_own_reportf(program, module, param->pos,
                   "`&fn` does not exist, so `%N` takes no `hold`; write `%N fn(...) Type` (or `move` if the body keeps it)",
                   param->name, param->name);
  }
}

static void report_callable(void *ctx, const MsOwnCallable *c) {
  const TakenCtx *tc = ctx;
  const bool modes = c->method != NULL || !c->func->external;
  if (modes) {
    report_function_modes(tc->program, tc->module, c->params);
  }
  const uint64_t mask = ms_own_taken_mask(tc->program, tc->module, c->node);
  for (uint32_t index = 0; mask != 0 && index < c->params.len && index < 64; index++) {
    const MsParam *param = c->params.ptr[index];
    const MsTy ty = ms_facts_type(&tc->program->modules.ptr[tc->module].facts, param->id);
    if (param->moving || param->is_mutable || (mask >> index & UINT64_C(1)) == 0 || ty == MS_TY_NONE ||
        ms_ty_kind(&tc->program->types, ty) == MS_TY_FUNCTION) {
      continue;
    }
    ms_own_reportf(tc->program, tc->module, param->pos,
                   "the body keeps `%N`, so the signature must say so: write `move %N Type` so the caller hands it over at its last use",
                   param->name, param->name);
  }
}

void ms_own_taken_report(MsCheckProgram *program) {
  for (uint32_t module = 0; module < program->modules.len; module++) {
    TakenCtx tc = {.program = program, .module = module};
    ms_own_module_callables(program->modules.ptr[module].tree, MS_OWN_CALL_DEFERRED, report_callable, &tc);
  }
}
