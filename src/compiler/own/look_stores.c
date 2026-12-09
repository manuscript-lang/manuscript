/* compiler/own/look_stores.c: immutability changes, closers, and unused-binding checks. */
#include "base/alloc.h"
#include "base/sort.h"
#include "compiler/check/properties.h"
#include "compiler/check/scope_walk.h"
#include "compiler/own/own_internal.h"

/* ---- changes ---- */

typedef struct Changes { MsCheckProgram *program; uint32_t module; MsSpan source; const MsScopeSite *site; const MsExpr *closure; const MsBinding *captured; } Changes;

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
    ms_own_reportf(pass->program, pass->module, at,
                   "cannot change `%S`: this method does not change its receiver; write `fn var` in its declaration to allow that",
                   written);
  } else if (binding->kind == MS_BK_PARAM) {
    ms_own_reportf(pass->program, pass->module, at,
                   "cannot change `%S`: parameter `%N` is not declared var; write `var %N <Type>` in the signature",
                   written, binding->name, binding->name);
  } else {
    ms_own_reportf(pass->program, pass->module, at,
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

static void changes_check_place(Changes *pass, const MsExpr *place, const MsBindingList *scope, bool by_argument) {
  const MsExpr *root = ms_own_place_root(place, NULL);
  if (!ms_own_is_name(root)) return;
  const MsBinding *binding = ms_scope_lookup(scope, root->u.sym);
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
    if (value != NULL) changes_check_place(pass, value, scope, !is_recv);
  }
}

static void changes_visit_store(void *ctx, const MsStmt *stmt, const MsBindingList *scope, const MsScopeSite *site) {
  Changes *pass = ctx;
  pass->site = site;
  changes_check_place(pass, stmt->u.assign.target, scope, false);
}

void ms_own_changes(MsCheckProgram *program, uint32_t m) {
  if (program->diagnostics.len != 0) return;
  Changes pass = {.program = program, .module = m, .source = program->modules.ptr[m].source};
  ms_scope_walk_module(program, m, &(MsScopeVisitor){.context = &pass, .expr = changes_visit_expr, .store = changes_visit_store});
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
      ms_own_reportf(program, m, c->pos,
                     "local binding %N is never read: the string on line %u writes {%N} as text, but only an f\"...\" string interpolates",
                     c->name, plain->pos.line, c->name);
    } else if (c->fed) {
      ms_own_reportf(program, m, c->pos,
                     "local binding %N is never read: it is only read to compute its own next value, so nothing observes it; "
                     "remove it, use it elsewhere, or write '_' to ignore it", c->name);
    } else {
      ms_own_reportf(program, m, c->pos,
                     "local binding %N is never read; remove it, use it, or write '_' to ignore it", c->name);
    }
  }
  candidate_list_free(&pass.candidates); offset_map_free(&pass.by_offset);
  feed_list_free(&pass.feeds); plain_list_free(&pass.plains);
}
