/* compiler/check/scope_walk.c: scope-keeping AST walk plus mutability, shadowing, fallthrough, and return checks. */
#include "compiler/check/scope_walk.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/mutate_fix.h"

#include "base/alloc.h"

/* ---- shared scope-keeping walk ---- */

typedef struct Walk {
  const MsScopeVisitor *visitor;
  MsBindingList scope; /* innermost last */
  MsScopeSite site;
  MsName self;
  uint32_t depth; /* the nesting the next binding is declared at */
  uint32_t anchor; /* the anchor of the next binding */
} Walk;

static void walk_stmts(Walk *pass, MsStmts body);
static void walk_expr(Walk *pass, const MsExpr *expr);
static bool unknown_callee(const Walk *pass, const MsExpr *callee);

static void set_kind(Walk *pass, MsBindingKind kind) {
  pass->scope.ptr[pass->scope.len - 1].kind = kind;
}

static void declare(Walk *pass, MsName name, MsPos decl, bool mutable_, MsBindingOrigin origin) {
  const MsBinding binding = {.name = name, .decl = decl, .mutable_ = mutable_, .origin = origin, .depth = pass->depth,
                           .anchor = pass->anchor};
  ms_binding_list_push(&pass->scope, binding);
  if (pass->visitor->declared != NULL) {
    pass->visitor->declared(pass->visitor->context, &binding, &pass->scope);
  }
}

void ms_binding_list_push(MsBindingList *list, MsBinding binding) {
  if (binding.name >= list->nlatest) {
    size_t grown = list->nlatest == 0 ? 64 : list->nlatest;
    while (grown <= binding.name) {
      grown *= 2;
    }
    list->latest = ms_realloc(list->latest, grown * sizeof *list->latest);
    __builtin_memset(list->latest + list->nlatest, 0, (grown - list->nlatest) * sizeof *list->latest);
    list->nlatest = grown;
  }
  binding.shadowed = list->latest[binding.name];
  MsList *erased = (MsList *)(void *)list;
  ms_list_push(erased, sizeof binding, &binding);
  list->latest[binding.name] = (uint32_t)list->len;
}

/* Drops the bindings from position `len` on. */
static void ms_binding_list_truncate(MsBindingList *list, size_t len) {
  while (list->len > len) {
    const MsBinding *top = &list->ptr[--list->len];
    list->latest[top->name] = top->shadowed;
  }
}

void ms_binding_list_free(MsBindingList *list) {
  ms_list_free((MsList *)(void *)list);
  ms_free(list->latest);
  *list = (MsBindingList){0};
}

const MsBinding *ms_scope_lookup(const MsBindingList *scope, MsName name) {
  if (name >= scope->nlatest || scope->latest[name] == 0) {
    return NULL;
  }
  return &scope->ptr[scope->latest[name] - 1];
}

static void declare_pattern(Walk *pass, const MsPattern *pattern, bool mutable_, MsBindingOrigin origin) {
  switch ((MsPatternKind)pattern->kind) {
  case MS_P_NAME:
    declare(pass, pattern->u.name, pattern->pos, mutable_, origin);
    return;
  case MS_P_LIST:
    for (uint32_t index = 0; index < pattern->u.list.len; index++) {
      declare_pattern(pass, pattern->u.list.ptr[index], mutable_, origin);
    }
    return;
  case MS_P_TYPE:
    for (uint32_t index = 0; index < pattern->u.fields.len; index++) {
      declare_pattern(pass, pattern->u.fields.ptr[index].pattern, mutable_, origin);
    }
    return;
  }
}

/* A default value sees the parameters before it, not itself. */
static void declare_params(Walk *pass, MsParams params) {
  for (uint32_t index = 0; index < params.len; index++) {
    const MsParam *param = params.ptr[index];
    if (param->def != NULL) {
      walk_expr(pass, param->def);
    }
    declare(pass, param->name, param->pos, param->is_mutable, MS_BIND_OTHER);
    set_kind(pass, param->moving ? MS_BK_OWNED_PARAM : MS_BK_PARAM);
    if (pass->visitor->invalid_param != NULL && pass->visitor->invalid_param(pass->visitor->context, param)) {
      pass->scope.ptr[pass->scope.len - 1].invalid = true;
    }
  }
}

