/* Owns the single-pass AST rules of lint.h:
 * - MSL103 unreachable statements
 * - MSL111 `while true` loop that never waits or exits
 * - MSL114 scope-closed resource with uncalled `flush`/`commit`
 * - MSL115 promise dropped immediately upon creation
 * - MSL117 integer literal interpolated into text
 * - MSL149 redundant `= null` default on `T?` parameter or field
 * - MSL161 `match` statement whose every arm returns a value
 * - MSL162 `UInt8` written as decimal where a character is meant
 * - MSL163 `Shared[Scalar]` wrapping a plain register-copy scalar */
#include "base/message.h"
#include "base/strbuild.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

typedef struct Scan {
  MsArena *arena;
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  MsSpan file;
  MsLintFindingList *findings;
  bool loops;
  bool may_wait_or_exit;
} Scan;

static void set_fix(MsLintFinding *found, MsPos from, MsPos to, MsSpan replacement) {
  found->has_fix = true;
  found->fix_pos = from;
  found->fix_end = to;
  found->replacement = replacement;
}

static bool is_uint8(const Scan *scan, const MsExpr *expr) {
  return ms_ty_is(&scan->program->types, ms_facts_type(&scan->module->facts, expr->id), MS_BUILTIN_UInt8);
}

/* ---- MSL103: unreachable statements ---- */

static void check_unreachable(const Scan *scan, MsStmts body) {
  bool reachable = true;
  for (uint32_t i = 0; i < body.len; i++) {
    const MsStmt *stmt = body.ptr[i];
    if (!reachable) {
      ms_lint_add(scan->findings, "MSL103", scan->file, stmt->pos, ms_span_of_text("Statement is unreachable"));
    }
    if (!ms_check_stmt_flow(scan->program, &scan->module->facts, stmt).falls) reachable = false;
  }
}

/* ---- MSL114 & MSL117: unclosed resource flush/commit and interpolated numbers ---- */

static void interpolated_number(const Scan *scan, const MsExpr *text) {
  for (uint32_t i = 0; i < text->u.text.len; i++) {
    const MsExpr *inner = text->u.text.ptr[i].expr;
    if (inner == NULL || inner->kind != MS_E_NUMBER) continue;
    const MsSpan digits = ms_names_span(scan->program->names, inner->u.sym);
    bool plain = digits.len > 0;
    for (size_t k = 0; k < digits.len; k++) plain = plain && digits.ptr[k] >= '0' && digits.ptr[k] <= '9';
    if (!plain) continue;
    ms_lint_add(scan->findings, "MSL117", scan->file, inner->pos,
                ms_message_format(scan->arena,
                                  "`{%S}` interpolates the number %S, not a literal brace; write `\\{%S\\}` for braces "
                                  "(a regex quantifier), or use `r\"...\"` raw text",
                                  digits, digits, digits));
  }
}

typedef struct Closing {
  const MsCheckProgram *program;
  bool has_close;
  const char *flush_name;
} Closing;

static void note_closing(void *ctx, const MsMethodEntry *entry) {
  Closing *closing = ctx;
  const MsTyTable *types = &closing->program->types;
  if (entry->ty == MS_TY_NONE || ms_ty_kind(types, entry->ty) != MS_TY_FUNCTION ||
      ms_ty_param_count(types, entry->ty) != 0 ||
      !ms_ty_is(types, ms_ty_result(types, entry->ty), MS_BUILTIN_Result)) {
    return;
  }
  const MsSpan name = ms_names_span(closing->program->names, entry->name);
  if (entry->source->consuming && ms_span_is_text(name, "close")) {
    closing->has_close = true;
  } else if (ms_span_is_text(name, "flush")) {
    closing->flush_name = "flush";
  } else if (ms_span_is_text(name, "commit") && closing->flush_name == NULL) {
    closing->flush_name = "commit";
  }
}

