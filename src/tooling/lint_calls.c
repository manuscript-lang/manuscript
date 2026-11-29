/* Owns the call and resource rules of lint.h: `Optional.get()` without a default (MSL110), scope-closed resources with
 * an uncalled `flush`/`commit` (MSL114), and an integer literal interpolated into text (MSL117). */
#include "base/message.h"
#include "compiler/syntax/walk.h"
#include "tooling/lint.h"

typedef struct Scan {
  MsArena *arena;
  const MsCheckProgram *program;
  const MsModuleInfo *module;
  MsSpan file;
  MsLintFindingList *findings;
} Scan;

/* `x.get()` on an Optional faults when the value is absent. */
static void optional_get(Scan *scan, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER || call->u.call.args.len != 0 ||
      !ms_span_is_text(ms_names_span(scan->program->names, callee->u.member.name), "get")) {
    return;
  }
  const MsTy ty = ms_facts_type(&scan->module->facts, callee->u.member.left->id);
  if (ty != MS_TY_NONE && ms_ty_is(&scan->program->types, ty, MS_BUILTIN_Optional)) {
    ms_lint_add(scan->findings, "MSL110", scan->file, call->pos,
                ms_span_of_text("Optional.get() without a default faults when the value is absent; use 'if value := "
                                "...', use get_or(default), or get_or_else"));
  }
}

/* `f"\d{4}"` reads as a regex quantifier but interpolates the number 4. */
static void interpolated_number(Scan *scan, const MsExpr *text) {
  for (uint32_t i = 0; i < text->u.text.len; i++) {
    const MsExpr *inner = text->u.text.ptr[i].expr;
    if (inner == NULL || inner->kind != MS_E_NUMBER) {
      continue;
    }
    const MsSpan digits = ms_names_span(scan->program->names, inner->u.sym);
    bool plain = digits.len > 0;
    for (size_t k = 0; k < digits.len; k++) {
      plain = plain && digits.ptr[k] >= '0' && digits.ptr[k] <= '9';
    }
    if (!plain) {
      continue;
    }
    ms_lint_add(scan->findings, "MSL117", scan->file, inner->pos,
                ms_message_format(scan->arena,
                                  "`{%S}` interpolates the number %S, not a literal brace; write `\\{%S\\}` for braces "
                                  "(a regex quantifier), or use `r\"...\"` raw text",
                                  digits, digits, digits));
  }
}

/* Whether `ty` is a closeable type with a zero-argument `flush` or `commit` method returning a Result. */
static const char *unflushed_method(const MsCheckProgram *program, MsTy ty) {
  const MsDef *def = ms_check_def_of(program, ty);
  if (def == NULL) {
    return NULL;
  }
  bool has_close = false;
  const char *flush_name = NULL;
  const MsTyTable *types = &program->types;
  for (size_t i = 0; i < program->methods.len; i++) {
    const MsMethodEntry *entry = &program->methods.ptr[i];
    const MsDef *rdef = ms_check_def_of(program, entry->receiver);
    if (rdef == NULL || rdef->symbol != def->symbol || entry->ty == MS_TY_NONE ||
        ms_ty_kind(types, entry->ty) != MS_TY_FUNCTION || ms_ty_param_count(types, entry->ty) != 0) {
      continue;
    }
    const MsTy ret = ms_ty_result(types, entry->ty);
    if (!ms_ty_is(types, ret, MS_BUILTIN_Result)) {
      continue;
    }
    const MsSpan name = ms_names_span(program->names, entry->name);
    if (entry->source != NULL && entry->source->consuming && ms_span_is_text(name, "close")) {
      has_close = true;
    } else if (ms_span_is_text(name, "flush")) {
      flush_name = "flush";
    } else if (ms_span_is_text(name, "commit") && flush_name == NULL) {
      flush_name = "commit";
    }
  }
  return has_close ? flush_name : NULL;
}

typedef struct FlushUse {
  const MsCheckProgram *program;
  MsName name;
  bool satisfied; /* flush(), commit(), close(), or moved/escaped */
} FlushUse;

static void flush_expr(void *context, const MsExpr *expr) {
  FlushUse *use = context;
  if (use->satisfied) {
    return;
  }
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
        use->satisfied = true; /* passed to another function or constructor */
        return;
      }
    }
  } else if (expr->kind == MS_E_LAMBDA) {
    /* A closure in the same scope may capture or flush the binding; scan conservatively. */
    use->satisfied = true;
  }
}

