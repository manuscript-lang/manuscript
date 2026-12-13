/* compiler/own/changes.c: which places a change may reach: immutable bindings, parameters and receivers not
 * declared `var`, and parts held through a `var` binding. */
#include "base/alloc.h"
#include "compiler/check/properties.h"
#include "compiler/own/own_internal.h"

enum { BK_OTHER = 0, BK_PARAM, BK_OWNED_PARAM, BK_LOOP, BK_SELF };

typedef struct BindInfo {
  MsName name;
  MsPos decl;
  const MsMethod *method;
  uint32_t lambda_depth;
  uint8_t kind;
  bool present, mutable_, is_local;
} BindInfo;

/* `held[n]`: the place call the `var` name pattern `n` is bound to. `frozen[n]`: the first owner that call is held
 * from that cannot be changed where the binding is made, so the `var` cannot change the part either. */
typedef struct Changes {
  MsCheckProgram *program;
  uint32_t module;
  const MsFacts *facts;
  MsSpan source;
  BindInfo *binds;
  const MsExpr *lambda, *closure;
  const BindInfo *captured, *owner;
  uint32_t lambda_depth;
  const MsExpr **held, **frozen;
  uint8_t *frozen_kind;
  uint32_t nheld;
} Changes;

static bool refuses_change(const BindInfo *b, bool by_argument) {
  return !b->mutable_ &&
         (b->kind == BK_PARAM || (b->kind == BK_SELF && !by_argument) || b->kind == BK_LOOP ||
          (b->kind == BK_OTHER && b->is_local));
}

static const BindInfo *bind_of_expr(const Changes *pass, const MsExpr *expr) {
  const MsRef *ref = ms_own_is_name(expr) ? ms_facts_ref(pass->facts, expr->id) : NULL;
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM) ||
      ref->decl.module != pass->module || ref->decl.node >= pass->facts->node_count) {
    return NULL;
  }
  const BindInfo *b = &pass->binds[ref->decl.node];
  return b->present ? b : NULL;
}

static void record_bind(Changes *pass, MsNode node, BindInfo info) {
  if (node >= pass->facts->node_count) return;
  info.present = true;
  info.lambda_depth = pass->lambda_depth;
  pass->binds[node] = info;
}

static void record_params(Changes *pass, MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    const MsParam *p = params.ptr[i];
    record_bind(pass, p->id, (BindInfo){.name = p->name, .decl = p->pos, .mutable_ = p->is_mutable,
                                        .kind = p->moving ? BK_OWNED_PARAM : BK_PARAM});
  }
}

static void note_held_place(void *ctx, const MsStmt *stmt) {
  Changes *pass = ctx;
  if (stmt->kind != MS_S_BIND || !stmt->u.bind.is_mutable || stmt->u.bind.pattern == NULL || stmt->u.bind.pattern->kind != MS_P_NAME ||
      stmt->u.bind.pattern->id > pass->facts->node_count) return;
  const MsCall *called = stmt->u.bind.value != NULL && stmt->u.bind.value->kind == MS_E_CALL ? ms_facts_call(pass->facts, stmt->u.bind.value->id) : NULL;
  if (called != NULL && ms_own_fn_returns_ref(&pass->program->types, called->callee_ty) && ms_own_call_is_place(pass->program, pass->facts, stmt->u.bind.value) &&
      !ms_own_call_takes_receiver(pass->program, pass->facts, stmt->u.bind.value)) {
    pass->held[stmt->u.bind.pattern->id] = stmt->u.bind.value;
    pass->nheld++;
  }
}

/* The first owner the place call `call` is held from, through chained place calls, that refuses a change. */
static const MsExpr *frozen_owner(Changes *pass, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(pass->facts, call->id);
  for (uint32_t i = 0; fact != NULL && i < fact->arg_count; i++) {
    bool is_recv = false;
    const MsExpr *value = ms_own_call_borrows(pass->program, fact, i) ? ms_own_call_arg_expr(call, &fact->args[i], &is_recv) : NULL;
    if (value == NULL) continue;
    if (value->kind == MS_E_CALL) {
      const MsExpr *inner = frozen_owner(pass, value);
      if (inner != NULL) return inner;
      continue;
    }
    const MsExpr *root = ms_own_place_root(value, NULL);
    const BindInfo *binding = bind_of_expr(pass, root);
    if (binding != NULL && refuses_change(binding, false)) { pass->owner = binding; return root; }
  }
  return NULL;
}

