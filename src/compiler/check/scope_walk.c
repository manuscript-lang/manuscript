/* compiler/check/scope_walk.c: scope walk, unknown-name, mutability, shadowing, fallthrough, and return passes. */
#include "compiler/check/scope_walk.h"
#include "abi/prelude.h"
#include "base/alloc.h"
#include "compiler/check/check_internal.h"

/* ---- shared scope-keeping walk ---- */

typedef struct Walk {
  const MsScopeVisitor *visitor;
  MsBindingList scope;
  MsScopeSite site;
  MsName self;
  uint32_t depth, anchor;
} Walk;

static void walk_stmts(Walk *pass, MsStmts body);
static void walk_expr(Walk *pass, const MsExpr *expr);
static bool unknown_callee(const Walk *pass, const MsExpr *callee);

static void set_kind(Walk *pass, MsBindingKind kind) { pass->scope.ptr[pass->scope.len - 1].kind = kind; }

static void declare(Walk *pass, MsName name, MsPos decl, bool mutable_, MsBindingOrigin origin, MsNode node) {
  const MsBinding binding = {.node = node, .name = name, .decl = decl, .mutable_ = mutable_, .origin = origin, .depth = pass->depth, .anchor = pass->anchor};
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
    if (pass->visitor->invalid_param != NULL && pass->visitor->invalid_param(pass->visitor->context, p)) {
      pass->scope.ptr[pass->scope.len - 1].invalid = true;
    }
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

static bool scrutinee_invalid(const Walk *pass, const MsExpr *scrutinee) {
  if (scrutinee->kind == MS_E_CALL) return unknown_callee(pass, scrutinee->u.call.callee);
  if (scrutinee->kind != MS_E_NAME) return false;
  const MsBinding *b = ms_scope_lookup(&pass->scope, scrutinee->u.sym);
  return b != NULL && b->invalid;
}

static void walk_match(Walk *pass, const MsExpr *expr) {
  walk_expr(pass, expr->u.match.scrutinee);
  if (scrutinee_invalid(pass, expr->u.match.scrutinee)) return;
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    const size_t mark = pass->scope.len;
    pass->depth++;
    const bool variant = arm->bare && arm->bindings.len == 1 && pass->visitor->variant_name != NULL &&
                         pass->visitor->variant_name(pass->visitor->context, arm->bindings.ptr[0].name);
    for (uint32_t at = 0; !variant && at < arm->bindings.len; at++) {
      declare(pass, arm->bindings.ptr[at].name, arm->bindings.ptr[at].pos, false, MS_BIND_PAYLOAD, 0);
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
    /* `Array[T, N]` is a type written in an expression (the callee of `Array[T, N](fill: v)`), not a binding. */
    if (expr->u.apply.types.len != 1 || expr->u.apply.types.ptr[0]->kind != MS_TYPE_ARRAY) walk_expr(pass, expr->u.apply.left);
    if (expr->u.apply.value != NULL) {
      pass->site.type_reading = expr->u.apply.value->kind == MS_E_NAME;
      walk_expr(pass, expr->u.apply.value);
      pass->site.type_reading = false;
    }
    return;
  case MS_E_INDEX: case MS_E_BINARY: walk_expr(pass, expr->u.bin.left); walk_expr(pass, expr->u.bin.right); return;
  case MS_E_PROBE: case MS_E_UNARY: walk_expr(pass, expr->u.bin.left); return;
  case MS_E_LIST: for (uint32_t i = 0; i < expr->u.list.len; i++) walk_expr(pass, expr->u.list.ptr[i]); return;
  case MS_E_MAP:
    for (uint32_t i = 0; i < expr->u.map.len; i++) { walk_expr(pass, expr->u.map.ptr[i].key); walk_expr(pass, expr->u.map.ptr[i].value); }
    return;
  case MS_E_LAMBDA: {
    const bool outer = pass->site.in_constant_call;
    pass->site.in_constant_call = pass->site.in_constant;
    walk_lambda(pass, expr);
    pass->site.in_constant_call = outer;
    return;
  }
  case MS_E_CALL: {
    const bool outer = pass->site.in_constant_call;
    pass->site.in_constant_call = pass->site.in_constant;
    walk_expr(pass, expr->u.call.callee);
    if (!unknown_callee(pass, expr->u.call.callee)) {
      for (uint32_t i = 0; i < expr->u.call.args.len; i++) walk_expr(pass, expr->u.call.args.ptr[i].value);
    }
    pass->site.in_constant_call = outer;
    return;
  }
  case MS_E_MATCH: walk_match(pass, expr); return;
  }
}

static bool unknown_callee(const Walk *pass, const MsExpr *callee) {
  if (pass->visitor->unknown == NULL) return false;
  while (callee->kind == MS_E_CALL) callee = callee->u.call.callee;
  return callee->kind == MS_E_NAME && pass->visitor->unknown(pass->visitor->context, callee);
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
      if (pass->visitor->store != NULL) pass->visitor->store(pass->visitor->context, stmt, &pass->scope, &pass->site);
    } else if (pass->visitor->assign != NULL) {
      pass->visitor->assign(pass->visitor->context, stmt, &pass->scope, &pass->site);
    }
    walk_expr(pass, stmt->u.assign.value);
    return;
  case MS_S_CALL: walk_expr(pass, stmt->u.expr); return;
  case MS_S_RETURN: if (stmt->u.expr != NULL) walk_expr(pass, stmt->u.expr); return;
  case MS_S_BREAK: case MS_S_CONTINUE: return;
  case MS_S_IF: walk_branch(pass, stmt); return;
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
  case MS_D_CONST:
    pass->site.in_constant = true;
    walk_expr(pass, decl->u.konst.value);
    pass->site.in_constant = false;
    return;
  case MS_D_TEST: walk_scoped(pass, decl->u.test.body); return;
  case MS_D_IMPL: pass->site.impl = decl; walk_methods(pass, decl->u.impl.methods.ptr, decl->u.impl.methods.len); pass->site.impl = NULL; return;
  case MS_D_INTERFACE: walk_methods(pass, decl->u.iface.methods.ptr, decl->u.iface.methods.len); return;
  case MS_D_TYPE:
    { // a field default reads the fields declared before it
      const size_t mark = pass->scope.len;
      for (uint32_t i = 0; i < decl->u.type.fields.len; i++) {
        const MsParam *field = decl->u.type.fields.ptr[i];
        if (field->def != NULL) walk_expr(pass, field->def);
        declare(pass, field->name, field->pos, true, MS_BIND_OTHER, 0);
      }
      ms_binding_list_truncate(&pass->scope, mark);
    }
    return;
  case MS_D_ENUM: case MS_D_ALIAS: return;
  }
}

