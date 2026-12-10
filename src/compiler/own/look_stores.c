/* compiler/own/look_stores.c: look-store lifetimes, immutability changes, closers, and unused-binding checks. */
#include "base/alloc.h"
#include "base/sort.h"
#include "compiler/check/properties.h"
#include "compiler/check/scope_walk.h"
#include "compiler/own/own_internal.h"

/* ---- look stores ---- */

enum { MAX_DEPTH = 16 };

typedef struct OwnScope { uint32_t parent, loop_scope, lo, hi, decl_count; } OwnScope;
typedef struct OwnBinding { uint32_t scope, decl_index; MsPos at; MsName name; bool is_closeable, is_param, is_hold, is_temp; } OwnBinding;
MS_LIST_DEFINE(OwnScopeList, own_scope_list, OwnScope)
MS_LIST_DEFINE(OwnBindingList, own_binding_list, OwnBinding)

typedef struct OwnScopes {
  OwnScopeList scopes;
  OwnBindingList bindings;
  int32_t *by_binding;
  uint32_t by_binding_cap;
  MsBindIdList bound_ids;
} OwnScopes;

typedef struct Link { uint32_t holder, source; } Link;
typedef struct Use { uint32_t binding, offset; } Use;
typedef struct Store { uint32_t holder, source, start, end; bool holder_param; MsPos at; } Store;
MS_LIST_DEFINE(LinkList, link_list, Link)
MS_LIST_DEFINE(UseList, use_list, Use)
MS_LIST_DEFINE(StoreList, store_list, Store)

typedef struct Stores {
  MsCheckProgram *program;
  uint32_t module, current;
  MsFacts *facts;
  OwnScopes scopes;
  LinkList links, aliases;
  UseList uses;
  StoreList stores;
  MsBindIdList pointees; /* names for a value read through a stored borrow: another value owns what they name */
} Stores;

static uint32_t push_scope(Stores *pass, uint32_t parent, uint32_t lo, uint32_t hi, bool is_loop) {
  const uint32_t id = (uint32_t)pass->scopes.scopes.len + 1;
  const uint32_t loop_scope = is_loop ? id : (parent != 0 ? pass->scopes.scopes.ptr[parent - 1].loop_scope : 0);
  own_scope_list_push(&pass->scopes.scopes, (OwnScope){.parent = parent, .loop_scope = loop_scope, .lo = lo, .hi = hi});
  pass->current = id;
  return id;
}

static void pop_scope(Stores *pass, uint32_t saved) {
  const uint32_t hi = pass->current != 0 ? pass->scopes.scopes.ptr[pass->current - 1].hi : 0;
  pass->current = saved;
  if (saved != 0 && hi > pass->scopes.scopes.ptr[saved - 1].hi) pass->scopes.scopes.ptr[saved - 1].hi = hi;
}

static void record_binding(Stores *pass, uint32_t binding, uint32_t scope, MsPos at, MsName name, MsNode ty_node, bool is_param) {
  if (binding >= pass->scopes.by_binding_cap || pass->scopes.by_binding[binding] >= 0) return;
  const MsTy ty = ms_facts_type(pass->facts, ty_node);
  const bool closeable = ty != MS_TY_NONE && ms_check_holds_resource(pass->program, ty);
  const uint32_t decl_index = scope != 0 ? pass->scopes.scopes.ptr[scope - 1].decl_count++ : 0;
  pass->scopes.by_binding[binding] = (int32_t)pass->scopes.bindings.len;
  ms_bind_id_list_push(&pass->scopes.bound_ids, binding);
  own_binding_list_push(&pass->scopes.bindings, (OwnBinding){.scope = scope, .decl_index = decl_index, .at = at,
                                                             .name = name, .is_closeable = closeable, .is_param = is_param});
}

static void scope_on_pattern(void *ctx, const MsPattern *name) {
  Stores *pass = ctx;
  uint32_t binding = 0;
  if (ms_bind_of(pass->facts, name->id, &binding)) record_binding(pass, binding, pass->current, name->pos, name->u.name, name->id, false);
}

static void store_visit_stmt(void *ctx, const MsStmt *stmt);
static void store_visit_expr(void *ctx, const MsExpr *expr);
static MsVisitor store_visitor(Stores *pass);

static void walk_on_expr(void *ctx, const MsExpr *expr) {
  Stores *pass = ctx;
  if (pass->current != 0 && expr->end.offset > pass->scopes.scopes.ptr[pass->current - 1].hi) {
    pass->scopes.scopes.ptr[pass->current - 1].hi = expr->end.offset;
  }
  store_visit_expr(ctx, expr);
}

static bool scope_enter_expr(void *ctx, const MsExpr *expr) {
  Stores *pass = ctx;
  MsVisitor v = store_visitor(pass);
  if (expr->kind == MS_E_LAMBDA) {
    const uint32_t saved = pass->current;
    (void)push_scope(pass, saved, expr->pos.offset, expr->end.offset, false);
    for (uint32_t i = 0; i < expr->u.lambda.params.len; i++) {
      const MsParam *p = expr->u.lambda.params.ptr[i];
      uint32_t binding = 0;
      if (ms_bind_of(pass->facts, p->id, &binding)) record_binding(pass, binding, pass->current, p->pos, p->name, p->id, true);
    }
    ms_walk_block(&v, expr->u.lambda.body);
    pop_scope(pass, saved);
    return true;
  }
  if (expr->kind == MS_E_MATCH) {
    ms_walk_expr(&v, expr->u.match.scrutinee);
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      const MsArm *arm = expr->u.match.arms.ptr[i];
      const uint32_t saved = pass->current;
      (void)push_scope(pass, saved, arm->pos.offset, arm->value != NULL ? arm->value->end.offset : 0, false);
      for (uint32_t at = 0; at < arm->bindings.len; at++) {
        record_binding(pass, arm->bindings.ptr[at].id, pass->current, arm->pos, arm->bindings.ptr[at].name, arm->bindings.ptr[at].id, false);
      }
      ms_walk_block(&v, arm->body);
      if (arm->value != NULL) ms_walk_expr(&v, arm->value);
      pop_scope(pass, saved);
    }
    walk_on_expr(pass, expr);
    return true;
  }
  return false;
}

static bool scope_enter_stmt(void *ctx, const MsStmt *stmt) {
  Stores *pass = ctx;
  MsVisitor v = store_visitor(pass);
  if (stmt->kind == MS_S_BIND) {
    store_visit_stmt(pass, stmt);
    if (stmt->u.bind.value != NULL) ms_walk_expr(&v, stmt->u.bind.value);
    ms_walk_pattern(stmt->u.bind.pattern, scope_on_pattern, pass);
    return true;
  }
  if (stmt->kind == MS_S_IF) {
    store_visit_stmt(pass, stmt);
    ms_walk_expr(&v, stmt->u.branch.cond);
    const uint32_t saved = pass->current;
    (void)push_scope(pass, saved, stmt->pos.offset, 0, false);
    ms_walk_pattern(stmt->u.branch.binding, scope_on_pattern, pass);
    ms_walk_block(&v, stmt->u.branch.body);
    pop_scope(pass, saved);
    if (stmt->u.branch.else_body.len != 0) {
      const uint32_t outer = pass->current;
      (void)push_scope(pass, outer, stmt->u.branch.else_body.ptr[0]->pos.offset, 0, false);
      ms_walk_block(&v, stmt->u.branch.else_body);
      pop_scope(pass, outer);
    }
    return true;
  }
  if (stmt->kind == MS_S_WHILE || stmt->kind == MS_S_FOR) {
    ms_walk_expr(&v, stmt->kind == MS_S_WHILE ? stmt->u.loop.cond : stmt->u.each.iter);
    const uint32_t saved = pass->current;
    (void)push_scope(pass, saved, stmt->pos.offset, 0, true);
    if (stmt->kind == MS_S_FOR) record_binding(pass, stmt->id, pass->current, stmt->pos, stmt->u.each.name, stmt->id, false);
    store_visit_stmt(pass, stmt);
    ms_walk_block(&v, stmt->kind == MS_S_WHILE ? stmt->u.loop.body : stmt->u.each.body);
    pop_scope(pass, saved);
    return true;
  }
  return false;
}

