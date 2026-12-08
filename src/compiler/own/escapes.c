/* compiler/own/escapes.c: which closures escape and parameter transfer modes (see own_internal.h). */
#include "compiler/own/own_internal.h"

#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"

typedef struct Callable {
  MsParams params;
  MsStmts body;
  MsNode id;
  uint32_t first;
  bool returns_promise;
} Callable;

typedef struct Tie { MsNode lambda, call; } Tie;
typedef struct Alias { uint32_t binding; MsNode rhs; uint32_t target; } Alias;
typedef struct Bound { const MsExpr *lambda; MsNode binding; } Bound;
typedef struct Loop { MsBindIdList declared; MsNode dummy; const MsExpr **lambdas; size_t len, cap; } Loop;

MS_LIST_DEFINE(CallableList, callable_list, Callable)
MS_LIST_DEFINE(TieList, tie_list, Tie)
MS_LIST_DEFINE(AliasList, alias_list, Alias)
MS_LIST_DEFINE(LambdaList, lambda_list, const MsExpr *)
MS_LIST_DEFINE(BoundList, bound_list, Bound)

enum {
  EF_OK = 1u << 0,
  EF_BAD = 1u << 1,
  EF_KEPT = 1u << 2,
  EF_HELD = 1u << 3,
  EF_MOVED = 1u << 4,
  EF_HOLDN = 1u << 5,
  EF_KEPT_RES = 1u << 6,
};

typedef struct Module {
  CallableList callables;
  TieList stored;
  uint8_t *flags; /* per node: EF_* bitmask */
  TieList ties;
} Module;

typedef struct LoopInfo {
  MsBindIdList declared;
  LambdaList lambdas;
} LoopInfo;

MS_LIST_DEFINE(LoopList, loop_list, LoopInfo)

typedef struct Pass {
  const MsFacts *facts;
  LoopList loops;
  BoundList bound;
  BoundList call_bound;
  AliasList aliases;
  LambdaList lambdas;
} Pass;

typedef struct Escapes {
  MsCheckProgram *program;
  Module *modules;
  uint32_t module;
  bool changed;
} Escapes;

static bool fact_bit(const uint64_t *arr, uint32_t node_count, MsNode node, uint32_t idx) {
  return arr != NULL && node < node_count && idx < 64 && ((arr[node] >> idx) & UINT64_C(1)) != 0;
}

static bool is_kept(const Escapes *pass, uint32_t mod, MsNode node, uint32_t idx) {
  const MsFacts *f = &pass->program->modules.ptr[mod].facts;
  return fact_bit(f->escape_kept, f->node_count, node, idx);
}

static bool is_held(const Escapes *pass, uint32_t mod, MsNode node, uint32_t idx) {
  const MsFacts *f = &pass->program->modules.ptr[mod].facts;
  return fact_bit(f->escape_held, f->node_count, node, idx);
}

static bool result_is_promise(const MsCheckProgram *program, const MsTypeRef *result) {
  return result != NULL && result->kind == MS_TYPE_NAMED &&
         ms_span_is_text(ms_names_span(program->names, result->name), "Promise");
}

typedef struct CollectEscapes { Escapes *pass; CallableList *list; } CollectEscapes;

static void collect_callable(void *ctx, const MsOwnCallable *c) {
  CollectEscapes *ce = ctx;
  callable_list_push(ce->list, (Callable){c->params, c->body, c->node, c->method != NULL ? 1u : 0u,
                                          c->func != NULL && result_is_promise(ce->pass->program, c->func->result)});
}

static void collect(Escapes *pass, uint32_t module) {
  CollectEscapes ce = {.pass = pass, .list = &pass->modules[module].callables};
  ms_own_module_callables(pass->program->modules.ptr[module].tree, MS_OWN_CALL_TESTS, collect_callable, &ce);
}