static void flush_stmt(void *context, const MsStmt *stmt) {
  FlushUse *use = context;
  if (use->satisfied) {
    return;
  }
  if (stmt->kind == MS_S_RETURN && stmt->u.expr != NULL) {
    if (stmt->u.expr->kind == MS_E_NAME && stmt->u.expr->u.sym == use->name) {
      use->satisfied = true;
    }
  } else if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.value != NULL &&
             stmt->u.assign.value->kind == MS_E_NAME && stmt->u.assign.value->u.sym == use->name) {
    use->satisfied = true;
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.value != NULL &&
             stmt->u.bind.value->kind == MS_E_NAME && stmt->u.bind.value->u.sym == use->name) {
    use->satisfied = true;
  }
}

static void scan_block_resources(Scan *scan, MsStmts body);

static void scan_expr_blocks(void *context, const MsExpr *expr) {
  Scan *scan = context;
  if (expr->kind == MS_E_LAMBDA) {
    scan_block_resources(scan, expr->u.lambda.body);
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t i = 0; i < expr->u.match.arms.len; i++) {
      scan_block_resources(scan, expr->u.match.arms.ptr[i]->body);
    }
  }
}

static void scan_block_resources(Scan *scan, MsStmts body) {
  for (uint32_t i = 0; i < body.len; i++) {
    const MsStmt *stmt = body.ptr[i];
    if (stmt->kind == MS_S_IF) {
      scan_block_resources(scan, stmt->u.branch.body);
      scan_block_resources(scan, stmt->u.branch.else_body);
    } else if (stmt->kind == MS_S_WHILE) {
      scan_block_resources(scan, stmt->u.loop.body);
    } else if (stmt->kind == MS_S_FOR) {
      scan_block_resources(scan, stmt->u.each.body);
    } else if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern != NULL &&
               stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.value != NULL) {
      const MsName name = stmt->u.bind.pattern->u.name;
      const MsSpan text = ms_names_span(scan->program->names, name);
      if (ms_span_is_text(text, "_")) {
        continue;
      }
      const MsTy ty = ms_facts_type(&scan->module->facts, stmt->u.bind.value->id);
      const char *method = ty != MS_TY_NONE ? unflushed_method(scan->program, ty) : NULL;
      if (method == NULL) {
        continue;
      }
      FlushUse use = {.program = scan->program, .name = name, .satisfied = false};
      const MsVisitor finder = {.ctx = &use, .stmt = flush_stmt, .expr = flush_expr};
      for (uint32_t j = i + 1; j < body.len && !use.satisfied; j++) {
        ms_walk_stmt(&finder, body.ptr[j]);
      }
      if (!use.satisfied) {
        ms_lint_add(scan->findings, "MSL114", scan->file, stmt->pos,
                    ms_message_format(scan->arena,
                                      "Resource '%S' is closed at scope end without calling %s(); call %S.%s()? "
                                      "before the scope ends, or close it explicitly",
                                      text, method, text, method));
      }
    }
    const MsVisitor nested = {.ctx = scan, .expr = scan_expr_blocks};
    ms_walk_stmt(&nested, stmt);
  }
}

static void visit(void *context, const MsExpr *expr) {
  Scan *scan = context;
  if (expr->kind == MS_E_CALL) {
    optional_get(scan, expr);
  } else if (expr->kind == MS_E_TEXT) {
    interpolated_number(scan, expr);
  }
}

void ms_lint_calls(MsArena *arena, const MsCheckProgram *program, uint32_t module_index,
                   MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  if (module->tree == NULL) {
    return;
  }
  Scan scan = {arena, program, module, ms_names_span(program->names, module->file), findings};
  const MsVisitor visitor = {.ctx = &scan, .expr = visit};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    ms_walk_decl(&visitor, decl);
    if (decl->kind == MS_D_FN) {
      scan_block_resources(&scan, decl->u.fn.body);
    } else if (decl->kind == MS_D_TEST) {
      scan_block_resources(&scan, decl->u.test.body);
    } else if (decl->kind == MS_D_IMPL) {
      for (uint32_t m = 0; m < decl->u.impl.methods.len; m++) {
        scan_block_resources(&scan, decl->u.impl.methods.ptr[m]->func.body);
      }
    }
  }
}