static void walk_exprs(Walk *pass, const MsExpr *const *items, uint32_t count) {
  for (uint32_t index = 0; index < count; index++) {
    walk_expr(pass, items[index]);
  }
}

static void walk_lambda(Walk *pass, const MsExpr *expr) {
  const size_t mark = pass->scope.len;
  const MsExpr *const outer = pass->site.lambda;
  const size_t outer_scope = pass->site.lambda_scope;
  pass->site.lambda = expr;
  pass->site.lambda_scope = mark;
  pass->depth++;
  declare_params(pass, expr->u.lambda.params);
  walk_stmts(pass, expr->u.lambda.body);
  pass->depth--;
  pass->site.lambda = outer;
  pass->site.lambda_scope = outer_scope;
  ms_binding_list_truncate(&pass->scope, mark);
}

/* A match on a name whose type is wrong has arms that cannot be understood, so they are left alone. */
static bool scrutinee_invalid(const Walk *pass, const MsExpr *scrutinee) {
  if (scrutinee->kind == MS_E_CALL) {
    return unknown_callee(pass, scrutinee->u.call.callee); /* a call of an unknown name has no type to match */
  }
  if (scrutinee->kind != MS_E_NAME) {
    return false;
  }
  const MsBinding *binding = ms_scope_lookup(&pass->scope, scrutinee->u.sym);
  return binding != NULL && binding->invalid;
}

static void walk_match(Walk *pass, const MsExpr *expr) {
  walk_expr(pass, expr->u.match.scrutinee);
  if (scrutinee_invalid(pass, expr->u.match.scrutinee)) {
    return;
  }
  for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
    const MsArm *arm = expr->u.match.arms.ptr[index];
    const size_t mark = pass->scope.len;
    pass->depth++;
    const bool variant = arm->bare && arm->bindings.len == 1 && pass->visitor->variant_name != NULL &&
                         pass->visitor->variant_name(pass->visitor->context, arm->bindings.ptr[0].name);
    for (uint32_t at = 0; !variant && at < arm->bindings.len; at++) {
      declare(pass, arm->bindings.ptr[at].name, arm->bindings.ptr[at].pos, false, MS_BIND_PAYLOAD);
    }
    walk_stmts(pass, arm->body);
    if (arm->value != NULL) {
      walk_expr(pass, arm->value);
    }
    pass->depth--;
    ms_binding_list_truncate(&pass->scope, mark);
  }
}

static void walk_expr(Walk *pass, const MsExpr *expr) {
  if (pass->visitor->expr != NULL) {
    pass->visitor->expr(pass->visitor->context, expr, &pass->scope, &pass->site);
  }
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER:
  case MS_E_BOOL:
  case MS_E_VOID:
    return;
  case MS_E_NAME:
    if (pass->visitor->name != NULL) {
      pass->visitor->name(pass->visitor->context, expr, &pass->scope, &pass->site);
    }
    return;
  case MS_E_TEXT:
    for (uint32_t index = 0; index < expr->u.text.len; index++) {
      if (expr->u.text.ptr[index].expr != NULL) {
        walk_expr(pass, expr->u.text.ptr[index].expr);
      }
    }
    return;
  case MS_E_MEMBER:
    walk_expr(pass, expr->u.member.left);
    return;
  case MS_E_APPLY:
    walk_expr(pass, expr->u.apply.left);
    if (expr->u.apply.value != NULL) {
      /* `f[T]` reads T as a value too; when it is a bare name it may be a type the value reading cannot see. */
      pass->site.type_reading = expr->u.apply.value->kind == MS_E_NAME;
      walk_expr(pass, expr->u.apply.value);
      pass->site.type_reading = false;
    }
    return;
  case MS_E_INDEX:
  case MS_E_BINARY:
    walk_expr(pass, expr->u.bin.left);
    walk_expr(pass, expr->u.bin.right);
    return;
  case MS_E_PROBE:
  case MS_E_UNARY:
    walk_expr(pass, expr->u.bin.left);
    return;
  case MS_E_LIST:
    walk_exprs(pass, (const MsExpr *const *)expr->u.list.ptr, expr->u.list.len);
    return;
  case MS_E_MAP:
    for (uint32_t index = 0; index < expr->u.map.len; index++) {
      walk_expr(pass, expr->u.map.ptr[index].key);
      walk_expr(pass, expr->u.map.ptr[index].value);
    }
    return;
  case MS_E_LAMBDA: {
    const bool outer = pass->site.in_constant_call;
    pass->site.in_constant_call = pass->site.in_constant;
    walk_lambda(pass, expr);
    pass->site.in_constant_call = outer;
    return;
  }
  case MS_E_CALL: {
    /* A call in a constant is reported as not constant; its unknown names are not reported again. */
    const bool outer = pass->site.in_constant_call;
    pass->site.in_constant_call = pass->site.in_constant;
    walk_expr(pass, expr->u.call.callee);
    if (!unknown_callee(pass, expr->u.call.callee)) {
      for (uint32_t index = 0; index < expr->u.call.args.len; index++) {
        walk_expr(pass, expr->u.call.args.ptr[index].value);
      }
    }
    pass->site.in_constant_call = outer;
    return;
  }
  case MS_E_MATCH:
    walk_match(pass, expr);
    return;
  }
}