static MsVisitor store_visitor(Stores *pass) {
  return (MsVisitor){.ctx = pass, .stmt = store_visit_stmt, .expr = walk_on_expr,
                     .enter_stmt = scope_enter_stmt, .enter_expr = scope_enter_expr};
}

static void scope_callable(void *ctx, const MsOwnCallable *c) {
  Stores *pass = ctx;
  const uint32_t lo = c->method != NULL ? c->method->pos.offset : c->decl->pos.offset;
  (void)push_scope(pass, 0, lo, 0, false);
  for (uint32_t i = 0; i < c->params.len; i++) {
    const MsParam *p = c->params.ptr[i];
    uint32_t binding = 0;
    if (ms_bind_of(pass->facts, p->id, &binding)) {
      record_binding(pass, binding, pass->current, p->pos, p->name, p->id, true);
      if (p->holding && pass->scopes.by_binding[binding] >= 0) pass->scopes.bindings.ptr[pass->scopes.by_binding[binding]].is_hold = true;
    }
  }
  const MsVisitor v = store_visitor(pass);
  ms_walk_block(&v, c->body);
  pass->current = 0;
}

static const OwnBinding *scopes_binding(const OwnScopes *s, uint32_t binding) {
  return binding < s->by_binding_cap && s->by_binding[binding] >= 0 ? &s->bindings.ptr[s->by_binding[binding]] : NULL;
}
static const OwnScope *scopes_scope(const OwnScopes *s, uint32_t id) {
  return id != 0 && id <= s->scopes.len ? &s->scopes.ptr[id - 1] : NULL;
}
static bool scopes_contains(const OwnScopes *s, uint32_t ancestor, uint32_t desc) {
  for (uint32_t cur = desc; cur != 0; cur = s->scopes.ptr[cur - 1].parent) if (cur == ancestor) return true;
  return false;
}

static bool param_binding(const Stores *pass, MsNode node, uint32_t binding) {
  if (ms_own_is_param(pass->facts, node, NULL)) return true;
  const OwnBinding *info = scopes_binding(&pass->scopes, binding);
  return info != NULL && info->is_param;
}

static bool is_look(const Stores *pass, const MsExpr *expr) {
  const MsTy ty = ms_facts_type(pass->facts, expr->id);
  return ty != MS_TY_NONE && ms_own_look_record(pass->program, ty);
}

static const MsExpr *root_name(const MsExpr *place) {
  for (;;) {
    place = ms_own_place_root(place, NULL);
    if (place != NULL && (place->kind == MS_E_PROBE || ms_own_is_try(place))) place = place->u.bin.left;
    else return place;
  }
}

static void add_link(LinkList *list, uint32_t holder, uint32_t source) {
  for (size_t at = 0; at < list->len; at++) if (list->ptr[at].holder == holder && list->ptr[at].source == source) return;
  link_list_push(list, (Link){holder, source});
}

static bool stored_as_borrow(const Stores *pass, const MsExpr *expr) {
  return ms_facts_conversion_of(pass->facts, expr->id, MS_CONV_REF) != NULL;
}

static void sources_of(Stores *pass, const MsExpr *expr, uint32_t holder, int depth) {
  if (expr == NULL || depth > MAX_DEPTH) return;
  const MsExpr *whole = expr;
  expr = root_name(expr);
  const MsCall *made = expr != NULL && expr->kind == MS_E_CALL ? ms_facts_call(pass->facts, expr->id) : NULL;
  const bool answers_address = made != NULL && ms_own_fn_returns_ref(&pass->program->types, made->callee_ty);
  if (stored_as_borrow(pass, whole) && !ms_own_is_name(expr) && !answers_address && whole->id < pass->scopes.by_binding_cap) {
    /* A borrow of a value made right here: the value lives to the end of the block this statement is in. */
    record_binding(pass, whole->id, pass->current, whole->pos, MS_NAME_EMPTY, whole->id, false);
    pass->scopes.bindings.ptr[pass->scopes.by_binding[whole->id]].is_temp = true;
    add_link(&pass->links, holder, whole->id);
    return;
  }
  if (ms_own_is_name(expr)) {
    uint32_t binding = 0;
    if (!ms_bind_of(pass->facts, expr->id, &binding)) return;
    bool through = false;
    for (size_t at = 0; at < pass->links.len; at++) {
      if (pass->links.ptr[at].holder == binding && pass->links.ptr[at].source != holder) {
        add_link(&pass->links, holder, pass->links.ptr[at].source);
        through = true;
      }
    }
    if (!through && (!is_look(pass, expr) || stored_as_borrow(pass, whole)) && !ms_bind_id_list_contains(&pass->pointees, binding)) {
      add_link(&pass->links, holder, binding);
    }
    return;
  }
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR) {
    sources_of(pass, expr->u.bin.left, holder, depth + 1);
    sources_of(pass, expr->u.bin.right, holder, depth + 1);
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) sources_of(pass, expr->u.match.arms.ptr[arm]->value, holder, depth + 1);
  } else if (expr->kind == MS_E_LIST) {
    for (uint32_t i = 0; i < expr->u.list.len; i++) sources_of(pass, expr->u.list.ptr[i], holder, depth + 1);
  } else if (expr->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < expr->u.map.len; i++) {
      sources_of(pass, expr->u.map.ptr[i].key, holder, depth + 1);
      sources_of(pass, expr->u.map.ptr[i].value, holder, depth + 1);
    }
  } else if (expr->kind == MS_E_CALL) {
    const MsCall *fact = ms_facts_call(pass->facts, expr->id);
    if (fact == NULL) return;
    const MsExpr *recv = ms_own_call_receiver(expr);
    const bool constructor = ms_bind_is_constructor(pass->facts, expr);
    const bool receiver = !constructor && recv != NULL && fact->callee.kind == MS_REF_METHOD;
    if (receiver && ms_own_call_borrows(pass->program, fact, 0)) sources_of(pass, recv, holder, depth + 1);
    for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
      const MsExpr *value = expr->u.call.args.ptr[i].value;
      uint32_t arg_idx = 0;
      const MsCallArg *arg = constructor ? ms_own_call_arg_for(fact, value, &arg_idx) : NULL;
      const bool looks = constructor && (is_look(pass, value) || (arg != NULL && ms_own_look_arg(pass->program, fact, arg_idx)));
      if (looks || (!constructor && ms_own_call_borrows(pass->program, fact, i + (receiver ? 1u : 0u)))) {
        sources_of(pass, value, holder, depth + 1);
      }
    }
  }
}

static void record_alias(Stores *pass, uint32_t holder, const MsExpr *expr) {
  if (expr == NULL) return;
  const MsExpr *root = root_name(expr);
  uint32_t target = 0;
  if (ms_own_is_name(root) && ms_bind_of(pass->facts, root->id, &target) && target != holder) {
    add_link(&pass->aliases, holder, target);
    return;
  }
  const MsCall *fact = root->kind == MS_E_CALL ? ms_facts_call(pass->facts, root->id) : NULL;
  const MsExpr *recv = ms_own_call_receiver(root);
  if (fact != NULL && recv != NULL && ms_own_call_borrows(pass->program, fact, 0)) record_alias(pass, holder, recv);
}

static void record_store_for(Stores *pass, uint32_t holder, bool holder_param, size_t begin, size_t end,
                             uint32_t start, uint32_t stop, MsPos at, int depth) {
  if (depth > MAX_DEPTH) return;
  bool aliased = false;
  for (size_t i = 0; i < pass->aliases.len; i++) {
    if (pass->aliases.ptr[i].holder == holder && pass->aliases.ptr[i].source != holder) {
      const uint32_t owner = pass->aliases.ptr[i].source;
      const OwnBinding *info = scopes_binding(&pass->scopes, owner);
      record_store_for(pass, owner, info != NULL && info->is_param, begin, end, start, stop, at, depth + 1);
      aliased = true;
    }
  }
  for (size_t i = begin; !aliased && i < end; i++) {
    store_list_push(&pass->stores, (Store){.holder = holder, .source = pass->links.ptr[i].source,
                                           .start = start, .end = stop, .holder_param = holder_param, .at = at});
  }
}

