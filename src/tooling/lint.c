/* Owns the lint entry point of lint.h: lexical rules (MSL001/002/133/143), banned-word/Internal-comment scans
 * (MSL159/160), effect reachability checks (MSL116/136), settings/allow filtering (MSL155), and ordering. */
#include "tooling/lint.h"

#include "base/chars.h"
#include "base/message.h"
#include "base/sort.h"
#include "base/strbuild.h"
#include "compiler/syntax/lex.h"
#include "compiler/syntax/walk.h"
#include "tooling/effects_reach.h"

MsLintFinding *ms_lint_add(MsLintFindingList *findings, const char *code, MsSpan file, MsPos pos, MsSpan message) {
  const MsLintRule *rule = ms_lint_rule(ms_span_of_text(code));
  const MsLintFinding finding = {.code = code,
                                 .severity = rule == NULL ? MS_LINT_ERROR : rule->severity,
                                 .file = file,
                                 .pos = pos,
                                 .message = message};
  ms_lint_finding_list_push(findings, finding);
  return &findings->ptr[findings->len - 1];
}

MsPos ms_lint_pos_at(MsSpan source, size_t offset) {
  uint32_t line = 1;
  size_t line_start = 0;
  for (size_t i = 0; i < offset && i < source.len; i++) {
    if (source.ptr[i] == '\n') {
      line++;
      line_start = i + 1;
    }
  }
  return (MsPos){(uint32_t)offset, line, (uint32_t)(offset - line_start + 1)};
}

bool ms_lint_balance_parens(MsSpan source, size_t *from, size_t *to) {
  if (*from >= *to || *to > source.len) return false;
  size_t depth = 0, need_left = 0;
  for (size_t i = *from; i < *to; i++) {
    const uint8_t c = source.ptr[i];
    if (c == '"' || c == '\'') {
      const uint8_t q = c;
      const bool raw = c == '"' && i > *from && source.ptr[i - 1] == 'r' &&
                       (i < *from + 2 || (!ms_ascii_is_alnum(source.ptr[i - 2]) && source.ptr[i - 2] != '_'));
      for (i++; i < *to && source.ptr[i] != q; i++) {
        if (!raw && source.ptr[i] == '\\' && i + 1 < *to) i++;
      }
      continue;
    }
    if (c == '(') depth++;
    else if (c == ')') {
      if (depth > 0) depth--;
      else need_left++;
    }
  }
  while (need_left > 0) {
    size_t p = *from;
    while (p > 0 && (source.ptr[p - 1] == ' ' || source.ptr[p - 1] == '\t')) p--;
    if (p == 0 || source.ptr[p - 1] != '(') return false;
    *from = p - 1;
    need_left--;
  }
  while (depth > 0) {
    size_t p = *to;
    while (p < source.len && (source.ptr[p] == ' ' || source.ptr[p] == '\t')) p++;
    if (p >= source.len || source.ptr[p] != ')') return false;
    *to = p + 1;
    depth--;
  }
  return true;
}

static MsName lint_path_root(const MsExpr *expr) {
  while (expr != NULL) {
    MsExpr *left = NULL, *idx = NULL;
    if (expr->kind == MS_E_MEMBER) {
      expr = expr->u.member.left;
    } else if (ms_expr_index(expr, &left, &idx)) {
      expr = left;
    } else {
      break;
    }
  }
  return expr != NULL && expr->kind == MS_E_NAME ? expr->u.sym : 0;
}

static bool lint_place_aliases(MsName root, MsName other) { return other != 0 && (root == 0 || other == root); }

static bool lint_var_aliases(MsName root, MsName other) { return root == 0 || other == 0 || other == root; }

static const MsCallArg *lint_find_arg(const MsCall *info, const MsExpr *expr) {
  for (uint32_t k = 0; k < info->arg_count; k++) {
    if (info->args[k].source == MS_ARG_WRITTEN && info->args[k].node.node == expr->id) return &info->args[k];
  }
  return NULL;
}

static bool arg_mutates_or_moves(uint8_t flags, bool is_ctor, MsName root, const MsExpr *arg) {
  const MsName ar = lint_path_root(arg);
  if ((flags & MS_PARAM_VAR) != 0 && lint_var_aliases(root, ar)) return true;
  return ((flags & MS_PARAM_MOVE) != 0 || is_ctor) && lint_place_aliases(root, ar);
}

static bool direct_call_mutates(const MsExpr *call, const MsCall *info, MsName root, const MsExpr *skip_expr) {
  if (call->u.call.callee->kind == MS_E_MEMBER) {
    const MsExpr *recv = call->u.call.callee->u.member.left;
    if (recv != skip_expr) {
      const MsCallArg *rarg = lint_find_arg(info, recv);
      if (rarg != NULL && arg_mutates_or_moves(rarg->flags, false, root, recv)) return true;
    }
  }
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *arg = call->u.call.args.ptr[i].value;
    if (arg == skip_expr) continue;
    const MsCallArg *matched = lint_find_arg(info, arg);
    if (arg_mutates_or_moves(matched != NULL ? matched->flags : 0, info->constructor, root, arg)) return true;
  }
  return false;
}

