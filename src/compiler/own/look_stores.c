/* compiler/own/look_stores.c: look-store lifetimes, closers, and unused-binding checks. */
#include "base/alloc.h"
#include "base/sort.h"
#include "compiler/check/properties.h"
#include "compiler/own/own_internal.h"

/* ---- look stores ---- */

enum { MAX_DEPTH = 16 };
typedef struct OwnScope { uint32_t parent, loop_scope, lo, hi, decl_count; } OwnScope;
typedef struct OwnBinding { uint32_t scope, decl_index; MsPos at; MsName name; bool is_closeable, is_param, is_hold, is_temp; } OwnBinding;
typedef struct Link { uint32_t holder, source; } Link;
typedef struct Use { uint32_t binding, offset; } Use;
typedef struct Store { uint32_t holder, source, start, end; bool holder_param; MsPos at; } Store;
MS_LIST_DEFINE(OwnScopeList, own_scope_list, OwnScope)
MS_LIST_DEFINE(OwnBindingList, own_binding_list, OwnBinding)
MS_LIST_DEFINE(LinkList, link_list, Link)
MS_LIST_DEFINE(UseList, use_list, Use)
MS_LIST_DEFINE(StoreList, store_list, Store)

typedef struct Stores {
  MsCheckProgram *program; uint32_t module, current, by_cap;
  MsFacts *facts; OwnScopeList scopes; OwnBindingList bindings;
  int32_t *by_binding; MsBindIdList bound_ids, pointees;
  LinkList links, aliases; UseList uses; StoreList stores;
} Stores;

static uint32_t push_scope(Stores *p, uint32_t parent, uint32_t lo, uint32_t hi, bool is_loop) {
  const uint32_t id = (uint32_t)p->scopes.len + 1;
  const uint32_t ls = is_loop ? id : (parent != 0 ? p->scopes.ptr[parent - 1].loop_scope : 0);
  own_scope_list_push(&p->scopes, (OwnScope){parent, ls, lo, hi, 0});
  return (p->current = id);
}
static void pop_scope(Stores *p, uint32_t saved) {
  const uint32_t hi = p->current != 0 ? p->scopes.ptr[p->current - 1].hi : 0;
  p->current = saved;
  if (saved != 0 && hi > p->scopes.ptr[saved - 1].hi) p->scopes.ptr[saved - 1].hi = hi;
}
static void record_binding(Stores *p, uint32_t b, uint32_t scope, MsPos at, MsName name, MsNode ty_node, bool is_param) {
  if (b >= p->by_cap || p->by_binding[b] >= 0) return;
  const MsTy ty = ms_facts_type(p->facts, ty_node);
  const uint32_t di = scope != 0 ? p->scopes.ptr[scope - 1].decl_count++ : 0;
  p->by_binding[b] = (int32_t)p->bindings.len;
  ms_bind_id_list_push(&p->bound_ids, b);
  own_binding_list_push(&p->bindings, (OwnBinding){scope, di, at, name, ty != MS_TY_NONE && ms_check_holds_resource(p->program, ty), is_param, false, false});
}
static const OwnBinding *get_binding(const Stores *p, uint32_t b) { return b < p->by_cap && p->by_binding[b] >= 0 ? &p->bindings.ptr[p->by_binding[b]] : NULL; }
static const OwnScope *get_scope(const Stores *p, uint32_t id) { return id != 0 && id <= p->scopes.len ? &p->scopes.ptr[id - 1] : NULL; }
static bool scope_contains(const Stores *p, uint32_t anc, uint32_t desc) {
  for (uint32_t cur = desc; cur != 0; cur = p->scopes.ptr[cur - 1].parent) if (cur == anc) return true;
  return false;
}
static bool param_binding(const Stores *p, MsNode n, uint32_t b) {
  if (ms_own_is_param(p->facts, n, NULL)) return true;
  const OwnBinding *info = get_binding(p, b);
  return info != NULL && info->is_param;
}
static bool is_look(const Stores *p, const MsExpr *e) { const MsTy ty = ms_facts_type(p->facts, e->id); return ty != MS_TY_NONE && ms_own_look_record(p->program, ty); }
static void add_link(LinkList *list, uint32_t h, uint32_t s) {
  for (size_t i = 0; i < list->len; i++) if (list->ptr[i].holder == h && list->ptr[i].source == s) return;
  link_list_push(list, (Link){h, s});
}

static void scope_on_pattern(void *ctx, const MsPattern *n) {
  Stores *p = ctx; uint32_t b = 0;
  if (ms_bind_of(p->facts, n->id, &b)) record_binding(p, b, p->current, n->pos, n->u.name, n->id, false);
}
static void store_visit_stmt(void *ctx, const MsStmt *s);
static void store_visit_expr(void *ctx, const MsExpr *e);
static MsVisitor store_visitor(Stores *p);

