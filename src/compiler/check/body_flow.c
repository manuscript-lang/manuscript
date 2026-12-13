/* compiler/check/body_flow.c: unknown-binding hints and statement fallthrough flow. */
#include "abi/prelude.h"
#include "compiler/check/body.h"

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
