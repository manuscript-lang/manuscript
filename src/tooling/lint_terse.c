/* Owns the terse rules of lint.h: longer spellings of shorter forms that mean the same thing (MSL118, MSL121,
 * MSL123 to MSL128, MSL130 to MSL132, MSL134, MSL135). */
#include <string.h>

#include "base/message.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/parse.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

MS_LIST_DEFINE(U32List, u32_list, uint32_t)

typedef struct TerseScan {
  MsArena *arena;
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  MsSpan file;
  MsLintFindingList *findings;
  U32List mutable_ids;
  MsName enclosing;
} TerseScan;

static bool name_is(const TerseScan *scan, MsName name, const char *text) {
  return ms_span_is_text(ms_names_span(scan->program->names, name), text);
}

static bool is_name(const MsExpr *e, MsName name) { return e->kind == MS_E_NAME && e->u.sym == name; }

static bool inside(const TerseScan *scan, const char *name) {
  return scan->enclosing != 0 && name_is(scan, scan->enclosing, name);
}

static bool type_is(const TerseScan *scan, MsNode node, MsBuiltin builtin) {
  const MsTy ty = ms_facts_type(&scan->module->facts, node);
  return ty != MS_TY_NONE && ms_ty_is(&scan->program->types, ty, builtin);
}

static bool span_of(const TerseScan *scan, size_t from, size_t to, MsSpan *out) {
  if (from > to || to > scan->module->source.len) return false;
  *out = ms_span_of(scan->module->source.ptr + from, to - from);
  return true;
}

static bool expr_text(const TerseScan *scan, const MsExpr *expr, MsSpan *out) {
  if (!span_of(scan, ms_expr_start(expr).offset, expr->end.offset, out)) return false;
  int64_t open = 0;
  for (size_t i = 0; i < out->len; i++) {
    const uint8_t c = out->ptr[i];
    if (c == '\n') return false;
    open += (c == '(' || c == '[' || c == '{') ? 1 : ((c == ')' || c == ']' || c == '}') ? -1 : 0);
    if (open < 0) return false;
  }
  return open == 0;
}

static bool contains_text(MsSpan text, const char *part) {
  size_t at = 0;
  return ms_span_find(text, ms_span_of_text(part), &at);
}

static void note(const TerseScan *scan, const char *code, MsSpan message, MsPos pos) {
  (void)ms_lint_add(scan->findings, code, scan->file, pos, message);
}

static void report_fix(const TerseScan *scan, const char *code, const char *message, MsPos pos, size_t from, size_t to,
                       MsSpan replacement) {
  MsLintFinding *found = ms_lint_add(scan->findings, code, scan->file, pos, ms_span_of_text(message));
  found->has_fix = true;
  found->fix_pos = ms_lint_pos_at(scan->module->source, from);
  found->fix_end = ms_lint_pos_at(scan->module->source, to);
  found->replacement = replacement;
}

static bool is_path(const MsExpr *e) {
  return e->kind == MS_E_NAME || (e->kind == MS_E_MEMBER && is_path(e->u.member.left));
}

static const MsExpr *member_call(const TerseScan *scan, const MsExpr *e, const char *method, size_t arguments) {
  if (e->kind != MS_E_CALL || e->u.call.callee->kind != MS_E_MEMBER || e->u.call.args.len != arguments ||
      !name_is(scan, e->u.call.callee->u.member.name, method)) {
    return NULL;
  }
  return e->u.call.callee->u.member.left;
}

static bool is_range(const TerseScan *scan, const MsExpr *e) {
  return e->kind == MS_E_CALL && e->u.call.callee->kind == MS_E_NAME && name_is(scan, e->u.call.callee->u.sym, "..");
}

static bool is_void_call(const TerseScan *scan, const MsExpr *e) {
  return e->kind == MS_E_CALL && type_is(scan, e->id, MS_BUILTIN_Void);
}

/* ---- expression rules (MSL118, MSL127, MSL130-MSL132, MSL134, MSL135) ---- */