typedef struct {
  const MsModuleInfo *module;
  MsName root;
  uint32_t lambda_depth;
  bool hit;
} SiblingMutScan;

static bool sibling_enter_expr(void *ctx, const MsExpr *expr) {
  SiblingMutScan *s = ctx;
  if (s->hit) return true;
  if (expr->kind == MS_E_LAMBDA) {
    if (s->root == 0) {
      s->hit = true;
      return true;
    }
    s->lambda_depth++;
    return false;
  }
  if (s->lambda_depth > 0 && expr->kind == MS_E_NAME && expr->u.sym == s->root) {
    s->hit = true;
    return true;
  }
  if (expr->kind == MS_E_CALL) {
    const MsCall *nested = ms_facts_call(&s->module->facts, expr->id);
    if (nested != NULL && direct_call_mutates(expr, nested, s->root, NULL)) {
      s->hit = true;
      return true;
    }
  } else if (expr->kind == MS_E_LIST) {
    for (uint32_t i = 0; i < expr->u.list.len; i++) {
      if (lint_place_aliases(s->root, lint_path_root(expr->u.list.ptr[i]))) {
        s->hit = true;
        return true;
      }
    }
  } else if (expr->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < expr->u.map.len; i++) {
      if (lint_place_aliases(s->root, lint_path_root(expr->u.map.ptr[i].key)) ||
          lint_place_aliases(s->root, lint_path_root(expr->u.map.ptr[i].value))) {
        s->hit = true;
        return true;
      }
    }
  }
  return false;
}

static void sibling_leave_expr(void *ctx, const MsExpr *expr) {
  SiblingMutScan *s = ctx;
  if (expr->kind == MS_E_LAMBDA && s->lambda_depth > 0) s->lambda_depth--;
}

static bool sibling_enter_stmt(void *ctx, const MsStmt *stmt) {
  SiblingMutScan *s = ctx;
  if (s->hit) return true;
  if (stmt->kind == MS_S_ASSIGN) {
    const MsName ar = stmt->u.assign.member_target ? lint_path_root(stmt->u.assign.target) : stmt->u.assign.name;
    if (lint_var_aliases(s->root, ar)) {
      s->hit = true;
      return true;
    }
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.value != NULL) {
    if (lint_place_aliases(s->root, lint_path_root(stmt->u.bind.value))) {
      s->hit = true;
      return true;
    }
  }
  return false;
}

static bool sibling_expr_mutates(const MsModuleInfo *module, MsName root, const MsExpr *expr) {
  SiblingMutScan scan = {.module = module, .root = root};
  const MsVisitor v = {
      .ctx = &scan, .enter_expr = sibling_enter_expr, .leave_expr = sibling_leave_expr, .enter_stmt = sibling_enter_stmt};
  ms_walk_expr(&v, expr);
  return scan.hit;
}

bool ms_lint_call_may_mutate(const MsModuleInfo *module, const MsExpr *call, const MsCall *info, const MsExpr *target,
                             const MsExpr *skip_expr) {
  const MsName root = lint_path_root(target);
  if (direct_call_mutates(call, info, root, skip_expr)) return true;
  if (call->u.call.callee->kind == MS_E_MEMBER) {
    const MsExpr *recv = call->u.call.callee->u.member.left;
    if (recv != skip_expr && sibling_expr_mutates(module, root, recv)) return true;
  } else if (call->u.call.callee != skip_expr && sibling_expr_mutates(module, root, call->u.call.callee)) {
    return true;
  }
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    const MsExpr *arg = call->u.call.args.ptr[i].value;
    if (arg != skip_expr && sibling_expr_mutates(module, root, arg)) return true;
  }
  return false;
}

typedef struct {
  const MsModuleInfo *module;
  const MsReach *reach;
  bool impure;
} PredPureScan;

static bool pred_pure_stmt(void *ctx, const MsStmt *stmt) {
  PredPureScan *s = ctx;
  if (s->impure) return true;
  if (stmt->kind == MS_S_ASSIGN) { s->impure = true; return true; }
  return false;
}

static bool pred_pure_expr(void *ctx, const MsExpr *expr) {
  PredPureScan *s = ctx;
  if (s->impure) return true;
  if (expr->kind != MS_E_CALL) return false;
  const MsCall *info = ms_facts_call(&s->module->facts, expr->id);
  if (info == NULL) { s->impure = true; return true; }
  for (uint32_t k = 0; k < info->arg_count; k++) {
    if ((info->args[k].flags & (MS_PARAM_VAR | MS_PARAM_MOVE)) != 0) { s->impure = true; return true; }
  }
  if (info->constructor || info->callee.kind == MS_REF_NATIVE) return false;
  if ((info->callee.kind == MS_REF_FUNCTION || info->callee.kind == MS_REF_METHOD) && s->reach != NULL) {
    const uint32_t node = ms_reach_find(s->reach, info->callee.decl.module, info->callee.decl.node);
    if (node != UINT32_MAX && s->reach->purity[node] == MS_PURITY_PURE) return false;
  }
  s->impure = true;
  return true;
}