static void walk_on_expr(void *ctx, const MsExpr *e) {
  Stores *p = ctx;
  if (p->current != 0 && e->end.offset > p->scopes.ptr[p->current - 1].hi) p->scopes.ptr[p->current - 1].hi = e->end.offset;
  store_visit_expr(ctx, e);
}
static bool scope_enter_expr(void *ctx, const MsExpr *e) {
  Stores *p = ctx; MsVisitor v = store_visitor(p);
  if (e->kind == MS_E_LAMBDA) {
    const uint32_t saved = p->current; (void)push_scope(p, saved, e->pos.offset, e->end.offset, false);
    for (uint32_t i = 0; i < e->u.lambda.params.len; i++) {
      const MsParam *pm = e->u.lambda.params.ptr[i]; uint32_t b = 0;
      if (ms_bind_of(p->facts, pm->id, &b)) record_binding(p, b, p->current, pm->pos, pm->name, pm->id, true);
    }
    ms_walk_block(&v, e->u.lambda.body); pop_scope(p, saved);
    return true;
  }
  if (e->kind == MS_E_MATCH) {
    ms_walk_expr(&v, e->u.match.scrutinee);
    for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
      const MsArm *arm = e->u.match.arms.ptr[i]; const uint32_t saved = p->current;
      (void)push_scope(p, saved, arm->pos.offset, arm->value != NULL ? arm->value->end.offset : 0, false);
      for (uint32_t at = 0; at < arm->bindings.len; at++) record_binding(p, arm->bindings.ptr[at].id, p->current, arm->pos, arm->bindings.ptr[at].name, arm->bindings.ptr[at].id, false);
      ms_walk_block(&v, arm->body);
      if (arm->value != NULL) ms_walk_expr(&v, arm->value);
      pop_scope(p, saved);
    }
    walk_on_expr(p, e);
    return true;
  }
  return false;
}
static bool scope_enter_stmt(void *ctx, const MsStmt *s) {
  Stores *p = ctx; MsVisitor v = store_visitor(p);
  if (s->kind == MS_S_BIND) { store_visit_stmt(p, s); if (s->u.bind.value != NULL) ms_walk_expr(&v, s->u.bind.value); ms_walk_pattern(s->u.bind.pattern, scope_on_pattern, p); return true; }
  if (s->kind == MS_S_IF) {
    store_visit_stmt(p, s); ms_walk_expr(&v, s->u.branch.cond);
    const uint32_t saved = p->current; (void)push_scope(p, saved, s->pos.offset, 0, false);
    ms_walk_pattern(s->u.branch.binding, scope_on_pattern, p); ms_walk_block(&v, s->u.branch.body); pop_scope(p, saved);
    if (s->u.branch.else_body.len != 0) {
      const uint32_t outer = p->current; (void)push_scope(p, outer, s->u.branch.else_body.ptr[0]->pos.offset, 0, false);
      ms_walk_block(&v, s->u.branch.else_body); pop_scope(p, outer);
    }
    return true;
  }
  if (s->kind == MS_S_WHILE || s->kind == MS_S_FOR) {
    ms_walk_expr(&v, s->kind == MS_S_WHILE ? s->u.loop.cond : s->u.each.iter);
    const uint32_t saved = p->current; (void)push_scope(p, saved, s->pos.offset, 0, true);
    if (s->kind == MS_S_FOR) record_binding(p, s->id, p->current, s->pos, s->u.each.name, s->id, false);
    store_visit_stmt(p, s); ms_walk_block(&v, s->kind == MS_S_WHILE ? s->u.loop.body : s->u.each.body); pop_scope(p, saved);
    return true;
  }
  return false;
}
static MsVisitor store_visitor(Stores *p) { return (MsVisitor){.ctx = p, .stmt = store_visit_stmt, .expr = walk_on_expr, .enter_stmt = scope_enter_stmt, .enter_expr = scope_enter_expr}; }

static void scope_callable(void *ctx, const MsOwnCallable *c) {
  Stores *p = ctx;
  (void)push_scope(p, 0, c->method != NULL ? c->method->pos.offset : c->decl->pos.offset, 0, false);
  for (uint32_t i = 0; i < c->params.len; i++) {
    const MsParam *pm = c->params.ptr[i]; uint32_t b = 0;
    if (ms_bind_of(p->facts, pm->id, &b)) {
      record_binding(p, b, p->current, pm->pos, pm->name, pm->id, true);
      if (pm->holding && p->by_binding[b] >= 0) p->bindings.ptr[p->by_binding[b]].is_hold = true;
    }
  }
  const MsVisitor v = store_visitor(p); ms_walk_block(&v, c->body); p->current = 0;
}

static void sources_of(Stores *p, const MsExpr *e, uint32_t holder, int depth) {
  if (e == NULL || depth > MAX_DEPTH) return;
  const MsExpr *whole = e;
  e = ms_own_expr_root(e, true);
  const MsCall *made = e != NULL && e->kind == MS_E_CALL ? ms_facts_call(p->facts, e->id) : NULL;
  if (ms_own_stored_borrow(p->facts, whole) && !ms_own_is_name(e) && !(made != NULL && ms_own_fn_returns_ref(&p->program->types, made->callee_ty)) && whole->id < p->by_cap) {
    record_binding(p, whole->id, p->current, whole->pos, MS_NAME_EMPTY, whole->id, false);
    p->bindings.ptr[p->by_binding[whole->id]].is_temp = true;
    add_link(&p->links, holder, whole->id);
    return;
  }
  if (ms_own_is_name(e)) {
    uint32_t b = 0; if (!ms_bind_of(p->facts, e->id, &b)) return;
    bool through = false;
    for (size_t i = 0; i < p->links.len; i++) if (p->links.ptr[i].holder == b && p->links.ptr[i].source != holder) { add_link(&p->links, holder, p->links.ptr[i].source); through = true; }
    if (!through && (!is_look(p, e) || ms_own_stored_borrow(p->facts, whole)) && !ms_bind_id_list_contains(&p->pointees, b)) add_link(&p->links, holder, b);
    return;
  }
  if (e->kind == MS_E_BINARY && e->op == MS_B_OR) { sources_of(p, e->u.bin.left, holder, depth + 1); sources_of(p, e->u.bin.right, holder, depth + 1); }
  else if (e->kind == MS_E_MATCH) { for (uint32_t i = 0; i < e->u.match.arms.len; i++) sources_of(p, e->u.match.arms.ptr[i]->value, holder, depth + 1); }
  else if (e->kind == MS_E_LIST) { for (uint32_t i = 0; i < e->u.list.len; i++) sources_of(p, e->u.list.ptr[i], holder, depth + 1); }
  else if (e->kind == MS_E_MAP) { for (uint32_t i = 0; i < e->u.map.len; i++) { sources_of(p, e->u.map.ptr[i].key, holder, depth + 1); sources_of(p, e->u.map.ptr[i].value, holder, depth + 1); } }
  else if (e->kind == MS_E_CALL && made != NULL) {
    const MsExpr *recv = ms_own_call_receiver(e);
    const bool ctor = ms_bind_is_constructor(p->facts, e), has_r = !ctor && recv != NULL && made->callee.kind == MS_REF_METHOD;
    if (has_r && ms_own_call_borrows(p->program, made, 0)) sources_of(p, recv, holder, depth + 1);
    for (uint32_t i = 0; i < e->u.call.args.len; i++) {
      const MsExpr *v = e->u.call.args.ptr[i].value; uint32_t ai = 0;
      const MsCallArg *arg = ctor ? ms_own_call_arg_for(made, v, &ai) : NULL;
      if ((ctor && (is_look(p, v) || (arg != NULL && ms_own_look_arg(p->program, made, ai)))) || (!ctor && ms_own_call_borrows(p->program, made, i + (has_r ? 1u : 0u)))) {
        sources_of(p, v, holder, depth + 1);
      }
    }
  }
}