static void record_pattern(Changes *pass, const MsPattern *p, bool mutable_) {
  if (p == NULL) return;
  if (p->kind == MS_P_NAME) {
    record_bind(pass, p->id, (BindInfo){.name = p->u.name, .decl = p->pos, .mutable_ = mutable_, .kind = BK_OTHER, .is_local = true});
    const MsExpr *call = pass->held != NULL && mutable_ && p->id <= pass->facts->node_count ? pass->held[p->id] : NULL;
    if (call != NULL && (pass->frozen[p->id] = frozen_owner(pass, call)) != NULL) {
      pass->frozen_kind[p->id] = pass->owner->kind;
    }
  } else if (p->kind == MS_P_LIST) {
    for (uint32_t i = 0; i < p->u.list.len; i++) record_pattern(pass, p->u.list.ptr[i], mutable_);
  } else if (p->kind == MS_P_TYPE) {
    for (uint32_t i = 0; i < p->u.fields.len; i++) record_pattern(pass, p->u.fields.ptr[i].pattern, mutable_);
  }
}

static void report_change(Changes *pass, const MsExpr *place, const MsExpr *root, const BindInfo *binding, MsPos at) {
  const size_t start = root->pos.offset < place->pos.offset ? root->pos.offset : place->pos.offset;
  const size_t len = place->end.offset > start ? place->end.offset - start : 0;
  if (place->end.offset > pass->source.len) return;
  const MsSpan written = {pass->source.ptr + start, len};
  if (binding->kind == BK_SELF) {
    ms_own_reportf(pass->program, pass->module, at, MS_CODE(3000, 19),
                   "cannot change `%S`: this method does not change its receiver; write `fn var` in its declaration to allow that",
                   written);
  } else if (binding->kind == BK_PARAM) {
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
  if (binding->kind == BK_SELF && binding->method != NULL) { fix.pos = binding->method->var_at; fix.end = binding->method->var_at; fix.replacement = ms_string_from_span(ms_span_of_text("var ")); has_fix = true; }
  else if (binding->kind == BK_PARAM) { fix.pos = binding->decl; fix.end = binding->decl; fix.replacement = ms_string_from_span(ms_span_of_text("var ")); has_fix = true; }
  else if (binding->kind != BK_SELF) has_fix = ms_var_fix(pass->source, binding->decl, &fix);
  if (has_fix) ms_check_attach_fix(pass->program, fix.pos, fix.end, fix.replacement);
}

static void changes_check_place(Changes *pass, const MsExpr *place, bool by_argument) {
  const MsExpr *root = ms_own_place_root(place, NULL);
  const BindInfo *binding = bind_of_expr(pass, root);
  if (binding == NULL) return;
  const MsNode node = ms_facts_ref(pass->facts, root->id)->decl.node;
  if (pass->held != NULL && (!binding->mutable_ || pass->frozen[node] == NULL)) return;
  const MsExpr *frozen = pass->held != NULL ? pass->frozen[node] : NULL;
  if (frozen != NULL) {
    const uint8_t kind = pass->frozen_kind[node];
    MsStrBuild text = ms_strbuild_new();
    ms_own_appendf(pass->program, &text, "cannot change `%N` in place: it borrows a part of `%N` through `%S`, and ",
                   binding->name, frozen->u.sym, ms_own_place_text(pass->source, pass->held[node]));
    if (kind == BK_SELF) ms_own_appendf(pass->program, &text, "this method does not change its receiver; write `fn var` in its declaration");
    else if (kind == BK_PARAM) ms_own_appendf(pass->program, &text, "parameter `%N` is not declared var; write `var %N <Type>` in the signature", frozen->u.sym, frozen->u.sym);
    else ms_own_appendf(pass->program, &text, "`%N` is an immutable binding; declare it `var %N`", frozen->u.sym, frozen->u.sym);
    ms_check_report(pass->program, pass->module, ms_expr_start(place), MS_CODE(3000, 21), ms_strbuild_finish(&text));
    return;
  }
  if (refuses_change(binding, by_argument)) {
    report_change(pass, place, root, binding, place->pos);
    const bool captured = pass->lambda != NULL && binding->lambda_depth < pass->lambda_depth;
    if (captured && binding->kind == BK_PARAM && (pass->closure != pass->lambda || pass->captured != binding)) {
      pass->closure = pass->lambda; pass->captured = binding;
      report_change(pass, root, root, binding, pass->lambda->pos);
    }
  }
}

static void changes_stmt(void *ctx, const MsStmt *stmt);
static void changes_expr(void *ctx, const MsExpr *expr);

static bool changes_enter_lambda(void *ctx, const MsExpr *expr) {
  Changes *pass = ctx;
  if (expr->kind != MS_E_LAMBDA) return false;
  const MsExpr *saved = pass->lambda;
  pass->lambda = expr;
  pass->lambda_depth++;
  record_params(pass, expr->u.lambda.params);
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = changes_stmt, .expr = changes_expr, .enter_expr = changes_enter_lambda},
                   expr->u.lambda.params, expr->u.lambda.body);
  pass->lambda_depth--;
  pass->lambda = saved;
  return true;
}

