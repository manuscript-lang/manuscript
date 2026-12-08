/* compiler/own/look_stores.c: reports a look stored where it outlives the value it looks at. */
#include "base/alloc.h"
#include "compiler/own/own_internal.h"

#include "compiler/check/properties.h"
#include "compiler/check/scope_walk.h"

enum { MAX_DEPTH = 16 };

typedef struct OwnScope {
  uint32_t parent;     /* 0 for a callable's root scope, else 1-based scope id */
  uint32_t loop_scope; /* nearest enclosing loop scope (including self), else 0 */
  uint32_t lo;         /* start offset of the scope/loop */
  uint32_t hi;         /* furthest expression end offset inside this scope */
  uint32_t decl_count; /* sequential declaration count inside this scope */
} OwnScope;

typedef struct OwnBinding {
  uint32_t scope;
  uint32_t decl_index;
  MsPos at;
  MsName name;
  bool is_closeable;
  bool is_param;
} OwnBinding;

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
  uint32_t module;
  MsFacts *facts;
  OwnScopes scopes;
  uint32_t current;
  LinkList links;
  LinkList aliases;
  UseList uses;
  StoreList stores;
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
  if (saved != 0 && hi > pass->scopes.scopes.ptr[saved - 1].hi) {
    pass->scopes.scopes.ptr[saved - 1].hi = hi;
  }
}

static void record_binding(Stores *pass, uint32_t binding, uint32_t scope, MsPos at, MsName name, MsNode ty_node,
                           bool is_param) {
  if (binding >= pass->scopes.by_binding_cap || pass->scopes.by_binding[binding] >= 0) {
    return;
  }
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
  if (ms_bind_of(pass->facts, name->id, &binding)) {
    record_binding(pass, binding, pass->current, name->pos, name->u.name, name->id, false);
  }
}

static void visit_stmt(void *ctx, const MsStmt *stmt);
static void visit_expr(void *ctx, const MsExpr *expr);
static MsVisitor fused_visitor(Stores *pass);

static void walk_on_expr(void *ctx, const MsExpr *expr) {
  Stores *pass = ctx;
  if (pass->current != 0 && expr->end.offset > pass->scopes.scopes.ptr[pass->current - 1].hi) {
    pass->scopes.scopes.ptr[pass->current - 1].hi = expr->end.offset;
  }
  visit_expr(ctx, expr);
}