/* Whether `callee` is a name already reported unknown, or a call of one: the arguments are then not checked. */
static bool unknown_callee(const Walk *pass, const MsExpr *callee) {
  if (pass->visitor->unknown == NULL) {
    return false;
  }
  while (callee->kind == MS_E_CALL) {
    callee = callee->u.call.callee;
  }
  if (callee->kind != MS_E_NAME) {
    return false;
  }
  return pass->visitor->unknown(pass->visitor->context, callee);
}

static void walk_scoped(Walk *pass, MsStmts body) {
  const size_t mark = pass->scope.len;
  pass->depth++;
  walk_stmts(pass, body);
  pass->depth--;
  ms_binding_list_truncate(&pass->scope, mark);
}

static void walk_branch(Walk *pass, const MsStmt *stmt) {
  walk_expr(pass, stmt->u.branch.cond);
  const size_t mark = pass->scope.len;
  if (stmt->u.branch.binding != NULL) {
    pass->depth++;
    pass->anchor = stmt->u.branch.cond->end.offset;
    declare_pattern(pass, stmt->u.branch.binding, stmt->u.branch.is_mutable, MS_BIND_NARROWED);
    pass->anchor = 0;
    pass->depth--;
  }
  walk_scoped(pass, stmt->u.branch.body);
  ms_binding_list_truncate(&pass->scope, mark);
  walk_scoped(pass, stmt->u.branch.else_body);
}

static void walk_stmt(Walk *pass, const MsStmt *stmt) {
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_BIND:
    walk_expr(pass, stmt->u.bind.value);
    declare_pattern(pass, stmt->u.bind.pattern, stmt->u.bind.is_mutable, MS_BIND_LOCAL);
    return;
  case MS_S_ASSIGN:
    if (stmt->u.assign.member_target) {
      walk_expr(pass, stmt->u.assign.target);
      if (pass->visitor->store != NULL) {
        pass->visitor->store(pass->visitor->context, stmt, &pass->scope, &pass->site);
      }
    } else {
      if (pass->visitor->assign != NULL) {
        pass->visitor->assign(pass->visitor->context, stmt, &pass->scope, &pass->site);
      }
    }
    walk_expr(pass, stmt->u.assign.value);
    return;
  case MS_S_CALL:
    walk_expr(pass, stmt->u.expr);
    return;
  case MS_S_RETURN:
    if (stmt->u.expr != NULL) {
      walk_expr(pass, stmt->u.expr);
    }
    return;
  case MS_S_BREAK:
  case MS_S_CONTINUE:
    return;
  case MS_S_IF:
    walk_branch(pass, stmt);
    return;
  case MS_S_WHILE:
    walk_expr(pass, stmt->u.loop.cond);
    walk_scoped(pass, stmt->u.loop.body);
    return;
  case MS_S_FOR: {
    walk_expr(pass, stmt->u.each.iter);
    const size_t mark = pass->scope.len;
    pass->depth++;
    declare(pass, stmt->u.each.name, stmt->pos, false, MS_BIND_OTHER);
    pass->depth--;
    set_kind(pass, MS_BK_LOOP);
    walk_scoped(pass, stmt->u.each.body);
    ms_binding_list_truncate(&pass->scope, mark);
    return;
  }
  }
}

static void walk_stmts(Walk *pass, MsStmts body) {
  for (uint32_t index = 0; index < body.len; index++) {
    walk_stmt(pass, body.ptr[index]);
  }
}