static void changes_expr(void *ctx, const MsExpr *expr) {
  Changes *pass = ctx;
  const MsCall *fact = expr->kind == MS_E_CALL ? ms_facts_call(pass->facts, expr->id) : NULL;
  for (uint32_t i = 0; fact != NULL && i < fact->arg_count; i++) {
    if ((fact->args[i].flags & MS_PARAM_VAR) == 0) continue;
    bool is_recv = false;
    const MsExpr *value = ms_own_call_arg_expr(expr, &fact->args[i], &is_recv);
    if (value != NULL) changes_check_place(pass, value, !is_recv);
  }
}

static void changes_stmt(void *ctx, const MsStmt *stmt) {
  Changes *pass = ctx;
  if (stmt->kind == MS_S_BIND) record_pattern(pass, stmt->u.bind.pattern, stmt->u.bind.is_mutable);
  else if (stmt->kind == MS_S_FOR) record_bind(pass, stmt->id, (BindInfo){.name = stmt->u.each.name, .decl = stmt->pos, .kind = BK_LOOP});
  else if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.target != NULL) changes_check_place(pass, stmt->u.assign.target, false);
}

static void changes_callable(void *ctx, const MsOwnCallable *c) {
  Changes *pass = ctx;
  if (c->method != NULL) {
    record_bind(pass, c->method->id, (BindInfo){.name = ms_names_intern(pass->program->names, ms_span_of_text("self")),
                                                .decl = c->method->pos, .method = c->method,
                                                .mutable_ = c->method->mutating || c->method->consuming, .kind = BK_SELF});
  }
  record_params(pass, c->params);
  ms_walk_callable(&(MsVisitor){.ctx = pass, .stmt = changes_stmt, .expr = changes_expr, .enter_expr = changes_enter_lambda},
                   c->params, c->body);
}

static void run_changes(Changes *pass) {
  const MsModule *tree = pass->program->modules.ptr[pass->module].tree;
  pass->binds = ms_alloc_zeroed(((size_t)pass->facts->node_count + 1) * sizeof *pass->binds);
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (!ms_own_decl_callables(tree->decls[i], MS_OWN_CALL_TESTS, changes_callable, pass)) {
      ms_walk_decl(&(MsVisitor){.ctx = pass, .stmt = changes_stmt, .expr = changes_expr, .enter_expr = changes_enter_lambda},
                   tree->decls[i]);
    }
  }
  ms_free(pass->binds);
}

void ms_own_changes(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0) return;
  Changes pass = {.program = program, .module = m, .facts = &program->modules.ptr[m].facts, .source = program->modules.ptr[m].source};
  run_changes(&pass);
}

/* The changes made through a `var` bound to a call that returns an address: each reaches the owner the call was
 * held from, so that owner must be changeable. Runs after the moves pass, which knows where an owner is at its
 * last use and so gives its part away instead. */
void ms_own_held_changes(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0) return;
  const MsFacts *facts = &program->modules.ptr[m].facts;
  Changes pass = {.program = program, .module = m, .facts = facts, .source = program->modules.ptr[m].source};
  const size_t nodes = (size_t)facts->node_count + 1;
  pass.held = ms_alloc_zeroed(2 * nodes * sizeof *pass.held);
  pass.frozen = pass.held + nodes;
  pass.frozen_kind = ms_alloc_zeroed(nodes);
  const MsModule *tree = program->modules.ptr[m].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) ms_walk_decl(&(MsVisitor){.ctx = &pass, .stmt = note_held_place}, tree->decls[i]);
  if (pass.nheld != 0) run_changes(&pass);
  ms_free(pass.held); ms_free(pass.frozen_kind);
}