static void note_store(Stores *pass, uint32_t holder, bool holder_param, const MsExpr *value,
                       uint32_t start, uint32_t end, MsPos at) {
  const size_t before = pass->links.len;
  sources_of(pass, value, holder, 0);
  record_store_for(pass, holder, holder_param, before, pass->links.len, start, end, at, 0);
}

typedef struct PatternSource { Stores *pass; const MsExpr *value; bool is_mutable, from_if; } PatternSource;

/* Notes a name whose declared type is a stored borrow, or that is bound to a read through one. */
static void note_pointee(Stores *pass, uint32_t binding, MsNode declared, const MsExpr *value) {
  const MsTy ty = ms_facts_type(pass->facts, declared);
  if ((ty != MS_TY_NONE && ms_ty_unref(&pass->program->types, ty) != ty) ||
      (value != NULL && ms_facts_conversion_of(pass->facts, value->id, MS_CONV_DEREF) != NULL)) {
    ms_bind_id_list_push(&pass->pointees, binding);
  }
}

static void on_pattern_source(void *ctx, const MsPattern *pattern) {
  PatternSource *ps = ctx;
  uint32_t binding = 0;
  if (!ms_bind_of(ps->pass->facts, pattern->id, &binding)) return;
  if (pattern->kind == MS_P_NAME) note_pointee(ps->pass, binding, pattern->id, ps->value);
  if (ps->from_if || is_look(ps->pass, ps->value) || ms_facts_use(ps->pass->facts, ps->value->id) != MS_USE_MOVE) {
    sources_of(ps->pass, ps->value, binding, 0);
  }
  if (ps->is_mutable && (ps->from_if || (ms_facts_use(ps->pass->facts, ps->value->id) != MS_USE_MOVE && !is_look(ps->pass, ps->value)))) {
    record_alias(ps->pass, binding, ps->value);
  }
}

static void store_visit_stmt(void *ctx, const MsStmt *stmt) {
  Stores *pass = ctx;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern != NULL && stmt->u.bind.value != NULL) {
    PatternSource ps = {pass, stmt->u.bind.value, stmt->u.bind.is_mutable, false};
    ms_walk_pattern(stmt->u.bind.pattern, on_pattern_source, &ps);
  } else if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.value != NULL &&
             (is_look(pass, stmt->u.assign.value) || stored_as_borrow(pass, stmt->u.assign.value))) {
    uint32_t holder = 0;
    MsNode node = stmt->id;
    if (stmt->u.assign.member_target) {
      const MsExpr *name = stmt->u.assign.target != NULL ? root_name(stmt->u.assign.target) : NULL;
      if (!ms_own_is_name(name)) return;
      node = name->id;
    }
    if (ms_bind_of(pass->facts, node, &holder)) {
      note_store(pass, holder, param_binding(pass, node, holder), stmt->u.assign.value,
                 stmt->pos.offset, stmt->u.assign.value->end.offset, stmt->pos);
    }
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    PatternSource ps = {pass, stmt->u.branch.cond, stmt->u.branch.is_mutable, true};
    ms_walk_pattern(stmt->u.branch.binding, on_pattern_source, &ps);
  } else if (stmt->kind == MS_S_FOR) {
    note_pointee(pass, stmt->id, stmt->id, NULL);
    sources_of(pass, stmt->u.each.iter, stmt->id, 0);
  }
}

static void store_visit_expr(void *ctx, const MsExpr *expr) {
  Stores *pass = ctx;
  uint32_t binding = 0;
  if (ms_own_is_name(expr) && ms_bind_of(pass->facts, expr->id, &binding)) {
    use_list_push(&pass->uses, (Use){binding, expr->pos.offset});
  } else if (expr->kind == MS_E_CALL) {
    const MsCall *fact = ms_facts_call(pass->facts, expr->id);
    if (fact == NULL || ms_bind_is_constructor(pass->facts, expr)) return;
    for (uint32_t at = 0; at < fact->arg_count; at++) {
      if ((fact->args[at].flags & MS_PARAM_VAR) == 0) continue;
      const MsExpr *place = ms_own_call_arg_expr(expr, &fact->args[at], NULL);
      const MsExpr *name = place != NULL ? root_name(place) : NULL;
      uint32_t holder = 0;
      if (!ms_own_is_name(name) || !ms_bind_of(pass->facts, name->id, &holder)) continue;
      for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
        const MsExpr *value = expr->u.call.args.ptr[i].value;
        const MsCallArg *arg = ms_own_call_arg_for(fact, value, NULL);
        if (arg != NULL && (fact->args[at].node.node != value->id) &&
            (((arg->flags & MS_PARAM_MOVE) != 0 && is_look(pass, value)) || stored_as_borrow(pass, value) ||
             ((arg->flags & MS_PARAM_HOLD) != 0 && is_look(pass, place)))) {
          note_store(pass, holder, param_binding(pass, name->id, holder), value,
                     ms_expr_start(expr).offset, expr->end.offset, expr->pos);
        }
      }
    }
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t at = 0; at < expr->u.match.arms.len; at++) {
      const MsArm *arm = expr->u.match.arms.ptr[at];
      for (uint32_t b = 0; b < arm->bindings.len; b++) {
        note_pointee(pass, arm->bindings.ptr[b].id, arm->bindings.ptr[b].id, NULL);
        sources_of(pass, expr->u.match.scrutinee, arm->bindings.ptr[b].id, 0);
      }
    }
  }
}

static bool outlives(const Stores *pass, const Store *store, const OwnBinding *source, const OwnBinding *holder) {
  const OwnScope *source_scope = scopes_scope(&pass->scopes, source->scope);
  if (source_scope == NULL) return false;
  const uint32_t loop_id = source_scope->loop_scope;
  const OwnScope *loop_scope = loop_id != 0 ? scopes_scope(&pass->scopes, loop_id) : NULL;
  const bool holder_outside_loop = loop_scope != NULL && !scopes_contains(&pass->scopes, loop_id, holder->scope);
  for (size_t at = 0; at < pass->uses.len; at++) {
    const Use *use = &pass->uses.ptr[at];
    if (use->binding != store->holder || (use->offset >= store->start && use->offset < store->end)) continue;
    if (use->offset > source_scope->hi ||
        (holder_outside_loop && use->offset >= loop_scope->lo && use->offset <= loop_scope->hi &&
         store->start >= loop_scope->lo && store->start <= loop_scope->hi)) {
      return true;
    }
  }
  return false;
}

static void store_judge(Stores *pass) {
  for (size_t at = 0; at < pass->stores.len; at++) {
    const Store *store = &pass->stores.ptr[at];
    const OwnBinding *source = scopes_binding(&pass->scopes, store->source);
    if (source == NULL || store->source == store->holder) continue;
    if (source->is_param) {
      /* What the caller passes for a `var` parameter outlives the call, so it can keep a borrow only of what
       * the signature says it may: a `hold` parameter. */
      const OwnBinding *kept = scopes_binding(&pass->scopes, store->holder);
      if (!store->holder_param && kept != NULL && !scopes_contains(&pass->scopes, source->scope, kept->scope)) {
        /* A closure's parameter is gone when the closure returns, and what it captured is not. */
        ms_own_reportf(pass->program, pass->module, store->at, MS_CHECK_TYPE,
                       "this stores a borrow of the closure's parameter `%N` in `%N`, which is used after the closure returns; store a borrow of the value where it is owned, such as in a `for` loop over its owner",
                       source->name, kept->name);
      } else if (store->holder_param && !source->is_hold) {
        ms_own_reportf(pass->program, pass->module, store->at, MS_CHECK_TYPE,
                       "this stores a borrow of the parameter `%N` in a place the caller keeps after the call; write `hold %N` in the signature so the caller knows what borrows it",
                       source->name, source->name);
      }
      continue;
    }
    const OwnBinding *holder = scopes_binding(&pass->scopes, store->holder);
    if (source->is_temp) {
      if (store->holder_param || (holder != NULL && outlives(pass, store, source, holder))) {
        ms_own_reportf(pass->program, pass->module, store->at, MS_CHECK_TYPE,
                       "this stores a borrow of a value made at %u:%u, which is gone when its block ends, in a place that is used after that; bind the value to a name that lives as long as the place that borrows it",
                       source->at.line, source->at.column);
      }
      continue;
    }
    const bool drop_order = holder != NULL && holder->is_closeable && holder->scope == source->scope &&
                            holder->decl_index < source->decl_index;
    if (store->holder_param || (holder != NULL && outlives(pass, store, source, holder))) {
      ms_own_reportf(pass->program, pass->module, store->at, MS_CHECK_TYPE,
                     "this stores a value that looks at `%N` (bound at %u:%u) in a place that is used after `%N` ends; declare "
                     "the owner before the place that holds the view, or end the holder's use before the owner ends",
                     source->name, source->at.line, source->at.column, source->name);
    } else if (drop_order) {
      ms_own_reportf(pass->program, pass->module, store->at, MS_CHECK_TYPE,
                     "this stores a value that looks at `%N` (bound at %u:%u) in a `Closeable` value declared earlier in the "
                     "same block, so `%N` would drop before `close()` runs; declare `%N` before the `Closeable` holder",
                     source->name, source->at.line, source->at.column, source->name, source->name);
    }
  }
  own_scope_list_clear(&pass->scopes.scopes);
  own_binding_list_clear(&pass->scopes.bindings);
  for (size_t i = 0; i < pass->scopes.bound_ids.len; i++) pass->scopes.by_binding[pass->scopes.bound_ids.ptr[i]] = -1;
  pass->scopes.bound_ids.len = 0;
  link_list_clear(&pass->links); link_list_clear(&pass->aliases);
  use_list_clear(&pass->uses); store_list_clear(&pass->stores); ms_bind_id_list_clear(&pass->pointees);
}