static bool scope_enter_expr(void *ctx, const MsExpr *expr) {
  Stores *pass = ctx;
  MsVisitor v = fused_visitor(pass);
  if (expr->kind == MS_E_LAMBDA) {
    const uint32_t saved = pass->current;
    (void)push_scope(pass, saved, expr->pos.offset, expr->end.offset, false);
    for (uint32_t i = 0; i < expr->u.lambda.params.len; i++) {
      const MsParam *p = expr->u.lambda.params.ptr[i];
      uint32_t binding = 0;
      if (ms_bind_of(pass->facts, p->id, &binding)) {
        record_binding(pass, binding, pass->current, p->pos, p->name, p->id, true);
      }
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
        record_binding(pass, arm->bindings.ptr[at].id, pass->current, arm->pos, arm->bindings.ptr[at].name,
                       arm->bindings.ptr[at].id, false);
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
  MsVisitor v = fused_visitor(pass);
  if (stmt->kind == MS_S_BIND) {
    visit_stmt(pass, stmt);
    if (stmt->u.bind.value != NULL) ms_walk_expr(&v, stmt->u.bind.value);
    ms_walk_pattern(stmt->u.bind.pattern, scope_on_pattern, pass);
    return true;
  }
  if (stmt->kind == MS_S_IF) {
    visit_stmt(pass, stmt);
    ms_walk_expr(&v, stmt->u.branch.cond);
    const uint32_t saved = pass->current;
    (void)push_scope(pass, saved, stmt->pos.offset, 0, false);
    ms_walk_pattern(stmt->u.branch.binding, scope_on_pattern, pass);
    ms_walk_block(&v, stmt->u.branch.body);
    pop_scope(pass, saved);
    if (stmt->u.branch.else_body.len != 0) {
      (void)push_scope(pass, saved, stmt->u.branch.else_body.ptr[0]->pos.offset, 0, false);
      ms_walk_block(&v, stmt->u.branch.else_body);
      pop_scope(pass, saved);
    }
    return true;
  }
  if (stmt->kind == MS_S_WHILE || stmt->kind == MS_S_FOR) {
    const MsExpr *head = stmt->kind == MS_S_WHILE ? stmt->u.loop.cond : stmt->u.each.iter;
    const MsStmts body = stmt->kind == MS_S_WHILE ? stmt->u.loop.body : stmt->u.each.body;
    ms_walk_expr(&v, head);
    const uint32_t saved = pass->current;
    (void)push_scope(pass, saved, stmt->pos.offset, 0, true);
    if (stmt->kind == MS_S_FOR) record_binding(pass, stmt->id, pass->current, stmt->pos, stmt->u.each.name, stmt->id, false);
    visit_stmt(pass, stmt);
    ms_walk_block(&v, body);
    pop_scope(pass, saved);
    return true;
  }
  return false;
}

static MsVisitor fused_visitor(Stores *pass) {
  return (MsVisitor){.ctx = pass, .stmt = visit_stmt, .expr = walk_on_expr,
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
    }
  }
  const MsVisitor v = fused_visitor(pass);
  ms_walk_block(&v, c->body);
  pass->current = 0;
}

static const OwnBinding *scopes_binding(const OwnScopes *scopes, uint32_t binding) {
  if (binding >= scopes->by_binding_cap) return NULL;
  const int32_t slot = scopes->by_binding[binding];
  return slot >= 0 ? &scopes->bindings.ptr[slot] : NULL;
}

static const OwnScope *scopes_scope(const OwnScopes *scopes, uint32_t id) {
  return id != 0 && id <= scopes->scopes.len ? &scopes->scopes.ptr[id - 1] : NULL;
}

static bool scopes_contains(const OwnScopes *scopes, uint32_t ancestor, uint32_t descendant) {
  for (uint32_t cur = descendant; cur != 0; cur = scopes->scopes.ptr[cur - 1].parent) {
    if (cur == ancestor) return true;
  }
  return false;
}

/* ---- look-store collection & judgement ---- */

static bool param_binding(const Stores *pass, MsNode node, uint32_t binding) {
  const MsRef *ref = ms_facts_ref(pass->facts, node);
  if (ref != NULL && ref->kind == MS_REF_PARAM) return true;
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
    if (place != NULL && (place->kind == MS_E_PROBE || (place->kind == MS_E_UNARY && place->op == MS_U_TRY))) {
      place = place->u.bin.left;
    } else {
      return place;
    }
  }
}

static void add_link(LinkList *list, uint32_t holder, uint32_t source) {
  for (size_t at = 0; at < list->len; at++) {
    if (list->ptr[at].holder == holder && list->ptr[at].source == source) {
      return;
    }
  }
  link_list_push(list, (Link){holder, source});
}

static void sources_of(Stores *pass, const MsExpr *expr, uint32_t holder, int depth) {
  if (expr == NULL || depth > MAX_DEPTH) {
    return;
  }
  expr = root_name(expr);
  if (expr->kind == MS_E_NAME) {
    uint32_t binding = 0;
    if (!ms_bind_of(pass->facts, expr->id, &binding)) {
      return;
    }
    bool through = false;
    for (size_t at = 0; at < pass->links.len; at++) {
      if (pass->links.ptr[at].holder == binding && pass->links.ptr[at].source != holder) {
        add_link(&pass->links, holder, pass->links.ptr[at].source);
        through = true;
      }
    }
    if (!through && !is_look(pass, expr)) {
      add_link(&pass->links, holder, binding);
    }
    return;
  }
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR) {
    sources_of(pass, expr->u.bin.left, holder, depth + 1);
    sources_of(pass, expr->u.bin.right, holder, depth + 1);
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) {
      sources_of(pass, expr->u.match.arms.ptr[arm]->value, holder, depth + 1);
    }
  } else if (expr->kind == MS_E_LIST) {
    for (uint32_t i = 0; i < expr->u.list.len; i++) {
      sources_of(pass, expr->u.list.ptr[i], holder, depth + 1);
    }
  } else if (expr->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < expr->u.map.len; i++) {
      sources_of(pass, expr->u.map.ptr[i].key, holder, depth + 1);
      sources_of(pass, expr->u.map.ptr[i].value, holder, depth + 1);
    }
  } else if (expr->kind == MS_E_CALL) {
    const MsCall *fact = ms_facts_call(pass->facts, expr->id);
    if (fact == NULL) {
      return;
    }
    const MsExpr *callee = expr->u.call.callee;
    const bool constructor = ms_bind_is_constructor(pass->facts, expr);
    const bool receiver = !constructor && callee->kind == MS_E_MEMBER && fact->callee.kind == MS_REF_METHOD;
    if (receiver && ms_own_call_borrows(pass->program, fact, 0)) {
      sources_of(pass, callee->u.member.left, holder, depth + 1);
    }
    for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
      const MsExpr *value = expr->u.call.args.ptr[i].value;
      uint32_t arg_idx = 0;
      const MsCallArg *arg = constructor ? ms_own_call_arg_for(fact, value, &arg_idx) : NULL;
      const bool looks = constructor && (is_look(pass, value) ||
                                         (arg != NULL && (ms_own_look_field(pass->program, fact, arg_idx) ||
                                                          ms_own_look_carrier(pass->program, fact, arg_idx))));
      if (looks || (!constructor && ms_own_call_borrows(pass->program, fact, i + (receiver ? 1u : 0u)))) {
        sources_of(pass, value, holder, depth + 1);
      }
    }
  }
}

