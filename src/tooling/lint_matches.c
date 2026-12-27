/* Owns match-shape rules (MSL106, MSL107, MSL108, MSL109), syntax-only nested-match checking over `.ms` and `.md`
 * fences, and unconditional self-recursion detection (MSL112). */
#include "base/message.h"
#include "base/strbuild.h"
#include "compiler/syntax/parse.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

/* ---- MSL107 allowance comments and syntax-only fence checking ---- */

static MsSpan line_of(MsSpan text, size_t number) {
  size_t line = 1, start = 0;
  for (size_t i = 0; i < text.len && line < number; i++) {
    if (text.ptr[i] == '\n') {
      line++;
      start = i + 1;
    }
  }
  if (line != number) return (MsSpan){0};
  size_t end = start;
  while (end < text.len && text.ptr[end] != '\n') end++;
  return ms_span_of(text.ptr + start, end - start);
}

static MsSpan trim_space(MsSpan s) {
  while (s.len > 0 && (s.ptr[0] == ' ' || s.ptr[0] == '\t' || s.ptr[0] == '\r' || s.ptr[0] == '\n')) {
    s.ptr++;
    s.len--;
  }
  while (s.len > 0 &&
         (s.ptr[s.len - 1] == ' ' || s.ptr[s.len - 1] == '\t' || s.ptr[s.len - 1] == '\r' || s.ptr[s.len - 1] == '\n')) {
    s.len--;
  }
  return s;
}

bool ms_lint_nested_match_allowed(MsSpan code, size_t line) {
  static const char ALLOWANCE[] = "// manuscript:allow-nested-match ";
  if (line < 2) return false;
  const MsSpan before = trim_space(line_of(code, line - 1));
  const size_t n = sizeof ALLOWANCE - 1;
  return before.len > n && ms_span_starts_with_text(before, ALLOWANCE) &&
         trim_space(ms_span_of(before.ptr + n, before.len - n)).len > 0;
}

static bool next_line(MsSpan text, size_t *cursor, MsSpan *out) {
  if (*cursor > text.len) return false;
  const size_t start = *cursor;
  size_t end = start;
  while (end < text.len && text.ptr[end] != '\n') end++;
  *out = ms_span_of(text.ptr + start, end - start);
  *cursor = end < text.len ? end + 1 : text.len + 1;
  return true;
}

static MsSpan wrap_fragment(MsArena *arena, MsSpan code, size_t *removed_indent) {
  size_t common = SIZE_MAX, cursor = 0;
  MsSpan text;
  while (next_line(code, &cursor, &text)) {
    if (trim_space(text).len == 0) continue;
    size_t n = 0;
    while (n < text.len && (text.ptr[n] == ' ' || text.ptr[n] == '\t')) n++;
    if (n < common) common = n;
  }
  const size_t drop = common == SIZE_MAX ? 0 : common;
  *removed_indent = drop;
  MsStrBuild out = ms_strbuild_new();
  ms_strbuild_append_text(&out, "fn fragment() Void {\n");
  cursor = 0;
  while (next_line(code, &cursor, &text)) {
    const size_t skip = text.len >= drop ? drop : 0;
    ms_strbuild_append_text(&out, "    ");
    ms_strbuild_append(&out, ms_span_of(text.ptr + skip, text.len - skip));
    ms_strbuild_append_byte(&out, '\n');
  }
  ms_strbuild_append_text(&out, "}\n");
  return ms_message_take_builder(arena, &out);
}

static void lint_unit(MsArena *arena, MsSpan file, MsSpan code, size_t first_line, MsLintFindingList *findings) {
  MsNames names;
  ms_names_init(&names);
  MsModule module = {0};
  MsDiag diag = {0};
  size_t shift = 0, removed = 0;
  bool parsed = ms_parse(arena, &names, code, &module, &diag);
  if (!parsed || module.ndecls == 0) {
    module = (MsModule){0};
    diag = (MsDiag){0};
    parsed = ms_parse(arena, &names, wrap_fragment(arena, code, &removed), &module, &diag);
    shift = 1;
  }
  if (parsed) {
    const size_t start = findings->len;
    ms_lint_nested_matches(&module, file, findings);
    size_t kept = start;
    for (size_t i = start; i < findings->len; i++) {
      MsLintFinding *f = &findings->ptr[i];
      const size_t within = f->pos.line - shift;
      if (ms_lint_nested_match_allowed(code, within)) continue;
      f->pos.line = (uint32_t)(first_line + within - 1);
      if (shift != 0 && f->pos.column > 4) f->pos.column = (uint32_t)(f->pos.column - 4 + removed);
      findings->ptr[kept++] = *f;
    }
    findings->len = kept;
  }
  ms_names_free(&names);
}