void ms_own_look_stores(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0 || program->modules.len <= program->user_modules) return;
  MsFacts *facts = &program->modules.ptr[m].facts;
  int32_t *by_binding = ms_alloc(((size_t)facts->node_count + 1) * sizeof *by_binding);
  for (uint32_t n = 0; n <= facts->node_count; n++) by_binding[n] = -1;
  Stores pass = {.program = program, .module = m, .facts = facts,
                 .scopes = {.by_binding = by_binding, .by_binding_cap = facts->node_count}};
  const MsModule *tree = program->modules.ptr[m].tree;
  const MsVisitor visitor = store_visitor(&pass);
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, scope_callable, &pass)) ms_walk_decl(&visitor, tree->decls[i]);
    store_judge(&pass);
  }
  own_scope_list_free(&pass.scopes.scopes); own_binding_list_free(&pass.scopes.bindings);
  ms_bind_id_list_free(&pass.scopes.bound_ids); ms_free(by_binding);
  link_list_free(&pass.links); link_list_free(&pass.aliases); use_list_free(&pass.uses); store_list_free(&pass.stores);
  ms_bind_id_list_free(&pass.pointees);
}

/* ---- changes ---- */

/* `held[n]`: the place call the `var` name pattern `n` is bound to. `frozen[n]`: the first owner that call is held
 * from that cannot be changed where the binding is made, so the `var` cannot change the part either. */
typedef struct Changes { MsCheckProgram *program; uint32_t module; MsSpan source; const MsScopeSite *site; const MsExpr *closure; const MsBinding *captured; const MsExpr **held, **frozen; uint8_t *frozen_kind; uint32_t nheld; const MsBinding *owner; } Changes;

static bool refuses_change(const MsBinding *b, bool by_argument);

static void note_held_place(void *ctx, const MsStmt *stmt) {
  Changes *pass = ctx;
  const MsFacts *facts = &pass->program->modules.ptr[pass->module].facts;
  if (stmt->kind != MS_S_BIND || !stmt->u.bind.is_mutable || stmt->u.bind.pattern == NULL || stmt->u.bind.pattern->kind != MS_P_NAME ||
      stmt->u.bind.pattern->id > facts->node_count) return;
  const MsCall *called = stmt->u.bind.value != NULL && stmt->u.bind.value->kind == MS_E_CALL ? ms_facts_call(facts, stmt->u.bind.value->id) : NULL;
  if (called != NULL && ms_own_fn_returns_ref(&pass->program->types, called->callee_ty) && ms_own_call_is_place(pass->program, facts, stmt->u.bind.value) &&
      !ms_own_call_takes_receiver(pass->program, facts, stmt->u.bind.value)) {
    pass->held[stmt->u.bind.pattern->id] = stmt->u.bind.value;
    pass->nheld++;
  }
}

/* The first owner the place call `call` is held from, through chained place calls, that refuses a change. */
static const MsExpr *frozen_owner(Changes *pass, const MsExpr *call, const MsBindingList *scope) {
  const MsFacts *facts = &pass->program->modules.ptr[pass->module].facts;
  const MsCall *fact = ms_facts_call(facts, call->id);
  for (uint32_t i = 0; fact != NULL && i < fact->arg_count; i++) {
    bool is_recv = false;
    const MsExpr *value = ms_own_call_borrows(pass->program, fact, i) ? ms_own_call_arg_expr(call, &fact->args[i], &is_recv) : NULL;
    if (value == NULL) continue;
    if (value->kind == MS_E_CALL) {
      const MsExpr *inner = frozen_owner(pass, value, scope);
      if (inner != NULL) return inner;
      continue;
    }
    const MsExpr *root = ms_own_place_root(value, NULL);
    const MsBinding *binding = ms_own_is_name(root) ? ms_scope_lookup(scope, root->u.sym) : NULL;
    if (binding != NULL && refuses_change(binding, false)) { pass->owner = binding; return root; }
  }
  return NULL;
}

static void changes_declared(void *ctx, const MsBinding *binding, const MsBindingList *scope) {
  Changes *pass = ctx;
  const MsExpr *call = pass->held != NULL && binding->mutable_ && binding->node != 0 ? pass->held[binding->node] : NULL;
  if (call == NULL || (pass->frozen[binding->node] = frozen_owner(pass, call, scope)) == NULL) return;
  pass->frozen_kind[binding->node] = (uint8_t)pass->owner->kind;
}

static void report_change(Changes *pass, const MsExpr *place, const MsExpr *root, const MsBinding *binding, MsPos at) {
  const size_t start = root->pos.offset < place->pos.offset ? root->pos.offset : place->pos.offset;
  const size_t len = place->end.offset > start ? place->end.offset - start : 0;
  if (place->end.offset > pass->source.len) return;
  const MsSpan written = {pass->source.ptr + start, len};
  const MsMethod *method = NULL;
  for (uint32_t each = 0; binding->kind == MS_BK_SELF && pass->site != NULL && pass->site->impl != NULL &&
                          each < pass->site->impl->u.impl.methods.len; each++) {
    const MsMethod *c = pass->site->impl->u.impl.methods.ptr[each];
    if (c->pos.offset == binding->decl.offset) method = c;
  }
  if (binding->kind == MS_BK_SELF) {
    ms_own_reportf(pass->program, pass->module, at, MS_CODE(3000, 19),
                   "cannot change `%S`: this method does not change its receiver; write `fn var` in its declaration to allow that",
                   written);
  } else if (binding->kind == MS_BK_PARAM) {
    ms_own_reportf(pass->program, pass->module, at, MS_CODE(3000, 18),
                   "cannot change `%S`: parameter `%N` is not declared var; write `var %N <Type>` in the signature",
                   written, binding->name, binding->name);
  } else {
    ms_own_reportf(pass->program, pass->module, at, MS_CODE(3060, 2),
                   "cannot change `%S`: `%N` is an immutable binding, immutable including its contents; declare it `var %N` to change it",
                   written, binding->name, binding->name);
  }
  MsVarFix fix = {0};
  bool has_fix = false;
  if (binding->kind == MS_BK_SELF && method != NULL) { fix.pos = method->var_at; fix.end = method->var_at; fix.replacement = ms_string_from_span(ms_span_of_text("var ")); has_fix = true; }
  else if (binding->kind == MS_BK_PARAM) { fix.pos = binding->decl; fix.end = binding->decl; fix.replacement = ms_string_from_span(ms_span_of_text("var ")); has_fix = true; }
  else if (binding->kind != MS_BK_SELF) has_fix = ms_var_fix(pass->source, binding->decl, &fix);
  if (has_fix) ms_check_attach_fix(pass->program, fix.pos, fix.end, fix.replacement);
}