static bool keeps(const Escapes *pass, const MsCall *call, const MsCallArg *arg, uint32_t index) {
  if ((arg->flags & MS_PARAM_MOVE) != 0) return true;
  const MsRefKind kind = call->callee.kind;
  if (kind == MS_REF_NATIVE || kind == MS_REF_LOCAL || kind == MS_REF_PARAM || kind == MS_REF_NONE) return false;
  if (kind != MS_REF_FUNCTION && kind != MS_REF_METHOD) return true;
  const MsFunc *func = kind == MS_REF_FUNCTION ? ms_own_find_func(pass->program, &call->callee) : NULL;
  if (func != NULL && func->external) return true;
  return is_kept(pass, call->callee.decl.module, call->callee.decl.node, index);
}

static bool holds(const Escapes *pass, const MsCall *call, uint32_t index) {
  return (call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_METHOD) &&
         is_held(pass, call->callee.decl.module, call->callee.decl.node, index);
}

static bool joins(const Escapes *pass, const MsCall *call, uint32_t index) {
  if (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) return false;
  const MsFunc *func = call->callee.kind == MS_REF_FUNCTION ? ms_own_find_func(pass->program, &call->callee) : NULL;
  return (func == NULL || !func->external) &&
         !is_kept(pass, call->callee.decl.module, call->callee.decl.node, index) &&
         !is_held(pass, call->callee.decl.module, call->callee.decl.node, index);
}

static void flag_node(Escapes *pass, MsNode node, uint8_t bit) {
  if (node < pass->program->modules.ptr[pass->module].facts.node_count) {
    pass->modules[pass->module].flags[node] |= bit;
  }
}

static void mark_result_kept(Escapes *pass, const MsExpr *expr) {
  if (expr->kind == MS_E_CALL) flag_node(pass, expr->id, EF_KEPT_RES);
  for (uint32_t at = 0; expr->kind == MS_E_LIST && at < expr->u.list.len; at++) mark_result_kept(pass, expr->u.list.ptr[at]);
}

static void roles_stmt(void *ctx, const MsStmt *stmt) {
  Escapes *pass = ctx;
  if (stmt->kind == MS_S_RETURN && stmt->u.expr != NULL) mark_result_kept(pass, stmt->u.expr);
  else if (stmt->kind == MS_S_BIND && stmt->u.bind.value != NULL &&
           (stmt->u.bind.is_mutable || stmt->u.bind.value->kind == MS_E_LIST)) {
    mark_result_kept(pass, stmt->u.bind.value);
  } else if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.value != NULL) {
    mark_result_kept(pass, stmt->u.assign.value);
  }
}

static void mark_elements_ok(Escapes *pass, const MsExpr *list) {
  for (uint32_t at = 0; at < list->u.list.len; at++) {
    const MsExpr *el = list->u.list.ptr[at];
    if (el->kind == MS_E_CALL || el->kind == MS_E_LAMBDA || el->kind == MS_E_NAME) flag_node(pass, el->id, EF_OK);
  }
}

static bool is_holder(const Module *module, const MsFacts *facts, const MsExpr *name) {
  uint32_t binding = 0;
  if (!ms_bind_of(facts, name->id, &binding)) return false;
  for (size_t at = 0; at < module->stored.len; at++) if (module->stored.ptr[at].lambda == binding) return true;
  return false;
}