bool ms_lint_pred_is_pure(const MsCheckProgram *program, const MsModuleInfo *module, const MsReach *reach,
                          const MsExpr *pred) {
  (void)program;
  if (pred == NULL) return false;
  if (pred->kind == MS_E_LAMBDA) {
    PredPureScan scan = {.module = module, .reach = reach};
    const MsVisitor v = {.ctx = &scan, .enter_stmt = pred_pure_stmt, .enter_expr = pred_pure_expr};
    ms_walk_expr(&v, pred);
    return !scan.impure;
  }
  if (pred->kind == MS_E_NAME && reach != NULL) {
    const MsRef *ref = ms_facts_ref(&module->facts, pred->id);
    if (ref != NULL && ref->kind == MS_REF_FUNCTION) {
      const uint32_t node = ms_reach_find(reach, ref->decl.module, ref->decl.node);
      return node != UINT32_MAX && reach->purity[node] == MS_PURITY_PURE;
    }
  }
  return false;
}

typedef struct {
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  const MsExpr *call;
  const MsExpr *list_recv;
  MsName root;
  size_t c_start, c_end;
  bool scalar_elem;
  uint32_t loop_depth;
  uint32_t lambda_depth;
  bool unsafe;
} ViewReplaceScan;

static bool expr_spans_call(const MsExpr *e, size_t c_start, size_t c_end) {
  return e != NULL && ms_expr_start(e).offset <= c_start && c_end <= e->end.offset;
}

static bool find_call_expr(void *ctx, const MsExpr *expr) {
  const MsExpr **want = ctx;
  if (expr == *want) { *want = NULL; return true; }
  return false;
}

static bool stmt_has_call(const MsStmt *stmt, const MsExpr *call) {
  const MsExpr *want = call;
  const MsVisitor v = {.ctx = &want, .enter_expr = find_call_expr};
  ms_walk_stmt(&v, stmt);
  return want == NULL;
}

static const MsExpr *enclosing_call_child(const MsExpr *outer, size_t c_start, size_t c_end) {
  if (outer->u.call.callee->kind == MS_E_MEMBER && expr_spans_call(outer->u.call.callee->u.member.left, c_start, c_end))
    return outer->u.call.callee->u.member.left;
  for (uint32_t i = 0; i < outer->u.call.args.len; i++) {
    if (expr_spans_call(outer->u.call.args.ptr[i].value, c_start, c_end)) return outer->u.call.args.ptr[i].value;
  }
  return outer->u.call.callee;
}

static bool view_replace_enter_expr(void *ctx, const MsExpr *expr) {
  ViewReplaceScan *s = ctx;
  if (s->unsafe) return true;
  if (expr == s->call) return true;
  if (expr->kind == MS_E_CALL && expr_spans_call(expr, s->c_start, s->c_end)) {
    const MsCall *info = ms_facts_call(&s->module->facts, expr->id);
    const MsExpr *skip = enclosing_call_child(expr, s->c_start, s->c_end);
    if (info == NULL || ms_lint_call_may_mutate(s->module, expr, info, s->list_recv, skip)) {
      s->unsafe = true;
      return true;
    }
    return false;
  }
  if (s->scalar_elem || s->root == 0) return false;
  if (s->loop_depth == 0 && expr->end.offset < s->c_start) return false;
  if (expr->kind == MS_E_LAMBDA) {
    s->lambda_depth++;
    return false;
  }
  if (s->lambda_depth > 0 && expr->kind == MS_E_NAME && expr->u.sym == s->root) { s->unsafe = true; return true; }
  if (expr->kind == MS_E_CALL) {
    const MsCall *info = ms_facts_call(&s->module->facts, expr->id);
    if (info != NULL && direct_call_mutates(expr, info, s->root, NULL)) { s->unsafe = true; return true; }
  } else if (expr->kind == MS_E_LIST) {
    for (uint32_t i = 0; i < expr->u.list.len; i++)
      if (lint_place_aliases(s->root, lint_path_root(expr->u.list.ptr[i]))) { s->unsafe = true; return true; }
  } else if (expr->kind == MS_E_MAP) {
    for (uint32_t i = 0; i < expr->u.map.len; i++)
      if (lint_place_aliases(s->root, lint_path_root(expr->u.map.ptr[i].key)) ||
          lint_place_aliases(s->root, lint_path_root(expr->u.map.ptr[i].value))) { s->unsafe = true; return true; }
  }
  return false;
}

static void view_replace_leave_expr(void *ctx, const MsExpr *expr) {
  ViewReplaceScan *s = ctx;
  if (expr->kind == MS_E_LAMBDA && s->lambda_depth > 0) s->lambda_depth--;
}

