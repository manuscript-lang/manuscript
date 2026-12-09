/* Owns the call and resource rules of lint.h: scope-closed resources with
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
/* Which of a resource's own methods a scan has seen: a consuming `close`, and `flush` or else `commit`. */
typedef struct Closing { const MsCheckProgram *program; bool has_close; const char *flush_name; } Closing;

static void note_closing(void *ctx, const MsMethodEntry *entry) {
  Closing *closing = ctx;
  const MsTyTable *types = &closing->program->types;
  if (entry->ty == MS_TY_NONE || ms_ty_kind(types, entry->ty) != MS_TY_FUNCTION || ms_ty_param_count(types, entry->ty) != 0 ||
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

/* The method a resource type must have called before its scope closes it, or NULL. */
static const char *unflushed_method(const MsCheckProgram *program, MsTy ty) {
  if (ms_check_def_of(program, ty) == NULL) {
    return NULL;
  }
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

/* Every statement list the walk reaches (bodies, branches, loops, arms, lambdas) is scanned once. */
static void scan_block_resources(void *context, MsStmts body) {
  Scan *scan = context;
  for (uint32_t i = 0; i < body.len; i++) {
    const MsStmt *stmt = body.ptr[i];
    if (stmt->kind != MS_S_BIND || stmt->u.bind.pattern == NULL || stmt->u.bind.pattern->kind != MS_P_NAME ||
        stmt->u.bind.value == NULL) {
      continue;
    }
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
}

static void visit(void *context, const MsExpr *expr) {
  Scan *scan = context;
  if (expr->kind == MS_E_TEXT) {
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
  const MsVisitor visitor = {.ctx = &scan, .expr = visit, .block = scan_block_resources};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    ms_walk_decl(&visitor, module->tree->decls[i]);
  }
}
