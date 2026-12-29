/* Owns the single-pass AST rules and size/complexity metrics of lint.h:
 * - MSL103 unreachable statements
 * - MSL111 `while true` loop that never waits or exits
 * - MSL114 scope-closed resource with uncalled `flush`/`commit`
 * - MSL115 promise dropped immediately upon creation
 * - MSL117 integer literal interpolated into text
 * - MSL137-MSL142, MSL154 file/function/project size & complexity limits
 * - MSL149 redundant `= null` default on `T?` parameter or field
 * - MSL161 `match` statement whose every arm returns a value
 * - MSL162 `UInt8` written as decimal where a character is meant
 * - MSL163 `Shared[Scalar]` wrapping a plain register-copy scalar
 * - MSL173 unnecessary numeric conversion (identity, round-trip, or widened compare/mask) */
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
  const MsSpan source = scan->module->source;
  if (statement != NULL) {
    size_t from = statement->pos.offset, to = expr->end.offset;
    if (from > to || to > source.len || !ms_lint_balance_parens(source, &from, &to)) return;
    const MsSpan text = ms_span_of(source.ptr + from, to - from);
    set_fix(found, (MsPos){.offset = (uint32_t)from}, (MsPos){.offset = (uint32_t)to},
            ms_message_format(scan->arena, "void %S.wait()", text));
  } else {
    size_t from = expr->pos.offset, to = expr->end.offset;
    if (from > to || to > source.len || !ms_lint_balance_parens(source, &from, &to)) return;
    const MsPos at = {.offset = (uint32_t)to};
    set_fix(found, at, at, ms_span_of_text(".wait()"));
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

/* ---- MSL173: unnecessary number conversion ---- */

typedef struct NumConv {
  const MsExpr *recv;
  MsBuiltin from;
  MsBuiltin to;
  MsSpan method;
  bool wrapping;
  bool lossless_order;
} NumConv;

static const char *num_builtin_name(MsBuiltin b) {
  switch (b) {
    case MS_BUILTIN_Int: return "Int";
    case MS_BUILTIN_Int8: return "Int8";
    case MS_BUILTIN_Int16: return "Int16";
    case MS_BUILTIN_Int32: return "Int32";
    case MS_BUILTIN_UInt8: return "UInt8";
    case MS_BUILTIN_UInt16: return "UInt16";
    case MS_BUILTIN_UInt32: return "UInt32";
    case MS_BUILTIN_UInt64: return "UInt";
    case MS_BUILTIN_Float: return "Float";
    case MS_BUILTIN_Float32: return "Float32";
    default: return NULL;
  }
}

static bool is_unsigned_int_builtin(MsBuiltin b) {
  return b >= MS_BUILTIN_UInt8 && b <= MS_BUILTIN_UInt64;
}

static bool is_num_conv_method(MsSpan name, bool *wrapping) {
  *wrapping = ms_span_ends_with_text(name, "_wrapping");
  const MsSpan base = *wrapping ? ms_span_of(name.ptr, name.len - 9) : name;
  static const char *const INT_M[] = {"to_int",   "to_int8",  "to_int16", "to_int32", "to_int64",
                                      "to_uint8", "to_uint16", "to_uint32", "to_uint64"};
  for (size_t i = 0; i < MS_COUNT_OF(INT_M); i++) {
    if (ms_span_is_text(base, INT_M[i])) return true;
  }
  if (*wrapping) return false;
  return ms_span_is_text(base, "to_float") || ms_span_is_text(base, "to_float32") ||
         ms_span_is_text(base, "to_float64");
}

static bool parse_num_conv(const Scan *scan, const MsExpr *expr, NumConv *out) {
  if (expr == NULL || expr->kind != MS_E_CALL || expr->u.call.args.len != 0 ||
      expr->u.call.callee->kind != MS_E_MEMBER) {
    return false;
  }
  const MsExpr *recv = expr->u.call.callee->u.member.left;
  const MsSpan src = scan->module->source;
  size_t at = recv->end.offset;
  while (at < expr->end.offset && expr->end.offset <= src.len && src.ptr[at] == ')') at++;
  if (at >= expr->end.offset || expr->end.offset > src.len || src.ptr[at] != '.') return false;
  const MsSpan method = ms_names_span(scan->program->names, expr->u.call.callee->u.member.name);
  bool wrapping = false;
  if (!is_num_conv_method(method, &wrapping)) return false;
  const MsTyTable *types = &scan->program->types;
  const MsBuiltin from = ms_ty_builtin(types, ms_facts_type(&scan->module->facts, recv->id));
  const MsBuiltin to = ms_ty_builtin(types, ms_facts_type(&scan->module->facts, expr->id));
  if (!ms_builtin_is_int(from) && !ms_builtin_is_float(from)) return false;
  const bool lossless_order =
      !wrapping && from != to &&
      ((ms_builtin_is_int(from) && ms_builtin_is_int(to)) || (from == MS_BUILTIN_Float32 && to == MS_BUILTIN_Float));
  *out = (NumConv){recv, from, to, method, wrapping, lossless_order};
  return true;
}

static void attach_replace_fix(const Scan *scan, MsLintFinding *found, const MsExpr *whole, const MsExpr *keep) {
  const MsSpan src = scan->module->source;
  size_t kfrom = ms_expr_start(keep).offset, kto = keep->end.offset;
  if (!ms_lint_balance_parens(src, &kfrom, &kto)) return;
  const MsSpan text = ms_span_of(src.ptr + kfrom, kto - kfrom);
  size_t from = ms_expr_start(whole).offset, to = whole->end.offset;
  if (!ms_lint_balance_parens(src, &from, &to)) return;
  const bool wrap = keep->kind == MS_E_BINARY || keep->kind == MS_E_UNARY || keep->kind == MS_E_MATCH ||
                    keep->kind == MS_E_LAMBDA;
  set_fix(found, ms_lint_pos_at(src, from), ms_lint_pos_at(src, to),
          ms_message_format(scan->arena, wrap ? "(%S)" : "%S", text));
}

static bool parse_int_literal(const Scan *scan, const MsExpr *expr, bool *neg, uint64_t *mag) {
  *neg = false;
  if (expr->kind == MS_E_UNARY && expr->op == MS_U_NEG && expr->u.bin.left != NULL) {
    *neg = true;
    expr = expr->u.bin.left;
  }
  if (expr->kind != MS_E_NUMBER) return false;
  const MsSpan raw = ms_names_span(scan->program->names, expr->u.sym);
  if (raw.len == 0 || raw.ptr[0] == 'b' || raw.ptr[0] == '\'') return false;
  size_t i = 0;
  uint64_t base = 10;
  if (raw.len > 2 && raw.ptr[0] == '0') {
    const uint8_t c = raw.ptr[1];
    if (c == 'x' || c == 'X') { base = 16; i = 2; }
    else if (c == 'b' || c == 'B') { base = 2; i = 2; }
    else if (c == 'o' || c == 'O') { base = 8; i = 2; }
  }
  uint64_t val = 0;
  bool any = false;
  for (; i < raw.len; i++) {
    const uint8_t c = raw.ptr[i];
    if (c == '_') continue;
    uint64_t d = 16;
    if (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
    else if (base == 16 && c >= 'a' && c <= 'f') d = (uint64_t)(c - 'a' + 10);
    else if (base == 16 && c >= 'A' && c <= 'F') d = (uint64_t)(c - 'A' + 10);
    else return false;
    if (d >= base || val > (UINT64_MAX - d) / base) return false;
    val = val * base + d;
    any = true;
  }
  if (!any) return false;
  if (val == 0) *neg = false;
  *mag = val;
  return true;
}

static bool int_literal_fits(MsBuiltin b, bool neg, uint64_t mag) {
  switch (b) {
    case MS_BUILTIN_UInt8: return !neg && mag <= 255;
    case MS_BUILTIN_UInt16: return !neg && mag <= 65535;
    case MS_BUILTIN_UInt32: return !neg && mag <= UINT32_MAX;
    case MS_BUILTIN_UInt64: return !neg;
    case MS_BUILTIN_Int8: return neg ? mag <= 128 : mag <= 127;
    case MS_BUILTIN_Int16: return neg ? mag <= 32768 : mag <= 32767;
    case MS_BUILTIN_Int32: return neg ? mag <= (uint64_t)INT32_MAX + 1 : mag <= INT32_MAX;
    case MS_BUILTIN_Int: return neg ? mag <= (uint64_t)INT64_MAX + 1 : mag <= INT64_MAX;
    default: return false;
  }
}

static bool is_msl162_widened_byte(const Scan *scan, const MsExpr *cmp) {
  const int value = decimal_value(scan, cmp->u.bin.right);
  if (value < 0 || !is_character_byte(value, cmp->op != MS_B_EQ && cmp->op != MS_B_NE)) return false;
  const MsExpr *left = cmp->u.bin.left;
  return left->kind == MS_E_CALL && left->u.call.args.len == 0 && left->u.call.callee->kind == MS_E_MEMBER &&
         ms_span_is_text(ms_names_span(scan->program->names, left->u.call.callee->u.member.name), "to_int") &&
         is_uint8(scan, left->u.call.callee->u.member.left);
}

static bool is_unsigned_zero_order(MsBuiltin from, uint32_t op, bool conv_on_left, bool neg, uint64_t mag) {
  if (!is_unsigned_int_builtin(from) || neg || mag != 0) return false;
  return conv_on_left ? (op == MS_B_LT || op == MS_B_GE) : (op == MS_B_GT || op == MS_B_LE);
}

static void check_redundant_conv_call(const Scan *scan, const MsExpr *call) {
  NumConv conv;
  if (!parse_num_conv(scan, call, &conv)) return;
  const char *from_name = num_builtin_name(conv.from);
  if (from_name == NULL) return;
  if (conv.from == conv.to && conv.recv->kind != MS_E_NUMBER) {
    MsLintFinding *f = ms_lint_add(
        scan->findings, "MSL173", scan->file, ms_expr_start(call),
        ms_message_format(scan->arena, "`.%S()` converts a value that is already `%s`; drop `.%S()`",
                          conv.method, from_name, conv.method));
    attach_replace_fix(scan, f, call, conv.recv);
    return;
  }
  NumConv inner;
  if ((ms_builtin_is_int(conv.to) || ms_builtin_is_float(conv.to)) && parse_num_conv(scan, conv.recv, &inner) &&
      inner.lossless_order && inner.from == conv.to) {
    const char *orig = num_builtin_name(inner.from);
    if (orig == NULL) return;
    MsLintFinding *f = ms_lint_add(
        scan->findings, "MSL173", scan->file, ms_expr_start(call),
        ms_message_format(scan->arena, "`.%S().%S()` widens `%s` and converts back to `%s`; use the value directly",
                          inner.method, conv.method, orig, orig));
    attach_replace_fix(scan, f, call, inner.recv);
    return;
  }
  if (is_unsigned_int_builtin(conv.to) && conv.recv->kind == MS_E_BINARY &&
      (conv.recv->op == MS_B_BITAND || conv.recv->op == MS_B_BITOR || conv.recv->op == MS_B_BITXOR)) {
    const MsExpr *bl = conv.recv->u.bin.left, *br = conv.recv->u.bin.right;
    bool neg = false;
    uint64_t mag = 0;
    const bool left_conv = parse_num_conv(scan, bl, &inner) && inner.lossless_order && inner.from == conv.to &&
                           parse_int_literal(scan, br, &neg, &mag) && int_literal_fits(conv.to, neg, mag);
    const bool right_conv = !left_conv && parse_num_conv(scan, br, &inner) && inner.lossless_order &&
                            inner.from == conv.to && parse_int_literal(scan, bl, &neg, &mag) &&
                            int_literal_fits(conv.to, neg, mag);
    if (left_conv || right_conv) {
      const char *orig = num_builtin_name(conv.to);
      ms_lint_add(scan->findings, "MSL173", scan->file, ms_expr_start(call),
                  ms_message_format(scan->arena,
                                    "`.%S()` widens `%s` only to mask and convert back with `.%S()`; operate on `%s` directly",
                                    inner.method, orig, conv.method, orig));
    }
  }
}

static void check_widened_mask_cmp(const Scan *scan, const MsExpr *bin, const MsExpr *lit) {
  if (bin->kind != MS_E_BINARY ||
      (bin->op != MS_B_BITAND && bin->op != MS_B_BITOR && bin->op != MS_B_BITXOR)) {
    return;
  }
  bool vneg = false, mneg = false;
  uint64_t vmag = 0, mmag = 0;
  if (!parse_int_literal(scan, lit, &vneg, &vmag)) return;
  NumConv c;
  const MsExpr *conv_expr = NULL;
  if (parse_num_conv(scan, bin->u.bin.left, &c) && c.lossless_order && is_unsigned_int_builtin(c.from) &&
      parse_int_literal(scan, bin->u.bin.right, &mneg, &mmag) && int_literal_fits(c.from, mneg, mmag) &&
      int_literal_fits(c.from, vneg, vmag)) {
    conv_expr = bin->u.bin.left;
  } else if (parse_num_conv(scan, bin->u.bin.right, &c) && c.lossless_order && is_unsigned_int_builtin(c.from) &&
             parse_int_literal(scan, bin->u.bin.left, &mneg, &mmag) && int_literal_fits(c.from, mneg, mmag) &&
             int_literal_fits(c.from, vneg, vmag)) {
    conv_expr = bin->u.bin.right;
  }
  if (conv_expr == NULL) return;
  const char *orig = num_builtin_name(c.from);
  if (orig == NULL) return;
  MsLintFinding *f = ms_lint_add(
      scan->findings, "MSL173", scan->file, ms_expr_start(conv_expr),
      ms_message_format(scan->arena, "`.%S()` widens `%s` just to mask and compare; operate on `%s` directly",
                        c.method, orig, orig));
  attach_replace_fix(scan, f, conv_expr, c.recv);
}

static void check_widened_comparison(const Scan *scan, const MsExpr *cmp) {
  if (is_msl162_widened_byte(scan, cmp)) return;
  const MsExpr *left = cmp->u.bin.left, *right = cmp->u.bin.right;
  NumConv lc, rc;
  const bool has_l = parse_num_conv(scan, left, &lc) && lc.lossless_order;
  const bool has_r = parse_num_conv(scan, right, &rc) && rc.lossless_order;
  if (has_l && has_r && lc.from == rc.from) {
    const char *orig = num_builtin_name(lc.from);
    if (orig == NULL) return;
    ms_lint_add(scan->findings, "MSL173", scan->file, ms_expr_start(cmp),
                ms_message_format(scan->arena,
                                  "both sides widen `%s` just to compare; compare the `%s` values directly",
                                  orig, orig));
    return;
  }
  if (has_l && ms_builtin_is_int(lc.from)) {
    bool neg = false;
    uint64_t mag = 0;
    if (parse_int_literal(scan, right, &neg, &mag) && int_literal_fits(lc.from, neg, mag) &&
        !is_unsigned_zero_order(lc.from, cmp->op, true, neg, mag)) {
      const char *orig = num_builtin_name(lc.from);
      if (orig != NULL) {
        MsLintFinding *f = ms_lint_add(
            scan->findings, "MSL173", scan->file, ms_expr_start(left),
            ms_message_format(scan->arena, "`.%S()` widens `%s` just to compare; compare `%s` directly",
                              lc.method, orig, orig));
        attach_replace_fix(scan, f, left, lc.recv);
      }
      return;
    }
  }
  if (has_r && ms_builtin_is_int(rc.from)) {
    bool neg = false;
    uint64_t mag = 0;
    if (parse_int_literal(scan, left, &neg, &mag) && int_literal_fits(rc.from, neg, mag) &&
        !is_unsigned_zero_order(rc.from, cmp->op, false, neg, mag)) {
      const char *orig = num_builtin_name(rc.from);
      if (orig != NULL) {
        MsLintFinding *f = ms_lint_add(
            scan->findings, "MSL173", scan->file, ms_expr_start(right),
            ms_message_format(scan->arena, "`.%S()` widens `%s` just to compare; compare `%s` directly",
                              rc.method, orig, orig));
        attach_replace_fix(scan, f, right, rc.recv);
      }
      return;
    }
  }
  check_widened_mask_cmp(scan, left, right);
  check_widened_mask_cmp(scan, right, left);
}

/* ---- MSL174: interpolated or concatenated SQL passed to SQLite ---- */

static bool expr_is_dynamic_sql(const MsExpr *e) {
  if (e == NULL) return false;
  if (e->kind == MS_E_TEXT) {
    for (uint32_t i = 0; i < e->u.text.len; i++) {
      if (e->u.text.ptr[i].expr != NULL) return true;
    }
    return false;
  }
  return e->kind == MS_E_BINARY && e->op == MS_B_ADD;
}

static bool is_sqlite_sql_method(MsSpan name) {
  return ms_span_is_text(name, "execute") || ms_span_is_text(name, "exec_script") ||
         ms_span_is_text(name, "query") || ms_span_is_text(name, "query_as") ||
         ms_span_is_text(name, "query_one") || ms_span_is_text(name, "query_one_as") ||
         ms_span_is_text(name, "query_stream") || ms_span_is_text(name, "query_stream_as") ||
         ms_span_is_text(name, "prepare");
}

static void check_sql_interp_call(const Scan *scan, const MsExpr *expr) {
  const MsCall *fact = ms_facts_call(&scan->module->facts, expr->id);
  if (fact == NULL || fact->callee.kind != MS_REF_METHOD || fact->callee.decl.module >= scan->program->modules.len ||
      fact->arg_count < 2) {
    return;
  }
  const MsSpan mod = ms_names_span(scan->program->names, scan->program->modules.ptr[fact->callee.decl.module].file);
  if (!ms_span_is_text(mod, "@std/db/sqlite.ms")) return;
  const MsExpr *callee = expr->u.call.callee;
  if (callee->kind == MS_E_APPLY) callee = callee->u.apply.left;
  if (callee->kind != MS_E_MEMBER) return;
  const MsSpan mname = ms_names_span(scan->program->names, callee->u.member.name);
  if (!is_sqlite_sql_method(mname)) return;
  const MsCallArg sql_arg = fact->args[1];
  if (sql_arg.source != MS_ARG_WRITTEN) return;
  const MsExpr *arg_expr = NULL;
  for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
    if (expr->u.call.args.ptr[i].value->id == sql_arg.node.node) {
      arg_expr = expr->u.call.args.ptr[i].value;
      break;
    }
  }
  if (!expr_is_dynamic_sql(arg_expr)) return;
  ms_lint_add(scan->findings, "MSL174", scan->file, ms_expr_start(arg_expr),
              ms_message_format(scan->arena,
                                "dynamic SQL string passed to `%S`; pass static SQL and bind values via `params` "
                                "to prevent SQL injection and reuse the statement cache",
                                mname));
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
    check_widened_comparison(scan, expr);
  } else if (expr->kind == MS_E_CALL) {
    check_shared_call(scan, expr);
    check_redundant_conv_call(scan, expr);
    check_sql_interp_call(scan, expr);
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

/* ---- MSL137-MSL142 & MSL154: size and complexity metrics ---- */

static size_t code_lines(MsSpan source) {
  size_t count = 0;
  for (size_t i = 0; i < source.len;) {
    size_t end = i;
    while (end < source.len && source.ptr[end] != '\n') end++;
    size_t at = i;
    while (at < end && (source.ptr[at] == ' ' || source.ptr[at] == '\t' || source.ptr[at] == '\r')) at++;
    if (at < end && !(at + 1 < end && source.ptr[at] == '/' && source.ptr[at + 1] == '/')) count++;
    i = end + 1;
  }
  return count;
}

typedef struct Measure {
  MsVisitor visitor;
  uint32_t depth, deepest, cyclomatic, cognitive;
  size_t last;
  bool else_if;
  uint8_t *absorbed;
} Measure;

static void measure_nest(Measure *m, MsStmts body) {
  m->depth++;
  if (m->depth > m->deepest) m->deepest = m->depth;
  ms_walk_block(&m->visitor, body);
  m->depth--;
}

static bool measure_enter_stmt(void *context, const MsStmt *stmt) {
  Measure *m = context;
  if (stmt->pos.offset > m->last) m->last = stmt->pos.offset;
  if (stmt->kind == MS_S_IF) {
    const MsStmts other = stmt->u.branch.else_body;
    m->cyclomatic++;
    m->cognitive += m->else_if ? 1 : 1 + m->depth;
    m->else_if = false;
    if (stmt->u.branch.cond != NULL) ms_walk_expr(&m->visitor, stmt->u.branch.cond);
    measure_nest(m, stmt->u.branch.body);
    if (other.len == 1 && other.ptr[0]->kind == MS_S_IF) {
      m->else_if = true;
      ms_walk_stmt(&m->visitor, other.ptr[0]);
    } else if (other.len > 0) {
      m->cognitive++;
      measure_nest(m, other);
    }
    return true;
  }
  if (stmt->kind != MS_S_WHILE && stmt->kind != MS_S_FOR) return false;
  m->cyclomatic++;
  m->cognitive += 1 + m->depth;
  const bool loop = stmt->kind == MS_S_WHILE;
  ms_walk_expr(&m->visitor, loop ? stmt->u.loop.cond : stmt->u.each.iter);
  measure_nest(m, loop ? stmt->u.loop.body : stmt->u.each.body);
  return true;
}

static bool measure_enter_expr(void *context, const MsExpr *e) {
  Measure *m = context;
  if (e->end.offset > m->last) m->last = e->end.offset;
  if (e->kind == MS_E_BINARY && (e->op == MS_B_AND || e->op == MS_B_OR)) {
    m->cyclomatic++;
    m->cognitive += m->absorbed[e->id] ? 0 : 1;
    const MsExpr *sides[2] = {e->u.bin.left, e->u.bin.right};
    for (size_t i = 0; i < 2; i++) {
      if (sides[i]->kind == MS_E_BINARY && sides[i]->op == e->op) m->absorbed[sides[i]->id] = 1;
    }
  } else if (e->kind == MS_E_UNARY && e->op == MS_U_TRY) {
    m->cyclomatic++;
  } else if (e->kind == MS_E_MATCH) {
    const bool written = !(e->u.match.arms.len > 0 && e->u.match.arms.ptr[0]->from_if);
    m->cyclomatic += written ? e->u.match.arms.len : 1;
    m->cognitive += 1 + m->depth;
    m->depth++;
    if (m->depth > m->deepest) m->deepest = m->depth;
  } else if (e->kind == MS_E_LAMBDA) {
    m->depth++;
    if (m->depth > m->deepest) m->deepest = m->depth;
  }
  return false;
}

static void measure_leave_expr(void *context, const MsExpr *e) {
  Measure *m = context;
  if (e->kind == MS_E_MATCH || e->kind == MS_E_LAMBDA) m->depth--;
}

static size_t function_end(MsSpan source, size_t last) {
  size_t end = last;
  while (end < source.len && source.ptr[end] != '\n') end++;
  for (size_t at = end; at < source.len;) {
    size_t next = at + 1;
    while (next < source.len && (source.ptr[next] == ' ' || source.ptr[next] == '\t' || source.ptr[next] == '\r')) {
      next++;
    }
    if (next < source.len && source.ptr[next] == '}') {
      end = next + 1;
      at = end;
      while (at < source.len && source.ptr[at] != '\n') at++;
      continue;
    }
    if (next < source.len && (source.ptr[next] == '\n' ||
                              (next + 1 < source.len && source.ptr[next] == '/' && source.ptr[next + 1] == '/'))) {
      while (next < source.len && source.ptr[next] != '\n') next++;
      at = next;
      continue;
    }
    break;
  }
  return end;
}

static void check_limit(const Scan *scan, const MsLintConfig *config, const char *code, MsPos pos, MsSpan name,
                        const char *what, size_t value, MsLintLimit limit) {
  const uint32_t bound = config->limits[limit];
  if (value <= bound) return;
  ms_lint_add(scan->findings, code, scan->file, pos,
              ms_message_format(scan->arena, "`%S`: %s %z, limit %u (lint.limits.%s in ms.toml)", name, what, value,
                                bound, MS_LINT_LIMITS[limit].name));
}

static void check_function_metrics(const Scan *scan, const MsLintConfig *config, uint8_t *absorbed, MsPos pos,
                                   const MsFunc *func) {
  if (!ms_func_has_body(func)) return;
  Measure m = {.cyclomatic = 1, .last = pos.offset, .absorbed = absorbed};
  m.visitor = (MsVisitor){
      .ctx = &m, .enter_stmt = measure_enter_stmt, .enter_expr = measure_enter_expr, .leave_expr = measure_leave_expr};
  ms_walk_callable(&m.visitor, func->params, func->body);
  const MsSpan name = ms_names_span(scan->program->names, func->name);
  const MsSpan source = scan->module->source;
  const size_t fn_lines = code_lines(ms_span_of(source.ptr + pos.offset, function_end(source, m.last) - pos.offset));
  check_limit(scan, config, "MSL138", pos, name, "lines of code", fn_lines, MS_LIMIT_FUNCTION_LINES);
  check_limit(scan, config, "MSL139", pos, name, "parameters", func->params.len, MS_LIMIT_PARAMETERS);
  check_limit(scan, config, "MSL140", pos, name, "nesting depth", m.deepest, MS_LIMIT_NESTING_DEPTH);
  check_limit(scan, config, "MSL141", pos, name, "cyclomatic complexity", m.cyclomatic, MS_LIMIT_CYCLOMATIC);
  check_limit(scan, config, "MSL142", pos, name, "cognitive complexity", m.cognitive, MS_LIMIT_COGNITIVE);
}

void ms_lint_metrics(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, const MsLintConfig *config,
                     MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) return;
  const MsSpan file = ms_names_span(program->names, module->file);
  const size_t lines = code_lines(module->source);
  if (lines > config->limits[MS_LIMIT_FILE_LINES]) {
    ms_lint_add(findings, "MSL137", file, (MsPos){.offset = 0, .line = 1, .column = 1},
                ms_message_format(arena, "this file has %z lines of code; the limit is %u (lint.limits.file_lines in ms.toml)",
                                  lines, config->limits[MS_LIMIT_FILE_LINES]));
  }
  const Scan scan = {arena, program, module, file, findings, false, false};
  uint8_t *absorbed = MS_ARENA_NEW_ARRAY(arena, uint8_t, module->tree->node_count + 1);
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    if (decl->kind == MS_D_FN) {
      check_function_metrics(&scan, config, absorbed, decl->pos, &decl->u.fn);
    } else if (decl->kind == MS_D_IMPL || decl->kind == MS_D_INTERFACE) {
      MsMethod *const *ptr = decl->kind == MS_D_IMPL ? decl->u.impl.methods.ptr : decl->u.iface.methods.ptr;
      const uint32_t len = decl->kind == MS_D_IMPL ? decl->u.impl.methods.len : decl->u.iface.methods.len;
      for (uint32_t m = 0; m < len; m++) check_function_metrics(&scan, config, absorbed, ptr[m]->pos, &ptr[m]->func);
    }
  }
}

void ms_lint_project_size(MsArena *arena, const MsCheckProgram *program, const MsLintConfig *config,
                          MsLintFindingList *findings) {
  size_t total = 0;
  MsSpan first = {0};
  for (uint32_t i = 0; i < program->user_modules; i++) {
    const MsSpan file = ms_names_span(program->names, program->modules.ptr[i].file);
    if (file.len == 0 || file.ptr[0] == '@') continue;
    total += code_lines(program->modules.ptr[i].source);
    if (first.len == 0 || ms_span_compare(file, first) < 0) first = file;
  }
  const uint32_t bound = config->limits[MS_LIMIT_PROJECT_LINES];
  if (total > bound) {
    ms_lint_add(findings, "MSL154", first, (MsPos){.offset = 0, .line = 1, .column = 1},
                ms_message_format(arena, "the project has %z lines of code; the limit is %u (lint.limits.project_lines in ms.toml)",
                                  total, bound));
  }
}
