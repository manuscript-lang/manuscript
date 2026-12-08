/* compiler/own/look_stores.c: reports a look stored where it outlives the value it looks at. */
#include "compiler/own/own_internal.h"

#include "compiler/check/properties.h"
#include "compiler/own/look_fields.h"
#include "compiler/own/result_borrows.h"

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
MS_MAP_DEFINE(OwnBindMap, own_bind_map, uint32_t, uint32_t, ms_hash_u32_key, ms_equal_u32_key)

typedef struct OwnScopes {
  OwnScopeList scopes;
  OwnBindingList bindings;
  OwnBindMap by_binding;
} OwnScopes;

typedef struct Link {
  uint32_t holder, source;
} Link;

typedef struct Use {
  uint32_t binding, offset;
} Use;

typedef struct Store {
  uint32_t holder, source, start, end;
  bool holder_param;
  MsPos at;
} Store;

MS_LIST_DEFINE(LinkList, link_list, Link)
MS_LIST_DEFINE(UseList, use_list, Use)
MS_LIST_DEFINE(StoreList, store_list, Store)

typedef struct Stores {
  MsCheckProgram *program;
  uint32_t module;
  MsFacts *facts;
  OwnScopes scopes;
  LinkList links;
  LinkList aliases;
  UseList uses;
  StoreList stores;
} Stores;

/* ---- lexical scope tree & binding collection ---- */

typedef struct ScopeWalk {
  MsCheckProgram *program;
  const MsFacts *facts;
  OwnScopes *out;
  uint32_t current;
} ScopeWalk;

static uint32_t push_scope(ScopeWalk *sc, uint32_t parent, uint32_t lo, uint32_t hi, bool is_loop) {
  const uint32_t id = (uint32_t)sc->out->scopes.len + 1;
  uint32_t loop_scope = is_loop ? id : (parent != 0 ? sc->out->scopes.ptr[parent - 1].loop_scope : 0);
  own_scope_list_push(&sc->out->scopes, (OwnScope){.parent = parent, .loop_scope = loop_scope, .lo = lo, .hi = hi});
  sc->current = id;
  return id;
}

static void pop_scope(ScopeWalk *sc, uint32_t saved) {
  const uint32_t hi = sc->current != 0 ? sc->out->scopes.ptr[sc->current - 1].hi : 0;
  sc->current = saved;
  if (saved != 0 && hi > sc->out->scopes.ptr[saved - 1].hi) {
    sc->out->scopes.ptr[saved - 1].hi = hi;
  }
}

static void record_binding(ScopeWalk *sc, uint32_t binding, uint32_t scope, MsPos at, MsName name, MsNode ty_node,
                           bool is_param) {
  if (own_bind_map_get(&sc->out->by_binding, binding) != NULL) {
    return;
  }
  const MsTy ty = ms_facts_type(sc->facts, ty_node);
  const bool closeable = ty != MS_TY_NONE && ms_check_holds_resource(sc->program, ty);
  const uint32_t decl_index = scope != 0 ? sc->out->scopes.ptr[scope - 1].decl_count++ : 0;
  const uint32_t slot = (uint32_t)sc->out->bindings.len;
  own_binding_list_push(&sc->out->bindings, (OwnBinding){.scope = scope, .decl_index = decl_index, .at = at,
                                                         .name = name, .is_closeable = closeable, .is_param = is_param});
  own_bind_map_put(&sc->out->by_binding, binding, slot);
}

static void scope_on_pattern(void *ctx, const MsPattern *name) {
  ScopeWalk *sc = ctx;
  uint32_t binding = 0;
  if (ms_bind_of(sc->facts, name->id, &binding)) {
    record_binding(sc, binding, sc->current, name->pos, name->u.name, name->id, false);
  }
}

static void scope_on_expr(void *ctx, const MsExpr *expr) {
  ScopeWalk *sc = ctx;
  if (sc->current != 0 && expr->end.offset > sc->out->scopes.ptr[sc->current - 1].hi) {
    sc->out->scopes.ptr[sc->current - 1].hi = expr->end.offset;
  }
}

static MsVisitor scope_visitor(ScopeWalk *sc);

static bool scope_enter_expr(void *ctx, const MsExpr *expr) {
  ScopeWalk *sc = ctx;
  MsVisitor v = scope_visitor(sc);
  if (expr->kind == MS_E_LAMBDA) {
    const uint32_t saved = sc->current;
    (void)push_scope(sc, saved, expr->pos.offset, expr->end.offset, false);
    for (uint32_t i = 0; i < expr->u.lambda.params.len; i++) {
      const MsParam *p = expr->u.lambda.params.ptr[i];
      uint32_t binding = 0;
      if (ms_bind_of(sc->facts, p->id, &binding)) {
        record_binding(sc, binding, sc->current, p->pos, p->name, p->id, true);
      }
    }
    ms_walk_block(&v, expr->u.lambda.body);
    pop_scope(sc, saved);
    return true;
  }
  if (expr->kind == MS_E_MATCH) {
    ms_walk_expr(&v, expr->u.match.scrutinee);
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      const MsArm *arm = expr->u.match.arms.ptr[i];
      const uint32_t saved = sc->current;
      (void)push_scope(sc, saved, arm->pos.offset, arm->value != NULL ? arm->value->end.offset : 0, false);
      for (uint32_t at = 0; at < arm->bindings.len; at++) {
        record_binding(sc, arm->bindings.ptr[at].id, sc->current, arm->pos, arm->bindings.ptr[at].name,
                       arm->bindings.ptr[at].id, false);
      }
      ms_walk_block(&v, arm->body);
      if (arm->value != NULL) {
        ms_walk_expr(&v, arm->value);
      }
      pop_scope(sc, saved);
    }
    return true;
  }
  return false;
}