static void terse_emptiness(const TerseScan *scan, const MsExpr *e, bool condition) {
  if (e->kind != MS_E_BINARY) return;
  if (e->op == MS_B_AND || e->op == MS_B_OR) {
    terse_emptiness(scan, e->u.bin.left, condition);
    terse_emptiness(scan, e->u.bin.right, condition);
    return;
  }
  const MsExpr *right = e->u.bin.right;
  const MsExpr *receiver = right->kind == MS_E_NUMBER && name_is(scan, right->u.sym, "0")
                               ? member_call(scan, e->u.bin.left, "length", 0)
                               : NULL;
  const bool collection = receiver != NULL &&
                          (type_is(scan, receiver->id, MS_BUILTIN_String) ||
                           type_is(scan, receiver->id, MS_BUILTIN_List) ||
                           type_is(scan, receiver->id, MS_BUILTIN_Map) || type_is(scan, receiver->id, MS_BUILTIN_Set));
  MsSpan recv = {0};
  const bool equal = e->op == MS_B_EQ && !condition;
  if (!collection || !expr_text(scan, receiver, &recv) || inside(scan, "is_empty") ||
      (!equal && !((e->op == MS_B_NE || e->op == MS_B_GT) && condition))) {
    return;
  }
  size_t from = ms_expr_start(e).offset, to = right->end.offset;
  if (!ms_lint_balance_parens(scan->module->source, &from, &to)) return;
  const bool wrap = receiver->kind == MS_E_BINARY || receiver->kind == MS_E_UNARY || receiver->kind == MS_E_MATCH ||
                    receiver->kind == MS_E_LAMBDA;
  report_fix(scan, "MSL118", "Use is_empty() instead of comparing length() with 0", e->pos, from, to,
             ms_message_format(scan->arena, wrap ? "%s(%S).is_empty()" : "%s%S.is_empty()", equal ? "" : "not ", recv));
}

static void slice_fallback(const TerseScan *scan, const MsExpr *e) {
  if (e->kind != MS_E_CALL || e->u.call.callee->kind != MS_E_MEMBER ||
      !name_is(scan, e->u.call.callee->u.member.name, "get_or")) {
    return;
  }
  const MsExpr *inner = e->u.call.callee->u.member.left;
  if (inner->kind != MS_E_CALL || inner->u.call.callee->kind != MS_E_MEMBER ||
      !name_is(scan, inner->u.call.callee->u.member.name, "slice") || !type_is(scan, inner->id, MS_BUILTIN_Result)) {
    return;
  }
  note(scan, "MSL132",
       ms_span_of_text("`slice(..).get_or(..)` returns the fallback for any bad range, including an end past the "
                       "length; use `?` to report it, or clamp the end with `min(end, xs.length())` first"),
       e->pos);
}

