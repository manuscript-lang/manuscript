/* compiler/own/look_stores.c: see look_stores.h. */
#include "compiler/own/look_stores.h"

#include "base/arena.h"
#include "compiler/own/bind.h"
#include "compiler/own/look_fields.h"
#include "compiler/own/result_borrows.h"
#include "compiler/own/scopes.h"
#include "compiler/syntax/walk.h"

enum { MAX_DEPTH = 16 };

typedef struct Link {
  uint32_t holder, source;
} Link;

typedef struct Use {
  uint32_t binding, offset;
} Use;

/* A look stored into a place whose root is `holder`: the store spans `start..end`. */
typedef struct Store {
  uint32_t holder, source, start, end;
  bool holder_param; /* the holder is a parameter: it outlives every local of the callee */
  MsPos at;
} Store;

MS_LIST_DEFINE(LinkList, link_list, Link)
MS_LIST_DEFINE(UseList, use_list, Use)
MS_LIST_DEFINE(StoreList, store_list, Store)

typedef struct Stores {
  MsCheckProgram *program;
  uint32_t module;
  MsFacts *facts;
  MsOwnScopes scopes;
  LinkList links;   /* look/borrow value sources: `holder` views `source` */
  LinkList aliases; /* mutable `var` aliases (`if var h = outer[0]?`, `var h = a.b`): `holder` mutates `source` */
  UseList uses;
  StoreList stores;
} Stores;

static bool param_binding(const Stores *pass, MsNode node, uint32_t binding) {
  const MsRef *ref = ms_facts_ref(pass->facts, node);
  if (ref != NULL && ref->kind == MS_REF_PARAM) {
    return true;
  }
  const MsOwnBinding *info = ms_own_scopes_binding(&pass->scopes, binding);
  return info != NULL && info->is_param;
}

static bool is_look(const Stores *pass, const MsExpr *expr) {
  const MsTy ty = ms_facts_type(pass->facts, expr->id);
  return ty != MS_TY_NONE && ms_own_look_record(pass->program, ty);
}

/* The name a place starts at: through members, indexes, probes, and `?`. */
static const MsExpr *root_name(const MsExpr *place) {
  for (;;) {
    MsExpr *left = NULL;
    MsExpr *index = NULL;
    if (place->kind == MS_E_MEMBER) {
      place = place->u.member.left;
    } else if (place->kind == MS_E_PROBE) {
      place = place->u.bin.left;
    } else if (ms_expr_index(place, &left, &index)) {
      place = left;
    } else if (place->kind == MS_E_UNARY && place->op == MS_U_TRY) {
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

/* Adds to `pass->links` the bindings the value of `expr` looks at. */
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
    /* a look keeps what it looks at; a binding that only borrows another owner stands for that owner */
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
    return;
  }
  if (expr->kind == MS_E_MATCH) {
    for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) {
      sources_of(pass, expr->u.match.arms.ptr[arm]->value, holder, depth + 1);
    }
    return;
  }
  if (expr->kind == MS_E_LIST) {
    for (uint32_t index = 0; index < expr->u.list.len; index++) {
      sources_of(pass, expr->u.list.ptr[index], holder, depth + 1);
    }
    return;
  }
  if (expr->kind == MS_E_MAP) {
    for (uint32_t index = 0; index < expr->u.map.len; index++) {
      sources_of(pass, expr->u.map.ptr[index].key, holder, depth + 1);
      sources_of(pass, expr->u.map.ptr[index].value, holder, depth + 1);
    }
    return;
  }
  if (expr->kind != MS_E_CALL) {
    return;
  }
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
  for (uint32_t index = 0; index < expr->u.call.args.len; index++) {
    const MsExpr *value = expr->u.call.args.ptr[index].value;
    bool looks = constructor && is_look(pass, value);
    for (uint32_t at = 0; constructor && !looks && at < fact->arg_count; at++) {
      looks = looks || (fact->args[at].source == MS_ARG_WRITTEN && fact->args[at].node.node == value->id &&
                        (ms_own_look_field(pass->program, fact, at) || ms_own_look_carrier(pass->program, fact, at)));
    }
    if (looks || (!constructor && ms_own_call_borrows(pass->program, fact, index + (receiver ? 1u : 0u)))) {
      sources_of(pass, value, holder, depth + 1);
    }
  }
}

/* Records a mutable alias (`if var h = outer[0]?`, `var h = a.b`) from `holder` to the owner `expr` points into. */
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
      const MsOwnBinding *info = ms_own_scopes_binding(&pass->scopes, owner);
      record_store_for(pass, owner, info != NULL && info->is_param, link_begin, link_end, start, end, at, depth + 1);
      aliased = true;
    }
  }
  if (aliased) {
    return;
  }
  for (size_t index = link_begin; index < link_end; index++) {
    store_list_push(&pass->stores, (Store){.holder = holder, .source = pass->links.ptr[index].source,
                                           .start = start, .end = end, .holder_param = holder_param, .at = at});
  }
}