void ms_lint_syntax(MsArena *arena, MsSpan file, MsSpan source, MsLintFindingList *findings) {
  if (!ms_span_ends_with_text(file, ".md")) {
    lint_unit(arena, file, source, 1, findings);
    return;
  }
  size_t body_start = 0, body_line = 0, offset = 0;
  bool open = false;
  for (size_t line = 1; offset <= source.len; line++) {
    size_t end = offset;
    while (end < source.len && source.ptr[end] != '\n') end++;
    MsSpan text = ms_span_of(source.ptr + offset, end - offset);
    if (text.len > 0 && text.ptr[text.len - 1] == '\r') text.len--;
    if (!open && (ms_span_is_text(text, "```manuscript") || ms_span_is_text(text, "```ms"))) {
      open = true;
      body_start = end < source.len ? end + 1 : end;
      body_line = line + 1;
    } else if (open && ms_span_is_text(text, "```")) {
      open = false;
      lint_unit(arena, file, ms_span_of(source.ptr + body_start, offset >= body_start ? offset - body_start : 0),
                body_line, findings);
    }
    if (end >= source.len) break;
    offset = end + 1;
  }
}

/* ---- MSL106, MSL107, MSL108, MSL109: match shape ---- */

typedef struct MatchScan {
  MsArena *arena;
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  MsSpan file;
  MsName enclosing;
  size_t depth;
  MsLintFindingList *findings;
} MatchScan;

static bool is_written_match(const MsExpr *expr) {
  return expr->kind == MS_E_MATCH && !(expr->u.match.arms.len > 0 && expr->u.match.arms.ptr[0]->from_if);
}

static MsSpan path_text(const MatchScan *scan, const MsExpr *path) {
  if (path->kind == MS_E_NAME) return ms_names_span(scan->program->names, path->u.sym);
  if (path->kind == MS_E_MEMBER) return ms_names_span(scan->program->names, path->u.member.name);
  return (MsSpan){0};
}

static bool scope_has_type_or_case(const MsCheckProgram *program, const MsScope *scope, MsName name) {
  const MsSymbolId *direct = ms_scope_get(scope, name);
  if (direct != NULL && *direct != 0) {
    const MsSymbol *sym = &program->symbols.ptr[*direct];
    if (sym->kind == MS_SYMBOL_TYPE || sym->kind == MS_SYMBOL_ALIAS) return true;
  }
  size_t cursor = 0;
  uint32_t key = 0;
  MsSymbolId *val = NULL;
  while (ms_scope_next(scope, &cursor, &key, &val)) {
    if (*val == 0) continue;
    const MsSymbol *sym = &program->symbols.ptr[*val];
    if (sym->kind != MS_SYMBOL_TYPE || sym->def == 0) continue;
    const MsDef *def = ms_defs_get(&program->defs, sym->def);
    size_t ci = 0;
    if (def->kind == MS_TY_ALTERNATIVE && ms_def_find_case(def, name, &ci)) return true;
  }
  return false;
}

