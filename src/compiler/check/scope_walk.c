/* compiler/check/scope_walk.c: lexical scope walk (for own/ and lsp/), unknown-binding hints, and statement flow. */
#include "compiler/check/scope_walk.h"
#include "abi/prelude.h"
#include "base/alloc.h"
#include "compiler/check/body.h"

/* ---- shared scope-keeping walk ---- */

typedef struct Walk {
  const MsScopeVisitor *visitor;
  MsBindingList scope;
  MsScopeSite site;
  MsName self;
  uint32_t depth;
} Walk;

static void walk_stmts(Walk *pass, MsStmts body);
static void walk_expr(Walk *pass, const MsExpr *expr);

static void set_kind(Walk *pass, MsBindingKind kind) { pass->scope.ptr[pass->scope.len - 1].kind = kind; }

static void declare(Walk *pass, MsName name, MsPos decl, bool mutable_, MsBindingOrigin origin, MsNode node) {
  const MsBinding binding = {.node = node, .name = name, .decl = decl, .mutable_ = mutable_, .origin = origin, .depth = pass->depth};
  ms_binding_list_push(&pass->scope, binding);
  if (pass->visitor->declared != NULL) pass->visitor->declared(pass->visitor->context, &binding, &pass->scope);
}

void ms_binding_list_push(MsBindingList *list, MsBinding binding) {
  uint32_t *latest = ms_name_index_slot(&list->latest, binding.name);
  binding.shadowed = *latest;
  ms_list_push((MsList *)(void *)list, sizeof binding, &binding);
  *latest = (uint32_t)list->len;
}

static void ms_binding_list_truncate(MsBindingList *list, size_t len) {
  while (list->len > len) {
    const MsBinding *top = &list->ptr[--list->len];
    list->latest.at[top->name] = top->shadowed;
  }
}

void ms_binding_list_free(MsBindingList *list) {
  ms_list_free((MsList *)(void *)list);
  ms_free(list->latest.at);
  *list = (MsBindingList){0};
}

const MsBinding *ms_scope_lookup(const MsBindingList *scope, MsName name) {
  return name < scope->latest.len && scope->latest.at[name] != 0 ? &scope->ptr[scope->latest.at[name] - 1] : NULL;
}

static void declare_pattern(Walk *pass, const MsPattern *pattern, bool mutable_, MsBindingOrigin origin) {
  switch ((MsPatternKind)pattern->kind) {
  case MS_P_NAME: declare(pass, pattern->u.name, pattern->pos, mutable_, origin, pattern->id); return;
  case MS_P_LIST: for (uint32_t i = 0; i < pattern->u.list.len; i++) declare_pattern(pass, pattern->u.list.ptr[i], mutable_, origin); return;
  case MS_P_TYPE: for (uint32_t i = 0; i < pattern->u.fields.len; i++) declare_pattern(pass, pattern->u.fields.ptr[i].pattern, mutable_, origin); return;
  }
}

static void declare_params(Walk *pass, MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    const MsParam *p = params.ptr[i];
    if (p->def != NULL) walk_expr(pass, p->def);
    declare(pass, p->name, p->pos, p->is_mutable, MS_BIND_OTHER, 0);
    set_kind(pass, p->moving ? MS_BK_OWNED_PARAM : MS_BK_PARAM);
  }
}

static void walk_lambda(Walk *pass, const MsExpr *expr) {
  const size_t mark = pass->scope.len, outer_scope = pass->site.lambda_scope;
  const MsExpr *const outer = pass->site.lambda;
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

static void walk_match(Walk *pass, const MsExpr *expr) {
  walk_expr(pass, expr->u.match.scrutinee);
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    const size_t mark = pass->scope.len;
    pass->depth++;
    for (uint32_t at = 0; at < arm->bindings.len; at++) {
      declare(pass, arm->bindings.ptr[at].name, arm->bindings.ptr[at].pos, false, MS_BIND_PAYLOAD, arm->bindings.ptr[at].id);
    }
    walk_stmts(pass, arm->body);
    if (arm->value != NULL) walk_expr(pass, arm->value);
    pass->depth--;
    ms_binding_list_truncate(&pass->scope, mark);
  }
}