static void visit_call(Escapes *pass, const MsExpr *call) {
  const MsExpr *callee = ms_own_unwrap_callable(call->u.call.callee);
  if (callee->kind == MS_E_NAME || callee->kind == MS_E_LAMBDA || callee->kind == MS_E_MEMBER) {
    flag_node(pass, callee->id, EF_OK);
  }
  const MsFacts *facts = &pass->program->modules.ptr[pass->module].facts;
  Module *module = &pass->modules[pass->module];
  const MsCall *fact = ms_facts_call(facts, call->id);
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsExpr *value = call->u.call.args.ptr[at].value;
    uint32_t index = 0;
    const MsCallArg *arg = fact == NULL ? NULL : ms_own_call_arg_for(fact, value, &index);
    if (arg != NULL && value->kind == MS_E_NAME && is_holder(module, facts, value) && joins(pass, fact, index)) {
      flag_node(pass, value->id, EF_OK);
      continue;
    }
    if (arg != NULL && value->kind == MS_E_LIST && joins(pass, fact, index)) {
      mark_elements_ok(pass, value);
      continue;
    }
    if (arg == NULL || keeps(pass, fact, arg, index)) {
      const MsRef *recv = callee->kind == MS_E_MEMBER && callee->u.member.left->kind == MS_E_NAME
                              ? ms_facts_ref(facts, callee->u.member.left->id)
                              : NULL;
      uint32_t holder = 0;
      if (value->kind == MS_E_CALL && fact != NULL && (fact->callee.kind == MS_REF_METHOD || fact->callee.kind == MS_REF_NATIVE) &&
          recv != NULL && recv->kind == MS_REF_LOCAL && index > 0 && ms_bind_of(facts, callee->u.member.left->id, &holder)) {
        tie_list_push(&module->stored, (Tie){holder, value->id});
        flag_node(pass, callee->u.member.left->id, EF_OK);
      } else {
        mark_result_kept(pass, value);
      }
      continue;
    }
    const bool holding = holds(pass, fact, index);
    const MsExpr *unwrapped = ms_own_unwrap_callable(value);
    if (value->kind == MS_E_LIST && !holding) {
      mark_elements_ok(pass, value);
    } else if (holding && (unwrapped->kind == MS_E_LAMBDA || ms_own_is_method_value(facts, unwrapped))) {
      tie_list_push(&module->ties, (Tie){unwrapped->id, call->id});
    } else if (holding && value->kind == MS_E_NAME && value->id < facts->node_count) {
      module->flags[value->id] |= EF_HOLDN;
      tie_list_push(&module->ties, (Tie){value->id, call->id});
    } else if (value->kind == MS_E_NAME || unwrapped->kind == MS_E_LAMBDA || ms_own_is_method_value(facts, unwrapped)) {
      flag_node(pass, unwrapped->id, EF_OK);
    }
  }
}

static void roles_expr(void *ctx, const MsExpr *expr) {
  if (expr->kind == MS_E_CALL) visit_call(ctx, expr);
}

static void uses_expr(void *ctx, const MsExpr *expr) {
  Escapes *pass = ctx;
  Module *module = &pass->modules[pass->module];
  const MsFacts *facts = &pass->program->modules.ptr[pass->module].facts;
  uint32_t binding = 0;
  if (expr->kind != MS_E_NAME || !ms_bind_of(facts, expr->id, &binding) ||
      binding >= facts->node_count || expr->id >= facts->node_count) {
    return;
  }
  const uint8_t f = module->flags[expr->id];
  if (facts->uses[expr->id] == MS_USE_MOVE) module->flags[binding] |= EF_MOVED;
  if ((f & EF_HOLDN) != 0) module->flags[binding] |= EF_HELD;
  else if ((f & EF_OK) == 0) module->flags[binding] |= (EF_BAD | EF_KEPT);
}

static void loop_stmt(void *ctx, const MsStmt *stmt) {
  LoopInfo *loop = ctx;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME) {
    ms_bind_id_list_push(&loop->declared, stmt->u.bind.pattern->id);
  } else if (stmt->kind == MS_S_FOR) {
    ms_bind_id_list_push(&loop->declared, stmt->id);
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.binding->kind == MS_P_NAME) {
    ms_bind_id_list_push(&loop->declared, stmt->u.branch.binding->id);
  }
}

static void loop_expr(void *ctx, const MsExpr *expr) {
  LoopInfo *loop = ctx;
  if (expr->kind == MS_E_LAMBDA) lambda_list_push(&loop->lambdas, expr);
}