static void walk_callable(Walk *pass, const MsFunc *func, const MsMethod *method) {
  const size_t mark = pass->scope.len;
  if (method != NULL) {
    declare(pass, pass->self, method->pos, method->mutating, MS_BIND_OTHER);
    set_kind(pass, method->consuming ? MS_BK_OWNED_PARAM : MS_BK_SELF);
  }
  declare_params(pass, func->params);
  walk_stmts(pass, func->body);
  ms_binding_list_truncate(&pass->scope, mark);
}

static void walk_methods(Walk *pass, MsMethod *const *methods, uint32_t count) {
  for (uint32_t index = 0; index < count; index++) {
    walk_callable(pass, &methods[index]->func, methods[index]);
  }
}

static void walk_decl(Walk *pass, const MsDecl *decl) {
  pass->site.decl = decl;
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN:
    walk_callable(pass, &decl->u.fn, NULL);
    return;
  case MS_D_CONST:
    pass->site.in_constant = true;
    walk_expr(pass, decl->u.konst.value);
    pass->site.in_constant = false;
    return;
  case MS_D_TEST:
    walk_scoped(pass, decl->u.test.body);
    return;
  case MS_D_IMPL:
    pass->site.impl = decl;
    walk_methods(pass, decl->u.impl.methods.ptr, decl->u.impl.methods.len);
    pass->site.impl = NULL;
    return;
  case MS_D_INTERFACE:
    walk_methods(pass, decl->u.iface.methods.ptr, decl->u.iface.methods.len);
    return;
  case MS_D_TYPE:
  case MS_D_ENUM:
  case MS_D_ALIAS:
    return;
  }
}

void ms_scope_walk_module(const MsModule *tree, const MsScopeVisitor *visitor, MsNames *names) {
  Walk pass = {.visitor = visitor, .self = ms_names_intern(names, ms_span_of_text("self"))};
  for (uint32_t index = 0; index < tree->ndecls; index++) {
    walk_decl(&pass, tree->decls[index]);
  }
  ms_binding_list_free(&pass.scope);
}

/* ---- mutability pass ---- */

typedef struct Mutate {
  MsCheckProgram *program;
  uint32_t module;
  MsSpan source;
} Mutate;

/* "cannot assign immutable binding NAME; declare it with 'var NAME = ...' instead of 'NAME := ...'" */
static void report_immutable(Mutate *pass, const MsStmt *stmt, const MsBinding *binding) {
  MsVarFix fix = {0};
  const bool has_fix = ms_var_fix(pass->source, binding->decl, &fix);
  ms_check_reportf(pass->program, pass->module, stmt->pos, MS_CHECK_TYPE,
                   "cannot assign immutable binding %N; declare it with 'var %N = ...' instead of '%N := ...'",
                   binding->name, binding->name, binding->name);
  if (has_fix) {
    ms_check_attach_fix(pass->program, fix.pos, fix.end, fix.replacement);
  }
}

static void report_not_a_binding(Mutate *pass, const MsStmt *stmt, const MsSymbol *symbol) {
  ms_check_reportf(pass->program, pass->module, stmt->pos, MS_CHECK_TYPE,
                   "cannot assign to %s %N; assignment targets are 'var' bindings and type fields",
                   ms_symbol_description(pass->module, symbol), stmt->u.assign.name);
}

static void check_assign(void *context, const MsStmt *stmt, const MsBindingList *scope, const MsScopeSite *site) {
  (void)site;
  Mutate *pass = context;
  const MsName name = stmt->u.assign.name;
  const MsBinding *binding = ms_scope_lookup(scope, name);
  if (binding != NULL) {
    if (!binding->mutable_) {
      report_immutable(pass, stmt, binding);
    }
    return;
  }
  const MsSymbolId *id = ms_scope_get(&pass->program->modules.ptr[pass->module].scope, name);
  if (id == NULL) {
    id = ms_scope_get(&pass->program->modules.ptr[pass->module].imports, name);
  }
  if (id != NULL && *id != 0) {
    report_not_a_binding(pass, stmt, &pass->program->symbols.ptr[*id]);
  }
}

void ms_check_mutation(MsCheckProgram *program, uint32_t module, MsSpan source) {
  Mutate pass = {.program = program, .module = module, .source = source};
  const MsScopeVisitor visitor = {.context = &pass, .assign = check_assign};
  ms_scope_walk_module(program->modules.ptr[module].tree, &visitor, program->names);
}