static bool view_replace_enter_stmt(void *ctx, const MsStmt *stmt);

static void view_replace_walk_stmts(ViewReplaceScan *s, MsStmts body) {
  const MsVisitor v = {.ctx = s,
                       .enter_expr = view_replace_enter_expr,
                       .leave_expr = view_replace_leave_expr,
                       .enter_stmt = view_replace_enter_stmt};
  for (size_t i = 0; i < body.len && !s->unsafe; i++) ms_walk_stmt(&v, body.ptr[i]);
}

static bool view_replace_enter_stmt(void *ctx, const MsStmt *stmt) {
  ViewReplaceScan *s = ctx;
  if (s->unsafe) return true;
  if ((stmt->kind == MS_S_FOR || stmt->kind == MS_S_WHILE) && stmt_has_call(stmt, s->call)) {
    const MsVisitor v = {.ctx = s,
                         .enter_expr = view_replace_enter_expr,
                         .leave_expr = view_replace_leave_expr,
                         .enter_stmt = view_replace_enter_stmt};
    s->loop_depth++;
    if (stmt->kind == MS_S_FOR) {
      if (stmt->u.each.iter != NULL) ms_walk_expr(&v, stmt->u.each.iter);
      view_replace_walk_stmts(s, stmt->u.each.body);
    } else {
      if (stmt->u.loop.cond != NULL) ms_walk_expr(&v, stmt->u.loop.cond);
      view_replace_walk_stmts(s, stmt->u.loop.body);
    }
    s->loop_depth--;
    return true;
  }
  if (s->scalar_elem) return false;
  if (stmt->kind == MS_S_RETURN && stmt->u.expr != NULL) {
    if (expr_spans_call(stmt->u.expr, s->c_start, s->c_end)) {
      const MsTy rty = ms_facts_type(&s->module->facts, stmt->u.expr->id);
      if (rty == MS_TY_NONE || !ms_ty_is_plain_scalar(&s->program->types, rty)) { s->unsafe = true; return true; }
    } else if (s->root != 0 && (s->loop_depth > 0 || stmt->u.expr->end.offset >= s->c_start) &&
               lint_place_aliases(s->root, lint_path_root(stmt->u.expr))) {
      s->unsafe = true;
      return true;
    }
  }
  if (s->root == 0) return false;
  if (stmt->kind == MS_S_ASSIGN) {
    const size_t end = stmt->u.assign.value != NULL ? stmt->u.assign.value->end.offset : stmt->pos.offset;
    if (s->loop_depth > 0 || end >= s->c_start) {
      const MsName ar = stmt->u.assign.member_target ? lint_path_root(stmt->u.assign.target) : stmt->u.assign.name;
      if (lint_var_aliases(s->root, ar)) { s->unsafe = true; return true; }
    }
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.value != NULL) {
    if ((s->loop_depth > 0 || stmt->u.bind.value->end.offset >= s->c_start) &&
        lint_place_aliases(s->root, lint_path_root(stmt->u.bind.value))) {
      s->unsafe = true;
      return true;
    }
  }
  return false;
}

bool ms_lint_view_replace_safe(const MsCheckProgram *program, const MsModuleInfo *module, const MsDecl *decl,
                               const MsExpr *call, const MsExpr *list_recv) {
  if (decl == NULL || call == NULL || list_recv == NULL) return false;
  const MsTy list_ty = ms_facts_type(&module->facts, list_recv->id);
  const bool scalar_elem = list_ty != MS_TY_NONE && ms_ty_arg_count(&program->types, list_ty) == 1 &&
                           ms_ty_is_plain_scalar(&program->types, ms_ty_args(&program->types, list_ty)[0]);
  ViewReplaceScan scan = {.program = program,
                          .module = module,
                          .call = call,
                          .list_recv = list_recv,
                          .root = lint_path_root(list_recv),
                          .c_start = ms_expr_start(call).offset,
                          .c_end = call->end.offset,
                          .scalar_elem = scalar_elem};
  const MsVisitor v = {.ctx = &scan,
                       .enter_expr = view_replace_enter_expr,
                       .leave_expr = view_replace_leave_expr,
                       .enter_stmt = view_replace_enter_stmt};
  ms_walk_decl(&v, decl);
  return !scan.unsafe;
}

/* ---- Lexical rules: MSL001, MSL002, MSL133, MSL143 ---- */

typedef struct LexCache {
  MsArena *arena;
  MsSpan source;
  bool lexed, ok;
  MsLexed lex;
} LexCache;

static bool lex_ready(LexCache *t) {
  if (!t->lexed) {
    MsDiag diag = {0};
    t->ok = ms_lex(t->arena, t->source, &t->lex, &diag);
    t->lexed = true;
  }
  return t->ok;
}

static bool outside_text(LexCache *t, size_t at) {
  if (!lex_ready(t)) return false;
  size_t lo = 0, hi = t->lex.ntokens;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (t->lex.tokens[mid].end.offset <= at) lo = mid + 1;
    else hi = mid;
  }
  return lo == t->lex.ntokens || !(t->lex.tokens[lo].kind == MS_T_String && t->lex.tokens[lo].pos.offset <= at);
}