static bool payload_type_has_case(const MatchScan *scan, MsTy scrutinee, const MsArmPat *pat, uint32_t binding_index,
                                  MsName name) {
  const MsCheckProgram *program = scan->program;
  const MsDef *def = ms_check_def_of(program, scrutinee);
  if (def == NULL || def->kind != MS_TY_ALTERNATIVE) return false;
  size_t ci = 0;
  if (ms_def_find_case(def, name, &ci)) return true;
  const MsSpan arm_name = path_text(scan, pat->path);
  for (size_t i = 0; i < def->cases.len; i++) {
    const MsTyCase *kase = &def->cases.ptr[i];
    if (!ms_span_equal(ms_names_span(program->names, kase->name), arm_name)) continue;
    if (binding_index < kase->fields.len) {
      const MsTy field_ty = kase->fields.ptr[binding_index].ty;
      const MsDef *field_def = ms_check_def_of(program, field_ty);
      if (field_def != NULL && field_def->kind == MS_TY_ALTERNATIVE && ms_def_find_case(field_def, name, &ci)) {
        return true;
      }
      const MsTyTable *types = &program->types;
      if (ms_ty_kind(types, field_ty) == MS_TY_VARIABLE) {
        const size_t nargs = ms_ty_arg_count(types, scrutinee);
        const MsTy *args = ms_ty_args(types, scrutinee);
        for (size_t v = 0; v < def->variables.len && v < nargs; v++) {
          if (def->variables.ptr[v] == field_ty) {
            const MsDef *arg_def = ms_check_def_of(program, args[v]);
            if (arg_def != NULL && arg_def->kind == MS_TY_ALTERNATIVE && ms_def_find_case(arg_def, name, &ci)) {
              return true;
            }
          }
        }
      }
    }
    break;
  }
  return false;
}

static void shadowed_payloads(MatchScan *scan, const MsExpr *expr) {
  const MsTy scrutinee = ms_facts_type(&scan->module->facts, expr->u.match.scrutinee->id);
  for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    const uint32_t npats = ms_arm_pat_count(arm);
    for (uint32_t pi = 0; pi < npats; pi++) {
      const MsArmPat pat = ms_arm_pat_at(arm, pi);
      for (uint32_t j = 0; j < pat.bindings.len; j++) {
        const MsArmBinding b = pat.bindings.ptr[j];
        const MsSpan text = ms_names_span(scan->program->names, b.name);
        if (text.len == 0 || text.ptr[0] < 'A' || text.ptr[0] > 'Z') continue;
        if (scope_has_type_or_case(scan->program, &scan->module->scope, b.name) ||
            scope_has_type_or_case(scan->program, &scan->module->imports, b.name) ||
            (scrutinee != MS_TY_NONE && payload_type_has_case(scan, scrutinee, &pat, j, b.name))) {
          ms_lint_add(scan->findings, "MSL106", scan->file, b.pos,
                      ms_message_format(scan->arena,
                                        "Match arm binding '%S' creates a fresh binding instead of matching a type or "
                                        "case; rename it to a lowercase name, or match the case in a helper",
                                        text));
        }
      }
    }
  }
}

static void two_arm(MatchScan *scan, const MsExpr *expr) {
  const MsExpr *scrutinee = expr->u.match.scrutinee;
  if (expr->u.match.arms.len != 2 ||
      (scrutinee->kind == MS_E_NAME && ms_span_is_text(path_text(scan, scrutinee), "self"))) {
    return;
  }
  const MsTy ty = ms_facts_type(&scan->module->facts, scrutinee->id);
  if (ty == MS_TY_NONE) return;
  const MsTyTable *types = &scan->program->types;
  const bool optional = ms_ty_is(types, ty, MS_BUILTIN_Nullable);
  if (!optional && !ms_ty_is(types, ty, MS_BUILTIN_Result)) return;
  if (optional && scan->enclosing != 0 &&
      ms_span_is_text(ms_names_span(scan->program->names, scan->enclosing), "get_or")) {
    return;
  }
  const char *first = optional ? "some" : "ok", *second = optional ? "null" : "error";
  bool has_first = false, has_second = false;
  for (uint32_t i = 0; i < 2; i++) {
    const MsArm *arm = expr->u.match.arms.ptr[i];
    if (ms_arm_pat_count(arm) != 1 || arm->range_end != NULL) return;
    const MsSpan text = arm->bare && optional ? ms_span_of_text("some") : path_text(scan, arm->path);
    has_first = has_first || ms_span_is_text(text, first);
    has_second = has_second || ms_span_is_text(text, second);
  }
  if (has_first && has_second) {
    ms_lint_add(scan->findings, optional ? "MSL108" : "MSL109", scan->file, expr->pos,
                optional
                    ? ms_span_of_text("Matching a nullable with only a payload arm and null; bind it with 'v := x' and "
                                      "test 'if v != null { ... }', or use 'x or default'")
                    : ms_span_of_text("Matching a Result with only ok and error; use a trailing '?', 'if value "
                                      ":= ... { ... }' with 'else { ... }', or a Result method such as get_or(default), "
                                      "is_error, or err"));
  }
}