/* ---- shadowing pass ---- */

typedef struct Shadow {
  MsCheckProgram *program;
  uint32_t module;
} Shadow;

static bool may_reuse(MsSpan text) {
  return (text.len != 0 && text.ptr[0] == '_') || ms_span_is_text(text, "self");
}

static void shadow_declared(void *context, const MsBinding *binding, const MsBindingList *scope) {
  Shadow *pass = context;
  const MsSpan name = ms_names_span(pass->program->names, binding->name);
  if (may_reuse(name)) {
    return;
  }
  bool outer = false;
  /* The earlier bindings of this name, innermost first (the one just declared is last in the scope). */
  for (uint32_t at = scope->ptr[scope->len - 1].shadowed; at != 0 && !outer; at = scope->ptr[at - 1].shadowed) {
    outer = scope->ptr[at - 1].depth < binding->depth;
  }
  if (!outer) {
    return;
  }
  ms_check_reportf(pass->program, pass->module, binding->decl, MS_CHECK_TYPE,
                   "binding %S shadows an outer binding of the same name; rename one of them, or assign to the outer 'var'",
                   name);
  pass->program->diagnostics.ptr[pass->program->diagnostics.len - 1].anchor = binding->anchor;
}

/* The lone name of an arm may be a variant: some declared enum has a variant of that name. */
static bool variant_name(void *context, MsName name) {
  const Shadow *pass = context;
  const MsDefs *defs = &pass->program->defs;
  for (size_t index = 1; index < defs->count; index++) {
    const MsDef *def = ms_defs_get(defs, (uint32_t)index);
    for (size_t at = 0; at < def->cases.len; at++) {
      if (def->cases.ptr[at].name == name) {
        return true;
      }
    }
  }
  return false;
}

void ms_check_shadowing(MsCheckProgram *program, uint32_t module) {
  Shadow pass = {.program = program, .module = module};
  const MsScopeVisitor visitor = {.context = &pass, .declared = shadow_declared, .variant_name = variant_name};
  ms_scope_walk_module(program->modules.ptr[module].tree, &visitor, program->names);
}

/* ---- written result formatting for fallthrough and return checks ---- */

static const char *const FALL_PRELUDE[] = {"Nullable", "Result", "Error", "List", "Map", "Set"};

static bool is_type_parameter(const MsFunc *func, MsName name) {
  for (uint32_t index = 0; index < func->type_params.len; index++) {
    if (func->type_params.ptr[index]->name == name) {
      return true;
    }
  }
  return false;
}

static bool is_fall_prelude(MsSpan text) {
  for (size_t index = 0; index < MS_COUNT_OF(FALL_PRELUDE); index++) {
    if (ms_span_is_text(text, FALL_PRELUDE[index])) {
      return true;
    }
  }
  return false;
}

static bool is_declared_type(const MsCheckProgram *program, uint32_t module, MsName name) {
  const MsSymbolId *id = ms_scope_get(&program->modules.ptr[module].scope, name);
  if (id == NULL) {
    id = ms_scope_get(&program->modules.ptr[module].imports, name); /* an imported type prints as written */
  }
  return id != NULL && *id != 0 && program->symbols.ptr[*id].kind == MS_SYMBOL_TYPE;
}

static bool known_name(const MsCheckProgram *program, uint32_t module, const MsFunc *func, MsName name) {
  const MsSpan text = ms_names_span(program->names, name);
  return ms_builtin_primitive(text) != MS_BUILTIN_NONE || is_fall_prelude(text) || is_type_parameter(func, name) ||
         is_declared_type(program, module, name);
}

static bool fall_type_text(const MsCheckProgram *program, uint32_t module, const MsFunc *func, const MsTypeRef *type,
                           MsStrBuild *out) {
  if (type->kind != MS_TYPE_NAMED || !known_name(program, module, func, type->name)) {
    return false;
  }
  const MsSpan name = ms_names_span(program->names, type->name);
  const bool optional = ms_span_is_text(name, "Nullable") && type->args.len == 1;
  if (optional) {
    const MsTypeRef *inner = type->args.ptr[0];
    if (!fall_type_text(program, module, func, inner, out)) {
      return false;
    }
    ms_strbuild_append_byte(out, '?');
    return true;
  }
  ms_strbuild_append(out, name);
  for (uint32_t index = 0; index < type->args.len; index++) {
    ms_strbuild_append_text(out, index == 0 ? "[" : ", ");
    if (!fall_type_text(program, module, func, type->args.ptr[index], out)) {
      return false;
    }
  }
  if (type->args.len != 0) {
    ms_strbuild_append_byte(out, ']');
  }
  return true;
}