static void record_alias(Stores *pass, uint32_t holder, const MsExpr *expr) {
  if (expr == NULL) {
    return;
  }
  const MsExpr *root = root_name(expr);
  uint32_t target = 0;
  if (root->kind == MS_E_NAME && ms_bind_of(pass->facts, root->id, &target) && target != holder) {
    add_link(&pass->aliases, holder, target);
    return;
  }
  if (root->kind == MS_E_CALL) {
    const MsCall *fact = ms_facts_call(pass->facts, root->id);
    if (fact != NULL && root->u.call.callee->kind == MS_E_MEMBER && ms_own_call_borrows(pass->program, fact, 0)) {
      record_alias(pass, holder, root->u.call.callee->u.member.left);
    }
  }
}

static void record_store_for(Stores *pass, uint32_t holder, bool holder_param, size_t link_begin, size_t link_end,
                             uint32_t start, uint32_t end, MsPos at, int depth) {
  if (depth > MAX_DEPTH) {
    return;
  }
  bool aliased = false;
  for (size_t i = 0; i < pass->aliases.len; i++) {
    if (pass->aliases.ptr[i].holder == holder && pass->aliases.ptr[i].source != holder) {
      const uint32_t owner = pass->aliases.ptr[i].source;
      const OwnBinding *info = scopes_binding(&pass->scopes, owner);
      record_store_for(pass, owner, info != NULL && info->is_param, link_begin, link_end, start, end, at, depth + 1);
      aliased = true;
    }
  }
  if (!aliased) {
    for (size_t i = link_begin; i < link_end; i++) {
      store_list_push(&pass->stores, (Store){.holder = holder, .source = pass->links.ptr[i].source,
                                             .start = start, .end = end, .holder_param = holder_param, .at = at});
    }
  }
}

static void note_store(Stores *pass, uint32_t holder, bool holder_param, const MsExpr *value, uint32_t start,
                       uint32_t end, MsPos at) {
  const size_t before = pass->links.len;
  sources_of(pass, value, holder, 0);
  record_store_for(pass, holder, holder_param, before, pass->links.len, start, end, at, 0);
}

typedef struct PatternSource {
  Stores *pass;
  const MsExpr *value;
  bool is_mutable;
  bool from_if;
} PatternSource;

static void on_pattern_source(void *ctx, const MsPattern *pattern) {
  PatternSource *ps = ctx;
  uint32_t binding = 0;
  if (!ms_bind_of(ps->pass->facts, pattern->id, &binding)) {
    return;
  }
  if (ps->from_if || is_look(ps->pass, ps->value) || ms_facts_use(ps->pass->facts, ps->value->id) != MS_USE_MOVE) {
    sources_of(ps->pass, ps->value, binding, 0);
  }
  if (ps->is_mutable && (ps->from_if || (ms_facts_use(ps->pass->facts, ps->value->id) != MS_USE_MOVE && !is_look(ps->pass, ps->value)))) {
    record_alias(ps->pass, binding, ps->value);
  }
}