static void map_update(const TerseScan *scan, const MsStmt *s) {
  const MsExpr *call = s->u.expr;
  const MsExpr *map = call == NULL ? NULL : member_call(scan, call, MS_INDEX_SET, 2);
  if (map == NULL || call->u.call.args.ptr[0].has_name || !is_path(map) || !type_is(scan, map->id, MS_BUILTIN_Map)) {
    return;
  }
  const MsExpr *value = call->u.call.args.ptr[1].value;
  static const char *const SYMBOLS[] = {[MS_B_ADD] = "+=", [MS_B_SUB] = "-=", [MS_B_MUL] = "*=", [MS_B_DIV] = "/=",
                                        [MS_B_REM] = "%="};
  if (value->kind != MS_E_BINARY || value->op < MS_B_ADD || value->op > MS_B_REM) return;
  const MsExpr *again = NULL, *key_expr = NULL;
  MsExpr *idx_left = NULL, *idx_key = NULL;
  if (ms_expr_index(value->u.bin.left, &idx_left, &idx_key) &&
      value->u.bin.left->pos.offset > map->end.offset) {
    again = idx_left;
    key_expr = idx_key;
  } else {
    const MsExpr *lookup = member_call(scan, value->u.bin.left, "get", 0);
    again = lookup == NULL ? NULL : member_call(scan, lookup, "get", 1);
    if (again != NULL && !lookup->u.call.args.ptr[0].has_name) key_expr = lookup->u.call.args.ptr[0].value;
  }
  if (again == NULL || key_expr == NULL || !is_path(key_expr)) return;
  if (key_expr->kind == MS_E_NAME || key_expr->kind == MS_E_MEMBER) {
    const MsTy kty = ms_facts_type(&scan->module->facts, key_expr->id);
    if (kty == MS_TY_NONE || !ms_check_property((MsCheckProgram *)(uintptr_t)scan->program, kty, MS_PROPERTY_CLONABLE))
      return;
  }
  MsSpan map_text = {0}, again_text = {0}, key_text = {0}, index_text = {0}, rest = {0}, whole = {0};
  const MsSpan source = scan->module->source;
  const size_t op_after = value->u.bin.left->end.offset;
  size_t rfrom = ms_expr_start(value->u.bin.right).offset, rto = value->u.bin.right->end.offset;
  if (!ms_lint_balance_parens(source, &rfrom, &rto)) return;
  for (;;) {
    size_t lp = rfrom, rp = rto;
    while (lp > op_after && (source.ptr[lp - 1] == ' ' || source.ptr[lp - 1] == '\t')) lp--;
    while (rp < source.len && (source.ptr[rp] == ' ' || source.ptr[rp] == '\t')) rp++;
    if (lp <= op_after || source.ptr[lp - 1] != '(' || rp >= source.len || source.ptr[rp] != ')') break;
    rfrom = lp - 1;
    rto = rp + 1;
  }
  if (!expr_text(scan, map, &map_text) || !expr_text(scan, again, &again_text) ||
      !expr_text(scan, key_expr, &key_text) || !expr_text(scan, call->u.call.args.ptr[0].value, &index_text) ||
      !span_of(scan, rfrom, rto, &rest)) {
    return;
  }
  const MsSpan cloned = ms_message_format(scan->arena, "%S.clone()", key_text);
  const bool same_index = ms_span_equal(index_text, key_text) || ms_span_equal(index_text, cloned);
  size_t from = s->pos.offset, to = rto;
  if (!ms_lint_balance_parens(source, &from, &to) || from != s->pos.offset) return;
  if (!ms_span_equal(map_text, again_text) || !same_index || !span_of(scan, from, to, &whole) ||
      contains_text(whole, "//") || contains_text(whole, "\n")) {
    return;
  }
  report_fix(scan, "MSL127", "Update the map entry in place with `m[k] op= value`", s->pos, from, to,
             ms_message_format(scan->arena, "%S[%S] %s %S", map_text, key_text, SYMBOLS[value->op], rest));
}

/* ---- name-use helpers for statement rules ---- */

typedef struct Uses {
  const TerseScan *scan;
  MsName name;
  size_t reads, writes;
} Uses;

static MsName path_root(const MsExpr *e) {
  while (e != NULL) {
    if (e->kind == MS_E_NAME) return e->u.sym;
    if (e->kind == MS_E_MEMBER) e = e->u.member.left;
    else return 0;
  }
  return 0;
}

static void uses_stmt(void *context, const MsStmt *s) {
  Uses *uses = context;
  if (s->kind == MS_S_ASSIGN) {
    const MsName root = s->u.assign.member_target ? path_root(s->u.assign.target) : s->u.assign.name;
    if (root == uses->name) uses->writes++;
  }
}

static void check_var_arg(Uses *uses, const MsCall *call, const MsExpr *value) {
  if (path_root(value) != uses->name) return;
  for (uint32_t k = 0; k < call->arg_count; k++) {
    if (call->args[k].source == MS_ARG_WRITTEN && call->args[k].node.node == value->id &&
        (call->args[k].flags & MS_PARAM_VAR) != 0) {
      uses->writes++;
      return;
    }
  }
}

static void uses_expr(void *context, const MsExpr *e) {
  Uses *uses = context;
  if (e->kind == MS_E_NAME && e->u.sym == uses->name) {
    uses->reads++;
  } else if (e->kind == MS_E_CALL) {
    const MsCall *call = ms_facts_call(&uses->scan->module->facts, e->id);
    if (call == NULL) return;
    if (e->u.call.callee->kind == MS_E_MEMBER) {
      check_var_arg(uses, call, e->u.call.callee->u.member.left);
    }
    for (uint32_t i = 0; i < e->u.call.args.len; i++) {
      check_var_arg(uses, call, e->u.call.args.ptr[i].value);
    }
  }
}

static Uses uses_in(const TerseScan *scan, MsName name, const MsStmt *const *stmts, size_t count) {
  Uses uses = {.scan = scan, .name = name};
  const MsVisitor visitor = {.ctx = &uses, .stmt = uses_stmt, .expr = uses_expr};
  for (size_t i = 0; i < count; i++) ms_walk_stmt(&visitor, stmts[i]);
  return uses;
}