static const char *unflushed_method(const MsCheckProgram *program, MsTy ty) {
  if (ms_check_def_of(program, ty) == NULL) return NULL;
  Closing closing = {.program = program};
  const uint32_t head = ms_check_method_head(program, ty);
  static const char *const NAMES[] = {"close", "flush", "commit"};
  for (size_t i = 0; i < MS_COUNT_OF(NAMES); i++) {
    MsName name = MS_NAME_EMPTY;
    if (ms_names_find(program->names, ms_span_of_text(NAMES[i]), &name)) {
      ms_check_head_methods(program, name, head, false, note_closing, &closing);
    }
  }
  return closing.has_close ? closing.flush_name : NULL;
}

typedef struct FlushUse {
  const MsCheckProgram *program;
  MsName name;
  bool satisfied;
} FlushUse;

static void flush_expr(void *context, const MsExpr *expr) {
  FlushUse *use = context;
  if (use->satisfied) return;
  if (expr->kind == MS_E_CALL) {
    const MsExpr *callee = expr->u.call.callee;
    if (callee->kind == MS_E_MEMBER && callee->u.member.left->kind == MS_E_NAME &&
        callee->u.member.left->u.sym == use->name && expr->u.call.args.len == 0) {
      const MsSpan m = ms_names_span(use->program->names, callee->u.member.name);
      if (ms_span_is_text(m, "flush") || ms_span_is_text(m, "commit") || ms_span_is_text(m, "close")) {
        use->satisfied = true;
        return;
      }
    }
    for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
      const MsExpr *arg = expr->u.call.args.ptr[i].value;
      if (arg != NULL && arg->kind == MS_E_NAME && arg->u.sym == use->name) {
        use->satisfied = true;
        return;
      }
    }
  } else if (expr->kind == MS_E_LAMBDA) {
    use->satisfied = true;
  }
}

static void flush_stmt(void *context, const MsStmt *stmt) {
  FlushUse *use = context;
  if (use->satisfied) return;
  const MsExpr *val = stmt->kind == MS_S_RETURN   ? stmt->u.expr
                      : stmt->kind == MS_S_ASSIGN ? stmt->u.assign.value
                      : stmt->kind == MS_S_BIND   ? stmt->u.bind.value
                                                  : NULL;
  if (val != NULL && val->kind == MS_E_NAME && val->u.sym == use->name) use->satisfied = true;
}

static void check_block_resources(const Scan *scan, MsStmts body) {
  for (uint32_t i = 0; i < body.len; i++) {
    const MsStmt *stmt = body.ptr[i];
    if (stmt->kind != MS_S_BIND || stmt->u.bind.pattern == NULL || stmt->u.bind.pattern->kind != MS_P_NAME ||
        stmt->u.bind.value == NULL) {
      continue;
    }
    const MsName name = stmt->u.bind.pattern->u.name;
    const MsSpan text = ms_names_span(scan->program->names, name);
    if (ms_span_is_text(text, "_")) continue;
    const MsTy ty = ms_facts_type(&scan->module->facts, stmt->u.bind.value->id);
    const char *method = ty != MS_TY_NONE ? unflushed_method(scan->program, ty) : NULL;
    if (method == NULL) continue;
    FlushUse use = {.program = scan->program, .name = name};
    const MsVisitor finder = {.ctx = &use, .stmt = flush_stmt, .expr = flush_expr};
    for (uint32_t j = i + 1; j < body.len && !use.satisfied; j++) ms_walk_stmt(&finder, body.ptr[j]);
    if (!use.satisfied) {
      ms_lint_add(scan->findings, "MSL114", scan->file, stmt->pos,
                  ms_message_format(scan->arena,
                                    "Resource '%S' is closed at scope end without calling %s(); call %S.%s()? "
                                    "before the scope ends, or close it explicitly",
                                    text, method, text, method));
    }
  }
}

/* ---- MSL111 & MSL115: promises ---- */