static size_t trim_end_blanks(MsSpan line, size_t end) {
  while (end > 0 && ms_ascii_is_blank(line.ptr[end - 1])) end--;
  return end;
}

static bool floor_division_shape(MsSpan line, size_t slash) {
  const size_t before = trim_end_blanks(line, slash);
  const bool operand_end = before > 0 && (ms_ascii_is_alnum(line.ptr[before - 1]) || line.ptr[before - 1] == ')' ||
                                          line.ptr[before - 1] == ']' || line.ptr[before - 1] == '_');
  size_t start = slash + 2, stop = line.len;
  while (start < stop && (ms_ascii_is_blank(line.ptr[start]) || line.ptr[start] == '\r')) start++;
  while (stop > start && (ms_ascii_is_blank(line.ptr[stop - 1]) || line.ptr[stop - 1] == '\r')) stop--;
  while (stop > start && (line.ptr[stop - 1] == ')' || line.ptr[stop - 1] == ']')) stop--;
  size_t expr = before;
  while (expr > 0 && line.ptr[expr - 1] != '=' && line.ptr[expr - 1] != ':') expr--;
  bool names_a_value = false;
  for (size_t i = expr; i < before; i++) {
    names_a_value = names_a_value || ms_ascii_is_alpha(line.ptr[i]) || line.ptr[i] == '_';
  }
  if (!operand_end || !names_a_value || start >= stop || !ms_ascii_is_digit(line.ptr[start])) return false;
  for (size_t i = start; i < stop; i++) {
    if (!ms_ascii_is_digit(line.ptr[i]) && line.ptr[i] != '.') return false;
  }
  return true;
}

static bool tok_is(const MsLexed *lex, size_t at, MsTok kind, const char *text) {
  const MsToken *tok = &lex->tokens[at];
  return tok->kind == kind &&
         (text == NULL ||
          ms_span_is_text(ms_span_of(lex->source.ptr + tok->pos.offset, tok->end.offset - tok->pos.offset), text));
}

void ms_lint_source(MsArena *arena, MsSpan file, MsSpan source, MsLintFindingList *findings) {
  LexCache tokens = {.arena = arena, .source = source};
  size_t offset = 0;
  uint32_t line = 0;
  while (offset < source.len) {
    size_t end = source.len - offset;
    (void)ms_span_find_byte(ms_span_of(source.ptr + offset, source.len - offset), '\n', &end);
    end += offset;
    const size_t next = end < source.len ? end + 1 : end;
    line++;
    MsSpan body = ms_span_of(source.ptr + offset, end - offset);
    if (body.len > 0 && body.ptr[body.len - 1] == '\r') body.len--;
    const size_t trimmed = trim_end_blanks(body, body.len);
    if (trimmed != body.len && outside_text(&tokens, offset + trimmed)) {
      const MsPos start = {(uint32_t)(offset + trimmed), line, (uint32_t)trimmed + 1};
      const MsPos stop = {(uint32_t)(offset + body.len), line, (uint32_t)body.len + 1};
      MsLintFinding *found = ms_lint_add(findings, "MSL001", file, start, ms_span_of_text("Remove trailing whitespace"));
      found->has_fix = true;
      found->fix_pos = start;
      found->fix_end = stop;
      found->replacement = ms_span_of_text("");
    }
    size_t slash = 0;
    if (ms_span_find(body, ms_span_of_text("//"), &slash) && floor_division_shape(body, slash) &&
        outside_text(&tokens, offset + slash)) {
      ms_lint_add(findings, "MSL133", file, (MsPos){(uint32_t)(offset + slash), line, (uint32_t)slash + 1},
                  ms_span_of_text("`//` starts a comment, so everything after it is ignored; Int `/` already "
                                  "truncates, so write `a / 2` for a floor division"));
    }
    offset = next;
  }
  if (lex_ready(&tokens)) {
    const MsLexed *lex = &tokens.lex;
    for (size_t i = 0; i + 3 < lex->ntokens; i++) {
      const bool constant = tok_is(lex, i, MS_T_Name, "ConstPtr");
      if ((constant || tok_is(lex, i, MS_T_Name, "Ptr")) && tok_is(lex, i + 1, MS_T_LBracket, NULL) &&
          tok_is(lex, i + 2, MS_T_Name, "Void") && tok_is(lex, i + 3, MS_T_RBracket, NULL)) {
        ms_lint_add(findings, "MSL143", file, lex->tokens[i].pos,
                    ms_span_of_text(constant
                                        ? "`ConstPtr[Void]` hides what the pointer points at; declare `extern type Name` "
                                          "and write `ConstPtr[Name]`"
                                        : "`Ptr[Void]` hides what the pointer points at; declare `extern type Name` and "
                                          "write `Ptr[Name]`"));
      }
    }
  }
  if (source.len > 0 && source.ptr[source.len - 1] != '\n') {
    const MsPos eof = ms_lint_pos_at(source, source.len);
    MsLintFinding *found = ms_lint_add(findings, "MSL002", file, eof, ms_span_of_text("End the file with a newline"));
    found->has_fix = true;
    found->fix_pos = eof;
    found->fix_end = eof;
    found->replacement = ms_span_of_text("\n");
  }
}