static size_t expr_reads(const TerseScan *scan, MsName name, const MsExpr *e) {
  Uses uses = {.scan = scan, .name = name};
  const MsVisitor visitor = {.ctx = &uses, .stmt = uses_stmt, .expr = uses_expr};
  ms_walk_expr(&visitor, e);
  return uses.reads;
}

static void has_call_expr(void *ctx, const MsExpr *e) {
  if (e->kind == MS_E_CALL) *(bool *)ctx = true;
}

static void has_probe_expr(void *ctx, const MsExpr *e) {
  if (e->kind == MS_E_PROBE || (e->kind == MS_E_UNARY && e->op == MS_U_TRY)) *(bool *)ctx = true;
}

static MsName bound_name(const MsStmt *s) {
  return s->kind == MS_S_BIND && s->u.bind.pattern->kind == MS_P_NAME ? s->u.bind.pattern->u.name : 0;
}

static bool is_mutable_binding(const TerseScan *scan, const MsExpr *name) {
  const MsRef *ref = ms_facts_ref(&scan->module->facts, name->id);
  if (ref == NULL || (ref->kind != MS_REF_LOCAL && ref->kind != MS_REF_PARAM)) return false;
  for (size_t i = 0; i < scan->mutable_ids.len; i++) {
    if (scan->mutable_ids.ptr[i] == ref->decl.node) return true;
  }
  return false;
}

/* ---- statement rules (MSL121, MSL123-MSL126, MSL128) ---- */

static void default_then_reassign(const TerseScan *scan, MsStmts body, size_t at) {
  if (at + 1 >= body.len) return;
  const MsStmt *first = body.ptr[at], *second = body.ptr[at + 1];
  const MsName name = bound_name(first);
  if (name == 0 || !first->u.bind.is_mutable || first->u.bind.ty != NULL || first->u.bind.has_group ||
      second->kind != MS_S_IF || second->u.branch.binding != NULL || second->u.branch.body.len != 1 ||
      second->u.branch.else_body.len != 0) {
    return;
  }
  const MsExpr *def = first->u.bind.value, *cond = second->u.branch.cond;
  const MsStmt *only = second->u.branch.body.ptr[0];
  if (only->kind != MS_S_ASSIGN || only->u.assign.member_target || only->u.assign.has_compound ||
      only->u.assign.name != name) {
    return;
  }
  const MsExpr *replacement = only->u.assign.value;
  bool simple = def->kind == MS_E_NUMBER || def->kind == MS_E_BOOL || def->kind == MS_E_NAME;
  if (def->kind == MS_E_TEXT) {
    simple = true;
    for (uint32_t i = 0; i < def->u.text.len; i++) simple = simple && def->u.text.ptr[i].expr == NULL;
  }
  const bool scalar = type_is(scan, def->id, MS_BUILTIN_String) || type_is(scan, def->id, MS_BUILTIN_Int) ||
                      type_is(scan, def->id, MS_BUILTIN_Float) || type_is(scan, def->id, MS_BUILTIN_Bool);
  bool cond_calls = false;
  const MsVisitor call_v = {.ctx = &cond_calls, .expr = has_call_expr};
  ms_walk_expr(&call_v, cond);
  const bool moves = def->kind == MS_E_NAME && is_mutable_binding(scan, def) && cond_calls;
  const Uses later = uses_in(scan, name, (const MsStmt *const *)body.ptr + at + 2, body.len - at - 2);
  if (!simple || !scalar || moves || later.writes > 0 ||
      expr_reads(scan, name, cond) + expr_reads(scan, name, replacement) > 0) {
    return;
  }
  const size_t from = first->pos.offset;
  const MsSpan source = scan->module->source;
  size_t to = replacement->end.offset;
  while (to < source.len &&
         (source.ptr[to] == ' ' || source.ptr[to] == '\t' || source.ptr[to] == '\n' || source.ptr[to] == '\r')) {
    to++;
  }
  if (to >= source.len || source.ptr[to] != '}') return;
  to++;
  MsSpan whole = {0}, a = {0}, c = {0}, b = {0};
  if (!span_of(scan, from, to, &whole) || !expr_text(scan, def, &a) || !expr_text(scan, cond, &c) ||
      !expr_text(scan, replacement, &b) || contains_text(whole, "//")) {
    return;
  }
  report_fix(scan, "MSL121", "Write the default and the override as one `x := if c { b } else { a }`", first->pos, from,
             to,
             ms_message_format(scan->arena, "%S := if %S { %S } else { %S }", ms_names_span(scan->program->names, name),
                               c, b, a));
}