static bool local_call(const Scan *scan, const MsExpr *call) {
  const MsFacts *facts = &scan->module->facts;
  const MsCall *fact = ms_facts_call(facts, call->id);
  if (fact != NULL && (fact->callee.kind == MS_REF_TYPE || fact->callee.kind == MS_REF_CASE)) return true;
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER) return false;
  const MsTy ty = ms_facts_type(facts, callee->u.member.left->id);
  if (ty == MS_TY_NONE) return false;
  const MsTyTable *types = &scan->program->types;
  if (ms_ty_kind(types, ty) == MS_TY_PRIMITIVE) return true;
  const MsBuiltin core[] = {MS_BUILTIN_List, MS_BUILTIN_Map, MS_BUILTIN_Set, MS_BUILTIN_Nullable, MS_BUILTIN_Result,
                            MS_BUILTIN_Bytes};
  for (size_t i = 0; i < MS_COUNT_OF(core); i++) {
    if (ms_ty_is(types, ty, core[i])) return true;
  }
  return false;
}

static void promise_body_stmt(void *context, const MsStmt *stmt) {
  Scan *scan = context;
  if (stmt->kind == MS_S_BREAK || stmt->kind == MS_S_RETURN) scan->may_wait_or_exit = true;
}

static void promise_body_expr(void *context, const MsExpr *expr) {
  Scan *scan = context;
  if ((expr->kind == MS_E_CALL && !local_call(scan, expr)) || expr->kind == MS_E_LAMBDA ||
      expr->kind == MS_E_MATCH) {
    scan->may_wait_or_exit = true;
  }
}

static bool is_promise(const Scan *scan, const MsExpr *expr) {
  const MsTy ty = ms_facts_type(&scan->module->facts, expr->id);
  return ty != MS_TY_NONE && ms_ty_is(&scan->program->types, ty, MS_BUILTIN_Promise);
}

static void report_dropped_promise(Scan *scan, const MsExpr *expr, const MsStmt *statement, bool allow_fix) {
  MsLintFinding *found = ms_lint_add(
      scan->findings, "MSL115", scan->file, expr->pos,
      ms_span_of_text("This promise is dropped as soon as it is made, which cancels it; bind it and call wait() on it, "
                      "or pass it to wait_all"));
  if (!allow_fix || expr->kind != MS_E_CALL) return;
  if (statement != NULL) {
    const MsSpan source = scan->module->source;
    if (statement->pos.offset > expr->end.offset || expr->end.offset > source.len) return;
    const MsSpan text = ms_span_of(source.ptr + statement->pos.offset, expr->end.offset - statement->pos.offset);
    set_fix(found, statement->pos, expr->end, ms_message_format(scan->arena, "void %S | .wait()", text));
  } else {
    set_fix(found, expr->end, expr->end, ms_span_of_text(" | .wait()"));
  }
}

static void check_promise_stmt(Scan *scan, const MsStmt *stmt) {
  if (stmt->kind == MS_S_CALL && is_promise(scan, stmt->u.expr)) {
    report_dropped_promise(scan, stmt->u.expr, stmt, true);
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME &&
             ms_span_is_text(ms_names_span(scan->program->names, stmt->u.bind.pattern->u.name), "_") &&
             is_promise(scan, stmt->u.bind.value)) {
    report_dropped_promise(scan, stmt->u.bind.value, NULL, stmt->u.bind.ty == NULL);
  }
  const bool forever = stmt->kind == MS_S_WHILE && stmt->u.loop.cond->kind == MS_E_BOOL && stmt->u.loop.cond->u.flag;
  if (forever && scan->loops) {
    const MsVisitor body = {.ctx = scan, .stmt = promise_body_stmt, .expr = promise_body_expr};
    ms_walk_block(&body, stmt->u.loop.body);
    if (!scan->may_wait_or_exit) {
      ms_lint_add(scan->findings, "MSL111", scan->file, stmt->u.loop.cond->pos,
                  ms_span_of_text("This loop never waits or exits, so other tasks cannot run and a timeout cannot "
                                  "stop it; wait inside the loop (sleep, or wait on a promise or a pipe), or return"));
    }
    scan->may_wait_or_exit = false;
  }
}

/* ---- MSL161: returning match ---- */