/* ---- MSL159 (banned words) & MSL160 (`// Internal:` comments) ---- */

static bool is_upper(uint8_t c) { return c >= 'A' && c <= 'Z'; }
static bool is_lower(uint8_t c) { return c >= 'a' && c <= 'z'; }

static size_t banned_word_at(MsSpan source, size_t at, MsSpan word) {
  const bool starts = at == 0 || !ms_ascii_is_alnum(source.ptr[at - 1]) ||
                      (is_lower(source.ptr[at - 1]) && is_upper(source.ptr[at]));
  if (at + word.len > source.len || !starts || !ms_ascii_equal_fold(ms_span_of(source.ptr + at, word.len), word)) {
    return 0;
  }
  const size_t end = at + word.len;
  static const char *const PLURALS[] = {"", "s", "es"};
  for (size_t i = 0; i < MS_COUNT_OF(PLURALS); i++) {
    const size_t suffix = __builtin_strlen(PLURALS[i]);
    if (end + suffix <= source.len &&
        ms_ascii_equal_fold(ms_span_of(source.ptr + end, suffix), ms_span_of_text(PLURALS[i])) &&
        (end + suffix >= source.len || !ms_ascii_is_alnum(source.ptr[end + suffix]) ||
         is_upper(source.ptr[end + suffix]))) {
      return word.len + suffix;
    }
  }
  return 0;
}

static void lint_banned(MsArena *arena, const MsCheckProgram *program, uint32_t module_index,
                        const MsLintConfig *config, MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  const MsSpan file = ms_names_span(program->names, module->file), source = module->source;
  for (size_t at = 0; at < source.len;) {
    size_t end = at;
    while (end < source.len && source.ptr[end] != '\n') end++;
    size_t indent = at;
    while (indent < end && (source.ptr[indent] == ' ' || source.ptr[indent] == '\t')) indent++;
    if (ms_span_starts_with_text(ms_span_of(source.ptr + indent, end - indent), "// Internal:")) {
      ms_lint_add(findings, "MSL160", file, ms_lint_pos_at(source, indent),
                  ms_span_of_text("an `Internal:` comment marks a helper that callers should not use; "
                                  "write it as an unexported function and describe what it does"));
    }
    at = end + 1;
  }
  for (size_t at = 0; at < source.len; at++) {
    for (size_t i = 0; i < config->banned_count; i++) {
      const MsLintBanned *banned = &config->banned[i];
      for (size_t k = 0; k < banned->word_count; k++) {
        const size_t length = banned_word_at(source, at, banned->words[k]);
        if (length == 0) continue;
        ms_lint_add(findings, "MSL159", file, ms_lint_pos_at(source, at),
                    ms_message_format(arena, "`%S` is banned in this project (lint.banned in ms.toml); %S",
                                      ms_span_of(source.ptr + at, length), banned->message));
      }
    }
  }
}

/* ---- MSL116 & MSL136: effects ---- */

/* Byte offset directly after the last `// ms: allow_effect` line in the file's leading comment block. */
static size_t file_header_insert_offset(MsSpan source) {
  size_t at = 0;
  size_t last_allow_end = 0;
  while (at < source.len) {
    size_t line_end = at;
    while (line_end < source.len && source.ptr[line_end] != '\n') line_end++;
    const size_t next = line_end < source.len ? line_end + 1 : line_end;
    size_t trim = at;
    while (trim < line_end && (source.ptr[trim] == ' ' || source.ptr[trim] == '\t')) trim++;
    size_t content_end = line_end;
    if (content_end > trim && source.ptr[content_end - 1] == '\r') content_end--;
    if (trim == content_end) break; /* blank line ends the file header */
    const MsSpan line = ms_span_of(source.ptr + trim, content_end - trim);
    if (!ms_span_starts_with_text(line, "//")) break;
    if (ms_span_starts_with_text(line, "// ms:")) {
      const MsSpan rest = ms_span_trim(ms_span_of(line.ptr + 6, line.len - 6));
      if (ms_span_starts_with_text(rest, "allow_effect ") || ms_span_starts_with_text(rest, "allow_effect\t")) {
        last_allow_end = next;
      }
    }
    at = next;
  }
  return last_allow_end;
}