static void record_alias(Stores *p, uint32_t holder, const MsExpr *e) {
  if (e == NULL) return;
  const MsExpr *root = ms_own_expr_root(e, true); uint32_t target = 0;
  if (ms_own_is_name(root) && ms_bind_of(p->facts, root->id, &target) && target != holder) { add_link(&p->aliases, holder, target); return; }
  const MsCall *fact = root->kind == MS_E_CALL ? ms_facts_call(p->facts, root->id) : NULL;
  const MsExpr *recv = ms_own_call_receiver(root);
  if (fact != NULL && recv != NULL && ms_own_call_borrows(p->program, fact, 0)) record_alias(p, holder, recv);
}

static void record_store_for(Stores *p, uint32_t holder, bool hparam, size_t begin, size_t end, uint32_t start, uint32_t stop, MsPos at, int depth) {
  if (depth > MAX_DEPTH) return;
  bool aliased = false;
  for (size_t i = 0; i < p->aliases.len; i++) {
    if (p->aliases.ptr[i].holder == holder && p->aliases.ptr[i].source != holder) {
      const uint32_t owner = p->aliases.ptr[i].source; const OwnBinding *info = get_binding(p, owner);
      record_store_for(p, owner, info != NULL && info->is_param, begin, end, start, stop, at, depth + 1);
      aliased = true;
    }
  }
  for (size_t i = begin; !aliased && i < end; i++) store_list_push(&p->stores, (Store){holder, p->links.ptr[i].source, start, stop, hparam, at});
}
static void note_store(Stores *p, uint32_t holder, bool hparam, const MsExpr *v, uint32_t start, uint32_t end, MsPos at) {
  const size_t before = p->links.len;
  sources_of(p, v, holder, 0);
  record_store_for(p, holder, hparam, before, p->links.len, start, end, at, 0);
}

typedef struct PatSrc { Stores *p; const MsExpr *v; bool mut, from_if; } PatSrc;
static void note_pointee(Stores *p, uint32_t b, MsNode decl, const MsExpr *v) {
  const MsTy ty = ms_facts_type(p->facts, decl);
  if ((ty != MS_TY_NONE && ms_ty_unref(&p->program->types, ty) != ty) || (v != NULL && ms_facts_conversion_of(p->facts, v->id, MS_CONV_DEREF) != NULL)) {
    ms_bind_id_list_push(&p->pointees, b);
  }
}
static void on_pattern_source(void *ctx, const MsPattern *pat) {
  PatSrc *ps = ctx; uint32_t b = 0;
  if (!ms_bind_of(ps->p->facts, pat->id, &b)) return;
  if (pat->kind == MS_P_NAME) note_pointee(ps->p, b, pat->id, ps->v);
  if (ps->from_if || is_look(ps->p, ps->v) || ms_facts_use(ps->p->facts, ps->v->id) != MS_USE_MOVE) sources_of(ps->p, ps->v, b, 0);
  if (ps->mut && (ps->from_if || (ms_facts_use(ps->p->facts, ps->v->id) != MS_USE_MOVE && !is_look(ps->p, ps->v)))) record_alias(ps->p, b, ps->v);
}

static void store_visit_stmt(void *ctx, const MsStmt *s) {
  Stores *p = ctx;
  if (s->kind == MS_S_BIND && s->u.bind.pattern != NULL && s->u.bind.value != NULL) {
    ms_walk_pattern(s->u.bind.pattern, on_pattern_source, &(PatSrc){p, s->u.bind.value, s->u.bind.is_mutable, false});
  } else if (s->kind == MS_S_ASSIGN && s->u.assign.value != NULL && (is_look(p, s->u.assign.value) || ms_own_stored_borrow(p->facts, s->u.assign.value))) {
    uint32_t holder = 0; MsNode node = s->id;
    if (s->u.assign.member_target) {
      const MsExpr *name = s->u.assign.target != NULL ? ms_own_expr_root(s->u.assign.target, true) : NULL;
      if (!ms_own_is_name(name)) return;
      node = name->id;
    }
    if (ms_bind_of(p->facts, node, &holder)) note_store(p, holder, param_binding(p, node, holder), s->u.assign.value, s->pos.offset, s->u.assign.value->end.offset, s->pos);
  } else if (s->kind == MS_S_IF && s->u.branch.binding != NULL) {
    ms_walk_pattern(s->u.branch.binding, on_pattern_source, &(PatSrc){p, s->u.branch.cond, s->u.branch.is_mutable, true});
  } else if (s->kind == MS_S_FOR) { note_pointee(p, s->id, s->id, NULL); sources_of(p, s->u.each.iter, s->id, 0); }
}

static void store_visit_expr(void *ctx, const MsExpr *e) {
  Stores *p = ctx; uint32_t b = 0;
  if (ms_own_is_name(e) && ms_bind_of(p->facts, e->id, &b)) use_list_push(&p->uses, (Use){b, e->pos.offset});
  else if (e->kind == MS_E_CALL) {
    const MsCall *fact = ms_facts_call(p->facts, e->id);
    if (fact == NULL || ms_bind_is_constructor(p->facts, e)) return;
    for (uint32_t i = 0; !ms_own_is_value_ref(fact->callee.kind) && i < e->u.call.args.len; i++) {
      const MsExpr *v = e->u.call.args.ptr[i].value;
      if (ms_own_stored_borrow(p->facts, v)) ms_own_reportf(p->program, p->module, v->pos, MS_CHECK_TYPE, "this call stores a borrow of `%E`, and a function value cannot say what keeps it; call the function or method by name", v);
    }
    for (uint32_t at = 0; at < fact->arg_count; at++) {
      if ((fact->args[at].flags & MS_PARAM_VAR) == 0) continue;
      const MsExpr *place = ms_own_call_arg_expr(e, &fact->args[at], NULL), *name = place != NULL ? ms_own_expr_root(place, true) : NULL;
      uint32_t holder = 0;
      if (!ms_own_is_name(name) || !ms_bind_of(p->facts, name->id, &holder)) continue;
      for (uint32_t i = 0; i < e->u.call.args.len; i++) {
        const MsExpr *v = e->u.call.args.ptr[i].value; const MsCallArg *arg = ms_own_call_arg_for(fact, v, NULL);
        if (arg != NULL && fact->args[at].node.node != v->id &&
            (((arg->flags & MS_PARAM_MOVE) != 0 && is_look(p, v)) || ms_own_stored_borrow(p->facts, v) || ((arg->flags & MS_PARAM_HOLD) != 0 && is_look(p, place)))) {
          note_store(p, holder, param_binding(p, name->id, holder), v, ms_expr_start(e).offset, e->end.offset, e->pos);
        }
      }
    }
  } else if (e->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
      const MsArm *arm = e->u.match.arms.ptr[i];
      for (uint32_t k = 0; k < arm->bindings.len; k++) { note_pointee(p, arm->bindings.ptr[k].id, arm->bindings.ptr[k].id, NULL); sources_of(p, e->u.match.scrutinee, arm->bindings.ptr[k].id, 0); }
    }
  }
}