static bool scope_enter_stmt(void *ctx, const MsStmt *stmt) {
  ScopeWalk *sc = ctx;
  MsVisitor v = scope_visitor(sc);
  if (stmt->kind == MS_S_BIND) {
    if (stmt->u.bind.value != NULL) {
      ms_walk_expr(&v, stmt->u.bind.value);
    }
    ms_walk_pattern(stmt->u.bind.pattern, scope_on_pattern, sc);
    return true;
  }
  if (stmt->kind == MS_S_IF) {
    ms_walk_expr(&v, stmt->u.branch.cond);
    const uint32_t saved = sc->current;
    (void)push_scope(sc, saved, stmt->pos.offset, 0, false);
    ms_walk_pattern(stmt->u.branch.binding, scope_on_pattern, sc);
    ms_walk_block(&v, stmt->u.branch.body);
    pop_scope(sc, saved);
    if (stmt->u.branch.else_body.len != 0) {
      (void)push_scope(sc, saved, stmt->u.branch.else_body.ptr[0]->pos.offset, 0, false);
      ms_walk_block(&v, stmt->u.branch.else_body);
      pop_scope(sc, saved);
    }
    return true;
  }
  if (stmt->kind == MS_S_WHILE || stmt->kind == MS_S_FOR) {
    const MsExpr *head = stmt->kind == MS_S_WHILE ? stmt->u.loop.cond : stmt->u.each.iter;
    const MsStmts body = stmt->kind == MS_S_WHILE ? stmt->u.loop.body : stmt->u.each.body;
    ms_walk_expr(&v, head);
    const uint32_t saved = sc->current;
    (void)push_scope(sc, saved, stmt->pos.offset, 0, true);
    if (stmt->kind == MS_S_FOR) {
      record_binding(sc, stmt->id, sc->current, stmt->pos, stmt->u.each.name, stmt->id, false);
    }
    ms_walk_block(&v, body);
    pop_scope(sc, saved);
    return true;
  }
  return false;
}

static MsVisitor scope_visitor(ScopeWalk *sc) {
  return (MsVisitor){.ctx = sc, .expr = scope_on_expr, .enter_stmt = scope_enter_stmt, .enter_expr = scope_enter_expr};
}

static void scope_callable(void *ctx, const MsOwnCallable *c) {
  ScopeWalk *sc = ctx;
  const uint32_t lo = c->method != NULL ? c->method->pos.offset : c->decl->pos.offset;
  (void)push_scope(sc, 0, lo, 0, false);
  for (uint32_t i = 0; i < c->params.len; i++) {
    const MsParam *p = c->params.ptr[i];
    uint32_t binding = 0;
    if (ms_bind_of(sc->facts, p->id, &binding)) {
      record_binding(sc, binding, sc->current, p->pos, p->name, p->id, true);
    }
  }
  const MsVisitor v = scope_visitor(sc);
  ms_walk_block(&v, c->body);
  sc->current = 0;
}

static const OwnBinding *scopes_binding(const OwnScopes *scopes, uint32_t binding) {
  const uint32_t *slot = own_bind_map_get(&scopes->by_binding, binding);
  return slot != NULL ? &scopes->bindings.ptr[*slot] : NULL;
}

static const OwnScope *scopes_scope(const OwnScopes *scopes, uint32_t id) {
  return id != 0 && id <= scopes->scopes.len ? &scopes->scopes.ptr[id - 1] : NULL;
}

static bool scopes_contains(const OwnScopes *scopes, uint32_t ancestor, uint32_t descendant) {
  for (uint32_t cur = descendant; cur != 0; cur = scopes->scopes.ptr[cur - 1].parent) {
    if (cur == ancestor) {
      return true;
    }
  }
  return false;
}

/* ---- look-store collection & judgement ---- */

static bool param_binding(const Stores *pass, MsNode node, uint32_t binding) {
  const MsRef *ref = ms_facts_ref(pass->facts, node);
  if (ref != NULL && ref->kind == MS_REF_PARAM) {
    return true;
  }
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
                     "the owner before the place that holds the view, or store `.clone()` of the part you need",
                     source->name, source->at.line, source->at.column, source->name);
    } else if (drop_order) {
      ms_own_reportf(pass->program, pass->module, store->at,
                     "this stores a value that looks at `%N` (bound at %u:%u) in a `Closeable` value declared earlier in the "
                     "same block, so `%N` would drop before `close()` runs; declare `%N` before the `Closeable` holder, or "
                     "store `.clone()` of the part you need",
                     source->name, source->at.line, source->at.column, source->name, source->name);
    }
  }
  own_scope_list_clear(&pass->scopes.scopes);
  own_binding_list_clear(&pass->scopes.bindings);
  own_bind_map_free(&pass->scopes.by_binding);
  pass->scopes.by_binding = (OwnBindMap){0};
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
    Stores pass = {.program = program, .module = module, .facts = &program->modules.ptr[module].facts};
    const MsModule *tree = program->modules.ptr[module].tree;
    const MsVisitor visitor = {.ctx = &pass, .stmt = visit_stmt, .expr = visit_expr};
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      ScopeWalk sc = {.program = program, .facts = pass.facts, .out = &pass.scopes};
      (void)ms_own_decl_callables(tree->decls[index], MS_OWN_CALL_TESTS, scope_callable, &sc);
      ms_walk_decl(&visitor, tree->decls[index]);
      judge(&pass);
    }
    own_scope_list_free(&pass.scopes.scopes);
    own_binding_list_free(&pass.scopes.bindings);
    own_bind_map_free(&pass.scopes.by_binding);
    link_list_free(&pass.links);
    link_list_free(&pass.aliases);
    use_list_free(&pass.uses);
    store_list_free(&pass.stores);
  }
}