static void scan_stmt(void *ctx, const MsStmt *stmt) {
  Pass *pass = ctx;
  if (stmt->kind == MS_S_WHILE || stmt->kind == MS_S_FOR) {
    LoopInfo loop = {0};
    ms_walk_block(&(MsVisitor){.ctx = &loop, .stmt = loop_stmt, .expr = loop_expr},
                  stmt->kind == MS_S_WHILE ? stmt->u.loop.body : stmt->u.each.body);
    if (stmt->kind == MS_S_FOR) ms_bind_id_list_push(&loop.declared, stmt->id);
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
    uint32_t binding = 0, target = 0;
    if (ms_bind_of(pass->facts, stmt->u.bind.pattern->id, &binding) &&
        ms_bind_of(pass->facts, stmt->u.bind.value->id, &target)) {
      alias_list_push(&pass->aliases, (Alias){binding, stmt->u.bind.value->id, target});
    }
  }
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.value != NULL &&
      stmt->u.bind.value->kind == MS_E_CALL) {
    bound_list_push(&pass->call_bound, (Bound){stmt->u.bind.value, stmt->u.bind.pattern->id});
  }
}

static void scan_expr(void *ctx, const MsExpr *expr) {
  Pass *pass = ctx;
  if (expr->kind == MS_E_LAMBDA || (expr->kind == MS_E_MEMBER && ms_own_is_method_value(pass->facts, expr))) {
    lambda_list_push(&pass->lambdas, expr);
  }
}

static bool captures_loop_local(const MsFacts *facts, const Pass *pass, const MsExpr *lambda) {
  bool found = false;
  MsBindIdList captures = ms_bind_captures(facts, lambda);
  for (size_t at = 0; !found && at < pass->loops.len; at++) {
    const LoopInfo *loop = &pass->loops.ptr[at];
    bool inside = false;
    for (size_t i = 0; i < loop->lambdas.len; i++) inside = inside || loop->lambdas.ptr[i] == lambda;
    for (size_t i = 0; inside && !found && i < captures.len; i++) {
      for (size_t one = 0; one < loop->declared.len; one++) found = found || loop->declared.ptr[one] == captures.ptr[i];
    }
  }
  ms_bind_id_list_free(&captures);
  return found;
}

static MsNode bound_binding(const Pass *pass, const MsExpr *lambda) {
  for (size_t i = 0; i < pass->bound.len; i++) if (pass->bound.ptr[i].lambda == lambda) return pass->bound.ptr[i].binding;
  return MS_NO_NODE;
}

static bool result_escapes(const Module *state, const MsFacts *facts, const Pass *scan, MsNode call) {
  if (call >= facts->node_count || (state->flags[call] & EF_OK) != 0) return false;
  if ((state->flags[call] & EF_KEPT_RES) != 0) return true;
  for (size_t i = 0; i < state->stored.len; i++) {
    if (state->stored.ptr[i].call == call) return (state->flags[state->stored.ptr[i].lambda] & EF_BAD) != 0;
  }
  for (size_t i = 0; i < scan->call_bound.len; i++) {
    if (scan->call_bound.ptr[i].lambda->id == call) return (state->flags[scan->call_bound.ptr[i].binding] & EF_MOVED) != 0;
  }
  return false;
}

static const Tie *tie_of(const Module *state, MsNode lambda) {
  for (size_t i = 0; i < state->ties.len; i++) if (state->ties.ptr[i].lambda == lambda) return &state->ties.ptr[i];
  return NULL;
}

static bool expr_escapes(const Module *state, const MsFacts *facts, const Pass *scan, const MsExpr *expr) {
  const MsNode binding = bound_binding(scan, expr);
  const Tie *tie = tie_of(state, expr->id);
  return tie != NULL ? result_escapes(state, facts, scan, tie->call) || captures_loop_local(facts, scan, expr)
                     : (state->flags[expr->id] & EF_OK) == 0 && (binding == MS_NO_NODE || (state->flags[binding] & EF_BAD) != 0);
}