static void attach_allow_fix(MsArena *arena, MsLintFinding *finding, MsSpan source, const MsReachViolation *violation) {
  if (violation->package_cap || source.len == 0 || violation->decl_pos.offset > source.len) return;
  bool crlf = false;
  for (size_t i = 0; i + 1 < source.len && source.ptr[i] != '\n'; i++) {
    if (source.ptr[i] == '\r' && source.ptr[i + 1] == '\n') {
      crlf = true;
      break;
    }
  }
  size_t insert_at = 0;
  MsSpan indent = ms_span_of_text("");
  if (violation->file_header) {
    insert_at = file_header_insert_offset(source);
  } else {
    size_t line_start = violation->decl_pos.offset;
    while (line_start > 0 && source.ptr[line_start - 1] != '\n') line_start--;
    size_t indent_end = line_start;
    while (indent_end < source.len && (source.ptr[indent_end] == ' ' || source.ptr[indent_end] == '\t')) indent_end++;
    insert_at = line_start;
    indent = ms_span_of(source.ptr + line_start, indent_end - line_start);
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, indent);
  ms_strbuild_append_text(&text, "// ms: allow_effect ");
  ms_strbuild_append(&text, violation->effect);
  ms_strbuild_append_text(&text, crlf ? "\r\n" : "\n");
  finding->has_fix = true;
  finding->fix_pos = finding->fix_end = ms_lint_pos_at(source, insert_at);
  finding->replacement = ms_message_take_builder(arena, &text);
}

static void lint_effects(MsArena *arena, const MsCheckProgram *program, const MsReach *reach,
                         MsLintFindingList *findings) {
  for (uint32_t i = 0; i < reach->directive_issue_count; i++) {
    const MsEffectDirectiveIssue *issue = &reach->directive_issues[i];
    ms_lint_add(findings, "MSL136", ms_names_span(program->names, issue->file), issue->pos, issue->message);
  }
  for (uint32_t i = 0; i < reach->violation_count; i++) {
    const MsReachViolation *v = &reach->violations[i];
    MsStrBuild message = ms_strbuild_new();
    ms_effect_message(&message, v->path_count > 0 ? v->path[0] : ms_span_of_text("this function"), v);
    MsLintFinding *finding = ms_lint_add(findings, "MSL116", ms_names_span(program->names, v->file), v->pos,
                                         ms_message_take_builder(arena, &message));
    if (v->package_cap) {
      finding->severity = MS_LINT_ERROR;
      finding->unsuppressible = true;
    }
    MsSpan src = {0};
    for (uint32_t m = 0; m < program->user_modules; m++) {
      if (program->modules.ptr[m].file == v->file) {
        src = program->modules.ptr[m].source;
        break;
      }
    }
    attach_allow_fix(arena, finding, src, v);
  }
}

/* ---- Settings and `// ms: allow <code> <reason>` filtering (MSL155) ---- */

typedef enum Allowance { ALLOW_NONE, ALLOW_NO_REASON, ALLOW_GIVEN } Allowance;

static size_t line_start_offset(MsSpan source, size_t line) {
  size_t at = 0;
  for (size_t n = 1; n < line && at < source.len; n++) {
    while (at < source.len && source.ptr[at] != '\n') at++;
    at++;
  }
  return at < source.len ? at : source.len;
}

static Allowance allowed_above(MsSpan source, size_t line, MsSpan code, uint32_t *at_line) {
  static const char ALLOW[] = "// ms: allow ";
  Allowance found = ALLOW_NONE;
  size_t end = line_start_offset(source, line);
  for (size_t above = line; above > 1 && end > 0; above--) {
    size_t start = end - 1;
    while (start > 0 && source.ptr[start - 1] != '\n') start--;
    size_t e = start;
    while (e < source.len && source.ptr[e] != '\n') e++;
    while (e > start && source.ptr[e - 1] == '\r') e--;
    const MsSpan trimmed = ms_span_trim(ms_span_of(source.ptr + start, e - start));
    if (!ms_span_starts_with_text(trimmed, "//")) break;
    Allowance one = ALLOW_NONE;
    if (ms_span_starts_with_text(trimmed, ALLOW)) {
      const MsSpan rest = ms_span_trim(ms_span_of(trimmed.ptr + sizeof ALLOW - 1, trimmed.len - (sizeof ALLOW - 1)));
      size_t word = 0;
      while (word < rest.len && rest.ptr[word] != ' ' && rest.ptr[word] != '\t') word++;
      if (ms_ascii_equal_fold(ms_span_of(rest.ptr, word), code)) {
        one = ms_span_trim(ms_span_of(rest.ptr + word, rest.len - word)).len == 0 ? ALLOW_NO_REASON : ALLOW_GIVEN;
      }
    }
    if (one > found) {
      found = one;
      *at_line = (uint32_t)(above - 1);
    }
    end = start;
  }
  return found;
}

