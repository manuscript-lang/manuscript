/* compiler/own/expr_text.c: how a diagnostic names an expression and formats own-pass diagnostics. */
#include "compiler/own/own_internal.h"

void ms_own_expr_text(MsStrBuild *out, const MsNames *names, const MsExpr *expr) {
  MsExpr *left = NULL;
  MsExpr *index = NULL;
  if (expr->kind == MS_E_NAME) {
    ms_strbuild_append(out, ms_names_span(names, expr->u.sym));
  } else if (expr->kind == MS_E_MEMBER) {
    ms_own_expr_text(out, names, expr->u.member.left);
    ms_strbuild_append_text(out, ".");
    ms_strbuild_append(out, ms_names_span(names, expr->u.member.name));
  } else if (expr->kind == MS_E_CALL) {
    ms_own_expr_text(out, names, expr->u.call.callee);
    ms_strbuild_append_text(out, "(..)");
  } else if (ms_expr_index(expr, &left, &index)) {
    ms_own_expr_text(out, names, left);
    ms_strbuild_append_text(out, "[..]");
  } else {
    ms_strbuild_append_text(out, "this value");
  }
}

static bool own_fmt_ext(MsStrBuild *out, const MsCheckProgram *program, char verb, va_list *ap) {
  if (verb != 'E') {
    return false;
  }
  ms_own_expr_text(out, program->names, va_arg(*ap, const MsExpr *));
  return true;
}

void ms_own_appendf(const MsCheckProgram *program, MsStrBuild *out, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(program, out, own_fmt_ext, fmt, &ap);
  va_end(ap);
}

void ms_own_reportf(MsCheckProgram *program, uint32_t module, MsPos pos, const char *fmt, ...) {
  MsStrBuild text = ms_strbuild_new();
  va_list ap;
  va_start(ap, fmt);
  ms_check_appendf_va(program, &text, own_fmt_ext, fmt, &ap);
  va_end(ap);
  ms_check_report(program, module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}