static bool outlives(const Stores *p, const Store *st, const OwnBinding *src, const OwnBinding *holder) {
  const OwnScope *ss = get_scope(p, src->scope);
  if (ss == NULL) return false;
  const OwnScope *ls = ss->loop_scope != 0 ? get_scope(p, ss->loop_scope) : NULL;
  const bool out_loop = ls != NULL && !scope_contains(p, ss->loop_scope, holder->scope);
  for (size_t i = 0; i < p->uses.len; i++) {
    const Use *u = &p->uses.ptr[i];
    if (u->binding != st->holder || (u->offset >= st->start && u->offset < st->end)) continue;
    if (u->offset > ss->hi || (out_loop && u->offset >= ls->lo && u->offset <= ls->hi && st->start >= ls->lo && st->start <= ls->hi)) return true;
  }
  return false;
}

static void store_judge(Stores *p) {
  for (size_t i = 0; i < p->stores.len; i++) {
    const Store *st = &p->stores.ptr[i]; const OwnBinding *src = get_binding(p, st->source);
    if (src == NULL || st->source == st->holder) continue;
    const OwnBinding *holder = get_binding(p, st->holder);
    if (src->is_param) {
      if (!st->holder_param && holder != NULL && !scope_contains(p, src->scope, holder->scope)) {
        ms_own_reportf(p->program, p->module, st->at, MS_CHECK_TYPE, "this stores a borrow of the closure's parameter `%N` in `%N`, which is used after the closure returns; store a borrow of the value where it is owned, such as in a `for` loop over its owner", src->name, holder->name);
      } else if (st->holder_param && !src->is_hold) {
        ms_own_reportf(p->program, p->module, st->at, MS_CHECK_TYPE, "this stores a borrow of the parameter `%N` in a place the caller keeps after the call; write `hold %N` in the signature so the caller knows what borrows it", src->name, src->name);
      }
      continue;
    }
    if (src->is_temp) {
      if (st->holder_param || (holder != NULL && outlives(p, st, src, holder))) {
        ms_own_reportf(p->program, p->module, st->at, MS_CHECK_TYPE, "this stores a borrow of a value made at %u:%u, which is gone when its block ends, in a place that is used after that; bind the value to a name that lives as long as the place that borrows it", src->at.line, src->at.column);
      }
      continue;
    }
    if (st->holder_param || (holder != NULL && outlives(p, st, src, holder))) {
      ms_own_reportf(p->program, p->module, st->at, MS_CHECK_TYPE, "this stores a value that looks at `%N` (bound at %u:%u) in a place that is used after `%N` ends; declare the owner before the place that holds the view, or end the holder's use before the owner ends", src->name, src->at.line, src->at.column, src->name);
    } else if (holder != NULL && holder->is_closeable && holder->scope == src->scope && holder->decl_index < src->decl_index) {
      ms_own_reportf(p->program, p->module, st->at, MS_CHECK_TYPE, "this stores a value that looks at `%N` (bound at %u:%u) in a `Closeable` value declared earlier in the same block, so `%N` would drop before `close()` runs; declare `%N` before the `Closeable` holder", src->name, src->at.line, src->at.column, src->name, src->name);
    }
  }
  own_scope_list_clear(&p->scopes); own_binding_list_clear(&p->bindings);
  for (size_t i = 0; i < p->bound_ids.len; i++) p->by_binding[p->bound_ids.ptr[i]] = -1;
  p->bound_ids.len = 0; link_list_clear(&p->links); link_list_clear(&p->aliases);
  use_list_clear(&p->uses); store_list_clear(&p->stores); ms_bind_id_list_clear(&p->pointees);
}

void ms_own_look_stores(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0 || program->modules.len <= program->user_modules) return;
  MsFacts *facts = &program->modules.ptr[m].facts;
  int32_t *by = ms_alloc(((size_t)facts->node_count + 1) * sizeof *by);
  for (uint32_t n = 0; n <= facts->node_count; n++) by[n] = -1;
  Stores p = {.program = program, .module = m, .facts = facts, .by_binding = by, .by_cap = facts->node_count};
  const MsModule *tree = program->modules.ptr[m].tree; const MsVisitor v = store_visitor(&p);
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, scope_callable, &p)) ms_walk_decl(&v, tree->decls[i]);
    store_judge(&p);
  }
  own_scope_list_free(&p.scopes); own_binding_list_free(&p.bindings); ms_bind_id_list_free(&p.bound_ids); ms_free(by);
  link_list_free(&p.links); link_list_free(&p.aliases); use_list_free(&p.uses); store_list_free(&p.stores); ms_bind_id_list_free(&p.pointees);
}

/* ---- closers ---- */

typedef struct Closers { MsCheckProgram *program; MsClassifier *classes; MsFacts *facts; uint32_t module, lambdas, escaping; MsName close; size_t first; MsBindIdList own; } Closers;

bool ms_own_closer_of(MsCheckProgram *p, MsTy ty, MsCloser *out) {
  if (ty == MS_TY_NONE) return false;
  if (ms_ty_kind(&p->types, ty) == MS_TY_CONTRACT) { *out = (MsCloser){.flags = MS_CLOSER_CONSUMES}; return ms_check_closeable(p, ty); }
  if (!ms_check_closeable(p, ty)) { *out = (MsCloser){.flags = MS_CLOSER_PARTS | MS_CLOSER_CONSUMES}; return ms_check_holds_resource(p, ty); }
  const MsMethodEntry *e = ms_own_close_method(p, ty, ms_names_intern(p->names, ms_span_of_text("close")));
  if (e == NULL) return false;
  *out = (MsCloser){.method = {e->module, e->source->id}, .flags = (uint16_t)((e->source->consuming ? MS_CLOSER_CONSUMES : 0) | (e->source->mutating ? MS_CLOSER_WRITES_BACK : 0))};
  return true;
}