/* Records that a look made from `value` is stored in the place rooted at `holder`, written over `start..end`. */
static void note_store(Stores *pass, uint32_t holder, bool holder_param, const MsExpr *value, uint32_t start,
                       uint32_t end, MsPos at) {
  const size_t before = pass->links.len;
  sources_of(pass, value, holder, 0);
  record_store_for(pass, holder, holder_param, before, pass->links.len, start, end, at, 0);
}

static void note_pattern_sources(Stores *pass, const MsPattern *pattern, const MsExpr *value, bool is_mutable) {
  if (pattern == NULL) {
    return;
  }
  switch ((MsPatternKind)pattern->kind) {
  case MS_P_NAME: {
    uint32_t binding = 0;
    if (!ms_bind_of(pass->facts, pattern->id, &binding)) {
      return;
    }
    if (is_look(pass, value) || ms_facts_use(pass->facts, value->id) != MS_USE_MOVE) {
      sources_of(pass, value, binding, 0);
    }
    if (is_mutable && ms_facts_use(pass->facts, value->id) != MS_USE_MOVE && !is_look(pass, value)) {
      record_alias(pass, binding, value);
    }
    return;
  }
  case MS_P_LIST:
    for (uint32_t index = 0; index < pattern->u.list.len; index++) {
      note_pattern_sources(pass, pattern->u.list.ptr[index], value, is_mutable);
    }
    return;
  case MS_P_TYPE:
    for (uint32_t index = 0; index < pattern->u.fields.len; index++) {
      note_pattern_sources(pass, pattern->u.fields.ptr[index].pattern, value, is_mutable);
    }
    return;
  }
}

static void note_bind(Stores *pass, const MsStmt *stmt) {
  if (stmt->u.bind.pattern == NULL || stmt->u.bind.value == NULL) {
    return;
  }
  note_pattern_sources(pass, stmt->u.bind.pattern, stmt->u.bind.value, stmt->u.bind.is_mutable);
}

static void note_assign(Stores *pass, const MsStmt *stmt) {
  const MsExpr *value = stmt->u.assign.value;
  if (value == NULL || !is_look(pass, value)) {
    return;
  }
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
    note_store(pass, holder, param_binding(pass, node, holder), value, stmt->pos.offset, value->end.offset, stmt->pos);
  }
}

/* A look passed to a `move` parameter of a call that also changes a place (`list.append(look)`) is stored there. */
static void note_call(Stores *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  if (fact == NULL || ms_bind_is_constructor(pass->facts, call)) {
    return;
  }
  const MsExpr *callee = call->u.call.callee;
  for (uint32_t at = 0; at < fact->arg_count; at++) {
    const MsCallArg *var = &fact->args[at];
    if (var->source != MS_ARG_WRITTEN || (var->flags & MS_PARAM_VAR) == 0) {
      continue;
    }
    const MsExpr *place = NULL;
    if (callee->kind == MS_E_MEMBER && var->node.node == callee->u.member.left->id) {
      place = callee->u.member.left;
    }
    for (uint32_t index = 0; place == NULL && index < call->u.call.args.len; index++) {
      if (call->u.call.args.ptr[index].value->id == var->node.node) {
        place = call->u.call.args.ptr[index].value;
      }
    }
    const MsExpr *name = place != NULL ? root_name(place) : NULL;
    uint32_t holder = 0;
    if (name == NULL || name->kind != MS_E_NAME || !ms_bind_of(pass->facts, name->id, &holder)) {
      continue;
    }
    for (uint32_t index = 0; index < call->u.call.args.len; index++) {
      const MsExpr *value = call->u.call.args.ptr[index].value;
      for (uint32_t other = 0; other < fact->arg_count; other++) {
        if (fact->args[other].source == MS_ARG_WRITTEN && fact->args[other].node.node == value->id &&
            (fact->args[other].flags & MS_PARAM_MOVE) != 0 && is_look(pass, value)) {
          note_store(pass, holder, param_binding(pass, name->id, holder), value, ms_expr_start(call).offset,
                     call->end.offset, call->pos);
        }
      }
    }
  }
}