static void note_call(Stores *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || ms_bind_is_constructor(pass->facts, call)) {
    return;
  }
  for (uint32_t at = 0; at < fact->arg_count; at++) {
    const MsCallArg *var = &fact->args[at];
    if ((var->flags & MS_PARAM_VAR) == 0) {
      continue;
    }
    const MsExpr *place = ms_own_call_arg_expr(call, var, NULL);
    const MsExpr *name = place != NULL ? root_name(place) : NULL;
    uint32_t holder = 0;
    if (name == NULL || name->kind != MS_E_NAME || !ms_bind_of(pass->facts, name->id, &holder)) {
      continue;
    }
    for (uint32_t i = 0; i < call->u.call.args.len; i++) {
      const MsExpr *value = call->u.call.args.ptr[i].value;
      const MsCallArg *arg = ms_own_call_arg_for(fact, value, NULL);
      if (arg != NULL && (arg->flags & MS_PARAM_MOVE) != 0 && is_look(pass, value)) {
        note_store(pass, holder, param_binding(pass, name->id, holder), value, ms_expr_start(call).offset,
                   call->end.offset, call->pos);
      }
    }
  }
}

static void visit_stmt(void *ctx, const MsStmt *stmt) {
  Stores *pass = ctx;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern != NULL && stmt->u.bind.value != NULL) {
    PatternSource ps = {pass, stmt->u.bind.value, stmt->u.bind.is_mutable, false};
    ms_walk_pattern(stmt->u.bind.pattern, on_pattern_source, &ps);
  } else if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.value != NULL && is_look(pass, stmt->u.assign.value)) {
    uint32_t holder = 0;
    MsNode node = stmt->id;
    if (stmt->u.assign.member_target) {
      const MsExpr *name = stmt->u.assign.target != NULL ? root_name(stmt->u.assign.target) : NULL;
      if (name == NULL || name->kind != MS_E_NAME) {
        return;
      }
      node = name->id;
    }
    if (ms_bind_of(pass->facts, node, &holder)) {
      note_store(pass, holder, param_binding(pass, node, holder), stmt->u.assign.value, stmt->pos.offset,
                 stmt->u.assign.value->end.offset, stmt->pos);
    }
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    PatternSource ps = {pass, stmt->u.branch.cond, stmt->u.branch.is_mutable, true};
    ms_walk_pattern(stmt->u.branch.binding, on_pattern_source, &ps);
  } else if (stmt->kind == MS_S_FOR) {
    sources_of(pass, stmt->u.each.iter, stmt->id, 0);
  }
}

static void visit_expr(void *ctx, const MsExpr *expr) {
  Stores *pass = ctx;
  uint32_t binding = 0;
  if (expr->kind == MS_E_NAME && ms_bind_of(pass->facts, expr->id, &binding)) {
    use_list_push(&pass->uses, (Use){binding, expr->pos.offset});
  } else if (expr->kind == MS_E_CALL) {
    note_call(pass, expr);
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t at = 0; at < expr->u.match.arms.len; at++) {
      const MsArm *arm = expr->u.match.arms.ptr[at];
      for (uint32_t b = 0; b < arm->bindings.len; b++) {
        sources_of(pass, expr->u.match.scrutinee, arm->bindings.ptr[b].id, 0);
      }
    }
  }
}

static bool outlives(const Stores *pass, const Store *store, const OwnBinding *source, const OwnBinding *holder) {
  const OwnScope *source_scope = scopes_scope(&pass->scopes, source->scope);
  if (source_scope == NULL) {
    return false;
  }
  const uint32_t loop_id = source_scope->loop_scope;
  const OwnScope *loop_scope = loop_id != 0 ? scopes_scope(&pass->scopes, loop_id) : NULL;
  const bool holder_outside_loop = loop_scope != NULL && !scopes_contains(&pass->scopes, loop_id, holder->scope);
  for (size_t at = 0; at < pass->uses.len; at++) {
    const Use *use = &pass->uses.ptr[at];
    if (use->binding != store->holder || (use->offset >= store->start && use->offset < store->end)) {
      continue;
    }
    if (use->offset > source_scope->hi) {
      return true;
    }
    if (holder_outside_loop && use->offset >= loop_scope->lo && use->offset <= loop_scope->hi &&
        store->start >= loop_scope->lo && store->start <= loop_scope->hi) {
      return true;
    }
  }
  return false;
}