static void add_closer(Closers *p, MsNode node, MsRefKind rk, uint32_t local, MsTy ty) {
  MsCloser c = {.node = node, .ref_kind = rk, .local = local};
  if (ty != MS_TY_NONE && ms_ty_has_variable(&p->program->types, ty)) c.flags = MS_CLOSER_GENERIC;
  else if (!ms_own_closer_of(p->program, ty, &c)) return;
  else { c.node = node; c.ref_kind = rk; c.local = local; }
  ms_closer_list_push(&p->facts->closers, c);
}
static void add_binding_closer(Closers *p, MsNode node, uint32_t local, MsTy ty, bool is_var) {
  const size_t before = p->facts->closers.len;
  add_closer(p, node, MS_REF_LOCAL, local, ty);
  if (is_var && p->facts->closers.len > before) p->facts->closers.ptr[before].flags |= MS_CLOSER_VAR;
}
typedef struct PatCloser { Closers *p; bool is_var; } PatCloser;
static void on_pattern_closer(void *ctx, const MsPattern *pat) {
  PatCloser *pc = ctx; uint32_t local = 0;
  if (ms_own_is_local(pc->p->facts, pat->id, &local)) add_binding_closer(pc->p, pat->id, local, ms_facts_type(pc->p->facts, pat->id), pc->is_var);
}
static bool reads_list_end(const Closers *p, const MsExpr *call) {
  const MsExpr *c = call->u.call.callee;
  if (call->u.call.args.len != 0 || c->kind != MS_E_MEMBER || ms_facts_call(p->facts, call->id) == NULL) return false;
  const MsSpan name = ms_names_span(p->program->names, c->u.member.name);
  const MsTy held = ms_facts_type(p->facts, c->u.member.left->id);
  return (ms_span_is_text(name, "first") || ms_span_is_text(name, "last")) && held != MS_TY_NONE && ms_ty_is(&p->program->types, held, MS_BUILTIN_List);
}

static void cl_visit_stmt(void *ctx, const MsStmt *s) {
  Closers *p = ctx; uint32_t local = 0;
  if (s->kind == MS_S_BIND && s->u.bind.pattern->kind != MS_P_NAME) {
    ms_walk_pattern(s->u.bind.pattern, on_pattern_closer, &(PatCloser){p, s->u.bind.is_mutable});
  } else if (s->kind == MS_S_IF && s->u.branch.binding != NULL && s->u.branch.binding->kind == MS_P_NAME && (!s->u.branch.is_mutable || s->u.branch.cond->kind == MS_E_CALL)) {
    const bool lent = !s->u.branch.is_mutable && s->u.branch.cond->kind == MS_E_CALL &&
                      (ms_own_native_get(p->program, p->facts, s->u.branch.cond) != MS_NATIVE_GET_NONE || reads_list_end(p, s->u.branch.cond));
    if (!lent && ms_own_is_local(p->facts, s->u.branch.binding->id, &local)) add_binding_closer(p, s->u.branch.binding->id, local, ms_facts_type(p->facts, s->u.branch.binding->id), s->u.branch.is_mutable);
  } else if (s->kind == MS_S_FOR && ms_own_is_local(p->facts, s->id, &local)) {
    const MsTyTable *t = &p->program->types; const MsTy src = ms_facts_type(p->facts, s->u.each.iter->id);
    if ((ms_facts_use(p->facts, s->u.each.iter->id) == MS_USE_MOVE || ms_own_is_last(p->facts, s->u.each.iter)) && src != MS_TY_NONE && ms_ty_is(t, src, MS_BUILTIN_List)) {
      if (ms_ty_arg_count(t, src) == 1) add_closer(p, s->id, MS_REF_LOCAL, local, ms_ty_args(t, src)[0]);
      return;
    }
    if (src != MS_TY_NONE && !ms_ty_is(t, src, MS_BUILTIN_List) && !ms_ty_is(t, src, MS_BUILTIN_Set) && !ms_ty_is(t, src, MS_BUILTIN_Map) && ms_ty_kind(t, src) == MS_TY_TYPE) {
      add_closer(p, s->id, MS_REF_LOCAL, local, ms_facts_type(p->facts, s->id));
    }
  } else if (s->kind == MS_S_BIND && s->u.bind.pattern->kind == MS_P_NAME && ms_own_is_local(p->facts, s->u.bind.pattern->id, &local)) {
    const MsNode node = s->u.bind.pattern->id;
    const MsNativeGet read = !s->u.bind.is_mutable && s->u.bind.value->kind == MS_E_CALL ? ms_own_native_get(p->program, p->facts, s->u.bind.value) : MS_NATIVE_GET_NONE;
    if (read == MS_NATIVE_GET_LIST || read == MS_NATIVE_GET_MAP || (!s->u.bind.is_mutable && s->u.bind.value->kind == MS_E_CALL && reads_list_end(p, s->u.bind.value))) return;
    const size_t before = p->facts->closers.len;
    add_binding_closer(p, node, local, ms_facts_type(p->facts, node), s->u.bind.is_mutable);
    if (s->u.bind.is_mutable && p->facts->closers.len == before) {
      ms_closer_list_push(&p->facts->closers, (MsCloser){.node = node, .ref_kind = MS_REF_LOCAL, .local = local, .flags = MS_CLOSER_DROP | MS_CLOSER_CONSUMES});
    }
  }
}