static bool refuses_change(const MsBinding *b, bool by_argument) {
  return !b->mutable_ && !b->invalid &&
         (b->kind == MS_BK_PARAM || (b->kind == MS_BK_SELF && !by_argument) || b->kind == MS_BK_LOOP ||
          (b->kind == MS_BK_OTHER && b->origin == MS_BIND_LOCAL));
}

static void changes_check_place(Changes *pass, const MsExpr *place, const MsBindingList *scope, bool by_argument, bool in_place) {
  const MsExpr *root = ms_own_place_root(place, NULL);
  const MsExpr *borrow = pass->held == NULL ? ms_own_through_stored_borrow(&pass->program->modules.ptr[pass->module].facts, place, in_place) : NULL;
  if (borrow != NULL) {
    ms_own_reportf(pass->program, pass->module, ms_expr_start(place), MS_CODE(3000, 24),
                   "cannot change `%S`: `%S` is a stored borrow, which only reads the value it points at; change the value through its owner",
                   ms_own_place_text(pass->source, place), ms_own_place_text(pass->source, borrow));
    return;
  }
  if (!ms_own_is_name(root)) return;
  const MsBinding *binding = ms_scope_lookup(scope, root->u.sym);
  if (pass->held != NULL && (binding == NULL || !binding->mutable_ || binding->node == 0 || pass->frozen[binding->node] == NULL)) return;
  const MsExpr *frozen = pass->held != NULL ? pass->frozen[binding->node] : NULL;
  if (frozen != NULL) {
    const MsBindingKind kind = (MsBindingKind)pass->frozen_kind[binding->node];
    MsStrBuild text = ms_strbuild_new();
    ms_own_appendf(pass->program, &text, "cannot change `%N` in place: it borrows a part of `%N` through `%S`, and ",
                   binding->name, frozen->u.sym, ms_own_place_text(pass->source, pass->held[binding->node]));
    if (kind == MS_BK_SELF) ms_own_appendf(pass->program, &text, "this method does not change its receiver; write `fn var` in its declaration");
    else if (kind == MS_BK_PARAM) ms_own_appendf(pass->program, &text, "parameter `%N` is not declared var; write `var %N <Type>` in the signature", frozen->u.sym, frozen->u.sym);
    else ms_own_appendf(pass->program, &text, "`%N` is an immutable binding; declare it `var %N`", frozen->u.sym, frozen->u.sym);
    ms_check_report(pass->program, pass->module, ms_expr_start(place), MS_CODE(3000, 21), ms_strbuild_finish(&text));
    return;
  }
  if (binding != NULL && refuses_change(binding, by_argument)) {
    report_change(pass, place, root, binding, place->pos);
    const MsExpr *lambda = pass->site != NULL ? pass->site->lambda : NULL;
    const bool captured = lambda != NULL && (size_t)(binding - scope->ptr) < pass->site->lambda_scope;
    if (captured && binding->kind == MS_BK_PARAM && (pass->closure != lambda || pass->captured != binding)) {
      pass->closure = lambda; pass->captured = binding;
      report_change(pass, root, root, binding, lambda->pos);
    }
  }
}

static void changes_visit_expr(void *ctx, const MsExpr *expr, const MsBindingList *scope, const MsScopeSite *site) {
  Changes *pass = ctx;
  pass->site = site;
  const MsCall *fact = expr->kind == MS_E_CALL ? ms_facts_call(&pass->program->modules.ptr[pass->module].facts, expr->id) : NULL;
  for (uint32_t i = 0; fact != NULL && i < fact->arg_count; i++) {
    if ((fact->args[i].flags & MS_PARAM_VAR) == 0) continue;
    bool is_recv = false;
    const MsExpr *value = ms_own_call_arg_expr(expr, &fact->args[i], &is_recv);
    if (value != NULL) changes_check_place(pass, value, scope, !is_recv, true);
  }
}

static void changes_visit_store(void *ctx, const MsStmt *stmt, const MsBindingList *scope, const MsScopeSite *site) {
  Changes *pass = ctx;
  pass->site = site;
  changes_check_place(pass, stmt->u.assign.target, scope, false, false);
}

void ms_own_changes(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0) return;
  Changes pass = {.program = program, .module = m, .source = program->modules.ptr[m].source};
  ms_scope_walk_module(program, m, &(MsScopeVisitor){.context = &pass, .declared = changes_declared, .expr = changes_visit_expr, .store = changes_visit_store});
}

/* The changes made through a `var` bound to a call that returns an address: each reaches the owner the call was
 * held from, so that owner must be changeable. Runs after the moves pass, which knows where an owner is at its
 * last use and so gives its part away instead. */
void ms_own_held_changes(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0) return;
  Changes pass = {.program = program, .module = m, .source = program->modules.ptr[m].source};
  const size_t nodes = (size_t)program->modules.ptr[m].facts.node_count + 1;
  pass.held = ms_alloc_zeroed(2 * nodes * sizeof *pass.held);
  pass.frozen = pass.held + nodes;
  pass.frozen_kind = ms_alloc_zeroed(nodes);
  const MsModule *tree = program->modules.ptr[m].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) ms_walk_decl(&(MsVisitor){.ctx = &pass, .stmt = note_held_place}, tree->decls[i]);
  if (pass.nheld != 0) ms_scope_walk_module(program, m, &(MsScopeVisitor){.context = &pass, .declared = changes_declared, .expr = changes_visit_expr, .store = changes_visit_store});
  ms_free(pass.held); ms_free(pass.frozen_kind);
}

/* ---- closers ---- */

typedef struct Closers { MsCheckProgram *program; MsClassifier *classes; MsFacts *facts; uint32_t module, lambdas, escaping; MsName close; size_t first; MsBindIdList own; } Closers;

bool ms_own_closer_of(MsCheckProgram *program, MsTy ty, MsCloser *out) {
  if (ty == MS_TY_NONE) return false;
  if (ms_ty_kind(&program->types, ty) == MS_TY_CONTRACT) { *out = (MsCloser){.flags = MS_CLOSER_CONSUMES}; return ms_check_closeable(program, ty); }
  if (!ms_check_closeable(program, ty)) { *out = (MsCloser){.flags = MS_CLOSER_PARTS | MS_CLOSER_CONSUMES}; return ms_check_holds_resource(program, ty); }
  const MsMethodEntry *e = ms_own_close_method(program, ty, ms_names_intern(program->names, ms_span_of_text("close")));
  if (e == NULL) return false;
  *out = (MsCloser){.method = {e->module, e->source->id},
                    .flags = (uint16_t)((e->source->consuming ? MS_CLOSER_CONSUMES : 0) | (e->source->mutating ? MS_CLOSER_WRITES_BACK : 0))};
  return true;
}

static void add_closer(Closers *pass, MsNode node, MsRefKind ref_kind, uint32_t local, MsTy ty) {
  MsCloser closer = {.node = node, .ref_kind = ref_kind, .local = local};
  if (ty != MS_TY_NONE && ms_ty_has_variable(&pass->program->types, ty)) closer.flags = MS_CLOSER_GENERIC;
  else if (!ms_own_closer_of(pass->program, ty, &closer)) return;
  else { closer.node = node; closer.ref_kind = ref_kind; closer.local = local; }
  ms_closer_list_push(&pass->facts->closers, closer);
}

static void add_binding_closer(Closers *pass, MsNode node, uint32_t local, MsTy ty, bool is_var) {
  const size_t before = pass->facts->closers.len;
  add_closer(pass, node, MS_REF_LOCAL, local, ty);
  if (is_var && pass->facts->closers.len > before) pass->facts->closers.ptr[before].flags |= MS_CLOSER_VAR;
}

typedef struct PatternCloser { Closers *pass; bool is_var; } PatternCloser;
static void on_pattern_closer(void *ctx, const MsPattern *p) {
  PatternCloser *pc = ctx;
  uint32_t local = 0;
  if (ms_own_is_local(pc->pass->facts, p->id, &local)) {
    add_binding_closer(pc->pass, p->id, local, ms_facts_type(pc->pass->facts, p->id), pc->is_var);
  }
}

static bool reads_list_end(const Closers *pass, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (call->u.call.args.len != 0 || callee->kind != MS_E_MEMBER || ms_facts_call(pass->facts, call->id) == NULL) return false;
  const MsSpan name = ms_names_span(pass->program->names, callee->u.member.name);
  const MsTy held = ms_facts_type(pass->facts, callee->u.member.left->id);
  return (ms_span_is_text(name, "first") || ms_span_is_text(name, "last")) && held != MS_TY_NONE &&
         ms_ty_is(&pass->program->types, held, MS_BUILTIN_List);
}