static void apply_settings(MsArena *arena, const MsCheckProgram *program, const MsLintConfig *config, size_t from,
                           MsLintFindingList *findings) {
  for (size_t i = 0; i < config->rule_count; i++) {
    const MsLintSetting *setting = &config->rules[i];
    if (ms_lint_rule(setting->code) == NULL) {
      ms_lint_add(findings, "MSL155", ms_span_of_text("ms.toml"), setting->at,
                  ms_message_format(arena,
                                    "[lint.rules] sets %S, which is not a known MSL<code> lint rule; remove it or "
                                    "fix the code",
                                    setting->code));
    }
  }
  const size_t count = findings->len;
  size_t kept = from;
  for (size_t i = from; i < count; i++) {
    MsLintFinding finding = findings->ptr[i];
    if (finding.unsuppressible) {
      findings->ptr[kept++] = finding;
      continue;
    }
    MsLintLevel level = MS_LEVEL_OFF;
    const bool listed = ms_lint_config_level(config, ms_span_of_text(finding.code), &level);
    if (listed && level == MS_LEVEL_OFF) continue;
    if (listed) finding.severity = level == MS_LEVEL_ERROR ? MS_LINT_ERROR : MS_LINT_WARNING;
    MsSpan src = {0};
    for (uint32_t m = 0; m < program->modules.len; m++) {
      if (ms_span_equal(ms_names_span(program->names, program->modules.ptr[m].file), finding.file)) {
        src = program->modules.ptr[m].source;
        break;
      }
    }
    uint32_t at_line = 0;
    const Allowance allowance = allowed_above(src, finding.pos.line, ms_span_of_text(finding.code), &at_line);
    if (allowance == ALLOW_GIVEN) continue;
    findings->ptr[kept++] = finding;
    if (allowance == ALLOW_NO_REASON) {
      ms_lint_add(findings, "MSL155", finding.file,
                  (MsPos){.offset = (uint32_t)line_start_offset(src, at_line), .line = at_line, .column = 1},
                  ms_message_format(arena, "`// ms: allow %s` needs a reason after the code", finding.code));
    }
  }
  for (size_t i = count; i < findings->len; i++) findings->ptr[kept++] = findings->ptr[i];
  findings->len = kept;
}

/* ---- Ordering and entry point ---- */

static int64_t compare_semantic(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsLintFinding *a = (const void *)left, *b = (const void *)right;
  int order = ms_span_compare(a->file, b->file);
  if (order == 0) order = a->pos.offset == b->pos.offset ? 0 : (a->pos.offset < b->pos.offset ? -1 : 1);
  if (order == 0) order = __builtin_strcmp(a->code, b->code);
  return order < 0 ? -1 : order > 0;
}

static int64_t compare_position(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsLintFinding *a = (const void *)left, *b = (const void *)right;
  int order = ms_span_compare(a->file, b->file);
  if (order == 0) order = a->pos.line == b->pos.line ? 0 : (a->pos.line < b->pos.line ? -1 : 1);
  if (order == 0) order = a->pos.column == b->pos.column ? 0 : (a->pos.column < b->pos.column ? -1 : 1);
  return order;
}

static bool is_skipped(const MsCheckProgram *program, MsSpan file) {
  return !program->all_std && ms_span_starts_with_text(file, "@std/");
}

void ms_lint_modules(MsArena *arena, const MsCheckProgram *program, const MsLintConfig *given,
                     MsLintFindingList *findings) {
  const MsLintConfig defaults = ms_lint_config_default();
  const MsLintConfig *config = given != NULL ? given : &defaults;
  const size_t first = findings->len;
  for (size_t i = 0; i < program->modules.len; i++) {
    const MsModuleInfo *module = &program->modules.ptr[i];
    const MsSpan file = ms_names_span(program->names, module->file);
    if (!is_skipped(program, file)) ms_lint_source(arena, file, module->source, findings);
  }
  if (program->diagnostics.len == 0) {
    const size_t lexical = findings->len;
    const MsReach reach = ms_check_effects(program, arena);
    for (uint32_t i = 0; i < program->modules.len; i++) {
      if (!is_skipped(program, ms_names_span(program->names, program->modules.ptr[i].file))) {
        ms_lint_imports(arena, program, i, findings);
        ms_lint_checks(arena, program, i, findings);
        ms_lint_matches(arena, program, i, findings);
        ms_lint_recursion(arena, program, i, findings);
        ms_lint_idioms(arena, program, i, &reach, findings);
        lint_banned(arena, program, i, config, findings);
        ms_lint_terse(arena, program, i, findings);
        ms_lint_metrics(arena, program, i, config, findings);
      }
    }
    lint_effects(arena, program, &reach, findings);
    ms_lint_project_size(arena, program, config, findings);
    if (findings->len - lexical > 1) {
      ms_sort((uint8_t *)(findings->ptr + lexical), findings->len - lexical, sizeof(MsLintFinding), compare_semantic,
              NULL);
    }
    size_t kept = lexical;
    for (size_t i = lexical; i < findings->len; i++) {
      if (!is_skipped(program, findings->ptr[i].file)) findings->ptr[kept++] = findings->ptr[i];
    }
    findings->len = kept;
  }
  apply_settings(arena, program, config, first, findings);
  ms_sort((uint8_t *)findings->ptr, findings->len, sizeof(MsLintFinding), compare_position, NULL);
}