static const MsStmt *arm_return(MsSpan source, const MsArm *arm) {
  if (arm->value != NULL || arm->body.len != 1 || arm->body.ptr[0]->kind != MS_S_RETURN ||
      arm->body.ptr[0]->u.expr == NULL) {
    return NULL;
  }
  const MsStmt *stmt = arm->body.ptr[0];
  size_t at = stmt->pos.offset;
  while (at > 0 && (source.ptr[at - 1] == ' ' || source.ptr[at - 1] == '\t')) at--;
  return at >= 2 && source.ptr[at - 1] == '>' && source.ptr[at - 2] == '=' ? stmt : NULL;
}

static void check_return_match(const Scan *scan, const MsExpr *match) {
  const MsSpan source = scan->module->source;
  if (match->u.match.arms.len < 2 || match->u.match.arms.ptr[0]->from_if) return;
  for (uint32_t i = 0; i < match->u.match.arms.len; i++) {
    if (arm_return(source, match->u.match.arms.ptr[i]) == NULL) return;
  }
  const size_t from = match->pos.offset, to = match->end.offset;
  if (to <= from || to > source.len) return;
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "return ");
  size_t at = from;
  for (uint32_t i = 0; i < match->u.match.arms.len; i++) {
    const size_t keyword = arm_return(source, match->u.match.arms.ptr[i])->pos.offset;
    size_t value = keyword + 6;
    while (value < to && (source.ptr[value] == ' ' || source.ptr[value] == '\t')) value++;
    ms_strbuild_append(&text, ms_span_of(source.ptr + at, keyword - at));
    at = value;
  }
  ms_strbuild_append(&text, ms_span_of(source.ptr + at, to - at));
  MsLintFinding *found = ms_lint_add(scan->findings, "MSL161", scan->file, match->pos,
                                     ms_span_of_text("every arm returns: write `return match ... { A => value }`"));
  set_fix(found, ms_lint_pos_at(source, from), ms_lint_pos_at(source, to), ms_message_take_builder(scan->arena, &text));
}

/* ---- MSL149: redundant `= null` default ---- */

static size_t default_start(MsSpan source, size_t at) {
  size_t i = at;
  while (i > 0 && (source.ptr[i - 1] == ' ' || source.ptr[i - 1] == '\t')) i--;
  if (i == 0 || source.ptr[i - 1] != '=') return at;
  i--;
  while (i > 0 && (source.ptr[i - 1] == ' ' || source.ptr[i - 1] == '\t')) i--;
  return i;
}

static void check_params_defaults(const Scan *scan, const MsParams *params) {
  const MsSpan source = scan->module->source;
  for (size_t i = 0; i < params->len; i++) {
    const MsParam *param = params->ptr[i];
    const MsExpr *def = param->def;
    const MsTypeRef *ty = param->ty;
    if (def == NULL || param->implied_default || def->kind != MS_E_NAME || ty == NULL || ty->kind != MS_TYPE_NAMED ||
        ty->args.len != 1 || !ms_span_is_text(ms_names_span(scan->program->names, ty->name), "Nullable") ||
        !ms_span_is_text(ms_names_span(scan->program->names, def->u.sym), "null")) {
      continue;
    }
    const size_t start = default_start(source, def->pos.offset);
    if (start == def->pos.offset) continue;
    MsLintFinding *found = ms_lint_add(scan->findings, "MSL149", scan->file, def->pos,
                                       ms_span_of_text("an optional parameter or field is null without a default"));
    set_fix(found, ms_lint_pos_at(source, start), ms_lint_pos_at(source, def->end.offset), (MsSpan){0});
  }
}

static void check_decl_defaults(const Scan *scan, const MsDecl *decl) {
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN: check_params_defaults(scan, &decl->u.fn.params); break;
  case MS_D_TYPE: check_params_defaults(scan, &decl->u.type.fields); break;
  case MS_D_IMPL:
    for (size_t i = 0; i < decl->u.impl.methods.len; i++) check_params_defaults(scan, &decl->u.impl.methods.ptr[i]->func.params);
    break;
  case MS_D_INTERFACE:
    for (size_t i = 0; i < decl->u.iface.methods.len; i++) check_params_defaults(scan, &decl->u.iface.methods.ptr[i]->func.params);
    break;
  case MS_D_ENUM:
    for (size_t c = 0; c < decl->u.enumeration.cases.len; c++) check_params_defaults(scan, &decl->u.enumeration.cases.ptr[c]->fields);
    break;
  default: break;
  }
}