static void note_if_pattern(Stores *pass, const MsPattern *pattern, const MsExpr *cond, bool is_mutable) {
  if (pattern == NULL) {
    return;
  }
  switch ((MsPatternKind)pattern->kind) {
  case MS_P_NAME: {
    uint32_t binding = 0;
    if (ms_bind_of(pass->facts, pattern->id, &binding)) {
      sources_of(pass, cond, binding, 0);
      if (is_mutable) {
        record_alias(pass, binding, cond);
      }
    }
    return;
  }
  case MS_P_LIST:
    for (uint32_t index = 0; index < pattern->u.list.len; index++) {
      note_if_pattern(pass, pattern->u.list.ptr[index], cond, is_mutable);
    }
    return;
  case MS_P_TYPE:
    for (uint32_t index = 0; index < pattern->u.fields.len; index++) {
      note_if_pattern(pass, pattern->u.fields.ptr[index].pattern, cond, is_mutable);
    }
    return;
  }
}

static void visit_stmt(void *ctx, const MsStmt *stmt) {
  Stores *pass = ctx;
  if (stmt->kind == MS_S_BIND) {
    note_bind(pass, stmt);
  } else if (stmt->kind == MS_S_ASSIGN) {
    note_assign(pass, stmt);
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    note_if_pattern(pass, stmt->u.branch.binding, stmt->u.branch.cond, stmt->u.branch.is_mutable);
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

/* Whether `holder` is read after `source` has ended: past the end of `source`'s scope, or in a loop enclosing
 * `source` while `holder` is declared outside that loop. Uses inside the store itself do not count. */
static bool outlives(const Stores *pass, const Store *store, const MsOwnBinding *source, const MsOwnBinding *holder) {
  const MsOwnScope *source_scope = ms_own_scopes_scope(&pass->scopes, source->scope);
  if (source_scope == NULL) {
    return false;
  }
  const uint32_t loop_id = source_scope->loop_scope;
  const MsOwnScope *loop_scope = loop_id != 0 ? ms_own_scopes_scope(&pass->scopes, loop_id) : NULL;
  const bool holder_outside_loop = loop_scope != NULL && !ms_own_scopes_contains(&pass->scopes, loop_id, holder->scope);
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

static bool close_order_hazard(const MsOwnBinding *source, const MsOwnBinding *holder) {
  return holder->is_closeable && holder->scope == source->scope && holder->decl_index < source->decl_index;
}

static void report(Stores *pass, const Store *store, const MsOwnBinding *source, bool drop_order) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "this stores a value that looks at `");
  ms_strbuild_append(&text, ms_names_span(pass->program->names, source->name));
  ms_strbuild_append_text(&text, "` (bound at ");
  ms_strbuild_append_u64(&text, source->at.line);
  ms_strbuild_append_text(&text, ":");
  ms_strbuild_append_u64(&text, source->at.column);
  if (drop_order) {
    ms_strbuild_append_text(&text, ") in a `Closeable` value declared earlier in the same block, so `");
    ms_strbuild_append(&text, ms_names_span(pass->program->names, source->name));
    ms_strbuild_append_text(&text, "` would drop before `close()` runs; declare `");
    ms_strbuild_append(&text, ms_names_span(pass->program->names, source->name));
    ms_strbuild_append_text(&text, "` before the `Closeable` holder, or store `.clone()` of the part you need");
  } else {
    ms_strbuild_append_text(&text, ") in a place that is used after `");
    ms_strbuild_append(&text, ms_names_span(pass->program->names, source->name));
    ms_strbuild_append_text(&text, "` ends; declare the owner before the place that holds the view, or store `.clone()` of the part you need");
  }
  ms_check_report(pass->program, pass->module, store->at, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static void judge(Stores *pass) {
  for (size_t at = 0; at < pass->stores.len; at++) {
    const Store *store = &pass->stores.ptr[at];
    const MsOwnBinding *source = ms_own_scopes_binding(&pass->scopes, store->source);
    if (source == NULL || source->is_param || store->source == store->holder) {
      continue; /* a parameter outlives every local of the callable */
    }
    const MsOwnBinding *holder = ms_own_scopes_binding(&pass->scopes, store->holder);
    if (store->holder_param) {
      report(pass, store, source, false);
    } else if (holder != NULL && outlives(pass, store, source, holder)) {
      report(pass, store, source, false);
    } else if (holder != NULL && close_order_hazard(source, holder)) {
      report(pass, store, source, true);
    }
  }
  ms_own_scopes_clear(&pass->scopes);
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
      ms_own_scopes_collect(&pass.scopes, program, pass.facts, tree->decls[index]);
      ms_walk_decl(&visitor, tree->decls[index]);
      judge(&pass);
    }
    ms_own_scopes_free(&pass.scopes);
    link_list_free(&pass.links);
    link_list_free(&pass.aliases);
    use_list_free(&pass.uses);
    store_list_free(&pass.stores);
  }
}