static bool fall_is_unit(const MsCheckProgram *program, const MsTypeRef *type) {
  if (type->kind != MS_TYPE_NAMED) {
    return false;
  }
  const MsSpan name = ms_names_span(program->names, type->name);
  if (ms_span_is_text(name, "Void")) {
    return true;
  }
  return ms_span_is_text(name, "Result") && type->args.len == 2 && type->args.ptr[0]->kind == MS_TYPE_NAMED &&
         ms_span_is_text(ms_names_span(program->names, type->args.ptr[0]->name), "Void");
}

/* ---- reachable-fallthrough pass ---- */

/* Whether control can reach the end of a statement: yes, no, or maybe (a call that may never return). */
typedef enum Reach { REACH_NO, REACH_MAYBE, REACH_YES } Reach;

typedef struct FallCtx {
  const MsCheckProgram *program;
  const MsFacts *facts; /* the types of the module's expressions */
} FallCtx;

typedef struct Flow {
  Reach reach;
  bool breaks; /* a `break` of the enclosing loop is reachable inside */
} Flow;

static Flow block_flow(const FallCtx *ctx, const MsStmts *body);
static Flow statement_flow(const FallCtx *ctx, const MsStmt *stmt);
static Flow expression_flow(const FallCtx *ctx, const MsExpr *expr);

static Reach join(Reach a, Reach b) {
  return a > b ? a : b;
}

/* One statement after another: a later statement is reached only while the earlier ones fall through. */
static Flow sequence(Flow before, Flow next) {
  if (before.reach == REACH_NO) {
    return before;
  }
  const Reach reach = next.reach == REACH_NO ? REACH_NO : (before.reach == REACH_MAYBE ? REACH_MAYBE : next.reach);
  return (Flow){.reach = reach, .breaks = before.breaks || next.breaks};
}

static Flow block_flow(const FallCtx *ctx, const MsStmts *body) {
  Flow flow = {.reach = REACH_YES};
  for (uint32_t index = 0; index < body->len; index++) {
    flow = sequence(flow, statement_flow(ctx, body->ptr[index]));
  }
  return flow;
}

static Flow arm_flow(const FallCtx *ctx, const MsArm *arm) {
  Flow flow = block_flow(ctx, &arm->body);
  if (arm->value != NULL) {
    flow = sequence(flow, expression_flow(ctx, arm->value));
  }
  return flow;
}

/* A match falls through when an arm does; one without arms never does. */
static Flow match_flow(const FallCtx *ctx, const MsExpr *match) {
  Flow flow = {.reach = REACH_NO};
  for (uint32_t index = 0; index < match->u.match.arms.len; index++) {
    const Flow arm = arm_flow(ctx, match->u.match.arms.ptr[index]);
    flow = (Flow){.reach = join(flow.reach, arm.reach), .breaks = flow.breaks || arm.breaks};
  }
  return flow;
}

/* A call falls through unless its type is Never; a call the checker could not type may be one that never
 * returns. */
static Reach call_reach(const FallCtx *ctx, const MsExpr *call) {
  const MsTy ty = ms_facts_type(ctx->facts, call->id);
  if (ty == MS_TY_NONE) {
    /* A callee that resolved to nothing is an unknown name: the call returns as far as the checker can tell. */
    const MsRef *callee = ms_facts_ref(ctx->facts, call->u.call.callee->id);
    return callee == NULL || callee->kind == MS_REF_NONE ? REACH_YES : REACH_MAYBE;
  }
  return ms_ty_is(&ctx->program->types, ty, MS_BUILTIN_Never) ? REACH_NO : REACH_YES;
}

/* A call whose receiver or argument never returns never runs, so what follows it is unreachable. */
static bool operand_never_returns(const FallCtx *ctx, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind == MS_E_MEMBER && expression_flow(ctx, callee->u.member.left).reach == REACH_NO) {
    return true;
  }
  for (uint32_t index = 0; index < call->u.call.args.len; index++) {
    if (expression_flow(ctx, call->u.call.args.ptr[index].value).reach == REACH_NO) {
      return true;
    }
  }
  return false;
}