static void cl_visit_stmt(void *ctx, const MsStmt *stmt) {
  Closers *pass = ctx;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind != MS_P_NAME) {
    PatternCloser pc = {.pass = pass, .is_var = stmt->u.bind.is_mutable};
    ms_walk_pattern(stmt->u.bind.pattern, on_pattern_closer, &pc);
    return;
  }
  uint32_t local = 0;
  if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.binding->kind == MS_P_NAME &&
      (!stmt->u.branch.is_mutable || stmt->u.branch.cond->kind == MS_E_CALL)) {
    const bool lent = !stmt->u.branch.is_mutable && stmt->u.branch.cond->kind == MS_E_CALL &&
                      (ms_own_native_get(pass->program, pass->facts, stmt->u.branch.cond) != MS_NATIVE_GET_NONE ||
                       reads_list_end(pass, stmt->u.branch.cond));
    if (!lent && ms_own_is_local(pass->facts, stmt->u.branch.binding->id, &local)) {
      add_binding_closer(pass, stmt->u.branch.binding->id, local, ms_facts_type(pass->facts, stmt->u.branch.binding->id),
                         stmt->u.branch.is_mutable);
    }
    return;
  }
  if (stmt->kind == MS_S_FOR) {
    const MsTyTable *types = &pass->program->types;
    const MsTy source = ms_facts_type(pass->facts, stmt->u.each.iter->id);
    if (!ms_own_is_local(pass->facts, stmt->id, &local)) return;
    if (ms_facts_use(pass->facts, stmt->u.each.iter->id) == MS_USE_MOVE || ms_own_is_last(pass->facts, stmt->u.each.iter)) {
      if (source != MS_TY_NONE && ms_ty_is(types, source, MS_BUILTIN_List)) {
        if (ms_ty_arg_count(types, source) == 1) add_closer(pass, stmt->id, MS_REF_LOCAL, local, ms_ty_args(types, source)[0]);
        return;
      }
    }
    const bool collection = source == MS_TY_NONE || ms_ty_is(types, source, MS_BUILTIN_List) ||
                            ms_ty_is(types, source, MS_BUILTIN_Set) || ms_ty_is(types, source, MS_BUILTIN_Map);
    if (!collection && ms_ty_kind(types, source) == MS_TY_TYPE) add_closer(pass, stmt->id, MS_REF_LOCAL, local, ms_facts_type(pass->facts, stmt->id));
    return;
  }
  if (stmt->kind != MS_S_BIND || stmt->u.bind.pattern->kind != MS_P_NAME) return;
  const MsNode node = stmt->u.bind.pattern->id;
  if (!ms_own_is_local(pass->facts, node, &local)) return;
  const MsNativeGet read = !stmt->u.bind.is_mutable && stmt->u.bind.value->kind == MS_E_CALL
                               ? ms_own_native_get(pass->program, pass->facts, stmt->u.bind.value) : MS_NATIVE_GET_NONE;
  const bool list_end = !stmt->u.bind.is_mutable && stmt->u.bind.value->kind == MS_E_CALL && reads_list_end(pass, stmt->u.bind.value);
  if (read == MS_NATIVE_GET_LIST || read == MS_NATIVE_GET_MAP || list_end) return;
  const size_t before = pass->facts->closers.len;
  add_binding_closer(pass, node, local, ms_facts_type(pass->facts, node), stmt->u.bind.is_mutable);
  if (stmt->u.bind.is_mutable && pass->facts->closers.len == before) {
    ms_closer_list_push(&pass->facts->closers, (MsCloser){.node = node, .ref_kind = MS_REF_LOCAL, .local = local,
                                                            .flags = MS_CLOSER_DROP | MS_CLOSER_CONSUMES});
  }
}

static MsTy bound_type(const Closers *pass, MsTy scrutinee, uint32_t kase, uint32_t at) {
  const MsTyTable *types = &pass->program->types;
  if (ms_ty_is(types, scrutinee, MS_BUILTIN_Nullable)) {
    return at == 0 && ms_ty_arg_count(types, scrutinee) > 0 ? ms_ty_args(types, scrutinee)[0] : MS_TY_NONE;
  }
  const MsDef *def = ms_check_def_of(pass->program, scrutinee);
  if (def == NULL || ms_ty_kind(types, scrutinee) != MS_TY_ALTERNATIVE || kase >= def->cases.len ||
      at >= def->cases.ptr[kase].fields.len) return MS_TY_NONE;
  return ms_check_part_type(pass->program, scrutinee, def, def->cases.ptr[kase].fields.ptr[at].ty);
}

static void visit_match(void *ctx, const MsExpr *expr) {
  Closers *pass = ctx;
  const MsExpr *subject = expr->kind == MS_E_MATCH ? expr->u.match.scrutinee : NULL;
  const bool owned = subject != NULL && (subject->kind == MS_E_CALL || (ms_own_is_name(subject) && ms_facts_use(pass->facts, subject->id) == MS_USE_MOVE));
  const MsTy scrutinee = owned ? ms_facts_type(pass->facts, subject->id) : MS_TY_NONE;
  if (scrutinee == MS_TY_NONE) return;
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    const MsRef *bound = ms_facts_ref(pass->facts, arm->id);
    if (bound == NULL || bound->kind != MS_REF_CASE) continue;
    for (uint32_t at = 0; at < arm->bindings.len; at++) {
      const MsTy ty = bound_type(pass, scrutinee, bound->index, at);
      if (ty != MS_TY_NONE && (ms_check_holds_resource(pass->program, ty) || ms_ty_has_variable(&pass->program->types, ty))) {
        add_closer(pass, arm->id, MS_REF_LOCAL, bound->local + at, ty);
        break;
      }
    }
  }
}

static bool fields_hold_resource(Closers *pass, MsTy ty) {
  const MsDef *def = ms_check_def_of(pass->program, ty);
  for (size_t i = 0; def != NULL && ms_ty_kind(&pass->program->types, ty) == MS_TY_TYPE && i < def->fields.len; i++) {
    if (ms_check_holds_resource(pass->program, ms_check_part_type(pass->program, ty, def, def->fields.ptr[i].ty))) return true;
  }
  return false;
}

static int64_t cmp_closer(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  const MsNode l = ((const MsCloser *)(const void *)a)->node, r = ((const MsCloser *)(const void *)b)->node;
  return l < r ? -1 : l > r;
}

static void flag_closer(Closers *pass, const MsRef *ref, uint16_t flags) {
  if (ref == NULL) return;
  for (size_t i = pass->first; i < pass->facts->closers.len; i++) {
    MsCloser *closer = &pass->facts->closers.ptr[i];
    if (closer->ref_kind == ref->kind && closer->local == ref->local &&
        !(ref->kind == MS_REF_PARAM && closer->node != ref->decl.node && ms_bind_id_list_contains(&pass->own, closer->node))) {
      closer->flags = (uint16_t)(closer->flags | flags);
      return;
    }
  }
}

static void flag_root(Closers *pass, const MsExpr *place, uint16_t flags) {
  const MsExpr *root = ms_own_member_root(place);
  if (ms_own_is_name(root)) flag_closer(pass, ms_facts_ref(pass->facts, root->id), flags);
}

static bool keeps_holder(const Closers *pass, const MsExpr *call, const MsExpr *value) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  uint32_t index = 0;
  const MsCallArg *arg = fact != NULL ? ms_own_call_arg_for(fact, value, &index) : NULL;
  if (arg == NULL) return false;
  if (ms_own_call_borrows(pass->program, fact, index) || (arg->flags & MS_PARAM_VAR) != 0) return true;
  const MsMethodEntry *e = fact->callee.kind == MS_REF_METHOD ? ms_check_method_at(pass->program, fact->callee.decl.module, fact->callee.decl.node) : NULL;
  return e != NULL && e->source->mutating && !e->source->consuming;
}