static void walk_expr(Walk *pass, const MsExpr *expr) {
  if (pass->visitor->expr != NULL) pass->visitor->expr(pass->visitor->context, expr, &pass->scope, &pass->site);
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: return;
  case MS_E_NAME: if (pass->visitor->name != NULL) pass->visitor->name(pass->visitor->context, expr, &pass->scope, &pass->site); return;
  case MS_E_TEXT:
    for (uint32_t i = 0; i < expr->u.text.len; i++) if (expr->u.text.ptr[i].expr != NULL) walk_expr(pass, expr->u.text.ptr[i].expr);
    return;
  case MS_E_MEMBER: walk_expr(pass, expr->u.member.left); return;
  case MS_E_APPLY:
    if (expr->u.apply.types.len != 1 || expr->u.apply.types.ptr[0]->kind != MS_TYPE_ARRAY) walk_expr(pass, expr->u.apply.left);
    if (expr->u.apply.value != NULL) walk_expr(pass, expr->u.apply.value);
    return;
  case MS_E_INDEX: case MS_E_BINARY: walk_expr(pass, expr->u.bin.left); walk_expr(pass, expr->u.bin.right); return;
  case MS_E_PROBE: case MS_E_UNARY: walk_expr(pass, expr->u.bin.left); return;
  case MS_E_LIST: for (uint32_t i = 0; i < expr->u.list.len; i++) walk_expr(pass, expr->u.list.ptr[i]); return;
  case MS_E_MAP:
    for (uint32_t i = 0; i < expr->u.map.len; i++) { walk_expr(pass, expr->u.map.ptr[i].key); walk_expr(pass, expr->u.map.ptr[i].value); }
    return;
  case MS_E_LAMBDA: walk_lambda(pass, expr); return;
  case MS_E_CALL:
    walk_expr(pass, expr->u.call.callee);
    for (uint32_t i = 0; i < expr->u.call.args.len; i++) walk_expr(pass, expr->u.call.args.ptr[i].value);
    return;
  case MS_E_MATCH: walk_match(pass, expr); return;
  }
}

static void walk_scoped(Walk *pass, MsStmts body) {
  const size_t mark = pass->scope.len;
  pass->depth++;
  walk_stmts(pass, body);
  pass->depth--;
  ms_binding_list_truncate(&pass->scope, mark);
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
      if (pass->visitor->store != NULL) pass->visitor->store(pass->visitor->context, stmt, &pass->scope, &pass->site);
    } else if (pass->visitor->assign != NULL) {
      pass->visitor->assign(pass->visitor->context, stmt, &pass->scope, &pass->site);
    }
    walk_expr(pass, stmt->u.assign.value);
    return;
  case MS_S_CALL: walk_expr(pass, stmt->u.expr); return;
  case MS_S_RETURN: if (stmt->u.expr != NULL) walk_expr(pass, stmt->u.expr); return;
  case MS_S_BREAK: case MS_S_CONTINUE: return;
  case MS_S_IF: {
    walk_expr(pass, stmt->u.branch.cond);
    const size_t mark = pass->scope.len;
    if (stmt->u.branch.binding != NULL) {
      pass->depth++;
      declare_pattern(pass, stmt->u.branch.binding, stmt->u.branch.is_mutable, MS_BIND_NARROWED);
      pass->depth--;
    }
    walk_scoped(pass, stmt->u.branch.body);
    ms_binding_list_truncate(&pass->scope, mark);
    walk_scoped(pass, stmt->u.branch.else_body);
    return;
  }
  case MS_S_WHILE: walk_expr(pass, stmt->u.loop.cond); walk_scoped(pass, stmt->u.loop.body); return;
  case MS_S_FOR: {
    walk_expr(pass, stmt->u.each.iter);
    const size_t mark = pass->scope.len;
    pass->depth++;
    declare(pass, stmt->u.each.name, stmt->pos, false, MS_BIND_OTHER, 0);
    pass->depth--;
    set_kind(pass, MS_BK_LOOP);
    walk_scoped(pass, stmt->u.each.body);
    ms_binding_list_truncate(&pass->scope, mark);
    return;
  }
  }
}