static bool is_void_type(const TerseScan *scan, const MsTypeRef *type) {
  return type != NULL && type->kind == MS_TYPE_NAMED && name_is(scan, type->name, "Void");
}

static void terse_trailing_return(const TerseScan *scan, const MsFunc *func) {
  const MsTypeRef *rt = func->result;
  if (rt == NULL || rt->kind != MS_TYPE_NAMED) return;
  const bool result = name_is(scan, rt->name, "Result") && rt->args.len == 1 && is_void_type(scan, rt->args.ptr[0]);
  if (func->body.len < 2 || !(result || is_void_type(scan, rt))) return;
  const MsStmt *last = func->body.ptr[func->body.len - 1];
  if (last->kind != MS_S_RETURN) return;
  const MsExpr *value = last->u.expr;
  bool redundant = false;
  if (value == NULL || value->kind == MS_E_VOID) {
    redundant = !result;
  } else if (result && value->kind == MS_E_CALL && value->u.call.callee->kind == MS_E_NAME &&
             name_is(scan, value->u.call.callee->u.sym, "ok")) {
    const size_t n = value->u.call.args.len;
    redundant = n == 0 || (n == 1 && !value->u.call.args.ptr[0].has_name && value->u.call.args.ptr[0].value->kind == MS_E_VOID);
  }
  if (!redundant) return;
  const MsSpan source = scan->module->source;
  size_t from = last->pos.offset, to = value == NULL ? from + 6 : value->end.offset;
  if (value != NULL && !ms_lint_balance_parens(source, &from, &to)) return;
  while (from > 0 && (source.ptr[from - 1] == ' ' || source.ptr[from - 1] == '\t')) from--;
  while (to < source.len && (source.ptr[to] == ' ' || source.ptr[to] == '\t')) to++;
  if (to + 1 < source.len && source.ptr[to] == '\r' && source.ptr[to + 1] == '\n') to += 2;
  else if (to < source.len && source.ptr[to] == '\n') to += 1;
  else if (to < source.len) return;
  MsSpan line = {0};
  if (!span_of(scan, from, to, &line) || contains_text(line, "//") || from == 0 || source.ptr[from - 1] != '\n') return;
  report_fix(scan, "MSL128", "Drop the final return: the end of the function already returns it", last->pos, from, to,
             (MsSpan){0});
}

static void temp_return(const TerseScan *scan, MsStmts body, size_t at) {
  if (at + 1 >= body.len) return;
  const MsStmt *first = body.ptr[at], *second = body.ptr[at + 1];
  const MsName name = bound_name(first);
  if (name == 0 || first->u.bind.ty != NULL || first->u.bind.has_group || second->kind != MS_S_RETURN ||
      second->u.expr == NULL || !is_name(second->u.expr, name)) {
    return;
  }
  size_t from = first->pos.offset, to = second->u.expr->end.offset;
  if (!ms_lint_balance_parens(scan->module->source, &from, &to)) return;
  MsSpan whole = {0}, value = {0};
  if (!span_of(scan, from, to, &whole) || !expr_text(scan, first->u.bind.value, &value) || contains_text(whole, "//")) {
    return;
  }
  report_fix(scan, "MSL126", "Return the value directly instead of binding it first", first->pos, from, to,
             ms_message_format(scan->arena, "return %S", value));
}

static void ends_expr(void *ctx, const MsExpr *e) {
  size_t *end = ctx;
  if (e->end.offset > *end) *end = e->end.offset;
}

static bool name_char(uint8_t c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 0x80;
}

static size_t count_in(MsSpan text, MsSpan pattern) {
  size_t count = 0;
  for (size_t i = 0; pattern.len > 0 && i + pattern.len <= text.len;) {
    if (ms_span_equal(ms_span_of(text.ptr + i, pattern.len), pattern)) {
      count++;
      i += pattern.len;
    } else {
      i++;
    }
  }
  return count;
}