/* ---- MSL162: byte literals ---- */

static int decimal_value(const Scan *scan, const MsExpr *expr) {
  if (expr->kind != MS_E_NUMBER) return -1;
  const MsSpan digits = ms_names_span(scan->program->names, expr->u.sym);
  int value = 0;
  for (size_t i = 0; i < digits.len; i++) {
    if (digits.ptr[i] < '0' || digits.ptr[i] > '9' || value > 255) return -1;
    value = value * 10 + (digits.ptr[i] - '0');
  }
  return digits.len == 0 ? -1 : value;
}

static bool is_character_byte(int value, bool ordering) {
  return (value >= 32 && value <= 126) || (!ordering && (value == 9 || value == 10 || value == 13));
}

static MsSpan byte_literal(MsArena *arena, int value) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "b'");
  const char *escape = value == 9 ? "\\t" : value == 10 ? "\\n" : value == 13 ? "\\r" : value == 39 ? "\\'" : value == 92 ? "\\\\" : NULL;
  if (escape != NULL) {
    ms_strbuild_append_text(&text, escape);
  } else {
    const uint8_t c = (uint8_t)value;
    ms_strbuild_append(&text, ms_span_of(&c, 1));
  }
  ms_strbuild_append_text(&text, "'");
  return ms_message_take_builder(arena, &text);
}

static MsLintFinding *report_byte(const Scan *scan, MsPos pos, int value) {
  return ms_lint_add(scan->findings, "MSL162", scan->file, pos,
                     ms_message_format(scan->arena, "the byte is a character: write `%S`", byte_literal(scan->arena, value)));
}

static void literal_byte_operand(const Scan *scan, const MsExpr *operand, bool ordering) {
  const int value = decimal_value(scan, operand);
  if (value < 0 || !is_uint8(scan, operand) || !is_character_byte(value, ordering)) return;
  set_fix(report_byte(scan, operand->pos, value), operand->pos, operand->end, byte_literal(scan->arena, value));
}

static void widened_byte_operand(const Scan *scan, const MsExpr *cmp) {
  const MsSpan source = scan->module->source;
  const MsExpr *left = cmp->u.bin.left, *right = cmp->u.bin.right;
  const int value = decimal_value(scan, right);
  if (value < 0 || !is_character_byte(value, cmp->op != MS_B_EQ && cmp->op != MS_B_NE)) return;
  if (left->kind != MS_E_CALL || left->u.call.args.len != 0 || left->u.call.callee->kind != MS_E_MEMBER ||
      !ms_span_is_text(ms_names_span(scan->program->names, left->u.call.callee->u.member.name), "to_int") ||
      !is_uint8(scan, left->u.call.callee->u.member.left)) {
    return;
  }
  const size_t from = ms_expr_start(left).offset, op_at = cmp->pos.offset, to = right->end.offset;
  size_t i = op_at;
  while (i > 0 && (source.ptr[i - 1] == ' ' || source.ptr[i - 1] == '\t')) i--;
  const size_t n = sizeof(".to_int()") - 1;
  if (i < from + n || !ms_span_ends_with_text(ms_span_of(source.ptr, i), ".to_int()") || to > source.len || to <= op_at) {
    return;
  }
  size_t value_at = right->pos.offset;
  while (value_at > op_at && (source.ptr[value_at - 1] == ' ' || source.ptr[value_at - 1] == '\t')) value_at--;
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, ms_span_of(source.ptr + from, i - n - from));
  ms_strbuild_append_text(&text, " ");
  ms_strbuild_append(&text, ms_span_of(source.ptr + op_at, value_at - op_at));
  ms_strbuild_append_text(&text, " ");
  ms_strbuild_append(&text, byte_literal(scan->arena, value));
  set_fix(report_byte(scan, right->pos, value), ms_lint_pos_at(source, from), ms_lint_pos_at(source, to),
          ms_message_take_builder(scan->arena, &text));
}

/* ---- MSL163: Shared[Scalar] ---- */