static void settle(Escapes *pass, uint32_t module, Pass *scan) {
  Module *state = &pass->modules[module];
  MsFacts *facts = &pass->program->modules.ptr[module].facts;
  pass->module = module;
  for (uint32_t node = 0; node < facts->node_count; node++) {
    state->flags[node] &= (uint8_t)~(EF_OK | EF_HOLDN | EF_KEPT_RES);
  }
  tie_list_clear(&state->ties);
  tie_list_clear(&state->stored);
  for (size_t at = 0; at < state->callables.len; at++) {
    const Callable *callable = &state->callables.ptr[at];
    ms_walk_callable(&(MsVisitor){.ctx = pass, .expr = roles_expr, .stmt = roles_stmt}, callable->params, callable->body);
  }
  for (size_t at = 0; at < scan->aliases.len; at++) {
    if (scan->aliases.ptr[at].rhs < facts->node_count) state->flags[scan->aliases.ptr[at].rhs] |= EF_OK;
  }
  for (bool again = true; again;) {
    again = false;
    for (uint32_t node = 0; node < facts->node_count; node++) {
      state->flags[node] &= (uint8_t)~(EF_BAD | EF_KEPT | EF_HELD | EF_MOVED);
    }
    for (size_t at = 0; at < state->callables.len; at++) {
      const Callable *callable = &state->callables.ptr[at];
      ms_walk_callable(&(MsVisitor){.ctx = pass, .expr = uses_expr}, callable->params, callable->body);
    }
    for (size_t at = 0; at < scan->lambdas.len; at++) {
      const MsExpr *closure = scan->lambdas.ptr[at];
      if (closure->id >= facts->node_count || facts->uses[closure->id] != MS_USE_MOVE) continue;
      if (closure->kind == MS_E_MEMBER) {
        uint32_t recv = 0;
        if (closure->u.member.left->kind == MS_E_NAME && ms_bind_of(facts, closure->u.member.left->id, &recv) &&
            recv < facts->node_count) {
          state->flags[recv] |= (EF_BAD | EF_HELD);
        }
        continue;
      }
      MsBindIdList captures = ms_bind_captures(facts, closure);
      for (size_t i = 0; i < captures.len; i++) {
        if (captures.ptr[i] < facts->node_count) state->flags[captures.ptr[i]] |= (EF_BAD | EF_HELD);
      }
      ms_bind_id_list_free(&captures);
    }
    for (size_t at = 0; at < state->ties.len; at++) {
      uint32_t binding = 0;
      const Tie *tie = &state->ties.ptr[at];
      if (ms_bind_of(facts, tie->lambda, &binding) && binding < facts->node_count &&
          (state->flags[binding] & EF_KEPT) == 0 && result_escapes(state, facts, scan, tie->call)) {
        state->flags[binding] |= (EF_KEPT | EF_BAD);
      }
    }
    for (bool prop = true; prop;) {
      prop = false;
      for (size_t at = 0; at < scan->aliases.len; at++) {
        const Alias alias = scan->aliases.ptr[at];
        if (alias.binding >= facts->node_count || alias.target >= facts->node_count) continue;
        const uint8_t bf = state->flags[alias.binding], tf = state->flags[alias.target];
        if ((bf & EF_KEPT) != 0 && (tf & EF_KEPT) == 0) { state->flags[alias.target] |= (EF_KEPT | EF_BAD); prop = true; }
        if ((bf & EF_HELD) != 0 && (tf & EF_HELD) == 0) { state->flags[alias.target] |= (EF_HELD | EF_BAD); prop = true; }
        if ((bf & EF_BAD) != 0 && (tf & EF_BAD) == 0) { state->flags[alias.target] |= EF_BAD; prop = true; }
      }
    }
    for (size_t at = 0; at < scan->lambdas.len; at++) {
      const MsExpr *lambda = scan->lambdas.ptr[at];
      const bool escapes = expr_escapes(state, facts, scan, lambda);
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
      const uint8_t pf = state->flags[param->id];
      if ((pf & EF_KEPT) != 0 && pos < 64 && facts->escape_kept != NULL && callable->id < facts->node_count &&
          !is_kept(pass, module, callable->id, pos)) {
        facts->escape_kept[callable->id] |= UINT64_C(1) << pos;
        pass->changed = true;
      }
      if ((pf & EF_HELD) != 0 && pos < 64 && facts->escape_held != NULL && callable->id < facts->node_count &&
          !is_held(pass, module, callable->id, pos)) {
        facts->escape_held[callable->id] |= UINT64_C(1) << pos;
        pass->changed = true;
      }
      if ((pf & EF_HELD) != 0 && index < 64 && facts->taken != NULL && callable->id < facts->node_count) {
        facts->taken[callable->id] |= UINT64_C(1) << index;
      }
    }
  }
}