static Flow expression_flow(const FallCtx *ctx, const MsExpr *expr) {
  if (expr->kind == MS_E_MATCH) {
    return match_flow(ctx, expr);
  }
  if (expr->kind != MS_E_CALL) {
    return (Flow){.reach = REACH_YES};
  }
  return (Flow){.reach = operand_never_returns(ctx, expr) ? REACH_NO : call_reach(ctx, expr)};
}

/* A value that is bound or assigned stops the path only when it is known to have type Never. */
static Flow value_flow(const FallCtx *ctx, const MsExpr *value) {
  const MsTy ty = ms_facts_type(ctx->facts, value->id);
  const bool never = ty != MS_TY_NONE && ms_ty_is(&ctx->program->types, ty, MS_BUILTIN_Never);
  /* a match whose every arm returns, or a call whose operand never returns, ends the path as well */
  const bool ends = !never && (value->kind == MS_E_MATCH || value->kind == MS_E_CALL) &&
                    expression_flow(ctx, value).reach == REACH_NO;
  return (Flow){.reach = never || ends ? REACH_NO : REACH_YES};
}

static Flow branch_flow(const FallCtx *ctx, const MsStmt *stmt) {
  if (stmt->u.branch.cond != NULL && expression_flow(ctx, stmt->u.branch.cond).reach == REACH_NO) {
    return (Flow){.reach = REACH_NO}; /* the condition never completes: neither branch runs */
  }
  const Flow then = block_flow(ctx, &stmt->u.branch.body);
  Flow other = {.reach = REACH_YES};
  if (stmt->u.branch.else_body.len != 0) {
    other = block_flow(ctx, &stmt->u.branch.else_body);
  }
  return (Flow){.reach = join(then.reach, other.reach), .breaks = then.breaks || other.breaks};
}

/* `while true` leaves only through a break; any other loop may run zero times. */
static Flow while_flow(const FallCtx *ctx, const MsStmt *stmt) {
  const Flow body = block_flow(ctx, &stmt->u.loop.body);
  const MsExpr *cond = stmt->u.loop.cond;
  const bool forever = cond->kind == MS_E_BOOL && cond->u.flag;
  /* A `break` in the condition (an arm of a match) belongs to the enclosing loop, not to this one. */
  return (Flow){.reach = !forever || body.breaks ? REACH_YES : REACH_NO, .breaks = expression_flow(ctx, cond).breaks};
}

static Flow statement_flow(const FallCtx *ctx, const MsStmt *stmt) {
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_RETURN:
  case MS_S_CONTINUE:
    return (Flow){.reach = REACH_NO};
  case MS_S_BREAK:
    return (Flow){.reach = REACH_NO, .breaks = true};
  case MS_S_CALL:
    return expression_flow(ctx, stmt->u.expr);
  case MS_S_IF:
    return branch_flow(ctx, stmt);
  case MS_S_WHILE:
    return while_flow(ctx, stmt);
  case MS_S_BIND:
    return value_flow(ctx, stmt->u.bind.value);
  case MS_S_ASSIGN:
    return value_flow(ctx, stmt->u.assign.value);
  case MS_S_FOR:
    return (Flow){.reach = REACH_YES};
  }
  return (Flow){.reach = REACH_YES};
}

static void fall_report(MsCheckProgram *program, uint32_t module, MsPos pos, MsStrBuild *type) {
  const MsSpan span = ms_strbuild_span(type);
  ms_check_reportf(program, module, pos, MS_CHECK_TYPE,
                   "reachable fallthrough in function returning %S; end every path with 'return <%S>' (or make the last branch return)",
                   span, span);
  program->diagnostics.ptr[program->diagnostics.len - 1].ends_decl = true;
}

static void fall_check_function(MsCheckProgram *program, uint32_t module, const MsFunc *func, MsPos pos) {
  if (func->external || func->result == NULL || fall_is_unit(program, func->result)) {
    return;
  }
  const FallCtx ctx = {.program = program, .facts = &program->modules.ptr[module].facts};
  if (block_flow(&ctx, &func->body).reach != REACH_YES) {
    return;
  }
  MsStrBuild type = ms_strbuild_new();
  if (fall_type_text(program, module, func, func->result, &type)) {
    fall_report(program, module, pos, &type);
  }
  ms_strbuild_free(&type);
}