static void judge(Stores *pass) {
  for (size_t at = 0; at < pass->stores.len; at++) {
    const Store *store = &pass->stores.ptr[at];
    const OwnBinding *source = scopes_binding(&pass->scopes, store->source);
    if (source == NULL || source->is_param || store->source == store->holder) {
      continue;
    }
    const OwnBinding *holder = scopes_binding(&pass->scopes, store->holder);
    const bool drop_order = holder != NULL && holder->is_closeable && holder->scope == source->scope &&
                            holder->decl_index < source->decl_index;
    if (store->holder_param || (holder != NULL && outlives(pass, store, source, holder))) {
      ms_own_reportf(pass->program, pass->module, store->at,
                     "this stores a value that looks at `%N` (bound at %u:%u) in a place that is used after `%N` ends; declare "
                     "the owner before the place that holds the view, or end the holder's use before the owner ends",
                     source->name, source->at.line, source->at.column, source->name);
    } else if (drop_order) {
      ms_own_reportf(pass->program, pass->module, store->at,
                     "this stores a value that looks at `%N` (bound at %u:%u) in a `Closeable` value declared earlier in the "
                     "same block, so `%N` would drop before `close()` runs; declare `%N` before the `Closeable` holder",
                     source->name, source->at.line, source->at.column, source->name, source->name);
    }
  }
  own_scope_list_clear(&pass->scopes.scopes);
  own_binding_list_clear(&pass->scopes.bindings);
  for (size_t i = 0; i < pass->scopes.bound_ids.len; i++) {
    pass->scopes.by_binding[pass->scopes.bound_ids.ptr[i]] = -1;
  }
  pass->scopes.bound_ids.len = 0;
  link_list_clear(&pass->links);
  link_list_clear(&pass->aliases);
  use_list_clear(&pass->uses);
  store_list_clear(&pass->stores);
}

void ms_own_look_stores(MsCheckProgram *program) {
  if (program->diagnostics.len != 0 || program->modules.len <= program->user_modules) {
    return;
  }
  for (uint32_t module = 0; module < (uint32_t)program->modules.len; module++) {
    if (program->modules.ptr[module].own_cached) {
      continue;
    }
    MsFacts *facts = &program->modules.ptr[module].facts;
    int32_t *by_binding = ms_alloc(((size_t)facts->node_count + 1) * sizeof *by_binding);
    for (uint32_t n = 0; n <= facts->node_count; n++) by_binding[n] = -1;
    Stores pass = {.program = program, .module = module, .facts = facts,
                   .scopes = {.by_binding = by_binding, .by_binding_cap = facts->node_count}};
    const MsModule *tree = program->modules.ptr[module].tree;
    const MsVisitor visitor = fused_visitor(&pass);
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      if (!ms_own_decl_callables(tree->decls[index], MS_OWN_CALL_TESTS, scope_callable, &pass)) {
        ms_walk_decl(&visitor, tree->decls[index]);
      }
      judge(&pass);
    }
    own_scope_list_free(&pass.scopes.scopes);
    own_binding_list_free(&pass.scopes.bindings);
    ms_bind_id_list_free(&pass.scopes.bound_ids);
    ms_free(by_binding);
    link_list_free(&pass.links);
    link_list_free(&pass.aliases);
    use_list_free(&pass.uses);
    store_list_free(&pass.stores);
  }
}

/* ---- changes (moved from changes.c) ---- */

typedef struct Changes {
  MsCheckProgram *program;
  uint32_t module;
  MsSpan source;
  const MsScopeSite *site; /* where the visited node sits */
  const MsExpr *closure;      /* the last lambda reported as changing a capture */
  const MsBinding *captured;  /* ... and the binding it changed */
} Changes;

/* A parameter gains the keyword in front of it: `var ` inserted where it is written. */
static bool parameter_fix(MsPos decl, MsVarFix *fix) {
  fix->pos = decl;
  fix->end = decl;
  fix->replacement = ms_string_from_span(ms_span_of_text("var "));
  return true;
}