static void report_kept_fn_params(const Escapes *pass, uint32_t module) {
  if (pass->program->diagnostics.len != 0) return;
  const Module *state = &pass->modules[module];
  const MsFacts *facts = &pass->program->modules.ptr[module].facts;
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
      if (!is_kept(pass, module, callable->id, pos) &&
          !(is_held(pass, module, callable->id, pos) && !callable->returns_promise)) {
        continue;
      }
      ms_own_reportf(pass->program, module, param->pos,
                     "the body keeps `%N`, so the signature must say so: write `move %N fn(...) Type`",
                     param->name, param->name);
    }
  }
}

void ms_own_escapes(MsCheckProgram *program) {
  const size_t count = program->modules.len;
  MsArena arena = ms_arena_new();
  Escapes pass = {.program = program, .modules = MS_ARENA_NEW_ARRAY(&arena, Module, count + 1)};
  Pass *scans = MS_ARENA_NEW_ARRAY(&arena, Pass, count + 1);
  for (size_t module = 0; module < count; module++) {
    MsFacts *facts = &program->modules.ptr[module].facts;
    pass.modules[module] = (Module){0};
    scans[module] = (Pass){.facts = facts};
    if (program->modules.ptr[module].own_cached || facts->uses == NULL) continue;
    pass.modules[module].flags = MS_ARENA_NEW_ARRAY(&arena, uint8_t, facts->node_count + 1);
    collect(&pass, (uint32_t)module);
    for (size_t at = 0; at < pass.modules[module].callables.len; at++) {
      const Callable *callable = &pass.modules[module].callables.ptr[at];
      ms_walk_callable(&(MsVisitor){.ctx = &scans[module], .stmt = scan_stmt, .expr = scan_expr},
                       callable->params, callable->body);
    }
  }
  do {
    pass.changed = false;
    for (size_t module = 0; module < count; module++) {
      if (pass.modules[module].flags != NULL) settle(&pass, (uint32_t)module, &scans[module]);
    }
  } while (pass.changed);
  for (size_t module = 0; module < count; module++) {
    const Module *state = &pass.modules[module];
    const MsFacts *facts = &program->modules.ptr[module].facts;
    if (state->flags == NULL) continue;
    report_kept_fn_params(&pass, (uint32_t)module);
    for (size_t at = 0; at < scans[module].lambdas.len; at++) {
      const MsExpr *expr = scans[module].lambdas.ptr[at];
      if (expr->kind != MS_E_MEMBER || !expr_escapes(state, facts, &scans[module], expr) ||
          !ms_own_method_mutates(program, facts, expr, false)) {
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
    bound_list_free(&scans[module].call_bound);
    alias_list_free(&scans[module].aliases);
    bound_list_free(&scans[module].bound);
    lambda_list_free(&scans[module].lambdas);
    for (size_t at = 0; at < scans[module].loops.len; at++) {
      ms_bind_id_list_free(&scans[module].loops.ptr[at].declared);
      lambda_list_free(&scans[module].loops.ptr[at].lambdas);
    }
    loop_list_free(&scans[module].loops);
  }
  ms_arena_free(&arena);
}

/* ---- taken (moved from taken.c) ---- */

typedef struct TakenScan {
  const MsFacts *facts;
  MsNode param_nodes[64];
  uint32_t count;
  uint64_t closed_eligible, open_eligible, found;
} TakenScan;

static uint64_t param_bit(const TakenScan *scan, const MsExpr *expr) {
  const MsRef *ref = expr != NULL && expr->kind == MS_E_NAME ? ms_facts_ref(scan->facts, expr->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_PARAM) return 0;
  for (uint32_t i = 0; i < scan->count; i++) if (scan->param_nodes[i] == ref->decl.node) return UINT64_C(1) << i;
  return 0;
}

static void taken_scan_expr(void *ctx, const MsExpr *expr) {
  TakenScan *scan = ctx;
  const uint64_t all = scan->closed_eligible | scan->open_eligible;
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE) {
    scan->found |= param_bit(scan, expr->u.bin.left) & all;
  }
  if (expr->kind == MS_E_CALL && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE &&
      expr->u.call.callee->kind == MS_E_MEMBER) {
    scan->found |= param_bit(scan, expr->u.call.callee->u.member.left) & all;
  }
  if (scan->closed_eligible != 0 && ms_facts_use(scan->facts, expr->id) == MS_USE_MOVE) {
    scan->found |= param_bit(scan, expr) & scan->closed_eligible;
    if (expr->kind == MS_E_MEMBER) {
      scan->found |= param_bit(scan, ms_own_member_root(expr->u.member.left)) & scan->closed_eligible;
    }
  }
  if (scan->open_eligible != 0 && expr->kind == MS_E_CALL) {
    const MsRef *callee = ms_facts_ref(scan->facts, expr->u.call.callee->id);
    for (uint32_t i = 0; callee != NULL && (callee->kind == MS_REF_TYPE || callee->kind == MS_REF_CASE) &&
                         i < expr->u.call.args.len; i++) {
      scan->found |= param_bit(scan, expr->u.call.args.ptr[i].value) & scan->open_eligible;
    }
  }
}

static void taken_scan_stmt(void *ctx, const MsStmt *stmt) {
  TakenScan *scan = ctx;
  const MsExpr *value = stmt->kind == MS_S_BIND ? stmt->u.bind.value
                        : stmt->kind == MS_S_ASSIGN ? stmt->u.assign.value : NULL;
  scan->found |= param_bit(scan, value) & scan->closed_eligible;
}

static uint64_t mask_of(MsCheckProgram *program, const MsFacts *facts, MsParams params, MsStmts body) {
  TakenScan scan = {.facts = facts, .count = params.len < 64 ? params.len : 64};
  for (uint32_t i = 0; i < scan.count; i++) {
    const MsParam *param = params.ptr[i];
    scan.param_nodes[i] = param->id;
    const MsRef *ref = ms_facts_ref(facts, param->id);
    const MsTy ty = ms_facts_type(facts, param->id);
    if (param->moving || ref == NULL || ref->kind != MS_REF_PARAM || ty == MS_TY_NONE ||
        (ms_ty_kind(&program->types, ty) != MS_TY_VARIABLE && ms_ty_kind(&program->types, ty) != MS_TY_FUNCTION &&
         !ms_ty_has_variable(&program->types, ty) && !ms_check_holds_resource(program, ty))) {
      continue;
    }
    const bool open = ms_ty_kind(&program->types, ty) == MS_TY_VARIABLE ||
                      (ms_ty_has_variable(&program->types, ty) && !ms_check_holds_resource(program, ty));
    if (open) scan.open_eligible |= UINT64_C(1) << i;
    else scan.closed_eligible |= UINT64_C(1) << i;
  }
  if (scan.closed_eligible == 0 && scan.open_eligible == 0) return 0;
  ms_walk_callable(&(MsVisitor){.ctx = &scan, .stmt = scan.closed_eligible != 0 ? taken_scan_stmt : NULL, .expr = taken_scan_expr},
                   params, body);
  return scan.found;
}

typedef struct TakenCtx { MsCheckProgram *program; uint32_t module; MsFacts *facts; bool changed; } TakenCtx;

static void take_callable(void *ctx, const MsOwnCallable *c) {
  TakenCtx *tc = ctx;
  if (c->node >= tc->facts->node_count) return;
  const uint64_t next = tc->facts->taken[c->node] | mask_of(tc->program, tc->facts, c->params, c->body);
  tc->changed |= tc->facts->taken[c->node] != next;
  tc->facts->taken[c->node] = next;
}

bool ms_own_taken(MsCheckProgram *program) {
  TakenCtx tc = {.program = program};
  for (uint32_t module = 0; module < program->modules.len; module++) {
    if (program->modules.ptr[module].own_cached) continue;
    tc.facts = &program->modules.ptr[module].facts;
    if (tc.facts->taken != NULL) ms_own_module_callables(program->modules.ptr[module].tree, MS_OWN_CALL_DEFERRED, take_callable, &tc);
  }
  return tc.changed;
}

uint64_t ms_own_taken_mask(const MsCheckProgram *program, uint32_t module, MsNode node) {
  if (module >= program->modules.len) return 0;
  const MsFacts *facts = &program->modules.ptr[module].facts;
  return facts->taken != NULL && node < facts->node_count ? facts->taken[node] : 0;
}

bool ms_own_call_takes(const MsCheckProgram *program, const MsCall *call, uint32_t index) {
  const bool method = call->callee.kind == MS_REF_METHOD;
  if ((call->callee.kind != MS_REF_FUNCTION && !method) || (method && index == 0)) return false;
  const uint32_t pos = method ? index - 1 : index;
  return pos < 64 && (ms_own_taken_mask(program, call->callee.decl.module, call->callee.decl.node) >> pos & UINT64_C(1)) != 0;
}

static void report_callable(void *ctx, const MsOwnCallable *c) {
  const TakenCtx *tc = ctx;
  if (c->method != NULL || !c->func->external) {
    for (uint32_t i = 0; i < c->params.len; i++) {
      const MsParam *p = c->params.ptr[i];
      const MsTy ty = ms_facts_type(&tc->program->modules.ptr[tc->module].facts, p->id);
      if (p->holding && ty != MS_TY_NONE && ms_ty_kind(&tc->program->types, ty) == MS_TY_FUNCTION) {
        ms_own_reportf(tc->program, tc->module, p->pos,
                       "`&fn` does not exist, so `%N` takes no `hold`; write `%N fn(...) Type` (or `move` if the body keeps it)",
                       p->name, p->name);
      }
    }
  }
  const uint64_t mask = ms_own_taken_mask(tc->program, tc->module, c->node);
  for (uint32_t i = 0; mask != 0 && i < c->params.len && i < 64; i++) {
    const MsParam *p = c->params.ptr[i];
    const MsTy ty = ms_facts_type(&tc->program->modules.ptr[tc->module].facts, p->id);
    if (p->moving || p->is_mutable || (mask >> i & UINT64_C(1)) == 0 || ty == MS_TY_NONE ||
        ms_ty_kind(&tc->program->types, ty) == MS_TY_FUNCTION) {
      continue;
    }
    ms_own_reportf(tc->program, tc->module, p->pos,
                   "the body keeps `%N`, so the signature must say so: write `move %N Type` so the caller hands it over at its last use",
                   p->name, p->name);
  }
}

void ms_own_taken_report(MsCheckProgram *program) {
  for (uint32_t module = 0; module < program->modules.len; module++) {
    TakenCtx tc = {.program = program, .module = module};
    ms_own_module_callables(program->modules.ptr[module].tree, MS_OWN_CALL_DEFERRED, report_callable, &tc);
  }
}