void ms_check_fallthrough(MsCheckProgram *program, uint32_t module, const MsDecl *decl) {
  if (!ms_check_is_user_module(program, module)) {
    return;
  }
  if (decl->kind == MS_D_FN) {
    fall_check_function(program, module, &decl->u.fn, decl->pos);
  }
  /* A block whose receiver names no type of the program was rejected whole: its methods are not checked. */
  const MsSymbolId *receiver = decl->kind == MS_D_IMPL && decl->u.impl.receiver != NULL
                                   ? ms_scope_get(&program->modules.ptr[module].scope, decl->u.impl.receiver->name)
                                   : NULL;
  const bool methods = decl->kind == MS_D_IMPL && (receiver != NULL || !ms_check_is_user_module(program, module));
  for (uint32_t index = 0; methods && index < decl->u.impl.methods.len; index++) {
    const MsMethod *method = decl->u.impl.methods.ptr[index];
    fall_check_function(program, module, &method->func, method->pos);
  }
}

/* ---- return-statement pass ---- */

typedef struct Returns {
  MsCheckProgram *program;
  uint32_t module;
  const MsFunc *func;
} Returns;

static void returns_walk_stmts(Returns *pass, MsStmts body);

static void report_bare(Returns *pass, const MsStmt *stmt) {
  if (fall_is_unit(pass->program, pass->func->result)) {
    return;
  }
  MsStrBuild type = ms_strbuild_new();
  if (fall_type_text(pass->program, pass->module, pass->func, pass->func->result, &type)) {
    const MsTypeRef *result = pass->func->result;
    const bool is_result = ms_span_is_text(ms_names_span(pass->program->names, result->name), "Result");
    ms_check_reportf(pass->program, pass->module, stmt->pos, MS_CHECK_TYPE,
                     "bare return requires Void or Void!; this function returns %S, so write %s",
                     ms_strbuild_span(&type),
                     is_result ? "'return ok(value)' for success or 'return error(e)' for failure" : "'return <value>'");
  }
  ms_strbuild_free(&type);
}

/* The arms of a match used as a statement or as a value hold statements that can return. */
static void returns_walk_expr(Returns *pass, const MsExpr *expr) {
  if (expr == NULL || expr->kind != MS_E_MATCH) {
    return;
  }
  for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
    returns_walk_stmts(pass, expr->u.match.arms.ptr[index]->body);
  }
}

static void returns_walk_stmt(Returns *pass, const MsStmt *stmt) {
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_RETURN:
    if (stmt->u.expr == NULL) {
      report_bare(pass, stmt);
    }
    returns_walk_expr(pass, stmt->u.expr);
    return;
  case MS_S_CALL:
    returns_walk_expr(pass, stmt->u.expr);
    return;
  case MS_S_BIND:
    returns_walk_expr(pass, stmt->u.bind.value);
    return;
  case MS_S_IF:
    returns_walk_stmts(pass, stmt->u.branch.body);
    returns_walk_stmts(pass, stmt->u.branch.else_body);
    return;
  case MS_S_WHILE:
    returns_walk_stmts(pass, stmt->u.loop.body);
    return;
  case MS_S_FOR:
    returns_walk_stmts(pass, stmt->u.each.body);
    return;
  case MS_S_ASSIGN:
  case MS_S_BREAK:
  case MS_S_CONTINUE:
    return;
  }
}

static void returns_walk_stmts(Returns *pass, MsStmts body) {
  for (uint32_t index = 0; index < body.len; index++) {
    returns_walk_stmt(pass, body.ptr[index]);
  }
}

static void returns_walk_function(Returns *pass, const MsFunc *func) {
  if (func->external || func->result == NULL) {
    return;
  }
  pass->func = func;
  returns_walk_stmts(pass, func->body);
}

void ms_check_returns(MsCheckProgram *program, uint32_t module) {
  Returns pass = {.program = program, .module = module};
  const MsModule *tree = program->modules.ptr[module].tree;
  for (uint32_t index = 0; index < tree->ndecls; index++) {
    const MsDecl *decl = tree->decls[index];
    if (decl->kind == MS_D_FN) {
      returns_walk_function(&pass, &decl->u.fn);
    }
  }
}