/* One reached declaration, or one method of it: bundled bodies are parsed when the checker reaches them. */
void ms_scope_walk_body(MsCheckProgram *program, const MsDecl *decl, const MsMethod *method, const MsScopeVisitor *visitor) {
  Walk pass = {.visitor = visitor, .self = ms_names_intern(program->names, ms_span_of_text("self")),
               .scope.latest = ms_name_index_take(program)};
  if (method == NULL) {
    walk_decl(&pass, decl);
  } else {
    pass.site.decl = decl;
    pass.site.impl = decl->kind == MS_D_IMPL ? decl : NULL;
    walk_callable(&pass, &method->func, method);
  }
  ms_binding_list_truncate(&pass.scope, 0);
  ms_name_index_give(program, &pass.scope.latest);
  ms_binding_list_free(&pass.scope);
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

/* ---- unknown-name habit hints & resolution pass (from names.c) ---- */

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

static bool receiver_has_field(const MsCheckProgram *program, uint32_t module, const MsScopeSite *site, MsName name) {
  if (site->impl == NULL || site->impl->u.impl.receiver == NULL) return false;
  const MsSymbolId *id = ms_scope_get(&program->modules.ptr[module].scope, site->impl->u.impl.receiver->name);
  if (id == NULL || program->symbols.ptr[*id].decl == NULL || program->symbols.ptr[*id].decl->kind != MS_D_TYPE) return false;
  const MsParams fields = program->symbols.ptr[*id].decl->u.type.fields;
  for (uint32_t i = 0; i < fields.len; i++) if (fields.ptr[i]->name == name) return true;
  return false;
}

static void collect_value_names(const MsCheckProgram *program, uint32_t module, const MsBindingList *scope, MsSpanList *names) {
  for (size_t i = 0; i < scope->len; i++) ms_span_list_push(names, ms_names_span(program->names, scope->ptr[i].name));
  const MsModuleInfo *info = &program->modules.ptr[module];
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

static void unknown_name_report(MsCheckProgram *program, uint32_t module, MsPos pos, MsName name,
                                const MsBindingList *scope, const MsScopeSite *site) {
  const MsSpan text = ms_names_span(program->names, name);
  if (ms_check_imported_from_missing(program, module, name)) return;
  Hint hint = {.text = ms_strbuild_new(), .near_edit = ms_strbuild_new(), .statement = ms_strbuild_new()};
  const bool has_self = ms_scope_lookup(scope, ms_names_intern(program->names, ms_span_of_text("self"))) != NULL;
  MsStrBuild habit = ms_strbuild_new();
  if (keyword_hint(text, has_self, &hint)) {
  } else if (name_habit(text, &habit, &hint.edit)) {
    ms_check_appendf(program, &hint.text, "; %S", ms_strbuild_span(&habit));
  } else {
    MsStrBuild module_path = ms_strbuild_new();
    if (has_self && receiver_has_field(program, module, site, name)) {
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
      collect_value_names(program, module, scope, &candidates);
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
  ms_check_reportf(program, module, pos, MS_CODE(2001, 1), "unknown binding %S%S", text, ms_strbuild_span(&hint.text));
  const MsPos end = {.offset = pos.offset + (uint32_t)text.len, .line = pos.line, .column = pos.column + (uint32_t)text.len};
  if (hint.edit != NULL) ms_check_attach_fix(program, pos, end, ms_string_from_span(ms_span_of_text(hint.edit)));
  else if (hint.near) ms_check_attach_fix(program, pos, end, ms_string_from_span(ms_strbuild_span(&hint.near_edit)));
  else if (hint.import) ms_check_attach_fix(program, (MsPos){0, 1, 1}, (MsPos){0, 1, 1}, ms_string_from_span(ms_strbuild_span(&hint.statement)));
  ms_strbuild_free(&hint.text);
  ms_strbuild_free(&hint.near_edit);
  ms_strbuild_free(&hint.statement);
}

typedef struct Names { MsCheckProgram *program; uint32_t module; const MsExpr *unknown; } Names;

static bool always_known(MsSpan text) {
  static const char *const SPECIAL[] = {"..", "_", "self", "fixture", "print", "ok_or", "__LINE__", "__FILE__"};
  for (size_t i = 0; i < MS_COUNT_OF(SPECIAL); i++) if (ms_span_is_text(text, SPECIAL[i])) return true;
  return ms_is_prelude_type(text);
}

/* The case names are gathered once per added module, so a lookup does not scan every enum of every module. */
bool ms_check_is_case_name(MsCheckProgram *program, MsName name) {
  if (program->case_names_modules != program->modules.len) {
    for (size_t m = program->case_names_modules; m < program->modules.len; m++) {
      const MsModule *tree = program->modules.ptr[m].tree;
      for (uint32_t i = 0; i < tree->ndecls; i++) {
        const MsDecl *d = tree->decls[i];
        for (uint32_t at = 0; d->kind == MS_D_ENUM && at < d->u.enumeration.cases.len; at++) {
          *ms_name_index_slot(&program->case_names, d->u.enumeration.cases.ptr[at]->name) = 1;
        }
      }
    }
    program->case_names_modules = program->modules.len;
  }
  return name < program->case_names.len && program->case_names.at[name] != 0;
}

static bool is_declared(const Names *pass, MsName name) {
  const MsModuleInfo *info = &pass->program->modules.ptr[pass->module];
  const MsSymbolId *imported = ms_scope_get(&info->imports, name);
  const MsSymbolId *ns = ms_scope_get(&info->namespaces, name);
  return ms_scope_has(&info->scope, name) || (imported != NULL && *imported != 0) || (ns != NULL && *ns != 0);
}

static void read_name(void *context, const MsExpr *expr, const MsBindingList *scope, const MsScopeSite *site) {
  Names *pass = context;
  if (site->in_constant_call || site->type_reading) return;
  const MsName name = expr->u.sym;
  const MsSpan text = ms_names_span(pass->program->names, name);
  if (ms_scope_lookup(scope, name) != NULL || is_declared(pass, name) || always_known(text) ||
      ms_builtin_primitive(text) != MS_BUILTIN_NONE || ms_check_is_case_name(pass->program, name) ||
      (site->impl != NULL && ms_span_is_text(text, "Self"))) {
    return;
  }
  const MsCheckDiagList *lists[2] = {&pass->program->diagnostics, &pass->program->deferred};
  for (size_t at = 0; at < 2; at++) {
    for (size_t i = 0; i < lists[at]->len; i++) {
      const MsCheckDiag *d = &lists[at]->ptr[i];
      if (d->module == pass->module && d->pos.offset == expr->pos.offset && ms_check_is_resolution(d->phase)) {
        pass->unknown = expr;
        return;
      }
    }
  }
  unknown_name_report(pass->program, pass->module, expr->pos, name, scope, site);
  pass->unknown = expr;
}

static void assign_name(void *context, const MsStmt *stmt, const MsBindingList *scope, const MsScopeSite *site) {
  const Names *pass = context;
  if (!site->in_constant_call && ms_scope_lookup(scope, stmt->u.assign.name) == NULL && !is_declared(pass, stmt->u.assign.name)) {
    unknown_name_report(pass->program, pass->module, stmt->pos, stmt->u.assign.name, scope, site);
  }
}

static bool was_reported(void *context, const MsExpr *expr) { return ((const Names *)context)->unknown == expr; }

static bool has_broken_type(void *context, const MsParam *param) {
  const Names *pass = context;
  if (param->ty == NULL) return false;
  for (size_t i = 0; i < pass->program->diagnostics.len; i++) {
    const MsCheckDiag *d = &pass->program->diagnostics.ptr[i];
    if (d->module == pass->module && ms_check_is_resolution(d->phase) && d->pos.offset == param->ty->pos.offset) return true;
  }
  return false;
}

static Names names_pass(MsCheckProgram *program, uint32_t module) { return (Names){.program = program, .module = module}; }

void ms_check_names_body(MsCheckProgram *program, uint32_t module, const MsDecl *decl, const MsMethod *method) {
  Names pass = names_pass(program, module);
  const MsScopeVisitor visitor = {.context = &pass, .name = read_name, .assign = assign_name, .invalid_param = has_broken_type, .unknown = was_reported};
  ms_scope_walk_body(program, decl, method, &visitor);
}

void ms_check_names(MsCheckProgram *program, uint32_t module) {
  Names pass = {.program = program, .module = module};
  const MsScopeVisitor visitor = {.context = &pass, .name = read_name, .assign = assign_name, .invalid_param = has_broken_type, .unknown = was_reported};
  ms_scope_walk_module(program, module, &visitor);
}

/* ---- mutability & shadowing passes ---- */

typedef struct Mutate { MsCheckProgram *program; uint32_t module; MsSpan source; } Mutate;

static void check_assign(void *context, const MsStmt *stmt, const MsBindingList *scope, const MsScopeSite *site) {
  (void)site;
  Mutate *pass = context;
  const MsName name = stmt->u.assign.name;
  const MsBinding *b = ms_scope_lookup(scope, name);
  if (b != NULL) {
    if (!b->mutable_) {
      MsVarFix fix = {0};
      const bool has_fix = ms_var_fix(pass->source, b->decl, &fix);
      ms_check_reportf(pass->program, pass->module, stmt->pos, MS_CODE(3060, 0),
                       "cannot assign immutable binding %N; declare it with 'var %N = ...' instead of '%N := ...'",
                       b->name, b->name, b->name);
      if (has_fix) ms_check_attach_fix(pass->program, fix.pos, fix.end, fix.replacement);
    }
    return;
  }
  const MsSymbolId *id = ms_scope_get(&pass->program->modules.ptr[pass->module].scope, name);
  if (id == NULL) id = ms_scope_get(&pass->program->modules.ptr[pass->module].imports, name);
  if (id != NULL && *id != 0) {
    ms_check_reportf(pass->program, pass->module, stmt->pos, MS_CHECK_TYPE,
                     "cannot assign to %s %N; assignment targets are 'var' bindings and type fields",
                     ms_symbol_description(pass->module, &pass->program->symbols.ptr[*id]), name);
  }
}

void ms_check_mutation(MsCheckProgram *program, uint32_t module, MsSpan source) {
  Mutate pass = {.program = program, .module = module, .source = source};
  ms_scope_walk_module(program, module, &(MsScopeVisitor){.context = &pass, .assign = check_assign});
}

typedef struct Shadow { MsCheckProgram *program; uint32_t module; } Shadow;

static void shadow_declared(void *context, const MsBinding *binding, const MsBindingList *scope) {
  Shadow *pass = context;
  const MsSpan name = ms_names_span(pass->program->names, binding->name);
  if (ms_span_is_text(name, "_") || ms_span_is_text(name, "self")) return;
  bool outer = false;
  for (uint32_t at = scope->ptr[scope->len - 1].shadowed; at != 0 && !outer; at = scope->ptr[at - 1].shadowed) {
    outer = scope->ptr[at - 1].depth < binding->depth;
  }
  if (!outer) return;
  ms_check_reportf(pass->program, pass->module, binding->decl, MS_CODE(3000, 4),
                   "binding %S shadows an outer binding of the same name; rename one of them, or assign to the outer 'var'", name);
  pass->program->diagnostics.ptr[pass->program->diagnostics.len - 1].anchor = binding->anchor;
}

static bool variant_name(void *context, MsName name) {
  const MsDefs *defs = &((const Shadow *)context)->program->defs;
  for (size_t i = 1; i < defs->count; i++) {
    const MsDef *def = ms_defs_get(defs, (uint32_t)i);
    for (size_t at = 0; at < def->cases.len; at++) if (def->cases.ptr[at].name == name) return true;
  }
  return false;
}

void ms_check_shadowing(MsCheckProgram *program, uint32_t module) {
  Shadow pass = {.program = program, .module = module};
  ms_scope_walk_module(program, module, &(MsScopeVisitor){.context = &pass, .declared = shadow_declared, .variant_name = variant_name});
}

/* ---- reachable-fallthrough & return-statement passes ---- */

static const char *const FALL_PRELUDE[] = {"Nullable", "Result", "Error", "List", "Map", "Set"};

static bool known_name(const MsCheckProgram *program, uint32_t module, const MsFunc *func, MsName name) {
  const MsSpan text = ms_names_span(program->names, name);
  if (ms_builtin_primitive(text) != MS_BUILTIN_NONE) return true;
  for (size_t i = 0; i < MS_COUNT_OF(FALL_PRELUDE); i++) if (ms_span_is_text(text, FALL_PRELUDE[i])) return true;
  for (uint32_t i = 0; i < func->type_params.len; i++) if (func->type_params.ptr[i]->name == name) return true;
  const MsSymbolId *id = ms_scope_get(&program->modules.ptr[module].scope, name);
  if (id == NULL) id = ms_scope_get(&program->modules.ptr[module].imports, name);
  return id != NULL && *id != 0 && program->symbols.ptr[*id].kind == MS_SYMBOL_TYPE;
}

static bool fall_type_text(const MsCheckProgram *program, uint32_t module, const MsFunc *func, const MsTypeRef *type, MsStrBuild *out) {
  if (type->kind != MS_TYPE_NAMED || !known_name(program, module, func, type->name)) return false;
  const MsSpan name = ms_names_span(program->names, type->name);
  const bool result = ms_span_is_text(name, "Result");
  if ((result || ms_span_is_text(name, "Nullable")) && type->args.len == 1) {
    if (!fall_type_text(program, module, func, type->args.ptr[0], out)) return false;
    ms_strbuild_append_byte(out, result ? '!' : '?');
    return true;
  }
  ms_strbuild_append(out, name);
  for (uint32_t i = 0; i < type->args.len; i++) {
    ms_strbuild_append_text(out, i == 0 ? "[" : ", ");
    if (!fall_type_text(program, module, func, type->args.ptr[i], out)) return false;
  }
  if (type->args.len != 0) ms_strbuild_append_byte(out, ']');
  return true;
}

static bool fall_is_unit(const MsCheckProgram *program, const MsTypeRef *type) {
  if (type->kind != MS_TYPE_NAMED) return false;
  const MsSpan name = ms_names_span(program->names, type->name);
  return ms_span_is_text(name, "Void") ||
         (ms_span_is_text(name, "Result") && type->args.len == 1 && type->args.ptr[0]->kind == MS_TYPE_NAMED &&
          ms_span_is_text(ms_names_span(program->names, type->args.ptr[0]->name), "Void"));
}

/* ---- how statements leave: shared by the fallthrough check and the unreachable-statement lint ---- */

/* How an expression leaves: it never returns, a `break` of the enclosing loop is reachable inside it, or (`unsure`) it
 * is a call that did not check, so whether it returns is unknown. */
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

/* Either of two paths: it falls through when one does, and is unsure only when no path surely falls through. */
static MsFlow join_flow(MsFlow a, MsFlow b) {
  const bool sure = (a.falls && !a.unsure) || (b.falls && !b.unsure);
  return (MsFlow){.falls = a.falls || b.falls, .breaks = a.breaks || b.breaks, .unsure = !sure && (a.falls || b.falls)};
}

/* A match falls through when an arm does; one that does not never returns. */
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

/* A value a statement binds or assigns: an unchecked call in it is taken to return. */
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

static void fall_check_function(MsCheckProgram *program, uint32_t module, const MsFunc *func, MsPos pos) {
  if (func->external || func->result == NULL || fall_is_unit(program, func->result)) return;
  const FallCtx ctx = {.program = program, .facts = &program->modules.ptr[module].facts};
  const MsFlow end = block_flow(&ctx, func->body);
  if (!end.falls || end.unsure) return;
  MsStrBuild type = ms_strbuild_new();
  if (fall_type_text(program, module, func, func->result, &type)) {
    const MsSpan span = ms_strbuild_span(&type);
    ms_check_reportf(program, module, pos, MS_CODE(3000, 6),
                     "reachable fallthrough in function returning %S; end every path with 'return <%S>' (or make the last branch return)",
                     span, span);
    program->diagnostics.ptr[program->diagnostics.len - 1].ends_decl = true;
  }
  ms_strbuild_free(&type);
}

void ms_check_fallthrough(MsCheckProgram *program, uint32_t module, const MsDecl *decl) {
  if (!ms_check_is_user_module(program, module)) return;
  if (decl->kind == MS_D_FN) fall_check_function(program, module, &decl->u.fn, decl->pos);
  const MsSymbolId *receiver = decl->kind == MS_D_IMPL && decl->u.impl.receiver != NULL
                                   ? ms_scope_get(&program->modules.ptr[module].scope, decl->u.impl.receiver->name) : NULL;
  for (uint32_t i = 0; decl->kind == MS_D_IMPL && receiver != NULL && i < decl->u.impl.methods.len; i++) {
    fall_check_function(program, module, &decl->u.impl.methods.ptr[i]->func, decl->u.impl.methods.ptr[i]->pos);
  }
}

static void returns_walk(MsCheckProgram *program, uint32_t module, const MsFunc *func, MsStmts body) {
  for (uint32_t i = 0; i < body.len; i++) {
    const MsStmt *stmt = body.ptr[i];
    const MsExpr *expr = NULL;
    switch ((MsStmtKind)stmt->kind) {
    case MS_S_RETURN:
      if (stmt->u.expr == NULL && !fall_is_unit(program, func->result)) {
        MsStrBuild type = ms_strbuild_new();
        if (fall_type_text(program, module, func, func->result, &type)) {
          const bool is_res = ms_span_is_text(ms_names_span(program->names, func->result->name), "Result");
          ms_check_reportf(program, module, stmt->pos, MS_CHECK_TYPE,
                           "bare return requires Void or Void!; this function returns %S, so write %s", ms_strbuild_span(&type),
                           is_res ? "'return ok(value)' for success or 'return error(e)' for failure" : "'return <value>'");
        }
        ms_strbuild_free(&type);
      }
      expr = stmt->u.expr;
      break;
    case MS_S_CALL: expr = stmt->u.expr; break;
    case MS_S_BIND: expr = stmt->u.bind.value; break;
    case MS_S_IF: returns_walk(program, module, func, stmt->u.branch.body); returns_walk(program, module, func, stmt->u.branch.else_body); continue;
    case MS_S_WHILE: returns_walk(program, module, func, stmt->u.loop.body); continue;
    case MS_S_FOR: returns_walk(program, module, func, stmt->u.each.body); continue;
    case MS_S_ASSIGN: case MS_S_BREAK: case MS_S_CONTINUE: continue;
    }
    if (expr != NULL && expr->kind == MS_E_MATCH) {
      for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) returns_walk(program, module, func, expr->u.match.arms.ptr[arm]->body);
    }
  }
}

void ms_check_returns(MsCheckProgram *program, uint32_t module) {
  const MsModule *tree = program->modules.ptr[module].tree;
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    if (tree->decls[i]->kind == MS_D_FN && !tree->decls[i]->u.fn.external && tree->decls[i]->u.fn.result != NULL) {
      returns_walk(program, module, &tree->decls[i]->u.fn, tree->decls[i]->u.fn.body);
    }
  }
}