static MsTy bound_type(const Closers *p, MsTy scrut, uint32_t kase, uint32_t at) {
  const MsTyTable *t = &p->program->types;
  if (ms_ty_is(t, scrut, MS_BUILTIN_Nullable)) return at == 0 && ms_ty_arg_count(t, scrut) > 0 ? ms_ty_args(t, scrut)[0] : MS_TY_NONE;
  const MsDef *def = ms_check_def_of(p->program, scrut);
  return def != NULL && ms_ty_kind(t, scrut) == MS_TY_ALTERNATIVE && kase < def->cases.len && at < def->cases.ptr[kase].fields.len
             ? ms_check_part_type(p->program, scrut, def, def->cases.ptr[kase].fields.ptr[at].ty) : MS_TY_NONE;
}
static void visit_match(void *ctx, const MsExpr *e) {
  Closers *p = ctx; const MsExpr *subj = e->kind == MS_E_MATCH ? e->u.match.scrutinee : NULL;
  const bool owned = subj != NULL && (subj->kind == MS_E_CALL || (ms_own_is_name(subj) && ms_facts_use(p->facts, subj->id) == MS_USE_MOVE));
  const MsTy scrut = owned ? ms_facts_type(p->facts, subj->id) : MS_TY_NONE;
  if (scrut == MS_TY_NONE) return;
  for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
    const MsArm *arm = e->u.match.arms.ptr[i]; const MsRef *bound = ms_facts_ref(p->facts, arm->id);
    if (bound == NULL || bound->kind != MS_REF_CASE) continue;
    for (uint32_t at = 0; at < arm->bindings.len; at++) {
      const MsTy ty = bound_type(p, scrut, bound->index, at);
      if (ty != MS_TY_NONE && (ms_check_holds_resource(p->program, ty) || ms_ty_has_variable(&p->program->types, ty))) { add_closer(p, arm->id, MS_REF_LOCAL, bound->local + at, ty); break; }
    }
  }
}
static int64_t cmp_closer(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env; const MsNode l = ((const MsCloser *)(const void *)a)->node, r = ((const MsCloser *)(const void *)b)->node;
  return l < r ? -1 : l > r;
}
static void flag_closer(Closers *p, const MsRef *ref, uint16_t flags) {
  if (ref == NULL) return;
  for (size_t i = p->first; i < p->facts->closers.len; i++) {
    MsCloser *c = &p->facts->closers.ptr[i];
    if (c->ref_kind == ref->kind && c->local == ref->local && !(ref->kind == MS_REF_PARAM && c->node != ref->decl.node && ms_bind_id_list_contains(&p->own, c->node))) {
      c->flags = (uint16_t)(c->flags | flags); return;
    }
  }
}
static void flag_root(Closers *p, const MsExpr *place, uint16_t flags) {
  const MsExpr *root = ms_own_member_root(place);
  if (ms_own_is_name(root)) flag_closer(p, ms_facts_ref(p->facts, root->id), flags);
}
static bool keeps_holder(const Closers *p, const MsExpr *call, const MsExpr *v) {
  const MsCall *fact = ms_facts_call(p->facts, call->id); uint32_t idx = 0;
  const MsCallArg *arg = fact != NULL ? ms_own_call_arg_for(fact, v, &idx) : NULL;
  if (arg == NULL) return false;
  if (ms_own_call_borrows(p->program, fact, idx) || (arg->flags & MS_PARAM_VAR) != 0) return true;
  const MsMethodEntry *e = fact->callee.kind == MS_REF_METHOD ? ms_check_method_at(p->program, fact->callee.decl.module, fact->callee.decl.node) : NULL;
  return e != NULL && e->source->mutating && !e->source->consuming;
}

static void cl_visit_stmt_changes(void *ctx, const MsStmt *s) {
  Closers *p = ctx;
  if (s->kind == MS_S_ASSIGN && s->u.assign.member_target && s->u.assign.target != NULL) {
    flag_root(p, s->u.assign.target, MS_CLOSER_MUTATED);
    if (s->u.assign.target->kind == MS_E_MEMBER && !s->u.assign.has_compound) add_closer(p, s->u.assign.target->id, MS_REF_LOCAL, 0, ms_facts_type(p->facts, s->u.assign.target->id));
  } else if (s->kind == MS_S_FOR && ms_own_is_last(p->facts, s->u.each.iter)) {
    const MsTy list = ms_facts_type(p->facts, s->u.each.iter->id);
    if (list != MS_TY_NONE && ms_ty_is(&p->program->types, list, MS_BUILTIN_List) && ms_ty_arg_count(&p->program->types, list) == 1) {
      const MsTy el = ms_ty_args(&p->program->types, list)[0];
      if (ms_ty_has_variable(&p->program->types, el) || ms_own_is_move_ty(p->classes, el)) flag_closer(p, ms_facts_ref(p->facts, s->u.each.iter->id), MS_CLOSER_MOVED);
    }
  } else if (s->kind == MS_S_IF && s->u.branch.binding != NULL && !s->u.branch.is_mutable && ms_own_is_last(p->facts, s->u.branch.cond)) {
    flag_closer(p, ms_facts_ref(p->facts, s->u.branch.cond->id), MS_CLOSER_MOVED);
  }
}