static bool assigned_in(MsSpan text, MsSpan pattern) {
  for (size_t i = 0; pattern.len > 0 && i + pattern.len <= text.len; i++) {
    if (!ms_span_equal(ms_span_of(text.ptr + i, pattern.len), pattern)) continue;
    size_t at = i + pattern.len;
    while (at < text.len && text.ptr[at] == ' ') at++;
    if (at + 1 < text.len && (text.ptr[at] == '<' || text.ptr[at] == '>') && text.ptr[at + 1] == text.ptr[at]) at += 2;
    else if (at < text.len && memchr("+-*/%&|^", text.ptr[at], 8) != NULL) at++;
    if (at < text.len && text.ptr[at] == '=' && (at + 1 >= text.len || text.ptr[at + 1] != '=')) return true;
  }
  return false;
}

static void index_loop(const TerseScan *scan, const MsStmt *s) {
  if (s->kind != MS_S_FOR) return;
  MsSpan text = {0};
  if (!expr_text(scan, s->u.each.iter, &text) || !ms_span_starts_with_text(text, "0..") ||
      !ms_span_ends_with_text(text, ".length()")) {
    return;
  }
  const MsSpan list = ms_span_of(text.ptr + 3, text.len >= 12 ? text.len - 12 : 0);
  bool plain = list.len > 0;
  for (size_t i = 0; i < list.len; i++) plain = plain && name_char(list.ptr[i]);
  const MsExpr *iter = s->u.each.iter;
  const MsExpr *length = is_range(scan, iter) && iter->u.call.args.len == 2 ? iter->u.call.args.ptr[1].value : NULL;
  if (!plain || length == NULL || length->kind != MS_E_CALL || length->u.call.callee->kind != MS_E_MEMBER ||
      !type_is(scan, length->u.call.callee->u.member.left->id, MS_BUILTIN_List)) {
    return;
  }
  const MsName name = s->u.each.name;
  const Uses uses = uses_in(scan, name, (const MsStmt *const *)s->u.each.body.ptr, s->u.each.body.len);
  size_t end = 0;
  for (uint32_t i = 0; i < s->u.each.body.len; i++) {
    size_t stmt_end = s->u.each.body.ptr[i]->pos.offset;
    const MsVisitor v = {.ctx = &stmt_end, .expr = ends_expr};
    ms_walk_stmt(&v, s->u.each.body.ptr[i]);
    if (stmt_end > end) end = stmt_end;
  }
  MsSpan region = {0};
  const MsSpan var_name = ms_names_span(scan->program->names, name);
  const MsSpan pattern = ms_message_format(scan->arena, "%S[%S]", list, var_name);
  const bool spanned = span_of(scan, s->pos.offset, end, &region);
  if (uses.reads > 0 && uses.reads == (spanned ? count_in(region, pattern) : 0) &&
      !(spanned && assigned_in(region, pattern)) && !inside(scan, "for_each")) {
    note(scan, "MSL123",
         ms_message_format(scan->arena, "Loop over the list directly: `for item in %S { ... }` instead of indexing %S",
                           list, pattern),
         s->pos);
  }
}

static bool appends_to(const TerseScan *scan, const MsStmt *s, MsName name) {
  if (s->kind != MS_S_CALL || s->u.expr == NULL || s->u.expr->kind != MS_E_CALL) return false;
  const MsExpr *callee = s->u.expr->u.call.callee;
  return callee->kind == MS_E_MEMBER && s->u.expr->u.call.args.len == 1 && name_is(scan, callee->u.member.name, "append") &&
         is_name(callee->u.member.left, name);
}