static void walk_stmts(Walk *pass, MsStmts body) {
  for (uint32_t i = 0; i < body.len; i++) walk_stmt(pass, body.ptr[i]);
}

static void walk_callable(Walk *pass, const MsFunc *func, const MsMethod *method) {
  const size_t mark = pass->scope.len;
  if (method != NULL) {
    declare(pass, pass->self, method->pos, method->mutating, MS_BIND_OTHER, 0);
    set_kind(pass, method->consuming ? MS_BK_OWNED_PARAM : MS_BK_SELF);
  }
  declare_params(pass, func->params);
  walk_stmts(pass, func->body);
  ms_binding_list_truncate(&pass->scope, mark);
}

static void walk_methods(Walk *pass, MsMethod *const *methods, uint32_t count) {
  for (uint32_t i = 0; i < count; i++) walk_callable(pass, &methods[i]->func, methods[i]);
}

static void walk_decl(Walk *pass, const MsDecl *decl) {
  pass->site.decl = decl;
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN: walk_callable(pass, &decl->u.fn, NULL); return;
  case MS_D_CONST: walk_expr(pass, decl->u.konst.value); return;
  case MS_D_TEST: walk_scoped(pass, decl->u.test.body); return;
  case MS_D_IMPL: pass->site.impl = decl; walk_methods(pass, decl->u.impl.methods.ptr, decl->u.impl.methods.len); pass->site.impl = NULL; return;
  case MS_D_INTERFACE: walk_methods(pass, decl->u.iface.methods.ptr, decl->u.iface.methods.len); return;
  case MS_D_TYPE: {
    const size_t mark = pass->scope.len;
    for (uint32_t i = 0; i < decl->u.type.fields.len; i++) {
      const MsParam *field = decl->u.type.fields.ptr[i];
      if (field->def != NULL) walk_expr(pass, field->def);
      declare(pass, field->name, field->pos, true, MS_BIND_OTHER, 0);
    }
    ms_binding_list_truncate(&pass->scope, mark);
    return;
  }
  case MS_D_ENUM: case MS_D_ALIAS: return;
  }
}

void ms_scope_walk_module(MsCheckProgram *program, uint32_t module, const MsScopeVisitor *visitor) {
  const MsModule *tree = program->modules.ptr[module].tree;
  Walk pass = {.visitor = visitor, .self = ms_names_intern(program->names, ms_span_of_text("self")),
               .scope.latest = ms_name_index_take(program)};
  for (uint32_t i = 0; i < tree->ndecls; i++) walk_decl(&pass, tree->decls[i]);
  ms_binding_list_truncate(&pass.scope, 0);
  ms_name_index_give(program, &pass.scope.latest);
  ms_binding_list_free(&pass.scope);
}

/* ---- unknown-binding habit hints & suggestions ---- */

typedef struct Habit { const char *names[10]; const char *text, *edit; } Habit;
static const Habit HABITS[] = {
    {{"range"}, "there is no range function: write start..end for the integers from start up to but excluding end, or range_by from \"@std/collections/collections.ms\" for a stepped list", NULL},
    {{"nil", "none", "None", "undefined"}, "Manuscript writes absence as null: a nullable `T?` is a `T` or null, and a present value is just the value, which converts where a nullable is expected", "null"},
    {{"Some"}, "there is no Some: a plain value converts where a nullable is expected, so pass it directly", NULL},
    {{"Ok"}, "write the lowercase ok(value) for a successful Result", "ok"},
    {{"Err", "err", "Error"}, "write error(Error(\"...\")) for a failed Result", "error"},
    {{"True"}, "booleans are lowercase: write true and false", "true"},
    {{"False"}, "booleans are lowercase: write true and false", "false"},
    {{"len"}, "there is no {}() function: call the length member, e.g. xs.length() (String length is bytes; scalar_length counts scalars)", NULL},
    {{"str", "toString", "repr", "sprintf"}, "to make text, interpolate: f\"{value}\", or call value.to_string()", NULL},
    {{"int", "parseInt", "atoi", "Number", "parse_int"}, "parse text with text.parse_int(), which returns Int?; Float has truncate_to_int()", NULL},
    {{"float", "parseFloat", "parse_float"}, "parse text with text.parse_float(), which returns Float?; an Int converts with value.to_float()", NULL},
    {{"Object", "Array", "dict", "list"}, "use the prelude List[T] and Map[K, V] types without imports; read a Map with m.keys(), m.values() or m.entries()", NULL},
    {{"Math", "math"}, "the math functions (floor, sqrt, pow, ...) are in \"@std/math/math.ms\": import floor from \"@std/math/math.ms\"", NULL},
    {{"console", "System", "fmt", "os", "println", "printf", "puts", "echo"}, "there is no {}: use print(value), which writes any value and a newline; for write errors or bytes import stdout from \"@std/io/io.ms\" and call stdout().write(\"text\\n\")", NULL},
    {{"spawn", "Promise", "Future", "Thread", "thread", "setTimeout", "setInterval"}, "there is no free {}: start concurrent work with promise(() => ...) from \"@std/concurrency/promise.ms\" and call wait() on the returned Promise", NULL},
};

