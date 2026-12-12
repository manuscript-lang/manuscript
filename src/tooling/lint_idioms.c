/* Owns the idiom rules of lint.h: an integer literal converted at run time instead of written with its type (MSL144),
 * constant text parsed at run time (MSL145), and a private function that only forwards to another (MSL146). */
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

/* `1.to_uint8()`, `300.to_int16_wrapping()`: an integer conversion method. */
static bool is_int_conversion(MsSpan name) {
  return ms_span_starts_with_text(name, "to_int") || ms_span_starts_with_text(name, "to_uint");
}

static void literal_conversion(const Scan *scan, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER || callee->u.member.left->kind != MS_E_NUMBER || call->u.call.args.len != 0) {
    return;
  }
  const MsSpan method = ms_names_span(scan->program->names, callee->u.member.name);
  if (!is_int_conversion(method)) {
    return;
  }
  const MsSpan digits = ms_names_span(scan->program->names, callee->u.member.left->u.sym);
  ms_lint_add(scan->findings, "MSL144", scan->file, ms_expr_start(call),
              ms_message_format(scan->arena,
                                "`%S.%S()` converts a literal at run time; give the binding or parameter the type "
                                "(`x UInt8 := %S`) so the literal takes it and is range-checked at compile time",
                                digits, method, digits));
}

static bool is_plain_text(const MsExpr *expr) {
  if (expr->kind != MS_E_TEXT) {
    return false;
  }
  for (uint32_t i = 0; i < expr->u.text.len; i++) {
    if (expr->u.text.ptr[i].expr != NULL) {
      return false;
    }
  }
  return true;
}

/* Whether `expr` is text fixed at compile time: a literal without interpolation, or a top-level `const` of one. */
static bool is_constant_text(const Scan *scan, const MsExpr *expr) {
  if (is_plain_text(expr)) {
    return true;
  }
  if (expr->kind != MS_E_NAME || ms_facts_ref(&scan->module->facts, expr->id)->kind != MS_REF_CONSTANT) {
    return false;
  }
  for (uint32_t i = 0; i < scan->module->tree->ndecls; i++) {
    const MsDecl *decl = scan->module->tree->decls[i];
    if (decl->kind == MS_D_CONST && decl->u.konst.name == expr->u.sym && decl->u.konst.value != NULL) {
      return is_plain_text(decl->u.konst.value);
    }
  }
  return false;
}

static void parsed_constant(const Scan *scan, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER) {
    return;
  }
  const MsSpan method = ms_names_span(scan->program->names, callee->u.member.name);
  if ((!ms_span_is_text(method, "lines") && !ms_span_is_text(method, "split")) ||
      !is_constant_text(scan, callee->u.member.left)) {
    return;
  }
  ms_lint_add(scan->findings, "MSL145", scan->file, ms_expr_start(call),
              ms_message_format(scan->arena,
                                "`%S()` splits fixed text every time it runs; write the pieces as a List or Map `const` "
                                "so nothing is parsed at run time",
                                method));
}

static void visit(void *context, const MsExpr *expr) {
  const Scan *scan = context;
  if (expr->kind == MS_E_CALL) {
    literal_conversion(scan, expr);
    parsed_constant(scan, expr);
  }
}

/* The call a function body consists of, or NULL: the body is one `return call(...)` or one call statement. */
static const MsExpr *only_call(MsStmts body) {
  if (body.len != 1 || (body.ptr[0]->kind != MS_S_RETURN && body.ptr[0]->kind != MS_S_CALL)) {
    return NULL;
  }
  const MsExpr *expr = body.ptr[0]->u.expr;
  return expr != NULL && expr->kind == MS_E_CALL ? expr : NULL;
}

static bool passes_params_in_order(const MsFunc *func, const MsExpr *call) {
  if (func->params.len == 0 || call->u.call.args.len != func->params.len) {
    return false;
  }
  for (uint32_t i = 0; i < func->params.len; i++) {
    const MsParam *param = func->params.ptr[i];
    const MsArg *arg = &call->u.call.args.ptr[i];
    if (param->def != NULL || param->is_mutable || param->holding || arg->has_name ||
        arg->value == NULL || arg->value->kind != MS_E_NAME || arg->value->u.sym != param->name) {
      return false;
    }
  }
  return true;
}

/* Whether the call passes every argument as written, with no default filled in and no conversion applied to an
 * argument or to the result: only then is calling the target directly the same program. */
static bool is_plain_forward(const Scan *scan, const MsExpr *call) {
  const MsFacts *facts = &scan->module->facts;
  const MsCall *info = ms_facts_call(facts, call->id);
  if (info == NULL || info->arg_count != call->u.call.args.len || ms_facts_conversion(facts, call->id) != NULL) {
    return false;
  }
  for (uint32_t i = 0; i < info->arg_count; i++) {
    if (info->args[i].source != MS_ARG_WRITTEN || ms_facts_conversion(facts, call->u.call.args.ptr[i].value->id) != NULL) {
      return false;
    }
  }
  return true;
}

/* Whether the module's function `name` is itself only a call to `back`: two wrappers of each other. */
static bool forwards_back(const Scan *scan, MsName name, MsName back) {
  for (uint32_t i = 0; i < scan->module->tree->ndecls; i++) {
    const MsDecl *decl = scan->module->tree->decls[i];
    if (decl->kind != MS_D_FN || decl->u.fn.name != name) {
      continue;
    }
    const MsExpr *call = only_call(decl->u.fn.body);
    return call != NULL && call->u.call.callee->kind == MS_E_NAME && call->u.call.callee->u.sym == back;
  }
  return false;
}

static void forwarding_wrapper(const Scan *scan, const MsDecl *decl) {
  const MsFunc *func = &decl->u.fn;
  const MsExpr *call = only_call(func->body);
  if (decl->is_exported || call == NULL || func->type_params.len != 0 || call->u.call.callee->kind != MS_E_NAME ||
      call->u.call.callee->u.sym == func->name || !passes_params_in_order(func, call) ||
      !is_plain_forward(scan, call) || forwards_back(scan, call->u.call.callee->u.sym, func->name)) {
    return;
  }
  const MsSpan target = ms_names_span(scan->program->names, call->u.call.callee->u.sym);
  const MsSpan name = ms_names_span(scan->program->names, func->name);
  ms_lint_add(scan->findings, "MSL146", scan->file, decl->pos,
              ms_message_format(scan->arena,
                                "`%S` only passes its parameters to `%S`; call `%S` where `%S` is called, or give the "
                                "wrapper work of its own",
                                name, target, target, name));
}

static bool is_test_file(MsSpan file) {
  return file.len >= 8 && ms_span_is_text(ms_span_of(file.ptr + file.len - 8, 8), "_test.ms");
}

void ms_lint_idioms(MsArena *arena, const MsCheckProgram *program, uint32_t module_index, MsLintFindingList *findings) {
  const MsModuleInfo *module = &program->modules.ptr[module_index];
  const MsSpan file = ms_names_span(program->names, module->file);
  if (module->tree == NULL || is_test_file(file)) {
    return;
  }
  Scan scan = {arena, program, module, file, findings};
  const MsVisitor visitor = {.ctx = &scan, .expr = visit};
  for (uint32_t i = 0; i < module->tree->ndecls; i++) {
    const MsDecl *decl = module->tree->decls[i];
    if (decl->kind == MS_D_FN) {
      forwarding_wrapper(&scan, decl);
    }
    if (decl->kind != MS_D_TEST) {
      ms_walk_decl(&visitor, decl);
    }
  }
}