static void accumulate_loop(const TerseScan *scan, MsStmts body, size_t at) {
  if (at + 1 >= body.len) return;
  const MsStmt *first = body.ptr[at], *second = body.ptr[at + 1];
  const MsName name = bound_name(first);
  if (name == 0 || !first->u.bind.is_mutable || second->kind != MS_S_FOR || second->u.each.body.len != 1) return;
  bool probed = false;
  const MsVisitor pv = {.ctx = &probed, .expr = has_probe_expr};
  ms_walk_stmt(&pv, second);
  if (probed) return;
  const MsExpr *value = first->u.bind.value;
  const MsStmt *only = second->u.each.body.ptr[0];
  MsSpan written = {0};
  const bool empty_list = (value->kind == MS_E_LIST && value->u.list.len == 0) ||
                          (expr_text(scan, value, &written) && ms_span_starts_with_text(written, "List[") &&
                           ms_span_ends_with_text(written, "]()"));
  const bool guarded = only->kind == MS_S_IF && only->u.branch.binding == NULL && only->u.branch.else_body.len == 0 &&
                       only->u.branch.body.len == 1 && appends_to(scan, only->u.branch.body.ptr[0], name);
  if (empty_list && (appends_to(scan, only, name) || guarded) && !inside(scan, "map") && !inside(scan, "filter")) {
    note(scan, "MSL124",
         ms_span_of_text("Build the list with `xs.map(x => ...)` or `xs.filter(x => ...)` instead of a loop that appends"),
         first->pos);
  } else if (value->kind == MS_E_NUMBER && only->kind == MS_S_ASSIGN && !only->u.assign.member_target &&
             only->u.assign.name == name && only->u.assign.has_compound && only->u.assign.compound == MS_B_ADD &&
             !is_range(scan, second->u.each.iter) && !inside(scan, "sum")) {
    note(scan, "MSL124", ms_span_of_text("Total with `xs.sum()` or `xs.map(...).sum()` instead of a loop that adds"),
         first->pos);
  }
}

static void append_all(const TerseScan *scan, const MsStmt *s) {
  if (s->kind != MS_S_FOR || s->u.each.body.len != 1) return;
  const MsStmt *only = s->u.each.body.ptr[0];
  if (only->kind != MS_S_CALL || only->u.expr == NULL || only->u.expr->kind != MS_E_CALL ||
      only->u.expr->u.call.callee->kind != MS_E_MEMBER || only->u.expr->u.call.args.len != 1) {
    return;
  }
  const MsExpr *call = only->u.expr, *arg = call->u.call.args.ptr[0].value;
  const MsName name = s->u.each.name;
  bool element = is_name(arg, name);
  if (arg->kind == MS_E_CALL && arg->u.call.args.len == 0 && arg->u.call.callee->kind == MS_E_MEMBER) {
    element = name_is(scan, arg->u.call.callee->u.member.name, "clone") && is_name(arg->u.call.callee->u.member.left, name);
  }
  if (element && name_is(scan, call->u.call.callee->u.member.name, "append") && !inside(scan, "extend")) {
    note(scan, "MSL125", ms_span_of_text("Append every element with `out.extend(xs)` instead of a loop"), s->pos);
  }
}

/* ---- visitors and entry point ---- */

static void visit_block(void *ctx, MsStmts body) {
  const TerseScan *scan = ctx;
  for (size_t at = 0; at < body.len; at++) {
    default_then_reassign(scan, body, at);
    temp_return(scan, body, at);
    accumulate_loop(scan, body, at);
    index_loop(scan, body.ptr[at]);
    append_all(scan, body.ptr[at]);
  }
}

static void visit_stmt(void *ctx, const MsStmt *s) {
  const TerseScan *scan = ctx;
  if (s->kind == MS_S_IF && s->u.branch.binding == NULL) {
    terse_emptiness(scan, s->u.branch.cond, true);
  } else if (s->kind == MS_S_WHILE) {
    terse_emptiness(scan, s->u.loop.cond, true);
  } else if (s->kind == MS_S_RETURN && s->u.expr != NULL) {
    terse_emptiness(scan, s->u.expr, true);
  } else if (s->kind == MS_S_CALL) {
    const MsExpr *e = s->u.expr;
    MsSpan recv = {0};
    if (e->kind == MS_E_CALL && e->u.call.callee->kind == MS_E_MEMBER && e->u.call.args.len == 0 &&
        name_is(scan, e->u.call.callee->u.member.name, "get") &&
        type_is(scan, e->u.call.callee->u.member.left->id, MS_BUILTIN_Result) &&
        expr_text(scan, e->u.call.callee->u.member.left, &recv)) {
      note(scan, "MSL130",
           ms_span_of_text("A statement `result.get()` faults when the call fails; write `call()?` in a function that "
                           "returns a Result (`main` can return `Void!`), or `void call()` to ignore the outcome"),
           e->pos);
    }
    if (e->kind == MS_E_CALL && e->u.call.callee->kind == MS_E_NAME && e->u.call.args.len == 1 &&
        name_is(scan, e->u.call.callee->u.sym, "print") &&
        type_is(scan, e->u.call.args.ptr[0].value->id, MS_BUILTIN_Result)) {
      note(scan, "MSL131",
           ms_span_of_text("`print` of a Result shows the `ok(...)` wrapper; write `call()?` in a function that "
                           "returns a Result, or `if value := call() { ... }` to read the success"),
           e->pos);
    }
    map_update(scan, s);
  } else if (s->kind == MS_S_BIND && s->u.bind.pattern->kind == MS_P_NAME && is_void_call(scan, s->u.bind.value)) {
    const MsSpan name = ms_names_span(scan->program->names, s->u.bind.pattern->u.name);
    if (!ms_span_is_text(name, "_")) {
      note(scan, "MSL134",
           ms_message_format(scan->arena,
                             "`%S` would hold Void: the call returns nothing, and sort() and reverse() change their "
                             "receiver in place; call it as a statement, or use sorted() or reversed() for a new list",
                             name),
           s->u.bind.value->pos);
    }
  }
}