static void append_template(MsStrBuild *out, const char *text, MsSpan name) {
  for (const char *at = text; *at != '\0'; at++) {
    if (at[0] == '{' && at[1] == '}') { ms_strbuild_append(out, name); at++; } else ms_strbuild_append_byte(out, (uint8_t)*at);
  }
}

static bool name_habit(MsSpan name, MsStrBuild *hint, const char **edit) {
  for (size_t i = 0; i < MS_COUNT_OF(HABITS); i++) {
    for (size_t j = 0; j < MS_COUNT_OF(HABITS[i].names) && HABITS[i].names[j] != NULL; j++) {
      if (ms_span_is_text(name, HABITS[i].names[j])) { append_template(hint, HABITS[i].text, name); *edit = HABITS[i].edit; return true; }
    }
  }
  return false;
}

typedef struct Hint { MsStrBuild text, near_edit, statement; const char *edit; bool near, import; } Hint;

static bool keyword_hint(MsSpan name, bool has_self, Hint *hint) {
  if (ms_span_is_text(name, "this")) {
    ms_strbuild_append_text(&hint->text, has_self ? "; the receiver in a method is 'self'; write self instead of this"
                                                  : "; there is no 'this'; inside a method the receiver is 'self'");
    hint->edit = has_self ? "self" : NULL;
    return true;
  }
  if (ms_span_is_text(name, "pass")) {
    ms_strbuild_append_text(&hint->text, "; 'pass' is not a keyword, so write 'void' for an empty block or match arm");
    return true;
  }
  return false;
}

static void collect_value_names(const Body *body, MsSpanList *names) {
  const MsCheckProgram *program = body->program;
  for (size_t i = 0; i < body->locals.len; i++) {
    if (!body->locals.ptr[i].rejected) ms_span_list_push(names, ms_names_span(program->names, body->locals.ptr[i].name));
  }
  const MsModuleInfo *info = &program->modules.ptr[body->module];
  size_t cur = 0;
  MsName key = 0;
  MsSymbolId *id = NULL;
  while (ms_scope_next(&info->scope, &cur, &key, &id)) {
    if (program->symbols.ptr[*id].kind == MS_SYMBOL_FN) ms_span_list_push(names, ms_names_span(program->names, key));
  }
  cur = 0;
  while (ms_scope_next(&info->imports, &cur, &key, &id)) {
    if (*id != 0 && program->symbols.ptr[*id].kind == MS_SYMBOL_FN) ms_span_list_push(names, ms_names_span(program->names, key));
  }
  ms_span_list_push(names, ms_span_of_text("print"));
  ms_span_list_push(names, ms_span_of_text("ok_or"));
}

static bool always_known(MsSpan text) {
  static const char *const SPECIAL[] = {"..", "_", "self", "fixture", "print", "ok_or", "__LINE__", "__FILE__"};
  for (size_t i = 0; i < MS_COUNT_OF(SPECIAL); i++) if (ms_span_is_text(text, SPECIAL[i])) return true;
  return ms_is_prelude_type(text) || ms_builtin_primitive(text) != MS_BUILTIN_NONE;
}