static void flag_taken_by(Closers *pass, const MsExpr *call) {
  if (ms_facts_use(pass->facts, call->id) == MS_USE_MOVE &&
      ms_own_native_get(pass->program, pass->facts, call) == MS_NATIVE_GET_PAYLOAD) {
    return;
  }
  const MsTy result = ms_facts_type(pass->facts, call->id);
  if (result == MS_TY_NONE || !(ms_ty_has_variable(&pass->program->types, result) || ms_check_holds_resource(pass->program, result))) return;
  const MsRef *callee = ms_facts_ref(pass->facts, call->u.call.callee->id);
  const bool constructor = callee != NULL && (callee->kind == MS_REF_TYPE || callee->kind == MS_REF_CASE);
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *arg = call->u.call.args.ptr[i].value;
    if (constructor && ms_own_is_name(arg)) continue;
    const MsTy arg_ty = ms_facts_type(pass->facts, arg->id);
    if (arg_ty != MS_TY_NONE && !ms_ty_has_variable(&pass->program->types, arg_ty) && !ms_check_holds_resource(pass->program, arg_ty)) continue;
    if (!keeps_holder(pass, call, arg) || (ms_own_is_name(arg) && ms_own_is_param(pass->facts, arg->id, NULL))) flag_root(pass, arg, MS_CLOSER_TAKEN);
  }
  const MsExpr *recv = ms_own_call_receiver(call);
  if (recv != NULL && (!keeps_holder(pass, call, recv) || (ms_own_is_name(recv) && ms_own_is_param(pass->facts, recv->id, NULL)))) {
    flag_root(pass, recv, MS_CLOSER_TAKEN);
  }
}

static void cl_visit_stmt_changes(void *ctx, const MsStmt *stmt) {
  Closers *pass = ctx;
  if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.member_target && stmt->u.assign.target != NULL) {
    flag_root(pass, stmt->u.assign.target, MS_CLOSER_MUTATED);
    if (stmt->u.assign.target->kind == MS_E_MEMBER && !stmt->u.assign.has_compound) {
      add_closer(pass, stmt->u.assign.target->id, MS_REF_LOCAL, 0, ms_facts_type(pass->facts, stmt->u.assign.target->id));
    }
  } else if (stmt->kind == MS_S_FOR && ms_own_is_last(pass->facts, stmt->u.each.iter)) {
    const MsTyTable *types = &pass->program->types;
    const MsTy list = ms_facts_type(pass->facts, stmt->u.each.iter->id);
    if (list != MS_TY_NONE && ms_ty_is(types, list, MS_BUILTIN_List) && ms_ty_arg_count(types, list) == 1) {
      const MsTy elem = ms_ty_args(types, list)[0];
      if (ms_ty_has_variable(types, elem) || ms_own_is_move_ty(pass->classes, elem)) {
        flag_closer(pass, ms_facts_ref(pass->facts, stmt->u.each.iter->id), MS_CLOSER_MOVED);
      }
    }
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && !stmt->u.branch.is_mutable && ms_own_is_last(pass->facts, stmt->u.branch.cond)) {
    flag_closer(pass, ms_facts_ref(pass->facts, stmt->u.branch.cond->id), MS_CLOSER_MOVED);
  }
}

static void cl_visit_expr(void *ctx, const MsExpr *expr) {
  Closers *pass = ctx;
  if (expr->kind == MS_E_LAMBDA) {
    pass->lambdas++;
    pass->escaping += ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE ? 1u : 0u;
    for (size_t i = 0; i < expr->u.lambda.params.len; i++) ms_bind_id_list_push(&pass->own, expr->u.lambda.params.ptr[i]->id);
    const MsTy fn_ty = ms_facts_type(pass->facts, expr->id);
    const MsTyTable *types = &pass->program->types;
    for (uint32_t i = 0; fn_ty != MS_TY_NONE && ms_ty_kind(types, fn_ty) == MS_TY_FUNCTION &&
                         i < expr->u.lambda.params.len && i < ms_ty_param_count(types, fn_ty); i++) {
      const MsNode node = expr->u.lambda.params.ptr[i]->id;
      uint32_t local = 0;
      if ((ms_ty_params(types, fn_ty)[i].flags & MS_PARAM_MOVE) != 0 && ms_own_is_param(pass->facts, node, &local)) {
        add_closer(pass, node, MS_REF_PARAM, local, ms_facts_type(pass->facts, node));
      }
    }
    return;
  }
  if (expr->kind == MS_E_CALL) {
    const MsCall *fact = ms_facts_call(pass->facts, expr->id);
    if (fact != NULL) {
      const MsMethodEntry *me = fact->callee.kind == MS_REF_METHOD ? ms_check_method_at(pass->program, fact->callee.decl.module, fact->callee.decl.node) : NULL;
      for (uint32_t i = 0; i < fact->arg_count; i++) {
        const MsExpr *w = ms_own_call_arg_expr(expr, &fact->args[i], NULL);
        if (w != NULL && ((fact->args[i].flags & MS_PARAM_VAR) != 0 || (i == 0 && me != NULL && me->source->mutating))) {
          flag_root(pass, w, MS_CLOSER_MUTATED);
        }
      }
    }
    flag_taken_by(pass, expr);
  }
  if (expr->kind == MS_E_MATCH && ms_own_is_last(pass->facts, expr->u.match.scrutinee)) {
    const MsTy scrut = ms_facts_type(pass->facts, expr->u.match.scrutinee->id);
    if (scrut != MS_TY_NONE && (ms_ty_is(&pass->program->types, scrut, MS_BUILTIN_Nullable) ||
                                ms_ty_kind(&pass->program->types, scrut) == MS_TY_ALTERNATIVE)) {
      flag_closer(pass, ms_facts_ref(pass->facts, expr->u.match.scrutinee->id), MS_CLOSER_MOVED);
    }
  }
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR && ms_own_is_last(pass->facts, expr->u.bin.left)) {
    const MsTy left = ms_facts_type(pass->facts, expr->u.bin.left->id);
    if (left != MS_TY_NONE && ms_ty_is(&pass->program->types, left, MS_BUILTIN_Nullable)) {
      flag_closer(pass, ms_facts_ref(pass->facts, expr->u.bin.left->id), MS_CLOSER_MOVED);
    }
  }
  const MsExpr *recv = expr->kind == MS_E_CALL && expr->u.call.args.len == 0 ? ms_own_call_receiver(expr) : NULL;
  if (ms_own_is_last(pass->facts, recv) && ms_own_native_get(pass->program, pass->facts, expr) == MS_NATIVE_GET_PAYLOAD) {
    flag_closer(pass, ms_facts_ref(pass->facts, recv->id), MS_CLOSER_MOVED);
  }
  if (ms_own_is_try(expr) && ms_own_is_name(expr->u.bin.left) && ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE) {
    flag_closer(pass, ms_facts_ref(pass->facts, expr->u.bin.left->id), MS_CLOSER_PARTIAL);
  }
  if (expr->kind != MS_E_NAME && expr->kind != MS_E_MEMBER) return;
  const MsExpr *root = ms_own_member_root(expr);
  const MsRef *ref = ms_own_is_name(root) ? ms_facts_ref(pass->facts, root->id) : NULL;
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM)) return;
  const bool own_param = ms_bind_id_list_contains(&pass->own, ref->decl.node);
  if (pass->lambdas != 0 && !own_param) {
    if (pass->escaping != 0 && ref->kind == MS_REF_LOCAL) flag_closer(pass, ref, MS_CLOSER_MOVED);
    else if (pass->escaping != 0 || ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE) flag_closer(pass, ref, MS_CLOSER_PARTIAL);
  } else if (ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE) {
    const MsExpr *inner = ms_own_unwrap_callable(expr);
    const bool method_value = ms_own_is_method_value(pass->facts, inner) && ms_own_is_name(inner->u.member.left);
    flag_closer(pass, ref, method_value || expr->kind == MS_E_NAME ? MS_CLOSER_MOVED : MS_CLOSER_PARTIAL);
  }
}

static void cl_leave_expr(void *ctx, const MsExpr *expr) {
  Closers *pass = ctx;
  if (expr->kind == MS_E_LAMBDA) { pass->lambdas--; pass->escaping -= ms_facts_use(pass->facts, expr->id) == MS_USE_MOVE ? 1u : 0u; }
}