static void visit_expr(void *ctx, const MsExpr *e) {
  const TerseScan *scan = ctx;
  if (e->kind == MS_E_BINARY && e->op == MS_B_EQ) terse_emptiness(scan, e, false);
  slice_fallback(scan, e);
  if (e->kind == MS_E_CALL && e->u.call.callee->kind == MS_E_NAME && e->u.call.args.len == 1 &&
      name_is(scan, e->u.call.callee->u.sym, "print") && is_void_call(scan, e->u.call.args.ptr[0].value)) {
    note(scan, "MSL134",
         ms_span_of_text("this prints `void`: the call returns nothing, and sort() and reverse() change their receiver "
                         "in place; call it as a statement, then print the list"),
         e->u.call.args.ptr[0].value->pos);
  }
  const MsExpr *left = member_call(scan, e, "to_string", 0);
  if (left != NULL && type_is(scan, left->id, MS_BUILTIN_Bytes)) {
    note(scan, "MSL135",
         ms_span_of_text("`to_string()` on Bytes gives `Bytes(104, 105)`, not the text; `decode_utf8()` returns the "
                         "text as a `String?`, so write `ok_or(x.decode_utf8(), Error(\"not UTF-8\", kind: \"EBADMSG\"))?`"),
         e->pos);
  }
}

static void mutable_params(TerseScan *scan, MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    if (params.ptr[i]->is_mutable) u32_list_push(&scan->mutable_ids, params.ptr[i]->id);
  }
}

static void mutable_stmt(void *ctx, const MsStmt *s) {
  TerseScan *scan = ctx;
  if (s->kind == MS_S_BIND && s->u.bind.is_mutable) u32_list_push(&scan->mutable_ids, s->u.bind.pattern->id);
}

static void mutable_expr(void *ctx, const MsExpr *e) {
  if (e->kind == MS_E_LAMBDA) mutable_params(ctx, e->u.lambda.params);
}

void ms_lint_terse(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) return;
  TerseScan scan = {
      .arena = arena, .program = program, .module = module, .file = ms_names_span(program->names, module->file),
      .findings = findings};
  const MsVisitor collect = {.ctx = &scan, .stmt = mutable_stmt, .expr = mutable_expr};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    if (decl->kind == MS_D_FN) {
      mutable_params(&scan, decl->u.fn.params);
      terse_trailing_return(&scan, &decl->u.fn);
    } else if (decl->kind == MS_D_IMPL) {
      for (uint32_t m = 0; m < decl->u.impl.methods.len; m++) {
        mutable_params(&scan, decl->u.impl.methods.ptr[m]->func.params);
        terse_trailing_return(&scan, &decl->u.impl.methods.ptr[m]->func);
      }
    }
    ms_walk_decl(&collect, decl);
  }
  const MsVisitor visitor = {.ctx = &scan, .block = visit_block, .stmt = visit_stmt, .expr = visit_expr};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    scan.enclosing = decl->kind == MS_D_FN                                          ? decl->u.fn.name
                     : decl->kind == MS_D_IMPL && decl->u.impl.methods.len == 1 ? decl->u.impl.methods.ptr[0]->func.name
                                                                                : 0;
    ms_walk_decl(&visitor, decl);
  }
  u32_list_free(&scan.mutable_ids);
}
