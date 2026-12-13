/* Owns the byte-literal rule of lint.h (MSL162): a `UInt8` written as a number where a character is meant, `c == 34`,
 * `c.to_int() == 34` or `out.append(34)`, is `c == b'"'`. */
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
} Scan;

static bool is_uint8(const Scan *scan, const MsExpr *expr) {
  return ms_ty_is(&scan->program->types, ms_facts_type(&scan->module->facts, expr->id), MS_BUILTIN_UInt8);
}

/* The value of a literal written as plain decimal digits, or -1. */
static int decimal_value(const Scan *scan, const MsExpr *expr) {
  if (expr->kind != MS_E_NUMBER) {
    return -1;
  }
  const MsSpan digits = ms_names_span(scan->program->names, expr->u.sym);
  int value = 0;
  for (size_t i = 0; i < digits.len; i++) {
    if (digits.ptr[i] < '0' || digits.ptr[i] > '9' || value > 255) {
      return -1;
    }
    value = value * 10 + (digits.ptr[i] - '0');
  }
  return digits.len == 0 ? -1 : value;
}

/* Whether `value` reads as a character: printable ASCII, or a tab, line feed or carriage return that `ordering` is not
 * using as a number. */
static bool is_character(int value, bool ordering) {
  if (value >= 32 && value <= 126) {
    return true;
  }
  return !ordering && (value == 9 || value == 10 || value == 13);
}

/* The byte literal for `value`: `b'a'`, `b'\n'`, `b'\''`. */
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

static MsLintFinding *report(const Scan *scan, MsPos pos, int value) {
  return ms_lint_add(scan->findings, "MSL162", scan->file, pos,
                     ms_message_format(scan->arena, "the byte is a character: write `%S`", byte_literal(scan->arena, value)));
}

/* `x == 34` where `34` is a `UInt8`: replace the number with the byte literal. */
static void literal_operand(const Scan *scan, const MsExpr *operand, bool ordering) {
  const int value = decimal_value(scan, operand);
  if (value < 0 || !is_uint8(scan, operand) || !is_character(value, ordering)) {
    return;
  }
  MsLintFinding *found = report(scan, operand->pos, value);
  found->has_fix = true;
  found->fix_pos = operand->pos;
  found->fix_end = operand->end;
  found->replacement = byte_literal(scan->arena, value);
}

static bool is_to_int(const Scan *scan, const MsExpr *call) {
  if (call->kind != MS_E_CALL || call->u.call.args.len != 0 || call->u.call.callee->kind != MS_E_MEMBER) {
    return false;
  }
  const MsExpr *callee = call->u.call.callee;
  return ms_span_is_text(ms_names_span(scan->program->names, callee->u.member.name), "to_int") &&
         is_uint8(scan, callee->u.member.left);
}

/* `c.to_int() == 34`: the byte compares directly, `c == b'"'`. `op_at` is the offset of the operator. */
static void widened_operand(const Scan *scan, MsSpan source, const MsExpr *cmp) {
  const MsExpr *left = cmp->u.bin.left, *right = cmp->u.bin.right;
  const bool ordering = cmp->op != MS_B_EQ && cmp->op != MS_B_NE;
  const int value = decimal_value(scan, right);
  if (value < 0 || !is_character(value, ordering) || !is_to_int(scan, left)) {
    return;
  }
  const size_t from = ms_expr_start(left).offset, op_at = cmp->pos.offset, to = right->end.offset;
  size_t i = op_at;
  while (i > 0 && (source.ptr[i - 1] == ' ' || source.ptr[i - 1] == '\t')) {
    i--;
  }
  const size_t n = sizeof(".to_int()") - 1;
  if (i < from + n || !ms_span_ends_with_text(ms_span_of(source.ptr, i), ".to_int()") || to > source.len || to <= op_at) {
    return;
  }
  size_t value_at = right->pos.offset;
  while (value_at > op_at && (source.ptr[value_at - 1] == ' ' || source.ptr[value_at - 1] == '\t')) {
    value_at--;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, ms_span_of(source.ptr + from, i - n - from));
  ms_strbuild_append_text(&text, " ");
  ms_strbuild_append(&text, ms_span_of(source.ptr + op_at, value_at - op_at));
  ms_strbuild_append_text(&text, " ");
  ms_strbuild_append(&text, byte_literal(scan->arena, value));
  MsLintFinding *found = report(scan, right->pos, value);
  found->has_fix = true;
  found->fix_pos = ms_lint_pos_at(source, from);
  found->fix_end = ms_lint_pos_at(source, to);
  found->replacement = ms_message_take_builder(scan->arena, &text);
}

static bool is_comparison(uint8_t op) {
  return op == MS_B_EQ || op == MS_B_NE || op == MS_B_LT || op == MS_B_GT || op == MS_B_LE || op == MS_B_GE;
}

static void expr_visit(void *ctx, const MsExpr *expr) {
  const Scan *scan = ctx;
  if (expr->kind == MS_E_BINARY && is_comparison(expr->op)) {
    const bool ordering = expr->op != MS_B_EQ && expr->op != MS_B_NE;
    literal_operand(scan, expr->u.bin.left, ordering);
    literal_operand(scan, expr->u.bin.right, ordering);
    widened_operand(scan, scan->module->source, expr);
    return;
  }
  if (expr->kind == MS_E_CALL && expr->u.call.callee->kind == MS_E_MEMBER && expr->u.call.args.len == 1 &&
      ms_span_is_text(ms_names_span(scan->program->names, expr->u.call.callee->u.member.name), "append")) {
    literal_operand(scan, expr->u.call.args.ptr[0].value, false);
  }
}

void ms_lint_bytes(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) {
    return;
  }
  Scan scan = {arena, program, module, ms_names_span(program->names, module->file), findings};
  const MsVisitor visitor = {.ctx = &scan, .expr = expr_visit};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    ms_walk_decl(&visitor, module->tree->decls[i]);
  }
}