void body_report_unknown_binding(Body *body, MsPos pos, MsName name, bool allow_special) {
  MsCheckProgram *program = body->program;
  const MsSpan text = ms_names_span(program->names, name);
  if (body->quiet || (allow_special && (always_known(text) || (body->self_ty != MS_TY_NONE && ms_span_is_text(text, "Self")))) ||
      ms_check_imported_from_missing(program, body->module, name)) {
    return;
  }
  for (size_t i = 0; i < program->diagnostics.len; i++) {
    const MsCheckDiag *d = &program->diagnostics.ptr[i];
    if (d->module == body->module && d->pos.offset == pos.offset && ms_check_is_resolution(d->phase)) return;
  }
  Hint hint = {.text = ms_strbuild_new(), .near_edit = ms_strbuild_new(), .statement = ms_strbuild_new()};
  const bool has_self = body->self_ty != MS_TY_NONE;
  MsStrBuild habit = ms_strbuild_new();
  if (keyword_hint(text, has_self, &hint)) {
  } else if (name_habit(text, &habit, &hint.edit)) {
    ms_check_appendf(program, &hint.text, "; %S", ms_strbuild_span(&habit));
  } else {
    MsStrBuild module_path = ms_strbuild_new();
    MsTy fty = MS_TY_NONE;
    uint32_t fi = 0;
    if (has_self && body_field(body, body->self_ty, name, &fty, &fi)) {
      ms_strbuild_printf(&hint.text, "; %.*s is a field of this method's receiver, so write self.%.*s",
                         (int)text.len, (const char *)text.ptr, (int)text.len, (const char *)text.ptr);
      ms_strbuild_append_text(&hint.near_edit, "self.");
      ms_strbuild_append(&hint.near_edit, text);
      hint.near = true;
    } else if (ms_std_exporter(program, text, false, &module_path)) {
      ms_check_appendf(program, &hint.text, "; add: import %S from \"%S\"", text, ms_strbuild_span(&module_path));
      hint.import = true;
      ms_check_appendf(program, &hint.statement, "import %S from \"%S\"\n", text, ms_strbuild_span(&module_path));
    } else {
      MsSpanList candidates = {0};
      MsSpan near_name = {0};
      collect_value_names(body, &candidates);
      if (ms_suggest_closest(text, &candidates, &near_name)) {
        ms_check_appendf(program, &hint.text, "; did you mean '%S'?", near_name);
        ms_strbuild_append(&hint.near_edit, near_name);
        hint.near = true;
      } else {
        ms_check_appendf(program, &hint.text, "; declare it with '%S := ...' before use, define 'fn %S(...) T { ... }', or import it from a module", text, text);
      }
      ms_span_list_free(&candidates);
    }
    ms_strbuild_free(&module_path);
  }
  ms_strbuild_free(&habit);
  ms_check_reportf(program, body->module, pos, MS_CODE(2001, 1), "unknown binding %S%S", text, ms_strbuild_span(&hint.text));
  const MsPos end = {.offset = pos.offset + (uint32_t)text.len, .line = pos.line, .column = pos.column + (uint32_t)text.len};
  if (hint.edit != NULL) ms_check_attach_fix(program, pos, end, ms_string_from_span(ms_span_of_text(hint.edit)));
  else if (hint.near) ms_check_attach_fix(program, pos, end, ms_string_from_span(ms_strbuild_span(&hint.near_edit)));
  else if (hint.import) ms_check_attach_fix(program, (MsPos){0, 1, 1}, (MsPos){0, 1, 1}, ms_string_from_span(ms_strbuild_span(&hint.statement)));
  ms_strbuild_free(&hint.text);
  ms_strbuild_free(&hint.near_edit);
  ms_strbuild_free(&hint.statement);
}

/* ---- how statements leave: shared by the fallthrough check and the unreachable-statement lint ---- */

typedef struct ExprFlow { bool no_return, breaks, unsure; } ExprFlow;
typedef struct FallCtx { const MsCheckProgram *program; const MsFacts *facts; } FallCtx;

static ExprFlow expr_flow(const FallCtx *ctx, const MsExpr *expr);
static MsFlow stmt_flow(const FallCtx *ctx, const MsStmt *stmt);