static void match_enter(void *ctx, const MsExpr *expr) {
  MatchScan *scan = ctx;
  if (!is_written_match(expr)) return;
  if (scan->depth > 0 && (scan->module == NULL || !ms_lint_nested_match_allowed(scan->module->source, expr->pos.line))) {
    ms_lint_add(scan->findings, "MSL107", scan->file, expr->pos,
                ms_span_of_text("Nested match obscures control flow; bind the outer payload with an early exit, use "
                                "a compatible trailing '?', or call a small helper"));
  }
  scan->depth++;
  if (scan->program != NULL) {
    shadowed_payloads(scan, expr);
    two_arm(scan, expr);
  }
}

static void match_leave(void *ctx, const MsExpr *expr) {
  MatchScan *scan = ctx;
  if (is_written_match(expr)) scan->depth--;
}

void ms_lint_matches(MsArena *arena, const MsCheckProgram *program, uint32_t module_index,
                     MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) return;
  MatchScan scan = {arena, program, module, ms_names_span(program->names, module->file), 0, 0, findings};
  const MsVisitor visitor = {.ctx = &scan, .expr = match_enter, .leave_expr = match_leave};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    scan.enclosing = decl->kind == MS_D_FN                                          ? decl->u.fn.name
                     : decl->kind == MS_D_IMPL && decl->u.impl.methods.len == 1 ? decl->u.impl.methods.ptr[0]->func.name
                                                                                : 0;
    ms_walk_decl(&visitor, decl);
  }
}

void ms_lint_nested_matches(const MsModule *tree, MsSpan file, MsLintFindingList *findings) {
  MatchScan scan = {NULL, NULL, NULL, file, 0, 0, findings};
  const MsVisitor visitor = {.ctx = &scan, .expr = match_enter, .leave_expr = match_leave};
  for (uint32_t i = 0; i < tree->ndecls; i++) ms_walk_decl(&visitor, tree->decls[i]);
}

/* ---- MSL112: unconditional self-recursion ---- */

typedef enum RecOutcome { REC_RECURSED, REC_ESCAPED, REC_CONTINUES } RecOutcome;

typedef struct RecScan {
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  uint32_t module_index;
  const MsDecl *own;
  bool check_exit, found;
} RecScan;

static bool always_enter(void *ctx, const MsExpr *expr) {
  RecScan *s = ctx;
  if (s->found) return true;
  if (s->check_exit) {
    if (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY) s->found = true;
    if (expr->kind == MS_E_CALL) {
      const MsTy ty = ms_facts_type(&s->module->facts, expr->id);
      if (ty != MS_TY_NONE && ms_ty_is(&s->program->types, ty, MS_BUILTIN_Never)) s->found = true;
    }
  } else if (expr->kind == MS_E_CALL) {
    const MsRef *ref = ms_facts_ref(&s->module->facts, expr->u.call.callee->id);
    if (ref != NULL && ref->kind == MS_REF_FUNCTION && ref->decl.module == s->module_index &&
        ref->decl.node == s->own->id) {
      s->found = true;
    }
  }
  if (s->found || expr->kind == MS_E_LAMBDA) return true;
  if (expr->kind == MS_E_MATCH) {
    const MsVisitor v = {.ctx = s, .enter_expr = always_enter};
    ms_walk_expr(&v, expr->u.match.scrutinee);
    return true;
  }
  if (expr->kind == MS_E_BINARY && (expr->op == MS_B_AND || expr->op == MS_B_OR)) {
    const MsVisitor v = {.ctx = s, .enter_expr = always_enter};
    ms_walk_expr(&v, expr->u.bin.left);
    return true;
  }
  return false;
}