/* Reports `place` changed through a binding that does not allow it; the first line of the oracle's wording. */
static void report_change(Changes *pass, const MsExpr *place, const MsExpr *root, const MsBinding *binding, MsPos at) {
  const size_t start = root->pos.offset < place->pos.offset ? root->pos.offset : place->pos.offset; /* the written place */
  const size_t length = place->end.offset > start ? place->end.offset - start : 0;
  if (place->end.offset > pass->source.len) {
    return;
  }
  const MsSpan written = {pass->source.ptr + start, length};
  const bool parameter = binding->kind == MS_BK_PARAM;
  const bool receiver = binding->kind == MS_BK_SELF;
  const MsMethod *method = NULL; /* the method whose receiver it is */
  for (uint32_t each = 0; receiver && pass->site != NULL && pass->site->impl != NULL && each < pass->site->impl->u.impl.methods.len; each++) {
    const MsMethod *candidate = pass->site->impl->u.impl.methods.ptr[each];
    method = candidate->pos.offset == binding->decl.offset ? candidate : method;
  }
  if (receiver) {
    ms_own_reportf(pass->program, pass->module, at,
                   "cannot change `%S`: this method does not change its receiver; write `fn var` in its declaration to allow that",
                   written);
  } else if (parameter) {
    ms_own_reportf(pass->program, pass->module, at,
                   "cannot change `%S`: parameter `%N` is not declared var; write `var %N <Type>` in the signature",
                   written, binding->name, binding->name);
  } else {
    ms_own_reportf(pass->program, pass->module, at,
                   "cannot change `%S`: `%N` is an immutable binding, immutable including its contents; declare it `var %N` to change it",
                   written, binding->name, binding->name);
  }
  MsVarFix fix = {0};
  const bool has_fix = receiver ? (method != NULL && parameter_fix(method->var_at, &fix))
                       : parameter ? parameter_fix(binding->decl, &fix) : ms_var_fix(pass->source, binding->decl, &fix);
  if (has_fix) {
    ms_check_attach_fix(pass->program, fix.pos, fix.end, fix.replacement);
  }
}

/* A parameter, `:=` local or loop variable that is not `var` cannot be changed in place. */
static bool refuses_change(const MsBinding *binding, bool by_argument) {
  if (binding->mutable_ || binding->invalid) {
    return false;
  }
  return binding->kind == MS_BK_PARAM || (binding->kind == MS_BK_SELF && !by_argument) || binding->kind == MS_BK_LOOP ||
         (binding->kind == MS_BK_OTHER && binding->origin == MS_BIND_LOCAL);
}

/* `by_argument`: the place is passed as a `var` argument, which a method may do with its own receiver. */
static void changes_check_place(Changes *pass, const MsExpr *place, const MsBindingList *scope, bool by_argument) {
  const MsExpr *root = ms_own_place_root(place, NULL);
  const MsTy pointer = ms_own_place_pointer(pass->program, &pass->program->modules.ptr[pass->module].facts, place);
  const bool c_memory = pointer != MS_TY_NONE;
  if (ms_ty_is(&pass->program->types, pointer, MS_BUILTIN_ConstPtr)) {
    ms_own_reportf(pass->program, pass->module, place->pos,
                   "cannot assign through a ConstPtr, which is read-only; take a Ptr[T] to write C memory");
    return;
  }
  if (root->kind != MS_E_NAME || c_memory) { /* a write through a pointer changes C memory, not a binding */
    return;
  }
  const MsBinding *binding = ms_scope_lookup(scope, root->u.sym);
  if (binding != NULL && refuses_change(binding, by_argument)) {
    report_change(pass, place, root, binding, place->pos);
    const MsExpr *lambda = pass->site != NULL ? pass->site->lambda : NULL;
    const bool captured = lambda != NULL && (size_t)(binding - scope->ptr) < pass->site->lambda_scope;
    if (captured && binding->kind == MS_BK_PARAM && (pass->closure != lambda || pass->captured != binding)) {
      pass->closure = lambda; /* the closure itself changes what it captured */
      pass->captured = binding;
      report_change(pass, root, root, binding, lambda->pos);
    }
  }
}

static void changes_visit_expr(void *context, const MsExpr *expr, const MsBindingList *scope, const MsScopeSite *site) {
  Changes *pass = context;
  pass->site = site;
  if (expr->kind != MS_E_CALL) {
    return;
  }
  const MsCall *fact = ms_facts_call(&pass->program->modules.ptr[pass->module].facts, expr->id);
  if (fact == NULL) {
    return;
  }
  for (uint32_t index = 0; index < fact->arg_count; index++) {
    const MsCallArg *arg = &fact->args[index];
    if ((arg->flags & MS_PARAM_VAR) == 0) {
      continue;
    }
    bool is_recv = false;
    const MsExpr *value = ms_own_call_arg_expr(expr, arg, &is_recv);
    if (value != NULL) {
      changes_check_place(pass, value, scope, !is_recv);
    }
  }
}