static ExprFlow either(ExprFlow a, ExprFlow b) {
  return (ExprFlow){.no_return = a.no_return || b.no_return, .breaks = a.breaks || b.breaks, .unsure = a.unsure};
}

static MsFlow block_flow(const FallCtx *ctx, MsStmts body) {
  MsFlow flow = {.falls = true};
  for (uint32_t i = 0; i < body.len && flow.falls; i++) {
    const MsFlow next = stmt_flow(ctx, body.ptr[i]);
    flow = (MsFlow){.falls = next.falls, .breaks = flow.breaks || next.breaks, .unsure = next.falls && (flow.unsure || next.unsure)};
  }
  return flow;
}

static MsFlow join_flow(MsFlow a, MsFlow b) {
  const bool sure = (a.falls && !a.unsure) || (b.falls && !b.unsure);
  return (MsFlow){.falls = a.falls || b.falls, .breaks = a.breaks || b.breaks, .unsure = !sure && (a.falls || b.falls)};
}

static ExprFlow match_flow(const FallCtx *ctx, const MsExpr *match) {
  const ExprFlow scrutinee = expr_flow(ctx, match->u.match.scrutinee);
  MsFlow arms = {0};
  for (uint32_t i = 0; i < match->u.match.arms.len; i++) {
    const MsArm *arm = match->u.match.arms.ptr[i];
    MsFlow path = block_flow(ctx, arm->body);
    if (arm->value != NULL && path.falls) {
      const ExprFlow value = expr_flow(ctx, arm->value);
      path = (MsFlow){.falls = !value.no_return, .breaks = path.breaks || value.breaks,
                      .unsure = !value.no_return && (path.unsure || value.unsure)};
    }
    arms = join_flow(arms, path);
  }
  return (ExprFlow){.no_return = scrutinee.no_return || !arms.falls,
                    .breaks = scrutinee.breaks || (!scrutinee.no_return && arms.breaks),
                    .unsure = !scrutinee.no_return && arms.unsure};
}

static ExprFlow expr_flow(const FallCtx *ctx, const MsExpr *expr) {
  const MsTy ty = ms_facts_type(ctx->facts, expr->id);
  ExprFlow flow = {.no_return = ty != MS_TY_NONE && ms_ty_is(&ctx->program->types, ty, MS_BUILTIN_Never)};
  switch ((MsExprKind)expr->kind) {
  case MS_E_TEXT:
    for (uint32_t i = 0; i < expr->u.text.len; i++) {
      if (expr->u.text.ptr[i].expr != NULL) flow = either(flow, expr_flow(ctx, expr->u.text.ptr[i].expr));
    }
    break;
  case MS_E_MEMBER: flow = either(flow, expr_flow(ctx, expr->u.member.left)); break;
  case MS_E_APPLY: flow = either(flow, expr_flow(ctx, expr->u.apply.left)); break;
  case MS_E_INDEX: flow = either(flow, either(expr_flow(ctx, expr->u.bin.left), expr_flow(ctx, expr->u.bin.right))); break;
  case MS_E_PROBE: case MS_E_UNARY: flow = either(flow, expr_flow(ctx, expr->u.bin.left)); break;
  case MS_E_LIST:
    for (uint32_t i = 0; i < expr->u.list.len; i++) flow = either(flow, expr_flow(ctx, expr->u.list.ptr[i]));
    break;
  case MS_E_MAP:
    for (uint32_t i = 0; i < expr->u.map.len; i++) {
      flow = either(flow, either(expr_flow(ctx, expr->u.map.ptr[i].key), expr_flow(ctx, expr->u.map.ptr[i].value)));
    }
    break;
  case MS_E_BINARY: {
    const bool logical = expr->op == MS_B_AND || expr->op == MS_B_OR;
    const ExprFlow left = expr_flow(ctx, expr->u.bin.left), right = expr_flow(ctx, expr->u.bin.right);
    flow.no_return = flow.no_return || left.no_return || (!logical && right.no_return);
    flow.breaks = flow.breaks || left.breaks || right.breaks;
    break;
  }
  case MS_E_CALL: {
    const MsRef *callee = ty == MS_TY_NONE ? ms_facts_ref(ctx->facts, expr->u.call.callee->id) : NULL;
    flow = either(flow, expr_flow(ctx, expr->u.call.callee));
    for (uint32_t i = 0; i < expr->u.call.args.len; i++) flow = either(flow, expr_flow(ctx, expr->u.call.args.ptr[i].value));
    flow.unsure = !flow.no_return && callee != NULL && callee->kind != MS_REF_NONE;
    break;
  }
  case MS_E_MATCH: flow = match_flow(ctx, expr); break;
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: case MS_E_NAME: case MS_E_LAMBDA: break;
  }
  return flow;
}