static void cl_on_callable(void *ctx, const MsOwnCallable *c) {
  Closers *pass = ctx;
  pass->first = pass->facts->closers.len;
  pass->lambdas = 0; pass->escaping = 0; pass->own.len = 0;
  if (c->method != NULL && c->method->consuming) {
    const MsMethodEntry *e = ms_check_method_at(pass->program, pass->module, c->method->id);
    if (e != NULL && c->method->func.name == pass->close && fields_hold_resource(pass, e->receiver) &&
        !ms_ty_has_variable(&pass->program->types, e->receiver)) {
      ms_closer_list_push(&pass->facts->closers, (MsCloser){.node = c->method->id, .ref_kind = MS_REF_PARAM, .local = 0,
                                                              .flags = MS_CLOSER_PARTS | MS_CLOSER_CONSUMES | MS_CLOSER_FIELDS});
    } else if (e != NULL && c->method->func.name != pass->close) {
      add_closer(pass, c->method->id, MS_REF_PARAM, 0, e->receiver);
    }
  }
  for (uint32_t i = 0; i < c->params.len; i++) {
    const MsNode node = c->params.ptr[i]->id;
    uint32_t local = 0;
    if (c->params.ptr[i]->moving && ms_own_is_param(pass->facts, node, &local)) {
      add_closer(pass, node, MS_REF_PARAM, local, ms_facts_type(pass->facts, node));
    }
  }
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = cl_visit_stmt, .expr = visit_match}, c->params, c->body);
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = cl_visit_stmt_changes, .expr = cl_visit_expr, .leave_expr = cl_leave_expr},
                   c->params, c->body);
}

void ms_own_closers(MsCheckProgram *program, MsClassifier *classes, uint32_t m) {
  Closers pass = {.program = program, .classes = classes, .close = ms_names_intern(program->names, ms_span_of_text("close"))};
  pass.facts = &program->modules.ptr[m].facts; pass.module = m;
  ms_own_module_callables(program->modules.ptr[m].tree, MS_OWN_CALL_TESTS, cl_on_callable, &pass);
  ms_sort((uint8_t *)(void *)pass.facts->closers.ptr, pass.facts->closers.len, sizeof(MsCloser), cmp_closer, NULL);
  ms_bind_id_list_free(&pass.own);
}

/* ---- unused bindings ---- */

typedef struct Candidate { MsName name; MsPos pos; int64_t reads; bool fed; uint32_t open_feed; } Candidate;
typedef struct Feed { uint32_t end, below; } Feed;
typedef struct Plain { MsSpan lit; MsPos pos; } Plain;
MS_LIST_DEFINE(CandidateList, candidate_list, Candidate)
MS_MAP_DEFINE(OffsetMap, offset_map, uint32_t, uint32_t, ms_hash_u32_key, ms_equal_u32_key)
MS_LIST_DEFINE(FeedList, feed_list, Feed)
MS_LIST_DEFINE(PlainList, plain_list, Plain)

typedef struct Unused { MsCheckProgram *program; uint32_t module; CandidateList candidates; OffsetMap by_offset; FeedList feeds; PlainList plains; } Unused;

static void un_declared(void *ctx, const MsBinding *b, const MsBindingList *scope) {
  (void)scope;
  Unused *pass = ctx;
  const MsSpan text = ms_names_span(pass->program->names, b->name);
  const MsFacts *facts = &pass->program->modules.ptr[pass->module].facts;
  /* A resource's scope-end close() is an observable use, so a guard such as `permit := Permit()` needs no read. */
  const bool exempt = ms_span_is_text(text, "_") ||
                      (b->origin == MS_BIND_LOCAL && b->node != 0 && ms_check_holds_resource(pass->program, ms_facts_type(facts, b->node))) || (b->origin == MS_BIND_NARROWED && b->mutable_) ||
                      (b->origin == MS_BIND_PAYLOAD &&
                       (ms_scope_has(&pass->program->modules.ptr[pass->module].scope, b->name) ||
                        ms_check_is_case_name(pass->program, b->name)));
  if (b->origin == MS_BIND_OTHER || exempt) return;
  offset_map_put(&pass->by_offset, b->decl.offset, (uint32_t)pass->candidates.len);
  candidate_list_push(&pass->candidates, (Candidate){.name = b->name, .pos = b->decl});
}

static Candidate *candidate_of(Unused *pass, const MsBinding *b) {
  const uint32_t *found = b != NULL ? offset_map_get(&pass->by_offset, b->decl.offset) : NULL;
  return found != NULL ? &pass->candidates.ptr[*found] : NULL;
}

static void un_read_name(void *ctx, const MsExpr *expr, const MsBindingList *scope, const MsScopeSite *site) {
  (void)site;
  Unused *pass = ctx;
  Candidate *c = candidate_of(pass, ms_scope_lookup(scope, expr->u.sym));
  if (c == NULL) return;
  while (c->open_feed != 0 && pass->feeds.ptr[c->open_feed - 1].end <= expr->pos.offset) c->open_feed = pass->feeds.ptr[c->open_feed - 1].below;
  if (c->open_feed != 0) c->fed = true;
  else c->reads++;
}

static void un_assign_name(void *ctx, const MsStmt *stmt, const MsBindingList *scope, const MsScopeSite *site) {
  (void)site;
  Unused *pass = ctx;
  Candidate *c = candidate_of(pass, ms_scope_lookup(scope, stmt->u.assign.name));
  if (c != NULL) {
    feed_list_push(&pass->feeds, (Feed){.end = stmt->u.assign.value->end.offset, .below = c->open_feed});
    c->open_feed = (uint32_t)pass->feeds.len;
  }
}

static void un_text(void *ctx, const MsExpr *expr, const MsBindingList *scope, const MsScopeSite *site) {
  (void)scope; (void)site;
  Unused *pass = ctx;
  const MsSpan source = pass->program->modules.ptr[pass->module].source;
  if (expr->kind != MS_E_TEXT || expr->pos.offset >= source.len || source.ptr[expr->pos.offset] != '"') return;
  for (uint32_t at = 0; at < expr->u.text.len; at++) plain_list_push(&pass->plains, (Plain){.lit = expr->u.text.ptr[at].lit, .pos = expr->pos});
}

static const Plain *plain_mention(const Unused *pass, const Candidate *c) {
  const MsSpan name = ms_names_span(pass->program->names, c->name);
  for (size_t i = 0; i < pass->plains.len; i++) {
    const Plain *p = &pass->plains.ptr[i];
    for (size_t at = 0; p->pos.offset > c->pos.offset && at + name.len + 2 <= p->lit.len; at++) {
      if (p->lit.ptr[at] == '{' && p->lit.ptr[at + name.len + 1] == '}' &&
          ms_span_equal(ms_span_of(p->lit.ptr + at + 1, name.len), name)) return p;
    }
  }
  return NULL;
}

void ms_own_unused(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0 || m >= program->user_modules || !ms_check_is_user_module(program, m)) return;
  Unused pass = {.program = program, .module = m};
  ms_scope_walk_module(program, m,
                       &(MsScopeVisitor){.context = &pass, .declared = un_declared, .expr = un_text, .name = un_read_name, .assign = un_assign_name});
  for (size_t i = 0; i < pass.candidates.len; i++) {
    const Candidate *c = &pass.candidates.ptr[i];
    if (c->reads != 0) continue;
    const Plain *plain = plain_mention(&pass, c);
    if (plain != NULL) {
      ms_own_reportf(program, m, c->pos, MS_CODE(3000, 1),
                     "local binding %N is never read: the string on line %u writes {%N} as text, but only an f\"...\" string interpolates",
                     c->name, plain->pos.line, c->name);
    } else if (c->fed) {
      ms_own_reportf(program, m, c->pos, MS_CODE(3000, 1),
                     "local binding %N is never read: it is only read to compute its own next value, so nothing observes it; "
                     "remove it, use it elsewhere, or write '_' to ignore it", c->name);
    } else {
      ms_own_reportf(program, m, c->pos, MS_CODE(3000, 1),
                     "local binding %N is never read; remove it, use it, or write '_' to ignore it", c->name);
    }
  }
  candidate_list_free(&pass.candidates); offset_map_free(&pass.by_offset);
  feed_list_free(&pass.feeds); plain_list_free(&pass.plains);
}
