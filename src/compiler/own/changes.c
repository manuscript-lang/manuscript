/* compiler/own/changes.c: which places a change may reach: immutable bindings, parameters and receivers not
 * declared `var`, parts held through a `var` binding, and values behind a stored borrow. */
#include "base/alloc.h"
#include "compiler/check/properties.h"
#include "compiler/check/scope_walk.h"
#include "compiler/own/own_internal.h"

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