static bool always_has(const RecScan *base, const MsExpr *expr, bool check_exit) {
  RecScan s = *base;
  s.check_exit = check_exit;
  s.found = false;
  const MsVisitor v = {.ctx = &s, .enter_expr = always_enter};
  ms_walk_expr(&v, expr);
  return s.found;
}

static RecOutcome rec_block(const RecScan *s, MsStmts stmts);

static RecOutcome rec_value(const RecScan *s, const MsExpr *expr, bool returned) {
  if (always_has(s, expr, true)) return REC_ESCAPED;
  if (expr->kind == MS_E_MATCH) {
    if (always_has(s, expr->u.match.scrutinee, false)) return REC_RECURSED;
    bool all_recursed = expr->u.match.arms.len > 0;
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      const MsArm *a = expr->u.match.arms.ptr[i];
      RecOutcome o = rec_block(s, a->body);
      if (o == REC_CONTINUES) o = a->value != NULL ? rec_value(s, a->value, returned) : (returned ? REC_ESCAPED : REC_CONTINUES);
      if (o == REC_ESCAPED) return REC_ESCAPED;
      all_recursed = all_recursed && o == REC_RECURSED;
    }
    return all_recursed ? REC_RECURSED : REC_CONTINUES;
  }
  if (always_has(s, expr, false)) return REC_RECURSED;
  return returned ? REC_ESCAPED : REC_CONTINUES;
}

static RecOutcome rec_loop(const RecScan *s, const MsExpr *head, MsStmts body) {
  const RecOutcome o = rec_value(s, head, false);
  return o == REC_CONTINUES && rec_block(s, body) == REC_ESCAPED ? REC_ESCAPED : o;
}

static RecOutcome rec_stmt(const RecScan *s, const MsStmt *n) {
  switch ((MsStmtKind)n->kind) {
  case MS_S_RETURN: return n->u.expr == NULL ? REC_ESCAPED : rec_value(s, n->u.expr, true);
  case MS_S_BIND: return rec_value(s, n->u.bind.value, false);
  case MS_S_ASSIGN: return rec_value(s, n->u.assign.value, false);
  case MS_S_CALL: return rec_value(s, n->u.expr, false);
  case MS_S_IF: {
    const RecOutcome cond = rec_value(s, n->u.branch.cond, false);
    if (cond != REC_CONTINUES) return cond;
    const RecOutcome a = rec_block(s, n->u.branch.body), b = rec_block(s, n->u.branch.else_body);
    return (a == REC_ESCAPED || b == REC_ESCAPED) ? REC_ESCAPED
           : (a == REC_RECURSED && b == REC_RECURSED) ? REC_RECURSED
                                                      : REC_CONTINUES;
  }
  case MS_S_WHILE: return rec_loop(s, n->u.loop.cond, n->u.loop.body);
  case MS_S_FOR: return rec_loop(s, n->u.each.iter, n->u.each.body);
  default: return REC_CONTINUES;
  }
}

static RecOutcome rec_block(const RecScan *s, MsStmts stmts) {
  for (uint32_t i = 0; i < stmts.len; i++) {
    const RecOutcome o = rec_stmt(s, stmts.ptr[i]);
    if (o != REC_CONTINUES) return o;
  }
  return REC_CONTINUES;
}

void ms_lint_recursion(MsArena *arena, const MsCheckProgram *program, uint32_t module_index,
                       MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) return;
  const MsSpan file = ms_names_span(program->names, module->file);
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    if (decl->kind != MS_D_FN || decl->u.fn.external || decl->u.fn.body.len == 0) continue;
    const RecScan scan = {.program = program, .module = module, .module_index = module_index, .own = decl};
    if (rec_block(&scan, decl->u.fn.body) == REC_RECURSED) {
      ms_lint_add(findings, "MSL112", file, decl->pos,
                  ms_message_format(arena,
                                    "%S calls itself on every path, so it never returns; add a base case that returns "
                                    "before the recursive call",
                                    ms_names_span(program->names, decl->u.fn.name), (MsSpan){0}));
    }
  }
}