static void changes_visit_store(void *context, const MsStmt *stmt, const MsBindingList *scope, const MsScopeSite *site) {
  Changes *pass = context;
  pass->site = site;
  changes_check_place(pass, stmt->u.assign.target, scope, false);
}

void ms_own_changes(MsCheckProgram *program) {
  if (program->diagnostics.len != 0) {
    return;
  }
  for (uint32_t module = 0; module < program->modules.len; module++) {
    if (program->modules.ptr[module].own_cached) {
      continue;
    }
    Changes pass = {.program = program, .module = module, .source = program->modules.ptr[module].source};
    const MsScopeVisitor visitor = {.context = &pass, .expr = changes_visit_expr, .store = changes_visit_store};
    ms_scope_walk_module(program->modules.ptr[module].tree, &visitor, program->names);
  }
}

/* ---- unused (moved from unused.c) ---- */

typedef struct Candidate {
  MsName name;
  MsPos pos;
  int64_t reads;
  bool fed; /* read only to compute its own next value */
  uint32_t open_feed; /* plus one: the innermost assignment to it whose value is still being walked, else zero */
} Candidate;

MS_LIST_DEFINE(CandidateList, candidate_list, Candidate)
MS_MAP_DEFINE(OffsetMap, offset_map, uint32_t, uint32_t, ms_hash_u32_key, ms_equal_u32_key)

/* An assignment to a binding, up to the end of its value: reads of the binding inside only feed it. */
typedef struct Feed {
  uint32_t end;
  uint32_t below; /* plus one: the assignment to the same binding this one is nested in, else zero */
} Feed;

MS_LIST_DEFINE(FeedList, feed_list, Feed)

/* The literal text of a plain (not f) string, which a writer may expect to interpolate. */
typedef struct Plain {
  MsSpan lit;
  MsPos pos;
} Plain;

MS_LIST_DEFINE(PlainList, plain_list, Plain)

typedef struct Unused {
  MsCheckProgram *program;
  uint32_t module;
  CandidateList candidates;
  OffsetMap by_offset; /* declaration offset -> candidate index */
  FeedList feeds;
  PlainList plains;
} Unused;

static bool is_exempt(const Unused *pass, const MsBinding *binding) {
  const MsSpan text = ms_names_span(pass->program->names, binding->name);
  if (text.len != 0 && text.ptr[0] == '_') {
    return true;
  }
  if (binding->origin == MS_BIND_NARROWED && binding->mutable_) {
    return true;
  }
  /* A payload name that shadows a declaration is explained by a lint, not reported here. */
  return binding->origin == MS_BIND_PAYLOAD &&
         (ms_scope_has(&pass->program->modules.ptr[pass->module].scope, binding->name) ||
          ms_check_is_case_name(pass->program, binding->name));
}

static void declared(void *context, const MsBinding *binding, const MsBindingList *scope) {
  (void)scope;
  Unused *pass = context;
  if (binding->origin == MS_BIND_OTHER || is_exempt(pass, binding)) {
    return;
  }
  offset_map_put(&pass->by_offset, binding->decl.offset, (uint32_t)pass->candidates.len);
  candidate_list_push(&pass->candidates, (Candidate){.name = binding->name, .pos = binding->decl});
}

static Candidate *candidate_of(Unused *pass, const MsBinding *binding) {
  const uint32_t *found = offset_map_get(&pass->by_offset, binding->decl.offset);
  if (found == NULL) {
    return NULL;
  }
  return &pass->candidates.ptr[*found];
}

static void read_name(void *context, const MsExpr *expr, const MsBindingList *scope, const MsScopeSite *site) {
  (void)site;
  Unused *pass = context;
  const MsBinding *binding = ms_scope_lookup(scope, expr->u.sym);
  Candidate *candidate = binding == NULL ? NULL : candidate_of(pass, binding);
  if (candidate == NULL) {
    return;
  }
  /* The walk reads names in source order, so an assignment that ended before this read can never hold a later one:
   * drop those, and what is left encloses the read. This keeps a read O(1) however many assignments precede it. */
  while (candidate->open_feed != 0 && pass->feeds.ptr[candidate->open_feed - 1].end <= expr->pos.offset) {
    candidate->open_feed = pass->feeds.ptr[candidate->open_feed - 1].below;
  }
  if (candidate->open_feed != 0) {
    candidate->fed = true;
    return;
  }
  candidate->reads++;
}