static void cl_visit_expr(void *ctx, const MsExpr *e) {
  Closers *p = ctx;
  if (e->kind == MS_E_LAMBDA) {
    p->lambdas++; p->escaping += ms_facts_use(p->facts, e->id) == MS_USE_MOVE ? 1u : 0u;
    for (size_t i = 0; i < e->u.lambda.params.len; i++) ms_bind_id_list_push(&p->own, e->u.lambda.params.ptr[i]->id);
    const MsTy fn_ty = ms_facts_type(p->facts, e->id); const MsTyTable *t = &p->program->types;
    for (uint32_t i = 0; fn_ty != MS_TY_NONE && ms_ty_kind(t, fn_ty) == MS_TY_FUNCTION && i < e->u.lambda.params.len && i < ms_ty_param_count(t, fn_ty); i++) {
      const MsNode node = e->u.lambda.params.ptr[i]->id; uint32_t local = 0;
      if ((ms_ty_params(t, fn_ty)[i].flags & MS_PARAM_MOVE) != 0 && ms_own_is_param(p->facts, node, &local)) add_closer(p, node, MS_REF_PARAM, local, ms_facts_type(p->facts, node));
    }
    return;
  }
  if (e->kind == MS_E_CALL) {
    const MsCall *fact = ms_facts_call(p->facts, e->id);
    if (fact != NULL) {
      const MsMethodEntry *me = fact->callee.kind == MS_REF_METHOD ? ms_check_method_at(p->program, fact->callee.decl.module, fact->callee.decl.node) : NULL;
      for (uint32_t i = 0; i < fact->arg_count; i++) {
        const MsExpr *w = ms_own_call_arg_expr(e, &fact->args[i], NULL);
        if (w != NULL && ((fact->args[i].flags & MS_PARAM_VAR) != 0 || (i == 0 && me != NULL && me->source->mutating))) flag_root(p, w, MS_CLOSER_MUTATED);
      }
    }
    const MsTy res = ms_facts_type(p->facts, e->id);
    if (!(ms_facts_use(p->facts, e->id) == MS_USE_MOVE && ms_own_native_get(p->program, p->facts, e) == MS_NATIVE_GET_PAYLOAD) &&
        res != MS_TY_NONE && (ms_ty_has_variable(&p->program->types, res) || ms_check_holds_resource(p->program, res))) {
      const MsRef *callee = ms_facts_ref(p->facts, e->u.call.callee->id);
      const bool ctor = callee != NULL && (callee->kind == MS_REF_TYPE || callee->kind == MS_REF_CASE);
      for (uint32_t i = 0; i < e->u.call.args.len; i++) {
        const MsExpr *arg = e->u.call.args.ptr[i].value; const MsTy aty = ms_facts_type(p->facts, arg->id);
        if ((ctor && ms_own_is_name(arg)) || (aty != MS_TY_NONE && !ms_ty_has_variable(&p->program->types, aty) && !ms_check_holds_resource(p->program, aty))) continue;
        if (!keeps_holder(p, e, arg) || (ms_own_is_name(arg) && ms_own_is_param(p->facts, arg->id, NULL))) flag_root(p, arg, MS_CLOSER_TAKEN);
      }
      const MsExpr *recv = ms_own_call_receiver(e);
      if (recv != NULL && (!keeps_holder(p, e, recv) || (ms_own_is_name(recv) && ms_own_is_param(p->facts, recv->id, NULL)))) flag_root(p, recv, MS_CLOSER_TAKEN);
    }
    const MsExpr *recv = e->u.call.args.len == 0 ? ms_own_call_receiver(e) : NULL;
    if (ms_own_is_last(p->facts, recv) && ms_own_native_get(p->program, p->facts, e) == MS_NATIVE_GET_PAYLOAD) flag_closer(p, ms_facts_ref(p->facts, recv->id), MS_CLOSER_MOVED);
  }
  if (e->kind == MS_E_MATCH && ms_own_is_last(p->facts, e->u.match.scrutinee)) {
    const MsTy scrut = ms_facts_type(p->facts, e->u.match.scrutinee->id);
    if (scrut != MS_TY_NONE && (ms_ty_is(&p->program->types, scrut, MS_BUILTIN_Nullable) || ms_ty_kind(&p->program->types, scrut) == MS_TY_ALTERNATIVE)) {
      flag_closer(p, ms_facts_ref(p->facts, e->u.match.scrutinee->id), MS_CLOSER_MOVED);
    }
  }
  if (ms_own_is_nullable_or(p->program, p->facts, e) && ms_own_is_last(p->facts, e->u.bin.left)) flag_closer(p, ms_facts_ref(p->facts, e->u.bin.left->id), MS_CLOSER_MOVED);
  if (ms_own_is_try(e) && ms_own_is_name(e->u.bin.left) && ms_facts_use(p->facts, e->id) == MS_USE_MOVE) flag_closer(p, ms_facts_ref(p->facts, e->u.bin.left->id), MS_CLOSER_PARTIAL);
  if (e->kind != MS_E_NAME && e->kind != MS_E_MEMBER) return;
  const MsExpr *root = ms_own_member_root(e);
  const MsRef *ref = ms_own_is_name(root) ? ms_facts_ref(p->facts, root->id) : NULL;
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM)) return;
  if (p->lambdas != 0 && !ms_bind_id_list_contains(&p->own, ref->decl.node)) {
    if (p->escaping != 0 && ref->kind == MS_REF_LOCAL) flag_closer(p, ref, MS_CLOSER_MOVED);
    else if (p->escaping != 0 || ms_facts_use(p->facts, e->id) == MS_USE_MOVE) flag_closer(p, ref, MS_CLOSER_PARTIAL);
  } else if (ms_facts_use(p->facts, e->id) == MS_USE_MOVE) {
    const MsExpr *in = ms_own_unwrap_callable(e);
    flag_closer(p, ref, (ms_own_is_method_value(p->facts, in) && ms_own_is_name(in->u.member.left)) || e->kind == MS_E_NAME ? MS_CLOSER_MOVED : MS_CLOSER_PARTIAL);
  }
}
static void cl_leave_expr(void *ctx, const MsExpr *e) {
  Closers *p = ctx;
  if (e->kind == MS_E_LAMBDA) { p->lambdas--; p->escaping -= ms_facts_use(p->facts, e->id) == MS_USE_MOVE ? 1u : 0u; }
}
static void cl_on_callable(void *ctx, const MsOwnCallable *c) {
  Closers *p = ctx; p->first = p->facts->closers.len; p->lambdas = p->escaping = 0; p->own.len = 0;
  if (c->method != NULL && c->method->consuming) {
    const MsMethodEntry *e = ms_check_method_at(p->program, p->module, c->method->id);
    if (e != NULL && c->method->func.name == p->close) {
      const MsDef *def = ms_check_def_of(p->program, e->receiver); bool has_res = false;
      for (size_t i = 0; def != NULL && ms_ty_kind(&p->program->types, e->receiver) == MS_TY_TYPE && !has_res && i < def->fields.len; i++) {
        has_res = ms_check_holds_resource(p->program, ms_check_part_type(p->program, e->receiver, def, def->fields.ptr[i].ty));
      }
      if (has_res && !ms_ty_has_variable(&p->program->types, e->receiver)) {
        ms_closer_list_push(&p->facts->closers, (MsCloser){.node = c->method->id, .ref_kind = MS_REF_PARAM, .local = 0, .flags = MS_CLOSER_PARTS | MS_CLOSER_CONSUMES | MS_CLOSER_FIELDS});
      }
    } else if (e != NULL) add_closer(p, c->method->id, MS_REF_PARAM, 0, e->receiver);
  }
  for (uint32_t i = 0; i < c->params.len; i++) {
    uint32_t local = 0;
    if (c->params.ptr[i]->moving && ms_own_is_param(p->facts, c->params.ptr[i]->id, &local)) add_closer(p, c->params.ptr[i]->id, MS_REF_PARAM, local, ms_facts_type(p->facts, c->params.ptr[i]->id));
  }
  ms_walk_callable(&(MsVisitor){.ctx = p, .stmt = cl_visit_stmt, .expr = visit_match}, c->params, c->body);
  ms_walk_callable(&(MsVisitor){.ctx = p, .stmt = cl_visit_stmt_changes, .expr = cl_visit_expr, .leave_expr = cl_leave_expr}, c->params, c->body);
}
void ms_own_closers(MsCheckProgram *program, MsClassifier *classes, uint32_t m) {
  Closers p = {.program = program, .classes = classes, .facts = &program->modules.ptr[m].facts, .module = m, .close = ms_names_intern(program->names, ms_span_of_text("close"))};
  ms_own_module_callables(program->modules.ptr[m].tree, MS_OWN_CALL_TESTS, cl_on_callable, &p);
  ms_sort((uint8_t *)(void *)p.facts->closers.ptr, p.facts->closers.len, sizeof(MsCloser), cmp_closer, NULL);
  ms_bind_id_list_free(&p.own);
}

/* ---- unused bindings ---- */

typedef struct UnCand { MsName name; MsPos pos; int64_t reads; bool fed; uint32_t open_feed; } UnCand;
typedef struct Feed { uint32_t end, below; } Feed;
typedef struct Plain { MsSpan lit; MsPos pos; } Plain;
MS_LIST_DEFINE(UnCandList, un_cand_list, UnCand)
MS_LIST_DEFINE(FeedList, feed_list, Feed)
MS_LIST_DEFINE(PlainList, plain_list, Plain)
typedef struct Unused { MsCheckProgram *program; uint32_t module; const MsFacts *facts; uint32_t *by_node; UnCandList cands; FeedList feeds; PlainList plains; } Unused;