static MsFlow value_flow(ExprFlow flow) { return (MsFlow){.falls = !flow.no_return, .breaks = flow.breaks}; }

static MsFlow stmt_flow(const FallCtx *ctx, const MsStmt *stmt) {
  switch ((MsStmtKind)stmt->kind) {
  case MS_S_BIND: return value_flow(expr_flow(ctx, stmt->u.bind.value));
  case MS_S_ASSIGN: {
    ExprFlow flow = expr_flow(ctx, stmt->u.assign.value);
    if (stmt->u.assign.member_target) flow = either(flow, expr_flow(ctx, stmt->u.assign.target));
    return value_flow(flow);
  }
  case MS_S_CALL: {
    const ExprFlow flow = expr_flow(ctx, stmt->u.expr);
    return (MsFlow){.falls = !flow.no_return, .breaks = flow.breaks, .unsure = flow.unsure};
  }
  case MS_S_RETURN: return (MsFlow){.breaks = stmt->u.expr != NULL && expr_flow(ctx, stmt->u.expr).breaks};
  case MS_S_BREAK: return (MsFlow){.breaks = true};
  case MS_S_CONTINUE: return (MsFlow){0};
  case MS_S_IF: {
    const ExprFlow cond = expr_flow(ctx, stmt->u.branch.cond);
    const MsFlow then = block_flow(ctx, stmt->u.branch.body);
    const MsFlow paths = join_flow(then, stmt->u.branch.else_body.len != 0 ? block_flow(ctx, stmt->u.branch.else_body) : (MsFlow){.falls = true});
    return (MsFlow){.falls = !cond.no_return && paths.falls, .breaks = cond.breaks || (!cond.no_return && paths.breaks),
                    .unsure = !cond.no_return && paths.unsure};
  }
  case MS_S_WHILE: {
    const ExprFlow cond = expr_flow(ctx, stmt->u.loop.cond);
    const MsFlow body = block_flow(ctx, stmt->u.loop.body);
    const bool forever = stmt->u.loop.cond->kind == MS_E_BOOL && stmt->u.loop.cond->u.flag;
    return (MsFlow){.falls = !cond.no_return && (!forever || body.breaks), .breaks = cond.breaks};
  }
  case MS_S_FOR: return value_flow(expr_flow(ctx, stmt->u.each.iter));
  }
  return (MsFlow){.falls = true};
}

MsFlow ms_check_stmt_flow(const MsCheckProgram *program, const MsFacts *facts, const MsStmt *stmt) {
  return stmt_flow(&(FallCtx){.program = program, .facts = facts}, stmt);
}

void ms_check_fallthrough_body(MsCheckProgram *program, uint32_t module, const MsFunc *func, MsPos pos, MsTy result) {
  if (!ms_check_is_user_module(program, module) || func->external || result == MS_TY_NONE ||
      ms_ty_has_invalid(&program->types, result)) {
    return;
  }
  const MsTyTable *types = &program->types;
  const MsTy ok = ms_ty_unwrap_result(types, result);
  if (ms_ty_is(types, result, MS_BUILTIN_Void) || (ok != MS_TY_NONE && ms_ty_is(types, ok, MS_BUILTIN_Void))) return;
  const FallCtx ctx = {.program = program, .facts = &program->modules.ptr[module].facts};
  const MsFlow end = block_flow(&ctx, func->body);
  if (!end.falls || end.unsure) return;
  ms_check_reportf(program, module, pos, MS_CODE(3000, 6),
                   "reachable fallthrough in function returning %T; end every path with 'return <%T>' (or make the last branch return)",
                   result, result);
}