static void assign_name(void *context, const MsStmt *stmt, const MsBindingList *scope, const MsScopeSite *site) {
  (void)site;
  Unused *pass = context;
  const MsBinding *binding = ms_scope_lookup(scope, stmt->u.assign.name);
  Candidate *candidate = binding == NULL ? NULL : candidate_of(pass, binding);
  if (candidate != NULL) {
    feed_list_push(&pass->feeds, (Feed){.end = stmt->u.assign.value->end.offset,
                                        .below = candidate->open_feed});
    candidate->open_feed = (uint32_t)pass->feeds.len;
  }
}

static void text(void *context, const MsExpr *expr, const MsBindingList *scope, const MsScopeSite *site) {
  (void)scope;
  (void)site;
  Unused *pass = context;
  const MsSpan source = pass->program->modules.ptr[pass->module].source;
  if (expr->kind != MS_E_TEXT || expr->pos.offset >= source.len || source.ptr[expr->pos.offset] != '"') {
    return;
  }
  for (uint32_t at = 0; at < expr->u.text.len; at++) {
    plain_list_push(&pass->plains, (Plain){.lit = expr->u.text.ptr[at].lit, .pos = expr->pos});
  }
}

/* The first plain string after the declaration whose text holds `{name}`, or NULL. */
static const Plain *plain_mention(const Unused *pass, const Candidate *candidate) {
  const MsSpan name = ms_names_span(pass->program->names, candidate->name);
  for (size_t index = 0; index < pass->plains.len; index++) {
    const Plain *plain = &pass->plains.ptr[index];
    for (size_t at = 0; plain->pos.offset > candidate->pos.offset && at + name.len + 2 <= plain->lit.len; at++) {
      if (plain->lit.ptr[at] == '{' && plain->lit.ptr[at + name.len + 1] == '}' &&
          ms_span_equal(ms_span_of(plain->lit.ptr + at + 1, name.len), name)) {
        return plain;
      }
    }
  }
  return NULL;
}

static void report_unused(Unused *pass, const Candidate *candidate) {
  const Plain *plain = plain_mention(pass, candidate);
  if (plain != NULL) {
    ms_own_reportf(pass->program, pass->module, candidate->pos,
                   "local binding %N is never read: the string on line %u writes {%N} as text, but only an f\"...\" "
                   "string interpolates",
                   candidate->name, plain->pos.line, candidate->name);
  } else if (candidate->fed) {
    ms_own_reportf(pass->program, pass->module, candidate->pos,
                   "local binding %N is never read: it is only read to compute its own next value, so nothing observes it; "
                   "remove it, use it elsewhere, or name it with a leading '_' to ignore it",
                   candidate->name);
  } else {
    ms_own_reportf(pass->program, pass->module, candidate->pos,
                   "local binding %N is never read; remove it, use it, or name it with a leading '_' to ignore it",
                   candidate->name);
  }
}

static void unused_check_module(MsCheckProgram *program, uint32_t module) {
  Unused pass = {.program = program, .module = module};
  const MsScopeVisitor visitor = {.context = &pass, .declared = declared, .expr = text, .name = read_name, .assign = assign_name};
  ms_scope_walk_module(program->modules.ptr[module].tree, &visitor, program->names);
  for (size_t index = 0; index < pass.candidates.len; index++) {
    if (pass.candidates.ptr[index].reads == 0) {
      report_unused(&pass, &pass.candidates.ptr[index]);
    }
  }
  candidate_list_free(&pass.candidates);
  offset_map_free(&pass.by_offset);
  feed_list_free(&pass.feeds);
  plain_list_free(&pass.plains);
}

void ms_own_unused(MsCheckProgram *program) {
  if (program->diagnostics.len != 0) {
    return;
  }
  for (uint32_t module = 0; module < program->user_modules; module++) {
    if (!ms_check_is_user_module(program, module) || program->modules.ptr[module].own_cached) {
      continue;
    }
    unused_check_module(program, module);
  }
}