static bool is_case_name(const MsCheckProgram *p, MsName name) {
  for (size_t m = 0; m < p->modules.len; m++) {
    const MsModule *tree = p->modules.ptr[m].tree;
    for (uint32_t i = 0; i < tree->ndecls; i++)
      for (uint32_t at = 0; tree->decls[i]->kind == MS_D_ENUM && at < tree->decls[i]->u.enumeration.cases.len; at++)
        if (tree->decls[i]->u.enumeration.cases.ptr[at]->name == name) return true;
  }
  return false;
}
static void un_add(Unused *p, MsNode node, MsName name, MsPos pos) {
  if (node >= p->facts->node_count || ms_span_is_text(ms_names_span(p->program->names, name), "_")) return;
  un_cand_list_push(&p->cands, (UnCand){.name = name, .pos = pos});
  p->by_node[node] = (uint32_t)p->cands.len;
}
static void un_pattern(Unused *p, const MsPattern *pat, bool check_res) {
  if (pat == NULL) return;
  if (pat->kind == MS_P_NAME) { if (!check_res || !ms_check_holds_resource(p->program, ms_facts_type(p->facts, pat->id))) un_add(p, pat->id, pat->u.name, pat->pos); }
  else if (pat->kind == MS_P_LIST) { for (uint32_t i = 0; i < pat->u.list.len; i++) un_pattern(p, pat->u.list.ptr[i], check_res); }
  else if (pat->kind == MS_P_TYPE) { for (uint32_t i = 0; i < pat->u.fields.len; i++) un_pattern(p, pat->u.fields.ptr[i].pattern, check_res); }
}
static UnCand *cand_of_ref(Unused *p, const MsRef *ref) {
  if (ref == NULL || ref->kind != MS_REF_LOCAL || ref->decl.module != p->module || ref->decl.node >= p->facts->node_count) return NULL;
  return p->by_node[ref->decl.node] != 0 ? &p->cands.ptr[p->by_node[ref->decl.node] - 1] : NULL;
}
static void un_stmt(void *ctx, const MsStmt *s) {
  Unused *p = ctx;
  if (s->kind == MS_S_BIND) un_pattern(p, s->u.bind.pattern, true);
  else if (s->kind == MS_S_IF && s->u.branch.binding != NULL && !s->u.branch.is_mutable) un_pattern(p, s->u.branch.binding, false);
  else if (s->kind == MS_S_ASSIGN && s->u.assign.target == NULL) {
    UnCand *c = cand_of_ref(p, ms_facts_ref(p->facts, s->id));
    if (c != NULL) { feed_list_push(&p->feeds, (Feed){s->u.assign.value->end.offset, c->open_feed}); c->open_feed = (uint32_t)p->feeds.len; }
  }
}
static void un_expr(void *ctx, const MsExpr *e) {
  Unused *p = ctx;
  if (e->kind == MS_E_NAME) {
    UnCand *c = cand_of_ref(p, ms_facts_ref(p->facts, e->id));
    if (c == NULL) return;
    while (c->open_feed != 0 && p->feeds.ptr[c->open_feed - 1].end <= e->pos.offset) c->open_feed = p->feeds.ptr[c->open_feed - 1].below;
    if (c->open_feed != 0) c->fed = true; else c->reads++;
  } else if (e->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < e->u.match.arms.len; i++) {
      for (uint32_t at = 0; at < e->u.match.arms.ptr[i]->bindings.len; at++) {
        const MsArmBinding b = e->u.match.arms.ptr[i]->bindings.ptr[at];
        if (!ms_scope_has(&p->program->modules.ptr[p->module].scope, b.name) && ms_facts_type(p->facts, b.id) != MS_TY_NONE && !is_case_name(p->program, b.name)) un_add(p, b.id, b.name, b.pos);
      }
    }
  } else if (e->kind == MS_E_TEXT) {
    const MsSpan src = p->program->modules.ptr[p->module].source;
    if (e->pos.offset < src.len && src.ptr[e->pos.offset] == '"') {
      for (uint32_t at = 0; at < e->u.text.len; at++) plain_list_push(&p->plains, (Plain){e->u.text.ptr[at].lit, e->pos});
    }
  }
}
void ms_own_unused(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0 || m >= program->user_modules || !ms_check_is_user_module(program, m)) return;
  const MsFacts *facts = &program->modules.ptr[m].facts;
  Unused p = {.program = program, .module = m, .facts = facts, .by_node = ms_alloc_zeroed(((size_t)facts->node_count + 1) * sizeof *p.by_node)};
  const MsModule *tree = program->modules.ptr[m].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) ms_walk_decl(&(MsVisitor){.ctx = &p, .stmt = un_stmt, .expr = un_expr}, tree->decls[i]);
  for (size_t i = 0; i < p.cands.len; i++) {
    const UnCand *c = &p.cands.ptr[i];
    if (c->reads != 0) continue;
    const MsSpan name = ms_names_span(program->names, c->name); const Plain *plain = NULL;
    for (size_t j = 0; plain == NULL && j < p.plains.len; j++) {
      const Plain *pl = &p.plains.ptr[j];
      for (size_t at = 0; pl->pos.offset > c->pos.offset && at + name.len + 2 <= pl->lit.len; at++) {
        if (pl->lit.ptr[at] == '{' && pl->lit.ptr[at + name.len + 1] == '}' && ms_span_equal(ms_span_of(pl->lit.ptr + at + 1, name.len), name)) { plain = pl; break; }
      }
    }
    if (plain != NULL) ms_own_reportf(program, m, c->pos, MS_CODE(3000, 1), "local binding %N is never read: the string on line %u writes {%N} as text, but only an f\"...\" string interpolates", c->name, plain->pos.line, c->name);
    else if (c->fed) ms_own_reportf(program, m, c->pos, MS_CODE(3000, 1), "local binding %N is never read: it is only read to compute its own next value, so nothing observes it; remove it, use it elsewhere, or write '_' to ignore it", c->name);
    else ms_own_reportf(program, m, c->pos, MS_CODE(3000, 1), "local binding %N is never read; remove it, use it, or write '_' to ignore it", c->name);
  }
  ms_free(p.by_node); un_cand_list_free(&p.cands); feed_list_free(&p.feeds); plain_list_free(&p.plains);
}