static void check_shared_call(const Scan *scan, const MsExpr *expr) {
  const MsCall *fact = ms_facts_call(&scan->module->facts, expr->id);
  if (fact == NULL || fact->callee.kind != MS_REF_FUNCTION || fact->callee.decl.module >= scan->program->modules.len) {
    return;
  }
  const MsSpan mod = ms_names_span(scan->program->names, scan->program->modules.ptr[fact->callee.decl.module].file);
  if (!ms_span_is_text(mod, "@std/shared.ms")) return;
  const MsExpr *callee = expr->u.call.callee;
  const MsName name = callee->kind == MS_E_NAME ? callee->u.sym : callee->kind == MS_E_MEMBER ? callee->u.member.name : 0;
  if (name == 0 || !ms_span_is_text(ms_names_span(scan->program->names, name), "shared")) return;
  const MsTy ty = ms_facts_type(&scan->module->facts, expr->id);
  if (ty == MS_TY_NONE || !ms_ty_is(&scan->program->types, ty, MS_BUILTIN_Shared) ||
      ms_ty_arg_count(&scan->program->types, ty) != 1) {
    return;
  }
  const MsTy inner = ms_ty_args(&scan->program->types, ty)[0];
  if (!ms_ty_is_plain_scalar(&scan->program->types, inner)) return;
  MsStrBuild shown_buf = ms_strbuild_new();
  ms_ty_show(&shown_buf, scan->program->names, &scan->program->types, inner);
  const MsSpan shown = ms_message_take_builder(scan->arena, &shown_buf);
  ms_lint_add(scan->findings, "MSL163", scan->file, expr->pos,
              ms_message_format(scan->arena,
                                "Shared[%S] wraps a scalar that already copies in registers; use `%S` directly",
                                shown, shown));
}

/* ---- Combined single-pass visitor ---- */

static void visit_block(void *ctx, MsStmts body) {
  const Scan *scan = ctx;
  check_unreachable(scan, body);
  check_block_resources(scan, body);
}

static void visit_stmt(void *ctx, const MsStmt *stmt) {
  Scan *scan = ctx;
  if (stmt->kind == MS_S_CALL && stmt->u.expr != NULL && stmt->u.expr->kind == MS_E_MATCH) {
    check_return_match(scan, stmt->u.expr);
  }
  check_promise_stmt(scan, stmt);
}

static void visit_expr(void *ctx, const MsExpr *expr) {
  const Scan *scan = ctx;
  if (expr->kind == MS_E_TEXT) {
    interpolated_number(scan, expr);
  } else if (expr->kind == MS_E_BINARY &&
             (expr->op == MS_B_EQ || expr->op == MS_B_NE || expr->op == MS_B_LT || expr->op == MS_B_GT ||
              expr->op == MS_B_LE || expr->op == MS_B_GE)) {
    const bool ordering = expr->op != MS_B_EQ && expr->op != MS_B_NE;
    literal_byte_operand(scan, expr->u.bin.left, ordering);
    literal_byte_operand(scan, expr->u.bin.right, ordering);
    widened_byte_operand(scan, expr);
  } else if (expr->kind == MS_E_CALL) {
    check_shared_call(scan, expr);
    if (expr->u.call.callee->kind == MS_E_MEMBER && expr->u.call.args.len == 1 &&
        ms_span_is_text(ms_names_span(scan->program->names, expr->u.call.callee->u.member.name), "append")) {
      literal_byte_operand(scan, expr->u.call.args.ptr[0].value, false);
    }
  }
}

void ms_lint_checks(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) return;
  bool loops = false;
  for (uint32_t i = 0; i < module->tree->nimports && !loops; i++) {
    loops = ms_span_ends_with_text(module->tree->imports[i].path, "promise.ms");
  }
  Scan scan = {arena, program, module, ms_names_span(program->names, module->file), findings, loops, false};
  const MsVisitor visitor = {.ctx = &scan, .block = visit_block, .stmt = visit_stmt, .expr = visit_expr};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    check_decl_defaults(&scan, module->tree->decls[i]);
    ms_walk_decl(&visitor, module->tree->decls[i]);
  }
}
